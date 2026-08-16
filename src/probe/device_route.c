/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Visibility and logical change-epoch probe for fatso.device.
 */

#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <exec/errors.h>
#include <exec/interrupts.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "device/fatso_device.h"

#define ROUTE_UNIT_COUNT 2
#define ROUTE_FAT_VIEW 0
#define ROUTE_NATIVE_VIEW 1
#define SECTOR_SIZE 512

static ULONG write_test_offset = 40UL * SECTOR_SIZE;

struct RouteUnit {
  struct IOExtTD *io;
  UBYTE *buffer;
  ULONG change;
  ULONG state;
  int opened;
};

static void prepare_command(struct IOExtTD *io, UWORD command, APTR data,
                            ULONG length, ULONG offset) {
  io->iotd_Req.io_Command = command;
  io->iotd_Req.io_Flags = 0;
  io->iotd_Req.io_Error = 0;
  io->iotd_Req.io_Actual = 0;
  io->iotd_Req.io_Length = length;
  io->iotd_Req.io_Data = data;
  io->iotd_Req.io_Offset = offset;
  io->iotd_Count = 0;
  io->iotd_SecLabel = NULL;
}

static LONG query_value(struct RouteUnit *unit, UWORD command, ULONG *value) {
  prepare_command(unit->io, command, NULL, 0, 0);
  DoIO((struct IORequest *)unit->io);
  if (unit->io->iotd_Req.io_Error == 0)
    *value = unit->io->iotd_Req.io_Actual;
  return unit->io->iotd_Req.io_Error;
}

static LONG query_geometry(struct RouteUnit *unit, struct DriveGeometry *dg) {
  memset(dg, 0, sizeof(*dg));
  prepare_command(unit->io, TD_GETGEOMETRY, dg, sizeof(*dg), 0);
  DoIO((struct IORequest *)unit->io);
  return unit->io->iotd_Req.io_Error;
}

static LONG sector_command(struct RouteUnit *unit, UWORD command, APTR buffer,
                           ULONG offset, ULONG maximum_change) {
  prepare_command(unit->io, command, buffer, SECTOR_SIZE, offset);
  unit->io->iotd_Count = maximum_change;
  DoIO((struct IORequest *)unit->io);
  return unit->io->iotd_Req.io_Error;
}

static LONG sector_read_with_retry(struct RouteUnit *unit, UWORD command,
                                   APTR buffer, ULONG offset,
                                   ULONG maximum_change) {
  LONG error = TDERR_NotSpecified;
  int attempt;

  for (attempt = 0; attempt < 3; attempt++) {
    error = sector_command(unit, command, buffer, offset, maximum_change);
    if (error == 0 || error == TDERR_DiskChanged)
      break;
  }
  return error;
}

static LONG read_with_command(struct RouteUnit *unit, UWORD command,
                              ULONG maximum_change) {
  return sector_command(unit, command, unit->buffer, 0, maximum_change);
}

static LONG read_visible_with_retry(struct RouteUnit *unit, UWORD command,
                                    ULONG maximum_change) {
  LONG error = TDERR_NotSpecified;
  int attempt;

  for (attempt = 0; attempt < 3; attempt++) {
    error = read_with_command(unit, command, maximum_change);
    if (error == 0 || error == TDERR_DiskChanged)
      break;
  }
  return error;
}

static LONG extended_status_command(struct RouteUnit *unit, UWORD command,
                                    ULONG maximum_change) {
  prepare_command(unit->io, command, NULL, 0, 0);
  unit->io->iotd_Count = maximum_change;
  DoIO((struct IORequest *)unit->io);
  return unit->io->iotd_Req.io_Error;
}

static int test_logical_geometry(struct RouteUnit units[ROUTE_UNIT_COUNT],
                                 ULONG expected_sectors, ULONG stale_maximum,
                                 int test_stale, int test_writes) {
  struct DriveGeometry fat;
  struct DriveGeometry native;
  ULONG beyond_offset;
  LONG error;
  int failures = 0;

  error = query_geometry(&units[ROUTE_FAT_VIEW], &fat);
  if (error != 0 || fat.dg_SectorSize != SECTOR_SIZE ||
      fat.dg_TotalSectors != expected_sectors ||
      units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual != sizeof(fat)) {
    printf("FAIL FAT geometry error=%ld actual=%lu sector=%lu total=%lu "
           "expected=%lu\n",
           error, units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual,
           fat.dg_SectorSize, fat.dg_TotalSectors, expected_sectors);
    failures++;
  } else {
    printf("PASS FAT geometry total=%lu cylinders=%lu heads=%lu track=%lu\n",
           fat.dg_TotalSectors, fat.dg_Cylinders, fat.dg_Heads,
           fat.dg_TrackSectors);
  }

  error = query_geometry(&units[ROUTE_NATIVE_VIEW], &native);
  if (error != 0 || native.dg_SectorSize != SECTOR_SIZE ||
      native.dg_TotalSectors < expected_sectors) {
    printf("FAIL physical geometry error=%ld sector=%lu total=%lu\n", error,
           native.dg_SectorSize, native.dg_TotalSectors);
    failures++;
  } else {
    printf("PASS physical geometry remains total=%lu\n",
           native.dg_TotalSectors);
  }

  if (expected_sectors == 0 || expected_sectors > 0x007fffffUL)
    return failures;
  error = sector_command(&units[ROUTE_FAT_VIEW], CMD_READ,
                         units[ROUTE_FAT_VIEW].buffer,
                         (expected_sectors - 1) * SECTOR_SIZE, 0);
  if (error != 0 ||
      units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual != SECTOR_SIZE) {
    printf("FAIL final logical sector error=%ld actual=%lu\n", error,
           units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS final logical sector\n");
  }

  beyond_offset = expected_sectors * SECTOR_SIZE;
  error = sector_command(&units[ROUTE_FAT_VIEW], CMD_READ,
                         units[ROUTE_FAT_VIEW].buffer, beyond_offset, 0);
  if (error != TDERR_BadSecPreamble ||
      units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual != 0) {
    printf("FAIL classic logical read bound error=%ld actual=%lu\n", error,
           units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS classic logical read bound\n");
  }
  error = sector_command(&units[ROUTE_FAT_VIEW], ETD_READ,
                         units[ROUTE_FAT_VIEW].buffer, beyond_offset,
                         units[ROUTE_FAT_VIEW].change);
  if (error != TDERR_BadSecPreamble ||
      units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual != 0) {
    printf("FAIL extended logical read bound error=%ld actual=%lu\n", error,
           units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS extended logical read bound\n");
  }
  if (test_writes) {
    error = sector_command(&units[ROUTE_FAT_VIEW], CMD_WRITE,
                           units[ROUTE_FAT_VIEW].buffer, beyond_offset, 0);
    if (error != TDERR_BadSecPreamble ||
        units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual != 0) {
      printf("FAIL classic logical write bound error=%ld actual=%lu\n", error,
             units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual);
      failures++;
    } else {
      printf("PASS classic logical write bound\n");
    }
    error = sector_command(&units[ROUTE_FAT_VIEW], ETD_WRITE,
                           units[ROUTE_FAT_VIEW].buffer, beyond_offset,
                           units[ROUTE_FAT_VIEW].change);
    if (error != TDERR_BadSecPreamble ||
        units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual != 0) {
      printf("FAIL extended logical write bound error=%ld actual=%lu\n", error,
             units[ROUTE_FAT_VIEW].io->iotd_Req.io_Actual);
      failures++;
    } else {
      printf("PASS extended logical write bound\n");
    }
  }
  if (test_stale) {
    error = sector_command(&units[ROUTE_FAT_VIEW], ETD_READ,
                           units[ROUTE_FAT_VIEW].buffer, beyond_offset,
                           stale_maximum);
    if (error != TDERR_DiskChanged) {
      printf("FAIL stale epoch precedes logical bound error=%ld\n", error);
      failures++;
    } else {
      printf("PASS stale epoch precedes logical bound\n");
    }
  }
  return failures;
}

static void make_write_pattern(UBYTE *pattern, const UBYTE *original,
                               UBYTE salt) {
  ULONG offset;

  for (offset = 0; offset < SECTOR_SIZE; offset++)
    pattern[offset] = original[offset] ^ (UBYTE)(salt + offset * 37UL);
}

static int check_sector(const char *label, struct RouteUnit *unit,
                        const UBYTE *expected) {
  LONG error = sector_read_with_retry(unit, CMD_READ, unit->buffer,
                                      write_test_offset, 0);

  if (error != 0 || unit->io->iotd_Req.io_Actual != SECTOR_SIZE ||
      memcmp(unit->buffer, expected, SECTOR_SIZE) != 0) {
    printf("FAIL %s readback error=%ld actual=%lu match=%ld\n", label, error,
           unit->io->iotd_Req.io_Actual,
           (LONG)(memcmp(unit->buffer, expected, SECTOR_SIZE) == 0));
    return 1;
  }
  printf("PASS %s readback\n", label);
  return 0;
}

static int restore_sector(struct RouteUnit *unit, const UBYTE *original) {
  LONG error = sector_command(unit, ETD_WRITE, (APTR)original,
                              write_test_offset, unit->change);

  if (error == 0)
    error = extended_status_command(unit, ETD_UPDATE, unit->change);
  if (error != 0) {
    printf("FAIL restore test sector error=%ld\n", error);
    return 1;
  }
  return check_sector("restored test sector", unit, original);
}

static int recover_changed_sector(const char *label, struct RouteUnit *unit,
                                  const UBYTE *original) {
  int failures = check_sector(label, unit, original);

  if (failures != 0) {
    printf("INFO attempting to restore unexpectedly changed test sector\n");
    failures += restore_sector(unit, original);
  }
  return failures;
}

static int test_writable_commands(struct RouteUnit *unit, ULONG stale_maximum,
                                  int test_stale) {
  UBYTE *original;
  UBYTE *pattern;
  LONG error;
  int modified = FALSE;
  int failures = 0;

  original = AllocVec(SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP);
  pattern = AllocVec(SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP);
  if (original == NULL || pattern == NULL) {
    printf("FAIL write-test allocation\n");
    failures++;
    goto cleanup;
  }

  error =
      sector_read_with_retry(unit, CMD_READ, original, write_test_offset, 0);
  if (error != 0 || unit->io->iotd_Req.io_Actual != SECTOR_SIZE) {
    printf("FAIL preserve test sector error=%ld actual=%lu\n", error,
           unit->io->iotd_Req.io_Actual);
    failures++;
    goto cleanup;
  }

  make_write_pattern(pattern, original, 0x35);
  modified = TRUE;
  error = sector_command(unit, CMD_WRITE, pattern, write_test_offset, 0);
  if (error != 0 || unit->io->iotd_Req.io_Actual != SECTOR_SIZE) {
    printf("FAIL CMD_WRITE error=%ld actual=%lu\n", error,
           unit->io->iotd_Req.io_Actual);
    failures++;
    goto cleanup;
  }
  error = extended_status_command(unit, CMD_UPDATE, 0);
  if (error != 0) {
    printf("FAIL CMD_UPDATE error=%ld\n", error);
    failures++;
  } else {
    printf("PASS CMD_UPDATE\n");
  }
  failures += check_sector("CMD_WRITE", unit, pattern);
  if (restore_sector(unit, original) == 0) {
    modified = FALSE;
  } else {
    failures++;
    goto cleanup;
  }

  make_write_pattern(pattern, original, 0xa7);
  modified = TRUE;
  error =
      sector_command(unit, ETD_WRITE, pattern, write_test_offset, unit->change);
  if (error != 0 || unit->io->iotd_Req.io_Actual != SECTOR_SIZE) {
    printf("FAIL ETD_WRITE error=%ld actual=%lu\n", error,
           unit->io->iotd_Req.io_Actual);
    failures++;
    goto cleanup;
  }
  error = extended_status_command(unit, ETD_UPDATE, unit->change);
  if (error != 0) {
    printf("FAIL ETD_UPDATE write flush error=%ld\n", error);
    failures++;
  } else {
    printf("PASS ETD_UPDATE write flush\n");
  }
  failures += check_sector("ETD_WRITE", unit, pattern);
  if (restore_sector(unit, original) == 0) {
    modified = FALSE;
  } else {
    failures++;
    goto cleanup;
  }

  if (test_stale) {
    int unchanged;

    make_write_pattern(pattern, original, 0x6d);
    modified = TRUE;
    error = sector_command(unit, ETD_WRITE, pattern, write_test_offset,
                           stale_maximum);
    if (error != TDERR_DiskChanged || unit->io->iotd_Req.io_Actual != 0) {
      printf("FAIL stale ETD_WRITE error=%ld actual=%lu\n", error,
             unit->io->iotd_Req.io_Actual);
      failures++;
    } else {
      printf("PASS stale ETD_WRITE rejected error=%ld\n", error);
    }
    unchanged = check_sector("stale ETD_WRITE unchanged", unit, original);
    failures += unchanged;
    if (unchanged == 0) {
      modified = FALSE;
    } else if (restore_sector(unit, original) == 0) {
      modified = FALSE;
    } else {
      failures++;
    }
  }

cleanup:
  if (modified && original != NULL)
    failures += restore_sector(unit, original);
  if (pattern != NULL)
    FreeVec(pattern);
  if (original != NULL)
    FreeVec(original);
  return failures;
}

static int test_protected_commands(struct RouteUnit *unit) {
  UBYTE *original;
  UBYTE *pattern;
  LONG error;
  int failures = 0;

  original = AllocVec(SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP);
  pattern = AllocVec(SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP);
  if (original == NULL || pattern == NULL) {
    printf("FAIL protected-write allocation\n");
    failures++;
    goto cleanup;
  }
  error =
      sector_read_with_retry(unit, CMD_READ, original, write_test_offset, 0);
  if (error != 0 || unit->io->iotd_Req.io_Actual != SECTOR_SIZE) {
    printf("FAIL protected preserve error=%ld actual=%lu\n", error,
           unit->io->iotd_Req.io_Actual);
    failures++;
    goto cleanup;
  }

  make_write_pattern(pattern, original, 0x59);
  error = sector_command(unit, CMD_WRITE, pattern, write_test_offset, 0);
  if (error == 0 && unit->io->iotd_Req.io_Actual == SECTOR_SIZE)
    error = extended_status_command(unit, CMD_UPDATE, 0);
  if (error != TDERR_WriteProt) {
    printf("FAIL protected classic transaction error=%ld actual=%lu\n", error,
           unit->io->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS protected classic transaction error=%ld\n", error);
  }
  error = extended_status_command(unit, ETD_CLEAR, unit->change);
  if (error != 0) {
    printf("FAIL protected classic cache clear error=%ld\n", error);
    failures++;
  }
  failures += recover_changed_sector("protected classic write unchanged", unit,
                                     original);

  error =
      sector_command(unit, ETD_WRITE, pattern, write_test_offset, unit->change);
  if (error == 0 && unit->io->iotd_Req.io_Actual == SECTOR_SIZE)
    error = extended_status_command(unit, ETD_UPDATE, unit->change);
  if (error != TDERR_WriteProt) {
    printf("FAIL protected extended transaction error=%ld actual=%lu\n", error,
           unit->io->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS protected extended transaction error=%ld\n", error);
  }
  error = extended_status_command(unit, ETD_CLEAR, unit->change);
  if (error != 0) {
    printf("FAIL protected extended cache clear error=%ld\n", error);
    failures++;
  }
  failures += recover_changed_sector("protected extended write unchanged", unit,
                                     original);

cleanup:
  if (pattern != NULL)
    FreeVec(pattern);
  if (original != NULL)
    FreeVec(original);
  return failures;
}

static int verify_hidden_write_unchanged(const char *label,
                                         struct RouteUnit *visible,
                                         const UBYTE *original) {
  LONG error;
  int failures = check_sector(label, visible, original);

  error = extended_status_command(visible, ETD_CLEAR, visible->change);
  if (error != 0) {
    printf("FAIL hidden-write cache clear error=%ld\n", error);
    failures++;
  }
  failures += recover_changed_sector("hidden write unchanged after clear",
                                     visible, original);
  return failures;
}

static int test_hidden_write_commands(struct RouteUnit *visible,
                                      struct RouteUnit *hidden) {
  UBYTE *original;
  ULONG protection = 0;
  LONG error;
  int failures = 0;

  original = AllocVec(SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP);
  if (original == NULL) {
    printf("FAIL hidden-write allocation\n");
    return 1;
  }
  error =
      sector_read_with_retry(visible, CMD_READ, original, write_test_offset, 0);
  if (error != 0 || visible->io->iotd_Req.io_Actual != SECTOR_SIZE) {
    printf("FAIL hidden-write preserve error=%ld actual=%lu\n", error,
           visible->io->iotd_Req.io_Actual);
    failures++;
    goto cleanup;
  }

  error = query_value(hidden, TD_PROTSTATUS, &protection);
  if (error != 0 || protection == 0) {
    printf("FAIL hidden protection error=%ld actual=%lu\n", error, protection);
    failures++;
  } else {
    printf("PASS hidden view reports protected\n");
  }

  memset(hidden->buffer, 0xa5, SECTOR_SIZE);
  error =
      sector_command(hidden, CMD_WRITE, hidden->buffer, write_test_offset, 0);
  if (error != TDERR_DiskChanged || hidden->io->iotd_Req.io_Actual != 0) {
    printf("FAIL hidden CMD_WRITE error=%ld actual=%lu\n", error,
           hidden->io->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS hidden CMD_WRITE rejected error=%ld\n", error);
  }
  failures += verify_hidden_write_unchanged("hidden CMD_WRITE unchanged",
                                            visible, original);

  error = sector_command(hidden, ETD_WRITE, hidden->buffer, write_test_offset,
                         hidden->change);
  if (error != TDERR_DiskChanged || hidden->io->iotd_Req.io_Actual != 0) {
    printf("FAIL hidden ETD_WRITE error=%ld actual=%lu\n", error,
           hidden->io->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS hidden ETD_WRITE rejected error=%ld\n", error);
  }
  failures += verify_hidden_write_unchanged("hidden ETD_WRITE unchanged",
                                            visible, original);

  error = extended_status_command(hidden, CMD_UPDATE, 0);
  if (error != TDERR_DiskChanged) {
    printf("FAIL hidden CMD_UPDATE error=%ld\n", error);
    failures++;
  } else {
    printf("PASS hidden CMD_UPDATE rejected error=%ld\n", error);
  }

cleanup:
  FreeVec(original);
  return failures;
}

static int expected_visible(const char *expected, int unit) {
  if (strcmp(expected, "fat") == 0)
    return unit == ROUTE_FAT_VIEW;
  if (strcmp(expected, "native") == 0)
    return unit == ROUTE_NATIVE_VIEW;
  return FALSE;
}

static int valid_expected_class(const char *expected) {
  return strcmp(expected, "fat") == 0 || strcmp(expected, "native") == 0 ||
         strcmp(expected, "absent") == 0;
}

static ULONG route_change_callback(void) { return 0; }

static int test_change_lifecycle(struct RouteUnit *units) {
  struct Interrupt interrupts[ROUTE_UNIT_COUNT];
  int failures = 0;
  int unit;

  memset(interrupts, 0, sizeof(interrupts));
  for (unit = 0; unit < ROUTE_UNIT_COUNT; unit++) {
    interrupts[unit].is_Node.ln_Type = NT_INTERRUPT;
    interrupts[unit].is_Node.ln_Pri = 0;
    interrupts[unit].is_Node.ln_Name = (char *)"fatso route probe";
    interrupts[unit].is_Code = (void (*)())route_change_callback;

    prepare_command(units[unit].io, TD_ADDCHANGEINT, &interrupts[unit],
                    sizeof(interrupts[unit]), 0);
    SendIO((struct IORequest *)units[unit].io);
    if (CheckIO((struct IORequest *)units[unit].io) != NULL) {
      WaitIO((struct IORequest *)units[unit].io);
      printf("FAIL change ADD unit=%ld completed error=%ld\n", (LONG)unit,
             (LONG)units[unit].io->iotd_Req.io_Error);
      failures++;
      continue;
    }

    prepare_command(units[unit].io, TD_REMCHANGEINT, &interrupts[unit],
                    sizeof(interrupts[unit]), 0);
    DoIO((struct IORequest *)units[unit].io);
    if (units[unit].io->iotd_Req.io_Error != 0) {
      printf("FAIL change REM unit=%ld error=%ld\n", (LONG)unit,
             (LONG)units[unit].io->iotd_Req.io_Error);
      failures++;
    } else {
      printf("PASS change ADD/REM unit=%ld\n", (LONG)unit);
    }

    prepare_command(units[unit].io, TD_ADDCHANGEINT, &interrupts[unit],
                    sizeof(interrupts[unit]), 0);
    SendIO((struct IORequest *)units[unit].io);
    AbortIO((struct IORequest *)units[unit].io);
    WaitIO((struct IORequest *)units[unit].io);
    if (units[unit].io->iotd_Req.io_Error != IOERR_ABORTED) {
      printf("FAIL change abort unit=%ld error=%ld\n", (LONG)unit,
             (LONG)units[unit].io->iotd_Req.io_Error);
      failures++;
    } else {
      printf("PASS change abort unit=%ld\n", (LONG)unit);
    }
  }
  return failures;
}

static int parse_ulong_argument(const char *text, ULONG *value) {
  char *end;
  ULONG parsed;

  if (text == NULL || text[0] == '\0')
    return FALSE;
  parsed = strtoul(text, &end, 0);
  if (*end != '\0')
    return FALSE;
  *value = parsed;
  return TRUE;
}

int main(int argc, char **argv) {
  const char *device = "fatso.device";
  const char *expected;
  struct RouteUnit units[ROUTE_UNIT_COUNT];
  struct MsgPort *port;
  ULONG public_units[ROUTE_UNIT_COUNT];
  ULONG drive_number = 0;
  ULONG stale_maximum = 0;
  int test_stale = FALSE;
  int test_writes = FALSE;
  int expected_protection = FALSE;
  ULONG expected_geometry = 0;
  int failures = 0;
  int argument;
  int unit;

  if (argc < 2) {
    printf("usage: fatso-devtest devroute [device] <fat|native|absent> "
           "[stale-maximum] [drive=N] [write|write-protected] [sector=N] "
           "[geometry=N]\n");
    return RETURN_ERROR;
  }
  if (argc == 2) {
    expected = argv[1];
  } else {
    device = argv[1];
    expected = argv[2];
  }
  if (!valid_expected_class(expected)) {
    printf("invalid expected class '%s'\n", expected);
    return RETURN_ERROR;
  }
  for (argument = 3; argument < argc; argument++) {
    if (strncmp(argv[argument], "drive=", 6) == 0) {
      if (!parse_ulong_argument(argv[argument] + 6, &drive_number)) {
        printf("invalid physical drive '%s'\n", argv[argument] + 6);
        return RETURN_ERROR;
      }
    } else if (strcmp(argv[argument], "write") == 0) {
      test_writes = TRUE;
      expected_protection = FALSE;
    } else if (strcmp(argv[argument], "write-protected") == 0) {
      test_writes = TRUE;
      expected_protection = TRUE;
    } else if (strncmp(argv[argument], "sector=", 7) == 0) {
      ULONG sector;

      if (!parse_ulong_argument(argv[argument] + 7, &sector) ||
          sector > 0x007fffffUL) {
        printf("invalid write-test sector '%s'\n", argv[argument] + 7);
        return RETURN_ERROR;
      }
      write_test_offset = sector * SECTOR_SIZE;
    } else if (strncmp(argv[argument], "geometry=", 9) == 0) {
      if (!parse_ulong_argument(argv[argument] + 9, &expected_geometry) ||
          expected_geometry == 0 || expected_geometry > 0x00800000UL) {
        printf("invalid expected geometry '%s'\n", argv[argument] + 9);
        return RETURN_ERROR;
      }
    } else if (!test_stale) {
      if (!parse_ulong_argument(argv[argument], &stale_maximum)) {
        printf("invalid stale maximum '%s'\n", argv[argument]);
        return RETURN_ERROR;
      }
      test_stale = TRUE;
    } else {
      printf("unexpected argument '%s'\n", argv[argument]);
      return RETURN_ERROR;
    }
  }
  if (drive_number >= FATSO_DRIVE_COUNT) {
    printf("invalid physical drive %lu\n", drive_number);
    return RETURN_ERROR;
  }
  public_units[ROUTE_FAT_VIEW] = FATSO_FAT_UNIT_FIRST + drive_number;
  public_units[ROUTE_NATIVE_VIEW] = FATSO_NATIVE_UNIT_FIRST + drive_number;

  memset(units, 0, sizeof(units));
  printf("device-route probe device=%s drive=%lu units=%lu/%lu expected=%s",
         device, drive_number, public_units[ROUTE_FAT_VIEW],
         public_units[ROUTE_NATIVE_VIEW], expected);
  if (test_stale)
    printf(" stale-maximum=%lu", stale_maximum);
  if (test_writes)
    printf(" writes=%s sector=%lu",
           expected_protection ? "protected" : "writable",
           write_test_offset / SECTOR_SIZE);
  if (expected_geometry != 0)
    printf(" geometry=%lu", expected_geometry);
  printf("\n");

  port = CreateMsgPort();
  if (port == NULL) {
    printf("FAIL CreateMsgPort\n");
    return RETURN_FAIL;
  }

  for (unit = 0; unit < ROUTE_UNIT_COUNT; unit++) {
    units[unit].io =
        (struct IOExtTD *)CreateIORequest(port, sizeof(struct IOExtTD));
    units[unit].buffer =
        AllocVec(SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP | MEMF_CLEAR);
    if (units[unit].io == NULL || units[unit].buffer == NULL) {
      printf("FAIL allocation unit=%ld\n", (LONG)unit);
      failures++;
      goto cleanup;
    }
    if (OpenDevice((CONST_STRPTR)device, public_units[unit],
                   (struct IORequest *)units[unit].io, 0) != 0) {
      printf("FAIL OpenDevice unit=%ld\n", (LONG)unit);
      failures++;
      goto cleanup;
    }
    units[unit].opened = TRUE;
  }

  {
    ULONG ignored;
    LONG error = query_value(&units[ROUTE_FAT_VIEW], TD_GETDRIVETYPE, &ignored);

    if (error != 0) {
      printf("FAIL initial worker barrier error=%ld\n", error);
      failures++;
    } else {
      printf("PASS initial worker barrier\n");
    }
  }

  for (unit = 0; unit < ROUTE_UNIT_COUNT; unit++) {
    LONG error = query_value(&units[unit], TD_CHANGENUM, &units[unit].change);
    if (error == 0)
      error = query_value(&units[unit], TD_CHANGESTATE, &units[unit].state);
    if (error != 0) {
      printf("FAIL status unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
      continue;
    }
    printf("INFO unit=%ld change=%lu state=%lu\n", (LONG)unit,
           units[unit].change, units[unit].state);
    if ((units[unit].state == 0) != expected_visible(expected, unit)) {
      printf("FAIL visibility unit=%ld state=%lu\n", (LONG)unit,
             units[unit].state);
      failures++;
    } else {
      printf("PASS visibility unit=%ld\n", (LONG)unit);
    }
  }

  if (expected_geometry != 0) {
    if (strcmp(expected, "fat") != 0) {
      printf("FAIL geometry test requires visible FAT media\n");
      failures++;
    } else {
      failures += test_logical_geometry(units, expected_geometry, stale_maximum,
                                        test_stale, test_writes);
    }
  }

  if (units[0].change != units[1].change) {
    printf("FAIL logical epochs differ fat=%lu native=%lu\n", units[0].change,
           units[1].change);
    failures++;
  } else {
    printf("PASS logical epochs match\n");
  }

  for (unit = 0; unit < ROUTE_UNIT_COUNT; unit++) {
    int visible = expected_visible(expected, unit);
    LONG error = visible ? read_visible_with_retry(&units[unit], CMD_READ, 0)
                         : read_with_command(&units[unit], CMD_READ, 0);

    if ((visible &&
         (error != 0 || units[unit].io->iotd_Req.io_Actual != SECTOR_SIZE)) ||
        (!visible && error != TDERR_DiskChanged)) {
      printf("FAIL CMD_READ unit=%ld error=%ld actual=%lu\n", (LONG)unit, error,
             units[unit].io->iotd_Req.io_Actual);
      failures++;
    } else {
      printf("PASS CMD_READ unit=%ld error=%ld actual=%lu\n", (LONG)unit, error,
             units[unit].io->iotd_Req.io_Actual);
    }
  }

  for (unit = 0; unit < ROUTE_UNIT_COUNT; unit++) {
    LONG error;

    if (!expected_visible(expected, unit))
      continue;
    error = read_visible_with_retry(&units[unit], ETD_READ, units[unit].change);
    if (error != 0 || units[unit].io->iotd_Req.io_Actual != SECTOR_SIZE) {
      printf("FAIL current ETD_READ unit=%ld error=%ld actual=%lu\n",
             (LONG)unit, error, units[unit].io->iotd_Req.io_Actual);
      failures++;
    } else {
      printf("PASS current ETD_READ unit=%ld\n", (LONG)unit);
    }

    error = read_visible_with_retry(&units[unit], ETD_READ, 0xffffffffUL);
    if (error != 0 || units[unit].io->iotd_Req.io_Actual != SECTOR_SIZE) {
      printf("FAIL future ETD_READ unit=%ld error=%ld actual=%lu\n", (LONG)unit,
             error, units[unit].io->iotd_Req.io_Actual);
      failures++;
    } else {
      printf("PASS future ETD_READ unit=%ld\n", (LONG)unit);
    }

    error =
        extended_status_command(&units[unit], ETD_UPDATE, units[unit].change);
    if (error != 0) {
      printf("FAIL current ETD_UPDATE unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
    } else {
      printf("PASS current ETD_UPDATE unit=%ld\n", (LONG)unit);
    }
    error = extended_status_command(&units[unit], ETD_UPDATE, 0xffffffffUL);
    if (error != 0) {
      printf("FAIL future ETD_UPDATE unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
    } else {
      printf("PASS future ETD_UPDATE unit=%ld\n", (LONG)unit);
    }
    error =
        extended_status_command(&units[unit], ETD_CLEAR, units[unit].change);
    if (error != 0) {
      printf("FAIL current ETD_CLEAR unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
    } else {
      printf("PASS current ETD_CLEAR unit=%ld\n", (LONG)unit);
    }

    if (test_stale) {
      error = read_with_command(&units[unit], ETD_READ, stale_maximum);
      if (error != TDERR_DiskChanged) {
        printf("FAIL stale ETD_READ unit=%ld error=%ld\n", (LONG)unit, error);
        failures++;
      } else {
        printf("PASS stale ETD_READ unit=%ld error=%ld\n", (LONG)unit, error);
      }
      error = extended_status_command(&units[unit], ETD_UPDATE, stale_maximum);
      if (error != TDERR_DiskChanged) {
        printf("FAIL stale ETD_UPDATE unit=%ld error=%ld\n", (LONG)unit, error);
        failures++;
      } else {
        printf("PASS stale ETD_UPDATE unit=%ld error=%ld\n", (LONG)unit, error);
      }
    }
  }

  if (test_writes) {
    int visible_unit = expected_visible(expected, ROUTE_FAT_VIEW)
                           ? ROUTE_FAT_VIEW
                           : ROUTE_NATIVE_VIEW;
    int hidden_unit =
        visible_unit == ROUTE_FAT_VIEW ? ROUTE_NATIVE_VIEW : ROUTE_FAT_VIEW;
    ULONG protection = 0;
    LONG error = query_value(&units[visible_unit], TD_PROTSTATUS, &protection);

    if (strcmp(expected, "absent") == 0) {
      printf("FAIL write test requires visible media\n");
      failures++;
    } else if (error != 0 || ((protection != 0) != expected_protection)) {
      printf("FAIL visible protection error=%ld actual=%lu expected=%ld\n",
             error, protection, (LONG)expected_protection);
      failures++;
    } else {
      printf("PASS visible protection reports %s\n",
             expected_protection ? "protected" : "writable");
      if (expected_protection)
        failures += test_protected_commands(&units[visible_unit]);
      else
        failures += test_writable_commands(&units[visible_unit], stale_maximum,
                                           test_stale);
      failures +=
          test_hidden_write_commands(&units[visible_unit], &units[hidden_unit]);
    }
  }

  for (unit = 0; unit < ROUTE_UNIT_COUNT; unit++) {
    LONG error;

    if (expected_visible(expected, unit))
      continue;
    error =
        extended_status_command(&units[unit], ETD_UPDATE, units[unit].change);
    if (error != TDERR_DiskChanged) {
      printf("FAIL hidden ETD_UPDATE unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
    } else {
      printf("PASS hidden ETD_UPDATE unit=%ld error=%ld\n", (LONG)unit, error);
    }
    error = extended_status_command(&units[unit], CMD_CLEAR, 0);
    if (error != 0) {
      printf("FAIL hidden CMD_CLEAR unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
    } else {
      printf("PASS hidden CMD_CLEAR unit=%ld\n", (LONG)unit);
    }
    error =
        extended_status_command(&units[unit], ETD_CLEAR, units[unit].change);
    if (error != 0) {
      printf("FAIL hidden ETD_CLEAR unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
    } else {
      printf("PASS hidden ETD_CLEAR unit=%ld\n", (LONG)unit);
    }
    error = extended_status_command(&units[unit], ETD_MOTOR, 0);
    if (error != 0) {
      printf("FAIL hidden motor-off unit=%ld error=%ld\n", (LONG)unit, error);
      failures++;
    } else {
      printf("PASS hidden motor-off unit=%ld\n", (LONG)unit);
    }
  }

  failures += test_change_lifecycle(units);

cleanup:
  for (unit = ROUTE_UNIT_COUNT - 1; unit >= 0; unit--) {
    if (units[unit].opened)
      CloseDevice((struct IORequest *)units[unit].io);
    if (units[unit].buffer != NULL)
      FreeVec(units[unit].buffer);
    if (units[unit].io != NULL)
      DeleteIORequest((struct IORequest *)units[unit].io);
  }
  DeleteMsgPort(port);

  if (failures != 0) {
    printf("DEVICE ROUTE TEST FAILED failures=%ld\n", (LONG)failures);
    return RETURN_FAIL;
  }
  printf("ALL DEVICE ROUTE TESTS PASSED\n");
  return RETURN_OK;
}
