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
#include <exec/memory.h>
#include <proto/dos.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fatso.h"

#define RDBSCAN_DEFAULT_BLOCKS RDB_LOCATION_LIMIT
#define RDBSCAN_MAX_CHAIN 64

static ULONG be32(const BYTE *p) {
  return ((ULONG)(UBYTE)p[0] << 24) | ((ULONG)(UBYTE)p[1] << 16) |
         ((ULONG)(UBYTE)p[2] << 8) | (ULONG)(UBYTE)p[3];
}

static LONG sbe32(const BYTE *p) { return (LONG)be32(p); }

static void usage(void) {
  printf("usage:\n");
  printf("  fatso-inspect rdb <device> <unit> <sectors> [flags] "
         "[scan_blocks]\n");
  printf("  fatso-inspect rdb plan-mixed\n");
  printf("examples:\n");
  printf("  fatso-inspect rdb uaehf.device 2 311296\n");
  printf("  fatso-inspect rdb plan-mixed\n");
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
  vol->de_copy.de_HighCyl = sectors - 1;
  vol->de_copy.de_NumBuffers = 30;
  vol->de_copy.de_BufMemType = MEMF_PUBLIC;
  vol->de_copy.de_MaxTransfer = 0x1fe00;
  vol->de_copy.de_Mask = 0x7ffffffe;
  vol->de_copy.de_DosType = FATSO_DOSTYPE;
  vol->de = &vol->de_copy;

  return fatso_disk_open(vol);
}

static const char *id_name(ULONG id) {
  switch (id) {
  case IDNAME_RIGIDDISK:
    return "RDSK";
  case IDNAME_PARTITION:
    return "PART";
  case IDNAME_FILESYSHEADER:
    return "FSHD";
  case IDNAME_LOADSEG:
    return "LSEG";
  case IDNAME_BADBLOCK:
    return "BADB";
  default:
    return "unknown";
  }
}

static int checksum_ok(const BYTE *buf, ULONG summed_longs, LONG *sum_out) {
  ULONG i;
  LONG sum = 0;

  if (summed_longs == 0 || summed_longs > 128) {
    *sum_out = 0;
    return 0;
  }
  for (i = 0; i < summed_longs; i++)
    sum += sbe32(buf + i * 4);
  *sum_out = sum;
  return sum == 0;
}

static ULONG field32(const BYTE *buf, ULONG offset) {
  return be32(buf + offset);
}

static void print_bstr_name(const char *label, const BYTE *p, ULONG max_len) {
  ULONG i;
  ULONG len = (UBYTE)p[0];

  if (len >= max_len)
    len = max_len - 1;
  printf("%s=", label);
  for (i = 0; i < len; i++) {
    UBYTE c = (UBYTE)p[1 + i];
    putchar((c >= 32 && c < 127) ? c : '.');
  }
  printf("\n");
}

static ULONG env_value(const BYTE *env, ULONG offset, ULONG table_size,
                       ULONG fallback) {
  if (offset > table_size)
    return fallback;
  return be32(env + offset * 4);
}

static int ulong_mul_ok(ULONG a, ULONG b, ULONG *result) {
  ULONG max_value = (ULONG) ~(ULONG)0;

  if (a != 0 && b > max_value / a)
    return 0;
  *result = a * b;
  return 1;
}

static int ulong_add_ok(ULONG a, ULONG b, ULONG *result) {
  ULONG max_value = (ULONG) ~(ULONG)0;

  if (b > max_value - a)
    return 0;
  *result = a + b;
  return 1;
}

static void print_partition_block(const BYTE *buf, ULONG block_no) {
  ULONG summed = field32(buf, offsetof(struct PartitionBlock, pb_SummedLongs));
  ULONG next = field32(buf, offsetof(struct PartitionBlock, pb_Next));
  ULONG flags = field32(buf, offsetof(struct PartitionBlock, pb_Flags));
  ULONG dev_flags = field32(buf, offsetof(struct PartitionBlock, pb_DevFlags));
  const BYTE *env = buf + offsetof(struct PartitionBlock, pb_Environment);
  ULONG table_size = be32(env + DE_TABLESIZE * 4);
  ULONG size_block = env_value(env, DE_SIZEBLOCK, table_size, 0);
  ULONG sec_org = env_value(env, DE_SECORG, table_size, 0);
  ULONG surfaces = env_value(env, DE_NUMHEADS, table_size, 0);
  ULONG sectors_per_block = env_value(env, DE_SECSPERBLK, table_size, 0);
  ULONG blocks_per_track = env_value(env, DE_BLKSPERTRACK, table_size, 0);
  ULONG reserved = env_value(env, DE_RESERVEDBLKS, table_size, 0);
  ULONG prealloc = env_value(env, DE_PREFAC, table_size, 0);
  ULONG interleave = env_value(env, DE_INTERLEAVE, table_size, 0);
  ULONG low_cyl = env_value(env, DE_LOWCYL, table_size, 0);
  ULONG high_cyl = env_value(env, DE_UPPERCYL, table_size, 0);
  ULONG num_buffers = env_value(env, DE_NUMBUFFERS, table_size, 0);
  ULONG buf_mem_type = env_value(env, DE_BUFMEMTYPE, table_size, 0);
  ULONG max_transfer = env_value(env, DE_MAXTRANSFER, table_size, 0);
  ULONG mask = env_value(env, DE_MASK, table_size, 0);
  ULONG boot_pri = env_value(env, DE_BOOTPRI, table_size, 0);
  ULONG dos_type = env_value(env, DE_DOSTYPE, table_size, 0);
  ULONG baud = env_value(env, DE_BAUD, table_size, 0);
  ULONG control = env_value(env, DE_CONTROL, table_size, 0);
  ULONG boot_blocks = env_value(env, DE_BOOTBLOCKS, table_size, 0);
  ULONG logical_block_size = 0;
  ULONG blocks_per_cyl;
  ULONG low_block;
  ULONG high_block_base;
  ULONG high_block;
  LONG sum;
  int ok;
  int logical_block_size_ok = 0;

  ok = checksum_ok(buf, summed, &sum);
  printf("PART block=%lu summed_longs=%lu checksum=%s sum=%ld next=%lu\n",
         block_no, summed, ok ? "ok" : "BAD", sum, next);
  printf("  flags=0x%08lx dev_flags=0x%08lx\n", flags, dev_flags);
  print_bstr_name("  drive_name",
                  buf + offsetof(struct PartitionBlock, pb_DriveName), 32);

  printf("  env TableSize=%lu", table_size);
  if (table_size >= DE_SIZEBLOCK)
    printf(" SizeBlock=%lu", size_block);
  if (table_size >= DE_SECORG)
    printf(" SecOrg=%lu", sec_org);
  printf("\n");
  if (table_size >= DE_NUMHEADS) {
    printf("    Surfaces=%lu", surfaces);
    if (table_size >= DE_SECSPERBLK)
      printf(" SectorPerBlock=%lu", sectors_per_block);
    if (table_size >= DE_BLKSPERTRACK)
      printf(" BlocksPerTrack=%lu", blocks_per_track);
    printf("\n");
  }
  if (table_size >= DE_RESERVEDBLKS) {
    printf("    Reserved=%lu", reserved);
    if (table_size >= DE_PREFAC)
      printf(" PreAlloc=%lu", prealloc);
    if (table_size >= DE_INTERLEAVE)
      printf(" Interleave=%lu", interleave);
    printf("\n");
  }
  if (table_size >= DE_LOWCYL) {
    printf("    LowCyl=%lu", low_cyl);
    if (table_size >= DE_UPPERCYL)
      printf(" HighCyl=%lu", high_cyl);
    printf("\n");
  }
  if (table_size >= DE_NUMBUFFERS) {
    printf("    NumBuffers=%lu", num_buffers);
    if (table_size >= DE_BUFMEMTYPE)
      printf(" BufMemType=0x%08lx", buf_mem_type);
    printf("\n");
  }
  if (table_size >= DE_MAXTRANSFER) {
    printf("    MaxTransfer=%lu (0x%08lx)", max_transfer, max_transfer);
    if (table_size >= DE_MASK)
      printf(" Mask=0x%08lx", mask);
    printf("\n");
  }
  if (table_size >= DE_BOOTPRI) {
    printf("    BootPri=%ld", (LONG)boot_pri);
    if (table_size >= DE_DOSTYPE)
      printf(" DosType=0x%08lx", dos_type);
    printf("\n");
  }
  if (table_size >= DE_BAUD) {
    printf("    Baud=%lu", baud);
    if (table_size >= DE_CONTROL)
      printf(" Control=0x%08lx", control);
    if (table_size >= DE_BOOTBLOCKS)
      printf(" BootBlocks=%lu", boot_blocks);
    printf("\n");
  }

  if (table_size < DE_NUMBUFFERS)
    printf("  WARNING: TableSize=%lu ends before required NumBuffers field\n",
           table_size);
  else if (table_size > DE_BOOTBLOCKS)
    printf("  NOTE: TableSize=%lu contains extended fields after BootBlocks\n",
           table_size);

  if (table_size < DE_BLKSPERTRACK) {
    printf("  WARNING: environment ends before complete block geometry\n");
  } else if (size_block == 0 || sectors_per_block == 0 || surfaces == 0 ||
             blocks_per_track == 0) {
    printf("  WARNING: zero block geometry SizeBlock=%lu SectorPerBlock=%lu "
           "Surfaces=%lu BlocksPerTrack=%lu\n",
           size_block, sectors_per_block, surfaces, blocks_per_track);
  }

  if (table_size >= DE_SECORG && sec_org != 0)
    printf("  WARNING: SecOrg=%lu is unsupported; expected zero\n", sec_org);
  if (table_size >= DE_SECSPERBLK && sectors_per_block != 1)
    printf("  WARNING: SectorPerBlock=%lu is unsupported; expected one\n",
           sectors_per_block);
  if (table_size >= DE_PREFAC && prealloc != 0)
    printf("  WARNING: PreAlloc=%lu is unsupported; expected zero\n", prealloc);

  if (table_size >= DE_SIZEBLOCK && size_block != 0) {
    if (ulong_mul_ok(size_block, (ULONG)sizeof(ULONG), &logical_block_size)) {
      logical_block_size_ok = 1;
      printf("  logical block size=%lu bytes\n", logical_block_size);
    } else {
      printf("  WARNING: SizeBlock overflows logical block size\n");
    }
  }

  if (table_size < DE_UPPERCYL) {
    printf("  WARNING: environment ends before complete cylinder range\n");
  } else if (high_cyl < low_cyl) {
    printf("  WARNING: invalid cylinder range LowCyl=%lu HighCyl=%lu\n",
           low_cyl, high_cyl);
  } else if (surfaces != 0 && blocks_per_track != 0) {
    if (!ulong_mul_ok(surfaces, blocks_per_track, &blocks_per_cyl) ||
        !ulong_mul_ok(low_cyl, blocks_per_cyl, &low_block) ||
        !ulong_mul_ok(high_cyl, blocks_per_cyl, &high_block_base) ||
        !ulong_add_ok(high_block_base, blocks_per_cyl - 1, &high_block)) {
      printf("  WARNING: block range overflows 32-bit geometry\n");
    } else {
      printf("  block range=%lu..%lu\n", low_block, high_block);
    }
  }

  if (table_size >= DE_MAXTRANSFER && logical_block_size_ok &&
      max_transfer != 0) {
    if (max_transfer < logical_block_size) {
      printf("  WARNING: MaxTransfer=%lu is below logical block size %lu\n",
             max_transfer, logical_block_size);
    } else if (max_transfer % logical_block_size != 0) {
      printf("  NOTE: MaxTransfer=%lu is not a whole number of logical blocks; "
             "effective sector-aligned ceiling=%lu\n",
             max_transfer,
             (max_transfer / logical_block_size) * logical_block_size);
    }
  }
}

static void scan_lseg_chain(ULONG first_block, ULONG total_sectors) {
  ULONG block = first_block;
  int depth;
  ULONG count = 0;

  if (block == 0xffffffff || block == 0) {
    printf("No LSEG chain.\n");
    return;
  }

  for (depth = 0; depth < 512; depth++) {
    BYTE buf[512];
    DRESULT dr;
    ULONG id;
    ULONG summed;
    ULONG next;
    LONG sum;
    int ok;

    if (block >= total_sectors) {
      printf("LSEG chain stops: block %lu is outside media\n", block);
      return;
    }
    dr = disk_read(0, buf, block, 1);
    if (dr != RES_OK) {
      printf("LSEG chain read block=%lu failed result=%ld\n", block, (LONG)dr);
      return;
    }
    id = field32(buf, offsetof(struct LoadSegBlock, lsb_ID));
    if (id != IDNAME_LOADSEG) {
      printf("LSEG chain expected LSEG at block=%lu, got 0x%08lx %s\n", block,
             id, id_name(id));
      return;
    }
    summed = field32(buf, offsetof(struct LoadSegBlock, lsb_SummedLongs));
    next = field32(buf, offsetof(struct LoadSegBlock, lsb_Next));
    ok = checksum_ok(buf, summed, &sum);
    count++;
    if (count <= 3 || next == 0xffffffff || next == 0)
      printf("  LSEG block=%lu summed_longs=%lu checksum=%s sum=%ld next=%lu\n",
             block, summed, ok ? "ok" : "BAD", sum, next);
    if (next == 0xffffffff || next == 0) {
      printf("  LSEG chain length=%lu blocks payload_capacity=%lu bytes\n",
             count, count * 123UL * 4UL);
      return;
    }
    block = next;
  }
  printf("LSEG chain stops: depth limit reached\n");
}

static void print_filesys_header(const BYTE *buf, ULONG block_no,
                                 ULONG total_sectors) {
  ULONG summed =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_SummedLongs));
  ULONG next = field32(buf, offsetof(struct FileSysHeaderBlock, fhb_Next));
  ULONG dos_type =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_DosType));
  ULONG version =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_Version));
  ULONG patch_flags =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_PatchFlags));
  ULONG stack_size =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_StackSize));
  ULONG priority =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_Priority));
  ULONG seg_blocks =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_SegListBlocks));
  ULONG global_vec =
      field32(buf, offsetof(struct FileSysHeaderBlock, fhb_GlobalVec));
  LONG sum;
  int ok;

  ok = checksum_ok(buf, summed, &sum);
  printf("FSHD block=%lu summed_longs=%lu checksum=%s sum=%ld next=%lu\n",
         block_no, summed, ok ? "ok" : "BAD", sum, next);
  printf("  dos_type=0x%08lx version=%lu.%lu patch_flags=0x%08lx\n", dos_type,
         version >> 16, version & 0xffff, patch_flags);
  printf(
      "  stack_size=%lu priority=%ld seg_list_blocks=%lu global_vec=0x%08lx\n",
      stack_size, (LONG)priority, seg_blocks, global_vec);
  printf("  file_sys_name=%s\n",
         (const char *)(buf +
                        offsetof(struct FileSysHeaderBlock, fhb_FileSysName)));
  scan_lseg_chain(seg_blocks, total_sectors);
}

static void scan_filesys_chain(ULONG first_block, ULONG total_sectors) {
  ULONG block = first_block;
  int depth;

  if (block == 0xffffffff || block == 0) {
    printf("No RDB filesystem header list.\n");
    return;
  }

  for (depth = 0; depth < RDBSCAN_MAX_CHAIN; depth++) {
    BYTE buf[512];
    DRESULT dr;
    ULONG id;
    ULONG next;

    if (block >= total_sectors) {
      printf("FSHD chain stops: block %lu is outside media\n", block);
      return;
    }
    dr = disk_read(0, buf, block, 1);
    if (dr != RES_OK) {
      printf("FSHD chain read block=%lu failed result=%ld\n", block, (LONG)dr);
      return;
    }
    id = field32(buf, offsetof(struct FileSysHeaderBlock, fhb_ID));
    if (id != IDNAME_FILESYSHEADER) {
      printf("FSHD chain expected FSHD at block=%lu, got 0x%08lx %s\n", block,
             id, id_name(id));
      return;
    }
    print_filesys_header(buf, block, total_sectors);
    next = field32(buf, offsetof(struct FileSysHeaderBlock, fhb_Next));
    if (next == 0xffffffff || next == 0)
      return;
    block = next;
  }
  printf("FSHD chain stops: depth limit reached\n");
}

static void scan_partition_chain(ULONG first_block, ULONG total_sectors) {
  ULONG block = first_block;
  int depth;

  if (block == 0xffffffff || block == 0) {
    printf("No RDB partition list.\n");
    return;
  }

  for (depth = 0; depth < RDBSCAN_MAX_CHAIN; depth++) {
    BYTE buf[512];
    DRESULT dr;
    ULONG id;
    ULONG next;

    if (block >= total_sectors) {
      printf("PART chain stops: block %lu is outside media\n", block);
      return;
    }
    dr = disk_read(0, buf, block, 1);
    if (dr != RES_OK) {
      printf("PART chain read block=%lu failed result=%ld\n", block, (LONG)dr);
      return;
    }
    id = field32(buf, offsetof(struct PartitionBlock, pb_ID));
    if (id != IDNAME_PARTITION) {
      printf("PART chain expected PART at block=%lu, got 0x%08lx %s\n", block,
             id, id_name(id));
      return;
    }
    print_partition_block(buf, block);
    next = field32(buf, offsetof(struct PartitionBlock, pb_Next));
    if (next == 0xffffffff || next == 0)
      return;
    block = next;
  }
  printf("PART chain stops: depth limit reached\n");
}

static void print_rdb(const BYTE *buf, ULONG block_no, ULONG total_sectors) {
  ULONG summed = field32(buf, offsetof(struct RigidDiskBlock, rdb_SummedLongs));
  ULONG block_bytes =
      field32(buf, offsetof(struct RigidDiskBlock, rdb_BlockBytes));
  ULONG flags = field32(buf, offsetof(struct RigidDiskBlock, rdb_Flags));
  ULONG part_list =
      field32(buf, offsetof(struct RigidDiskBlock, rdb_PartitionList));
  ULONG fs_list =
      field32(buf, offsetof(struct RigidDiskBlock, rdb_FileSysHeaderList));
  ULONG cylinders =
      field32(buf, offsetof(struct RigidDiskBlock, rdb_Cylinders));
  ULONG sectors = field32(buf, offsetof(struct RigidDiskBlock, rdb_Sectors));
  ULONG heads = field32(buf, offsetof(struct RigidDiskBlock, rdb_Heads));
  ULONG rdb_lo = field32(buf, offsetof(struct RigidDiskBlock, rdb_RDBBlocksLo));
  ULONG rdb_hi = field32(buf, offsetof(struct RigidDiskBlock, rdb_RDBBlocksHi));
  ULONG lo_cyl = field32(buf, offsetof(struct RigidDiskBlock, rdb_LoCylinder));
  ULONG hi_cyl = field32(buf, offsetof(struct RigidDiskBlock, rdb_HiCylinder));
  ULONG cyl_blocks =
      field32(buf, offsetof(struct RigidDiskBlock, rdb_CylBlocks));
  ULONG high_rdsk =
      field32(buf, offsetof(struct RigidDiskBlock, rdb_HighRDSKBlock));
  LONG sum;
  int ok;

  ok = checksum_ok(buf, summed, &sum);
  printf("RDSK block=%lu summed_longs=%lu checksum=%s sum=%ld\n", block_no,
         summed, ok ? "ok" : "BAD", sum);
  printf(
      "  block_bytes=%lu flags=0x%08lx partition_list=%lu fs_header_list=%lu\n",
      block_bytes, flags, part_list, fs_list);
  printf("  geometry cylinders=%lu heads=%lu sectors=%lu cyl_blocks=%lu\n",
         cylinders, heads, sectors, cyl_blocks);
  printf("  rdb_blocks=%lu..%lu lo_cyl=%lu hi_cyl=%lu high_rdsk_block=%lu\n",
         rdb_lo, rdb_hi, lo_cyl, hi_cyl, high_rdsk);

  scan_partition_chain(part_list, total_sectors);
  scan_filesys_chain(fs_list, total_sectors);
}

static void scan_raw_blocks(ULONG total_sectors, ULONG scan_blocks) {
  ULONG i;
  int found = 0;

  if (scan_blocks == 0)
    scan_blocks = RDBSCAN_DEFAULT_BLOCKS;
  if (scan_blocks > total_sectors)
    scan_blocks = total_sectors;

  printf("Scanning first %lu blocks for RDB-family blocks...\n", scan_blocks);
  for (i = 0; i < scan_blocks; i++) {
    BYTE buf[512];
    DRESULT dr = disk_read(0, buf, i, 1);
    ULONG id;
    ULONG summed;
    LONG sum;

    if (dr != RES_OK) {
      printf("block %lu read failed result=%ld\n", i, (LONG)dr);
      continue;
    }
    id = field32(buf, 0);
    if (id != IDNAME_RIGIDDISK && id != IDNAME_PARTITION &&
        id != IDNAME_FILESYSHEADER && id != IDNAME_LOADSEG &&
        id != IDNAME_BADBLOCK)
      continue;
    found = 1;
    summed = field32(buf, 4);
    printf("block %lu id=0x%08lx %s summed_longs=%lu checksum=%s", i, id,
           id_name(id), summed, checksum_ok(buf, summed, &sum) ? "ok" : "BAD");
    printf(" sum=%ld\n", sum);
    if (id == IDNAME_RIGIDDISK)
      print_rdb(buf, i, total_sectors);
    else if (id == IDNAME_FILESYSHEADER)
      print_filesys_header(buf, i, total_sectors);
  }

  if (!found)
    printf("No RDB-family blocks found in scanned range.\n");
}

static void plan_mixed(void) {
  printf("Hybrid MBR/RDB planning for misc/mbr_mixed.hdf:\n");
  printf("  Keep the MBR partition table/signature in sector 0 for PC/Mac "
         "detection.\n");
  printf("  Also place RDSK in the first 256 bytes of block 0.\n");
  printf("  Place PART blocks at 1..4.\n");
  printf("  Reserve RDB blocks 0..15 and leave FAT partitions starting at "
         "2048+.\n");
  printf(
      "  Use RDB geometry Surfaces=1 SectorsPerTrack=1 so cylinder == LBA.\n");
  printf("  Proposed RDB partitions:\n");
  printf("    MBR12  LowCyl=2048   HighCyl=4927   DosType=0x4d534400\n");
  printf("    MBR16  LowCyl=8192   HighCyl=40959  DosType=0x4d534400\n");
  printf("    MBR32  LowCyl=45057  HighCyl=176128 DosType=0x4d534400\n");
  printf("    MBREXF LowCyl=178177 HighCyl=309248 DosType=0x4d534400\n");
  printf("  This is a planning report only. No blocks are written.\n");
}

int main(struct FatsoVolume *vol, int argc, char **argv) {
  const char *device;
  ULONG unit;
  ULONG sectors;
  ULONG flags = 0;
  ULONG scan_blocks = RDBSCAN_DEFAULT_BLOCKS;
  LONG err;

  if (argc == 2 && strcmp(argv[1], "plan-mixed") == 0) {
    plan_mixed();
    return RETURN_OK;
  }

  if (argc < 4) {
    usage();
    return RETURN_ERROR;
  }

  device = argv[1];
  unit = strtoul(argv[2], NULL, 0);
  sectors = strtoul(argv[3], NULL, 0);
  if (argc > 4)
    flags = strtoul(argv[4], NULL, 0);
  if (argc > 5)
    scan_blocks = strtoul(argv[5], NULL, 0);
  if (sectors == 0) {
    printf("sector count must be non-zero\n");
    return RETURN_ERROR;
  }

  printf("fatso-inspect rdb device=%s unit=%lu sectors=%lu flags=%lu "
         "scan_blocks=%lu\n",
         device, unit, sectors, flags, scan_blocks);
  err = setup_volume(vol, device, unit, flags, sectors);
  printf("fatso_disk_open err=%ld block_size=%lu block_count=%lu "
         "first_block=%lu\n",
         err, vol->block_size, vol->block_count, vol->first_block);
  if (err != 0)
    return RETURN_FAIL;

  scan_raw_blocks(sectors, scan_blocks);
  fatso_disk_close(vol);
  return RETURN_OK;
}
