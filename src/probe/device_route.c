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

static LONG read_with_command(struct RouteUnit *unit, UWORD command,
                              ULONG maximum_change) {
  prepare_command(unit->io, command, unit->buffer, SECTOR_SIZE, 0);
  unit->io->iotd_Count = maximum_change;
  DoIO((struct IORequest *)unit->io);
  return unit->io->iotd_Req.io_Error;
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

int main(int argc, char **argv) {
  const char *device = "fatso.device";
  const char *expected;
  struct RouteUnit units[ROUTE_UNIT_COUNT];
  struct MsgPort *port;
  ULONG public_units[ROUTE_UNIT_COUNT];
  ULONG drive_number = 0;
  ULONG stale_maximum = 0;
  int test_stale = FALSE;
  int failures = 0;
  int argument;
  int unit;

  if (argc < 2) {
    printf("usage: fatso-probe devroute [device] <fat|native|absent> "
           "[stale-maximum] [drive=N]\n");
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
      drive_number = strtoul(argv[argument] + 6, NULL, 0);
    } else if (!test_stale) {
      stale_maximum = strtoul(argv[argument], NULL, 0);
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
