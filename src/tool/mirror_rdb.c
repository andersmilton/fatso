/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <devices/hardblocks.h>
#include <dos/dos.h>
#include <dos/filehandler.h>
#include <errno.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "device/fatso_media_classify.h"
#include "fatso.h"
#include "version.h"

const char fatso_mirror_rdb_version_string[] =
    "$VER: fatso-format mirror-rdb " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

#define MIRROR_RDB_MAX_RDB_SCAN RDB_LOCATION_LIMIT
#define MIRROR_RDB_MAX_PARTITIONS 4
#define MIRROR_RDB_MAX_CHAIN 128
#define MIRROR_RDB_MBR_TABLE_OFFSET 446
#define MIRROR_RDB_MBR_SIG_OFFSET 510
#define MIRROR_RDB_MBR_ENTRY_SIZE 16
#define MIRROR_RDB_MBR_TYPE_FAT12 0x01
#define MIRROR_RDB_MBR_TYPE_FAT16 0x06
#define MIRROR_RDB_MBR_TYPE_FAT32_LBA 0x0c
#define MIRROR_RDB_MBR_TYPE_EXFAT_NTFS 0x07
#define MIRROR_RDB_NULL_BLOCK 0xffffffffUL

struct MirrorRdbPart {
  ULONG rdb_block;
  ULONG start;
  ULONG count;
  BYTE mbr_type;
  char name[32];
  char fs_name[12];
};

static void usage(void) {
  printf("fatso-format mirror-rdb %s\n", FATSO_VERSION);
  printf("usage:\n");
  printf(
      "  fatso-format mirror-rdb <device> <unit> <sectors> [flags] [plan]\n");
  printf("  fatso-format mirror-rdb <device> <unit> <sectors> [flags] write "
         "YES\n");
  printf("examples:\n");
  printf("  fatso-format mirror-rdb uaehf.device 2 131072\n");
  printf("  fatso-format mirror-rdb uaehf.device 2 131072 write YES\n");
  printf("\n");
  printf(
      "The write form adds PC MBR primary partition entries and the 0x55aa\n");
  printf(
      "signature to block 0 of a normal RDB disk. It refuses to overwrite\n");
  printf("existing non-matching MBR bytes. Make a backup first.\n");
}

static int parse_ulong_arg(const char *text, const char *field, ULONG *value) {
  char *end;
  unsigned long parsed;

  if (text == NULL || text[0] == '\0' || text[0] == '-') {
    printf("Invalid %s '%s'.\n", field, text != NULL ? text : "");
    return 0;
  }
  errno = 0;
  parsed = strtoul(text, &end, 0);
  if (errno == ERANGE || end == text || *end != '\0' || parsed > 0xffffffffUL) {
    printf("Invalid %s '%s'.\n", field, text);
    return 0;
  }
  *value = (ULONG)parsed;
  return 1;
}

static ULONG be32_at(const BYTE *buf, ULONG offset) {
  return ((ULONG)(UBYTE)buf[offset + 0] << 24) |
         ((ULONG)(UBYTE)buf[offset + 1] << 16) |
         ((ULONG)(UBYTE)buf[offset + 2] << 8) | (ULONG)(UBYTE)buf[offset + 3];
}

static void put_le32(BYTE *buf, ULONG offset, ULONG value) {
  buf[offset + 0] = (BYTE)value;
  buf[offset + 1] = (BYTE)(value >> 8);
  buf[offset + 2] = (BYTE)(value >> 16);
  buf[offset + 3] = (BYTE)(value >> 24);
}

static int checksum_ok(const BYTE *buf, ULONG summed_longs) {
  ULONG i;
  ULONG sum = 0;

  if (summed_longs == 0 || summed_longs > 128) {
    return 0;
  }

  for (i = 0; i < summed_longs; i++) {
    sum += be32_at(buf, i * 4);
  }

  return sum == 0;
}

static ULONG env_value(const BYTE *env, ULONG offset, ULONG table_size,
                       ULONG fallback) {
  if (offset > table_size) {
    return fallback;
  }
  return be32_at(env, offset * 4);
}

static void copy_bstr_name(char *dst, ULONG dst_size, const BYTE *bstr,
                           ULONG max_size) {
  ULONG i;
  ULONG len;

  if (dst_size == 0) {
    return;
  }

  dst[0] = '\0';
  if (max_size == 0) {
    return;
  }

  len = (UBYTE)bstr[0];
  if (len >= max_size) {
    len = max_size - 1;
  }
  if (len >= dst_size) {
    len = dst_size - 1;
  }

  for (i = 0; i < len; i++) {
    UBYTE c = (UBYTE)bstr[1 + i];
    dst[i] = (char)((c >= 32 && c < 127) ? c : '.');
  }
  dst[len] = '\0';
}

static LONG setup_volume(struct FatsoVolume *vol, const char *device,
                         ULONG unit, ULONG flags, ULONG sectors) {
  memset(vol, 0, sizeof(*vol));
  strncpy(vol->device_name, device, sizeof(vol->device_name) - 1);
  vol->unit = unit;
  vol->flags = flags;

  memset(&vol->de_copy, 0, sizeof(vol->de_copy));
  vol->de_copy.de_TableSize = DE_BOOTBLOCKS;
  vol->de_copy.de_SizeBlock = 128;
  vol->de_copy.de_SecOrg = 0;
  vol->de_copy.de_Surfaces = 1;
  vol->de_copy.de_SectorPerBlock = 1;
  vol->de_copy.de_BlocksPerTrack = 1;
  vol->de_copy.de_Reserved = 0;
  vol->de_copy.de_PreAlloc = 0;
  vol->de_copy.de_Interleave = 0;
  vol->de_copy.de_LowCyl = 0;
  vol->de_copy.de_HighCyl = sectors != 0 ? sectors - 1 : 0;
  vol->de_copy.de_NumBuffers = 30;
  vol->de_copy.de_BufMemType = MEMF_PUBLIC;
  vol->de_copy.de_MaxTransfer = 0x1fe00;
  vol->de_copy.de_Mask = 0x7ffffffe;
  vol->de_copy.de_DosType = FATSO_DOSTYPE;
  vol->de = &vol->de_copy;

  return fatso_disk_open(vol);
}

static BYTE infer_mbr_type(const BYTE *boot, char *fs_name, ULONG fs_name_size,
                           ULONG *filesystem_sectors) {
  struct FatsoMediaInfo media;
  const char *name;
  BYTE type;

  if (filesystem_sectors != NULL)
    *filesystem_sectors = 0;
  if (!fatso_classify_sector((const uint8_t *)boot, &media)) {
    if (fs_name_size != 0)
      fs_name[0] = '\0';
    return 0;
  }

  switch (media.type) {
  case FATSO_FS_FAT12:
    name = "FAT12";
    type = MIRROR_RDB_MBR_TYPE_FAT12;
    break;
  case FATSO_FS_FAT16:
    name = "FAT16";
    type = MIRROR_RDB_MBR_TYPE_FAT16;
    break;
  case FATSO_FS_FAT32:
    name = "FAT32";
    type = MIRROR_RDB_MBR_TYPE_FAT32_LBA;
    break;
  case FATSO_FS_EXFAT:
    name = "exFAT";
    type = MIRROR_RDB_MBR_TYPE_EXFAT_NTFS;
    break;
  default:
    if (fs_name_size != 0)
      fs_name[0] = '\0';
    return 0;
  }

  if (fs_name_size != 0) {
    strncpy(fs_name, name, fs_name_size - 1);
    fs_name[fs_name_size - 1] = '\0';
  }
  if (filesystem_sectors != NULL)
    *filesystem_sectors = (ULONG)media.total_sectors;
  return type;
}

static void build_mbr_entry(BYTE *entry, BYTE type, ULONG start, ULONG count) {
  memset(entry, 0, MIRROR_RDB_MBR_ENTRY_SIZE);
  entry[0] = 0x00;
  entry[1] = 0xfe;
  entry[2] = 0xff;
  entry[3] = 0xff;
  entry[4] = type;
  entry[5] = 0xfe;
  entry[6] = 0xff;
  entry[7] = 0xff;
  put_le32(entry, 8, start);
  put_le32(entry, 12, count);
}

static int mbr_area_is_empty(const BYTE *block0) {
  ULONG i;

  for (i = MIRROR_RDB_MBR_TABLE_OFFSET; i < MIRROR_RDB_MBR_SIG_OFFSET; i++) {
    if (block0[i] != 0) {
      return 0;
    }
  }

  return block0[MIRROR_RDB_MBR_SIG_OFFSET] == 0 &&
         block0[MIRROR_RDB_MBR_SIG_OFFSET + 1] == 0;
}

static int mbr_area_matches(const BYTE *block0, const BYTE *proposed) {
  return memcmp(block0 + MIRROR_RDB_MBR_TABLE_OFFSET,
                proposed + MIRROR_RDB_MBR_TABLE_OFFSET,
                512 - MIRROR_RDB_MBR_TABLE_OFFSET) == 0;
}

static int find_rdb(BYTE *out, ULONG *block_out) {
  ULONG block;

  for (block = 0; block < MIRROR_RDB_MAX_RDB_SCAN; block++) {
    DRESULT dr = disk_read(0, out, block, 1);
    ULONG id;

    if (dr != RES_OK) {
      printf("Read block %lu failed result=%ld\n", block, (LONG)dr);
      return 0;
    }

    id = be32_at(out, offsetof(struct RigidDiskBlock, rdb_ID));
    if (id == IDNAME_RIGIDDISK) {
      *block_out = block;
      return 1;
    }
  }

  return 0;
}

static int collect_partitions(ULONG first_part, ULONG total_sectors,
                              struct MirrorRdbPart *parts, ULONG *part_count) {
  ULONG block = first_part;
  ULONG count = 0;
  int depth;

  *part_count = 0;

  if (block == MIRROR_RDB_NULL_BLOCK || block == 0) {
    printf("RDB has no partition list.\n");
    return 0;
  }

  for (depth = 0; depth < MIRROR_RDB_MAX_CHAIN; depth++) {
    BYTE part_block[512];
    BYTE boot_block[512];
    const BYTE *env;
    ULONG id;
    ULONG summed;
    ULONG next;
    ULONG table_size;
    ULONG surfaces;
    ULONG blocks_per_track;
    ULONG low_cyl;
    ULONG high_cyl;
    ULONG start;
    ULONG high_exclusive;
    ULONG filesystem_sectors;
    DRESULT dr;

    if (block >= total_sectors) {
      printf("PART block %lu is outside media.\n", block);
      return 0;
    }

    dr = disk_read(0, part_block, block, 1);
    if (dr != RES_OK) {
      printf("Read PART block %lu failed result=%ld\n", block, (LONG)dr);
      return 0;
    }

    id = be32_at(part_block, offsetof(struct PartitionBlock, pb_ID));
    if (id != IDNAME_PARTITION) {
      printf("Expected PART at block %lu, found 0x%08lx.\n", block, id);
      return 0;
    }

    summed =
        be32_at(part_block, offsetof(struct PartitionBlock, pb_SummedLongs));
    if (!checksum_ok(part_block, summed)) {
      printf("PART block %lu has a bad checksum.\n", block);
      return 0;
    }

    if (count >= MIRROR_RDB_MAX_PARTITIONS) {
      printf("RDB has more than four partitions; PC MBR primary table cannot "
             "represent it safely.\n");
      return 0;
    }

    env = part_block + offsetof(struct PartitionBlock, pb_Environment);
    table_size = be32_at(env, DE_TABLESIZE * 4);
    surfaces = env_value(env, DE_NUMHEADS, table_size, 0);
    blocks_per_track = env_value(env, DE_BLKSPERTRACK, table_size, 0);
    low_cyl = env_value(env, DE_LOWCYL, table_size, 0);
    high_cyl = env_value(env, DE_UPPERCYL, table_size, 0);

    if (surfaces == 0 || blocks_per_track == 0 || high_cyl < low_cyl) {
      printf("PART block %lu has unsupported geometry.\n", block);
      return 0;
    }
    if (low_cyl > 0xffffffffUL / surfaces ||
        low_cyl * surfaces > 0xffffffffUL / blocks_per_track ||
        (high_cyl + 1) < high_cyl || (high_cyl + 1) > 0xffffffffUL / surfaces ||
        (high_cyl + 1) * surfaces > 0xffffffffUL / blocks_per_track) {
      printf("PART block %lu geometry overflows 32-bit MBR fields.\n", block);
      return 0;
    }

    start = low_cyl * surfaces * blocks_per_track;
    high_exclusive = (high_cyl + 1) * surfaces * blocks_per_track;
    if (high_exclusive <= start || high_exclusive > total_sectors) {
      printf("PART block %lu range %lu..%lu is invalid for media size %lu.\n",
             block, start, high_exclusive - 1, total_sectors);
      return 0;
    }

    dr = disk_read(0, boot_block, start, 1);
    if (dr != RES_OK) {
      printf(
          "Read boot sector for PART block %lu at LBA %lu failed result=%ld\n",
          block, start, (LONG)dr);
      return 0;
    }

    memset(&parts[count], 0, sizeof(parts[count]));
    parts[count].rdb_block = block;
    parts[count].start = start;
    parts[count].count = high_exclusive - start;
    copy_bstr_name(parts[count].name, sizeof(parts[count].name),
                   part_block + offsetof(struct PartitionBlock, pb_DriveName),
                   32);
    parts[count].mbr_type =
        infer_mbr_type(boot_block, parts[count].fs_name,
                       sizeof(parts[count].fs_name), &filesystem_sectors);
    if (parts[count].mbr_type == 0) {
      printf("Could not infer FAT/exFAT MBR type for RDB partition '%s' at "
             "LBA %lu.\n",
             parts[count].name, start);
      return 0;
    }
    if (filesystem_sectors > parts[count].count) {
      printf("Filesystem in RDB partition '%s' declares %lu sectors but the "
             "partition contains only %lu.\n",
             parts[count].name, filesystem_sectors, parts[count].count);
      return 0;
    }

    count++;
    next = be32_at(part_block, offsetof(struct PartitionBlock, pb_Next));
    if (next == MIRROR_RDB_NULL_BLOCK || next == 0) {
      *part_count = count;
      return 1;
    }
    block = next;
  }

  printf("PART chain depth limit reached.\n");
  return 0;
}

static void print_plan(const struct MirrorRdbPart *parts, ULONG part_count) {
  ULONG i;

  printf("Proposed MBR primary partitions:\n");
  for (i = 0; i < part_count; i++) {
    printf("  slot %lu: %-15s %-5s type=0x%02lx start=%lu count=%lu\n", i + 1,
           parts[i].name[0] != '\0' ? parts[i].name : "(unnamed)",
           parts[i].fs_name, (ULONG)parts[i].mbr_type, parts[i].start,
           parts[i].count);
  }
}

static int run_main(struct FatsoVolume *vol, int argc, char **argv) {
  const char *device;
  ULONG unit;
  ULONG sectors;
  ULONG flags = 0;
  BYTE write_mode = FALSE;
  BYTE block0[512];
  BYTE rdb[512];
  BYTE proposed[512];
  ULONG rdb_block;
  ULONG summed;
  ULONG part_list;
  struct MirrorRdbPart parts[MIRROR_RDB_MAX_PARTITIONS];
  ULONG part_count;
  LONG err;
  DRESULT dr;

  if (argc == 2 &&
      (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0)) {
    printf("%s\n", fatso_mirror_rdb_version_string + 6);
    return RETURN_OK;
  }

  if (argc < 4) {
    usage();
    return RETURN_ERROR;
  }

  device = argv[1];
  if (!parse_ulong_arg(argv[2], "unit", &unit) ||
      !parse_ulong_arg(argv[3], "sector count", &sectors)) {
    return RETURN_ERROR;
  }

  if (argc > 4) {
    if (strcmp(argv[4], "write") == 0 || strcmp(argv[4], "plan") == 0) {
      write_mode = strcmp(argv[4], "write") == 0;
    } else if (!parse_ulong_arg(argv[4], "flags", &flags)) {
      return RETURN_ERROR;
    }
  }
  if (argc > 5) {
    if (strcmp(argv[5], "write") == 0 || strcmp(argv[5], "plan") == 0) {
      write_mode = strcmp(argv[5], "write") == 0;
    } else if (strcmp(argv[5], "YES") != 0) {
      printf("Unknown option '%s'.\n", argv[5]);
      usage();
      return RETURN_ERROR;
    }
  }

  if (write_mode) {
    if (argc < 6 || strcmp(argv[argc - 1], "YES") != 0) {
      printf("Refusing to write without final YES argument.\n");
      usage();
      return RETURN_ERROR;
    }
  }

  if (sectors == 0) {
    printf("sector count must be non-zero\n");
    return RETURN_ERROR;
  }

  printf("fatso-format mirror-rdb device=%s unit=%lu sectors=%lu flags=%lu "
         "mode=%s\n",
         device, unit, sectors, flags, write_mode ? "write" : "plan");

  err = setup_volume(vol, device, unit, flags, sectors);
  printf("fatso_disk_open err=%ld block_size=%lu block_count=%lu "
         "first_block=%lu\n",
         err, vol->block_size, vol->block_count, vol->first_block);
  if (err != 0) {
    return RETURN_FAIL;
  }

  dr = disk_read(0, block0, 0, 1);
  if (dr != RES_OK) {
    printf("Read block 0 failed result=%ld\n", (LONG)dr);
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  if (!find_rdb(rdb, &rdb_block)) {
    printf("No RDSK block found in the first %lu blocks.\n",
           (ULONG)MIRROR_RDB_MAX_RDB_SCAN);
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  summed = be32_at(rdb, offsetof(struct RigidDiskBlock, rdb_SummedLongs));
  printf("Found RDSK at block %lu summed_longs=%lu checksum=%s\n", rdb_block,
         summed, checksum_ok(rdb, summed) ? "ok" : "BAD");

  if (!checksum_ok(rdb, summed)) {
    printf("Refusing to convert a disk with a bad RDSK checksum.\n");
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }
  if (rdb_block != 0) {
    printf("Refusing to write: RDSK is not in block 0. This conservative tool "
           "only creates same-sector MBR/RDSK hybrids.\n");
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }
  if (summed * 4UL > MIRROR_RDB_MBR_TABLE_OFFSET) {
    printf("Refusing to write: RDSK checksum area extends into the MBR "
           "partition table area.\n");
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  part_list = be32_at(rdb, offsetof(struct RigidDiskBlock, rdb_PartitionList));
  if (!collect_partitions(part_list, sectors, parts, &part_count)) {
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  print_plan(parts, part_count);

  memcpy(proposed, block0, sizeof(proposed));
  memset(proposed + MIRROR_RDB_MBR_TABLE_OFFSET, 0,
         MIRROR_RDB_MBR_SIG_OFFSET - MIRROR_RDB_MBR_TABLE_OFFSET);
  {
    ULONG i;

    for (i = 0; i < part_count; i++) {
      build_mbr_entry(proposed + MIRROR_RDB_MBR_TABLE_OFFSET +
                          i * MIRROR_RDB_MBR_ENTRY_SIZE,
                      parts[i].mbr_type, parts[i].start, parts[i].count);
    }
  }
  proposed[MIRROR_RDB_MBR_SIG_OFFSET] = 0x55;
  proposed[MIRROR_RDB_MBR_SIG_OFFSET + 1] = 0xaa;

  if (mbr_area_matches(block0, proposed)) {
    printf("Block 0 already contains the proposed MBR table/signature.\n");
    fatso_disk_close(vol);
    return RETURN_OK;
  }

  if (!mbr_area_is_empty(block0)) {
    printf("Block 0 already contains non-matching MBR bytes.\n");
    printf("Write mode would refuse to overwrite them; no blocks written.\n");
    fatso_disk_close(vol);
    return write_mode ? RETURN_FAIL : RETURN_OK;
  }

  if (!write_mode) {
    printf(
        "Plan only; no blocks written. Re-run with 'write YES' to convert.\n");
    fatso_disk_close(vol);
    return RETURN_OK;
  }

  printf("Writing MBR table/signature to block 0...\n");
  dr = disk_write(0, proposed, 0, 1);
  if (dr != RES_OK) {
    printf("Write block 0 failed result=%ld\n", (LONG)dr);
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  err = fatso_disk_sync(vol);
  fatso_disk_close(vol);
  if (err != 0) {
    printf("fatso_disk_sync err=%ld\n", err);
    return RETURN_FAIL;
  }

  printf("CONVERT OK: RDB disk now has a PC MBR partition table/signature.\n");
  return RETURN_OK;
}

int main(int argc, char **argv) {
  struct FatsoVolume *vol;
  int result;

  vol = AllocMem(sizeof(*vol), MEMF_PUBLIC | MEMF_CLEAR);
  if (vol == NULL) {
    return RETURN_FAIL;
  }
  if (!fatso_bind_task_volume(vol)) {
    FreeMem(vol, sizeof(*vol));
    return RETURN_FAIL;
  }
  result = run_main(vol, argc, argv);
  fatso_unbind_task_volume();
  FreeMem(vol, sizeof(*vol));
  return result;
}
