/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <dos/filehandler.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fatso.h"

static UWORD ld_le16(const BYTE *p) {
  return (UWORD)((UBYTE)p[0] | ((UWORD)(UBYTE)p[1] << 8));
}

static ULONG ld_le32(const BYTE *p) {
  return (ULONG)(UBYTE)p[0] | ((ULONG)(UBYTE)p[1] << 8) |
         ((ULONG)(UBYTE)p[2] << 16) | ((ULONG)(UBYTE)p[3] << 24);
}

static void usage(void) {
  printf("usage:\n");
  printf("  fatso-probe mbrscan <mountname:> [dosdrivers [prefix]]\n");
  printf("  fatso-probe mbrscan <device> <unit> <sectors> [flags] "
         "[dosdrivers [prefix]]\n");
  printf("examples:\n");
  printf("  fatso-probe mbrscan FAT0:\n");
  printf("  fatso-probe mbrscan uaehf.device 0 131072\n");
  printf("  fatso-probe mbrscan uaehf.device 0 131072 0 dosdrivers FAT\n");
}

static void copy_bstr_to_c(char *dst, ULONG dst_size, BSTR bstr) {
  UBYTE *src;
  UBYTE len;

  if (dst_size == 0)
    return;
  dst[0] = '\0';
  if (bstr == 0)
    return;

  src = (UBYTE *)BADDR(bstr);
  if (src == NULL || TypeOfMem(src) == 0)
    return;

  len = src[0];
  if (len >= dst_size)
    len = dst_size - 1;
  memcpy(dst, &src[1], len);
  dst[len] = '\0';
}

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;

  if (de == NULL || offset > table[DE_TABLESIZE])
    return fallback;
  return table[offset];
}

static int resolve_mount_name(const char *mount_name, char *device,
                              ULONG device_size, ULONG *unit, ULONG *flags,
                              ULONG *start, ULONG *sectors) {
  char name[64];
  struct DosList *dl;
  struct DeviceNode *dn;
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;
  ULONG surfaces;
  ULONG blocks_per_track;
  ULONG low_cyl;
  ULONG high_cyl;
  ULONG cylinders;

  strncpy(name, mount_name, sizeof(name) - 1);
  name[sizeof(name) - 1] = '\0';
  if (strlen(name) > 0 && name[strlen(name) - 1] == ':')
    name[strlen(name) - 1] = '\0';

  dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (dl == NULL)
    return 0;
  dl = FindDosEntry(dl, (STRPTR)name, LDF_DEVICES);
  if (dl == NULL) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  dn = (struct DeviceNode *)dl;
  if (dn->dn_Startup == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
  if (startup == NULL || TypeOfMem(startup) == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de == NULL || TypeOfMem(de) == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  copy_bstr_to_c(device, device_size, startup->fssm_Device);
  *unit = startup->fssm_Unit;
  *flags = startup->fssm_Flags;
  surfaces = envec_value(de, DE_NUMHEADS, 1);
  blocks_per_track = envec_value(de, DE_BLKSPERTRACK, 1);
  low_cyl = envec_value(de, DE_LOWCYL, 0);
  high_cyl = envec_value(de, DE_UPPERCYL, 0);
  if (surfaces == 0 || blocks_per_track == 0 || high_cyl < low_cyl) {
    *start = 0;
    *sectors = 0;
  } else {
    cylinders = high_cyl - low_cyl + 1;
    *start = low_cyl * surfaces * blocks_per_track;
    *sectors = cylinders * surfaces * blocks_per_track;
  }

  UnLockDosList(LDF_DEVICES | LDF_READ);
  return device[0] != '\0' && *sectors != 0;
}

static LONG setup_volume(const char *device, ULONG unit, ULONG flags,
                         ULONG start, ULONG sectors) {
  memset(&g_fatso_volume, 0, sizeof(g_fatso_volume));
  strncpy(g_fatso_volume.device_name, device,
          sizeof(g_fatso_volume.device_name) - 1);
  g_fatso_volume.unit = unit;
  g_fatso_volume.flags = flags;

  memset(&g_fatso_volume.de_copy, 0, sizeof(g_fatso_volume.de_copy));
  g_fatso_volume.de_copy.de_TableSize = DE_BOOTBLOCKS;
  g_fatso_volume.de_copy.de_SizeBlock = 128;
  g_fatso_volume.de_copy.de_SecOrg = 0;
  g_fatso_volume.de_copy.de_Surfaces = 1;
  g_fatso_volume.de_copy.de_SectorPerBlock = 1;
  g_fatso_volume.de_copy.de_BlocksPerTrack = 1;
  g_fatso_volume.de_copy.de_Reserved = 0;
  g_fatso_volume.de_copy.de_PreAlloc = 0;
  g_fatso_volume.de_copy.de_Interleave = 0;
  g_fatso_volume.de_copy.de_LowCyl = start;
  g_fatso_volume.de_copy.de_HighCyl = start + sectors - 1;
  g_fatso_volume.de_copy.de_NumBuffers = 30;
  g_fatso_volume.de_copy.de_BufMemType = MEMF_PUBLIC;
  g_fatso_volume.de_copy.de_MaxTransfer = 0x1fe00;
  g_fatso_volume.de_copy.de_Mask = 0x7ffffffe;
  g_fatso_volume.de_copy.de_DosType = FATSO_DOSTYPE;
  g_fatso_volume.de = &g_fatso_volume.de_copy;

  return fatso_disk_open();
}

static void print_sector_summary(const char *label, const BYTE *buf) {
  int i;

  printf("%s first16:", label);
  for (i = 0; i < 16; i++)
    printf(" %02lx", (ULONG)(UBYTE)buf[i]);
  printf(" sig510=%02lx sig511=%02lx\n", (ULONG)(UBYTE)buf[510],
         (ULONG)(UBYTE)buf[511]);
}

static int sector_has_sig(const BYTE *buf) {
  return (UBYTE)buf[510] == 0x55 && (UBYTE)buf[511] == 0xaa;
}

static int looks_exfat_vbr(const BYTE *buf) {
  return memcmp(buf + 3, "EXFAT   ", 8) == 0 && sector_has_sig(buf);
}

static int looks_fat_vbr(const BYTE *buf) {
  if (!sector_has_sig(buf))
    return 0;
  if (memcmp(buf + 54, "FAT12   ", 8) == 0 ||
      memcmp(buf + 54, "FAT16   ", 8) == 0 ||
      memcmp(buf + 82, "FAT32   ", 8) == 0)
    return 1;
  if (ld_le16(buf + 11) == 512 && buf[13] != 0 && buf[16] != 0)
    return 1;
  return 0;
}

static const char *mbr_type_name(BYTE type) {
  switch (type) {
  case 0x01:
    return "FAT12";
  case 0x04:
  case 0x06:
  case 0x0e:
    return "FAT16";
  case 0x0b:
  case 0x0c:
    return "FAT32";
  case 0x07:
    return "exFAT/NTFS";
  case 0x0f:
  case 0x05:
    return "extended";
  case 0x76:
    return "Amiga/other";
  default:
    return "unknown";
  }
}

static int g_emit_dosdrivers = 0;
static const char *g_dosdriver_prefix = "FAT";
static ULONG g_dosdriver_index = 0;

static void print_suggested_dosdriver(const char *device, ULONG unit,
                                      ULONG flags, ULONG start, ULONG count,
                                      int index) {
  char name[32];

  if (count == 0)
    return;

  if (g_emit_dosdrivers) {
    sprintf(name, "%s%lu", g_dosdriver_prefix, g_dosdriver_index++);
    printf("\n; %s generated for partition %d\n", name, index);
    printf("%s:\n", name);
    printf("  FileSystem  = L:fatso\n");
    printf("  StackSize   = 16384\n");
    printf("  Priority    = 10\n");
    printf("  GlobVec     = -1\n");
    printf("  Device      = %s\n", device);
    printf("  Unit        = %lu\n", unit);
    printf("  Flags       = %lu\n", flags);
    printf("  Surfaces    = 1\n");
    printf("  SectorsPerTrack = 1\n");
    printf("  SectorSize  = 512\n");
    printf("  LowCyl      = %lu\n", start);
    printf("  HighCyl     = %lu\n", start + count - 1);
    printf("  Buffers     = 30\n");
    printf("  BufMemType  = 1\n");
    printf("  MaxTransfer = 0x1fe00\n");
    printf("  Mask        = 0x7ffffffe\n");
    printf("  DosType     = 0x4d534400\n");
    printf("  Activate    = 1\n");
    return;
  }

  printf("\nSuggested DOSDriver geometry for partition %d:\n", index);
  printf("Device      = %s\n", device);
  printf("Unit        = %lu\n", unit);
  printf("Flags       = %lu\n", flags);
  printf("Surfaces    = 1\n");
  printf("SectorsPerTrack = 1\n");
  printf("SectorSize  = 512\n");
  printf("LowCyl      = %lu\n", start);
  printf("HighCyl     = %lu\n", start + count - 1);
  printf("DosType     = 0x4d534400\n");
}

static void probe_partition_vbr(ULONG start) {
  BYTE vbr[512];
  DRESULT dr;

  dr = disk_read(0, vbr, start, 1);
  printf("  first-sector read result=%ld\n", (LONG)dr);
  if (dr != RES_OK) {
    return;
  }
  print_sector_summary("  partition VBR", vbr);

  if (looks_exfat_vbr(vbr)) {
    printf("; appears to be exFAT\n");
  } else if (looks_fat_vbr(vbr)) {
    const char *kind = "FAT";
    if (memcmp(vbr + 54, "FAT12   ", 8) == 0)
      kind = "FAT12";
    else if (memcmp(vbr + 54, "FAT16   ", 8) == 0)
      kind = "FAT16";
    else if (memcmp(vbr + 82, "FAT32   ", 8) == 0)
      kind = "FAT32";
    printf("; appears to be %s\n", kind);
  } else if (sector_has_sig(vbr)) {
    printf("; boot signature present, but not recognized as FAT/exFAT\n");
  } else {
    printf("; no boot signature\n");
  }
}

static int is_extended_type(BYTE type) {
  return type == 0x05 || type == 0x0f || type == 0x85;
}

static void scan_extended(const char *device, ULONG unit, ULONG flags,
                          ULONG total_sectors, ULONG ext_start,
                          ULONG ext_sectors, int *logical_index) {
  ULONG ebr_lba = ext_start;
  ULONG ext_end;
  int depth;

  if (ext_sectors == 0 || ext_start + ext_sectors - 1 < ext_start)
    return;
  ext_end = ext_start + ext_sectors - 1;

  printf("Scanning extended partition chain at start=%lu sectors=%lu\n",
         ext_start, ext_sectors);

  for (depth = 0; depth < 16; depth++) {
    BYTE ebr[512];
    DRESULT dr;
    const BYTE *p0;
    const BYTE *p1;
    BYTE type0;
    BYTE type1;
    ULONG rel0;
    ULONG cnt0;
    ULONG rel1;
    ULONG cnt1;
    ULONG data_start;
    ULONG data_end;
    ULONG next_ebr;

    if (ebr_lba < ext_start || ebr_lba > ext_end || ebr_lba >= total_sectors) {
      printf("  stopping: EBR LBA %lu is outside extended/media bounds\n",
             ebr_lba);
      return;
    }

    dr = disk_read(0, ebr, ebr_lba, 1);
    printf("  EBR at %lu read result=%ld\n", ebr_lba, (LONG)dr);
    if (dr != RES_OK)
      return;
    print_sector_summary("  EBR", ebr);
    if (!sector_has_sig(ebr)) {
      printf("  stopping: EBR signature missing\n");
      return;
    }

    p0 = ebr + 446;
    p1 = ebr + 446 + 16;
    type0 = p0[4];
    type1 = p1[4];
    rel0 = ld_le32(p0 + 8);
    cnt0 = ld_le32(p0 + 12);
    rel1 = ld_le32(p1 + 8);
    cnt1 = ld_le32(p1 + 12);

    if (type0 != 0 && cnt0 != 0) {
      data_start = ebr_lba + rel0;
      data_end = data_start + cnt0 - 1;
      printf("logical partition %d: type=0x%02lx %-10s start=%lu sectors=%lu\n",
             *logical_index, (ULONG)type0, mbr_type_name(type0), data_start,
             cnt0);
      if (data_start < ebr_lba || data_end < data_start) {
        printf("  warning: logical partition end overflows 32-bit sector "
               "number\n");
      } else if (data_start < ext_start || data_end > ext_end ||
                 data_end >= total_sectors) {
        printf("  warning: logical partition exceeds extended/media bounds\n");
      } else {
        probe_partition_vbr(data_start);
        print_suggested_dosdriver(device, unit, flags, data_start, cnt0,
                                  *logical_index);
      }
      (*logical_index)++;
    }

    if (!is_extended_type(type1) || cnt1 == 0)
      return;

    next_ebr = ext_start + rel1;
    if (next_ebr == ebr_lba) {
      printf("  stopping: EBR chain loops to itself\n");
      return;
    }
    ebr_lba = next_ebr;
  }

  printf("  stopping: EBR traversal depth limit reached\n");
}

static void scan_mbr(const char *device, ULONG unit, ULONG flags,
                     ULONG total_sectors, const BYTE *buf) {
  int i;
  int found = 0;
  int logical_index = 5;

  printf("MBR signature: %s\n", sector_has_sig(buf) ? "present" : "missing");
  if (!sector_has_sig(buf))
    return;

  for (i = 0; i < 4; i++) {
    const BYTE *p = buf + 446 + i * 16;
    BYTE boot = p[0];
    BYTE type = p[4];
    ULONG start = ld_le32(p + 8);
    ULONG count = ld_le32(p + 12);
    ULONG end;
    int bounds_ok = 0;

    if (type == 0 && count == 0)
      continue;
    found = 1;
    printf(
        "partition %d: boot=0x%02lx type=0x%02lx %-10s start=%lu sectors=%lu\n",
        i + 1, (ULONG)boot, (ULONG)type, mbr_type_name(type), start, count);

    if (boot != 0x00 && boot != 0x80)
      printf("  warning: unusual boot flag 0x%02lx\n", (ULONG)boot);

    if (count == 0) {
      printf("  warning: empty partition length\n");
    } else if (start + count - 1 < start) {
      printf("  warning: partition end overflows 32-bit sector number\n");
    } else {
      end = start + count - 1;
      if (start >= total_sectors || end >= total_sectors) {
        printf("  warning: partition exceeds supplied media size %lu sectors\n",
               total_sectors);
      } else {
        bounds_ok = 1;
      }
    }

    if (bounds_ok) {
      if (is_extended_type(type)) {
        scan_extended(device, unit, flags, total_sectors, start, count,
                      &logical_index);
      } else {
        probe_partition_vbr(start);
        print_suggested_dosdriver(device, unit, flags, start, count, i + 1);
      }
    }
  }

  if (!found) {
    printf("No non-empty MBR partition entries found.\n");
  }
}

static void parse_output_options(int first, int argc, char **argv) {
  int i;

  for (i = first; i < argc; i++) {
    if (strcmp(argv[i], "dosdrivers") == 0 ||
        strcmp(argv[i], "dosdriver") == 0) {
      g_emit_dosdrivers = 1;
      if (i + 1 < argc) {
        g_dosdriver_prefix = argv[i + 1];
      }
      return;
    }
  }
}

int main(int argc, char **argv) {
  char resolved_device[256];
  const char *device;
  ULONG unit;
  ULONG start = 0;
  ULONG sectors;
  ULONG flags = 0;
  LONG err;
  BYTE buf[512];
  DRESULT dr;

  if (argc >= 2 && strchr(argv[1], ':') != NULL) {
    if (!resolve_mount_name(argv[1], resolved_device, sizeof(resolved_device),
                            &unit, &flags, &start, &sectors)) {
      printf("Could not resolve mounted device '%s'.\n", argv[1]);
      return RETURN_FAIL;
    }
    device = resolved_device;
    parse_output_options(2, argc, argv);
  } else if (argc >= 4) {
    device = argv[1];
    unit = strtoul(argv[2], NULL, 0);
    sectors = strtoul(argv[3], NULL, 0);
    if (argc > 4 && strcmp(argv[4], "dosdrivers") != 0 &&
        strcmp(argv[4], "dosdriver") != 0)
      flags = strtoul(argv[4], NULL, 0);
    parse_output_options(4, argc, argv);
  } else {
    usage();
    return RETURN_ERROR;
  }
  if (sectors == 0) {
    printf("sector count must be non-zero\n");
    return RETURN_ERROR;
  }

  printf("fatso-probe mbrscan device=%s unit=%lu start=%lu sectors=%lu "
         "flags=%lu\n",
         device, unit, start, sectors, flags);
  err = setup_volume(device, unit, flags, start, sectors);
  printf("fatso_disk_open err=%ld block_size=%lu block_count=%lu "
         "first_block=%lu\n",
         err, g_fatso_volume.block_size, g_fatso_volume.block_count,
         g_fatso_volume.first_block);
  if (err != 0)
    return RETURN_FAIL;

  dr = disk_read(0, buf, 0, 1);
  printf("read sector 0 result=%ld\n", (LONG)dr);
  if (dr != RES_OK) {
    fatso_disk_close();
    return RETURN_FAIL;
  }

  print_sector_summary("sector 0", buf);

  if (looks_exfat_vbr(buf)) {
    printf("sector 0 appears to be a raw exFAT VBR (superfloppy).\n");
    print_suggested_dosdriver(device, unit, flags, 0, sectors, 0);
  } else if (looks_fat_vbr(buf)) {
    printf("sector 0 appears to be a raw FAT VBR (superfloppy).\n");
    print_suggested_dosdriver(device, unit, flags, 0, sectors, 0);
  } else {
    printf("sector 0 does not look like a FAT/exFAT VBR; scanning as MBR.\n");
    scan_mbr(device, unit, flags, sectors, buf);
  }

  fatso_disk_close();
  return RETURN_OK;
}
