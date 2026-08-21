/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 */

#include <devices/hardblocks.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <libraries/expansion.h>
#include <libraries/expansionbase.h>

#if defined(__GNUC__)
static struct ExpansionBase *rdbm_expansion_base;
#define EXPANSION_BASE_NAME rdbm_expansion_base
#define RDBM_EXPANSION_BASE rdbm_expansion_base
#else
#define RDBM_EXPANSION_BASE ExpansionBase
#endif

#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/expansion.h>
#include <resources/filesysres.h>

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fatso.h"

#define RDBM_NULL_BLOCK 0xffffffffUL
#define RDBM_MAX_ENV_INDEX 31UL
#define RDBM_MAX_PARTS 256UL
#define RDBM_MAX_FSHD 256UL
#define RDBM_MAX_LSEG 4096UL
#define RDBM_MAX_PAYLOAD (4UL * 1024UL * 1024UL)
#define RDBM_MIN_STACK 4096UL
#define RDBM_MAX_STACK (1024UL * 1024UL)
#define RDBM_DEFAULT_PREFIX "FAT"
#define RDBM_UNIT_LIMIT 16UL
#define RDBM_TEMP_TRIES 64UL
#define RDBM_WRITE_CHUNK 32768UL
#define RDBM_SEMAPHORE_NAME "fatso-mount.rdb"

struct RdbmBounds {
  ULONG low;
  ULONG high;
  ULONG high_used;
  ULONG partition_low;
  ULONG partition_high;
  ULONG media_blocks;
};

struct RdbmRange {
  ULONG rdb_block;
  ULONG first_block;
  ULONG last_block;
};

struct RdbmPartition {
  ULONG env[RDBM_MAX_ENV_INDEX + 1];
  ULONG table_size;
  ULONG dev_flags;
  ULONG first_block;
  ULONG last_block;
  ULONG rdb_block;
  ULONG ordinal;
  char preferred_name[32];
};

struct RdbmFsChoice {
  ULONG block;
  ULONG version;
  ULONG stack_size;
  LONG priority;
  ULONG first_lseg;
};

struct RdbmLsegInfo {
  ULONG block;
  ULONG next;
  ULONG summed_longs;
  ULONG payload_size;
};

struct RdbmScanResult {
  struct RdbmPartition *parts;
  ULONG part_count;
  struct RdbmRange *ranges;
  ULONG range_count;
  struct RdbmFsChoice fs;
  int have_fs;
  UBYTE *payload;
  ULONG payload_size;
};

struct RdbmFsTemplate {
  ULONG version;
  ULONG stack_size;
  LONG priority;
  BPTR seglist;
  BPTR global_vec;
};

struct RdbmPublishedEntry {
  struct FileSysEntry entry;
  char creator[16];
};

static ULONG rdbm_temp_serial;

static int rdbm_trim_hunk_padding(struct RdbmScanResult *scan);

static ULONG rdbm_be32(const UBYTE *p) {
  return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) |
         (ULONG)p[3];
}

static LONG rdbm_sbe32(const UBYTE *p) { return (LONG)rdbm_be32(p); }

static ULONG rdbm_field(const UBYTE *block, ULONG offset) {
  return rdbm_be32(block + offset);
}

static int rdbm_checksum_ok(const UBYTE *block, ULONG summed_longs,
                            ULONG minimum_longs) {
  ULONG i;
  ULONG sum = 0;

  if (summed_longs < minimum_longs || summed_longs > 512UL / 4UL)
    return 0;
  for (i = 0; i < summed_longs; i++)
    sum += rdbm_be32(block + i * 4UL);
  return sum == 0;
}

static int rdbm_add_ok(ULONG a, ULONG b, ULONG *out) {
  if (b > 0xffffffffUL - a)
    return 0;
  *out = a + b;
  return 1;
}

static int rdbm_mul_ok(ULONG a, ULONG b, ULONG *out) {
  if (a != 0 && b > 0xffffffffUL / a)
    return 0;
  *out = a * b;
  return 1;
}

static int rdbm_parse_ulong(const char *text, const char *what, ULONG *out) {
  char *end;
  unsigned long value;

  if (text == NULL || text[0] == '\0' || text[0] == '-') {
    printf("rdb: invalid %s '%s'\n", what, text != NULL ? text : "");
    return 0;
  }
  errno = 0;
  value = strtoul(text, &end, 0);
  if (errno == ERANGE || end == text || *end != '\0' || value > 0xffffffffUL) {
    printf("rdb: invalid %s '%s'\n", what, text);
    return 0;
  }
  *out = (ULONG)value;
  return 1;
}

static int rdbm_ascii_equal(int a, int b) {
  if (a >= 'A' && a <= 'Z')
    a += 'a' - 'A';
  if (b >= 'A' && b <= 'Z')
    b += 'a' - 'A';
  return a == b;
}

static int rdbm_cstr_case_equal(const char *a, const char *b) {
  while (*a != '\0' && *b != '\0') {
    if (!rdbm_ascii_equal((UBYTE)*a, (UBYTE)*b))
      return 0;
    a++;
    b++;
  }
  return *a == *b;
}

static int rdbm_valid_bptr(BPTR value) {
  return value > 1024 && (((ULONG)value & 0xc0000000UL) == 0);
}

static int rdbm_bstr_case_equal(BSTR bstr, const char *text) {
  const UBYTE *value;
  ULONG length;
  ULONG i;

  if (!rdbm_valid_bptr(bstr) || text == NULL)
    return 0;
  value = (const UBYTE *)BADDR(bstr);
  if (value == NULL || TypeOfMem((APTR)value) == 0)
    return 0;
  length = value[0];
  if (strlen(text) != length)
    return 0;
  for (i = 0; i < length; i++) {
    if (!rdbm_ascii_equal(value[i + 1], (UBYTE)text[i]))
      return 0;
  }
  return 1;
}

static int rdbm_name_valid(const char *name) {
  ULONG length;
  ULONG i;

  if (name == NULL)
    return 0;
  length = strlen(name);
  if (length == 0 || length > 31 || name[0] == ' ' || name[length - 1] == ' ')
    return 0;
  for (i = 0; i < length; i++) {
    UBYTE c = (UBYTE)name[i];
    if (c < 33 || c > 126 || c == ':' || c == '/' || c == '\\')
      return 0;
  }
  return 1;
}

static void rdbm_copy_part_name(char *out, const UBYTE *bstr) {
  ULONG length = bstr[0];
  ULONG i;

  if (length > 31)
    length = 31;
  for (i = 0; i < length; i++)
    out[i] = (char)bstr[i + 1];
  out[length] = '\0';
  if (!rdbm_name_valid(out))
    out[0] = '\0';
}

static int rdbm_metadata_block_valid(const struct RdbmBounds *bounds,
                                     ULONG block) {
  return block < bounds->media_blocks && block >= bounds->low &&
         block <= bounds->high_used;
}

static int rdbm_seen(const ULONG *blocks, ULONG count, ULONG block) {
  ULONG i;

  for (i = 0; i < count; i++) {
    if (blocks[i] == block)
      return 1;
  }
  return 0;
}

static int rdbm_read_block(ULONG block, UBYTE *buffer, const char *kind) {
  DRESULT result = disk_read(0, buffer, block, 1);

  if (result == RES_OK)
    return 1;
  printf("rdb: %s block %lu read failed result=%ld\n", kind, block,
         (LONG)result);
  return 0;
}

static LONG rdbm_setup_volume(struct FatsoVolume *vol, const char *device,
                              ULONG unit, ULONG flags, ULONG sectors) {
  memset(vol, 0, sizeof(*vol));
  strncpy(vol->device_name, device, sizeof(vol->device_name) - 1);
  vol->device_name[sizeof(vol->device_name) - 1] = '\0';
  vol->unit = unit;
  vol->flags = flags;

  memset(&vol->de_copy, 0, sizeof(vol->de_copy));
  vol->de_copy.de_TableSize = DE_BOOTBLOCKS;
  vol->de_copy.de_SizeBlock = 128;
  vol->de_copy.de_SecOrg = 0;
  vol->de_copy.de_Surfaces = 1;
  vol->de_copy.de_SectorPerBlock = 1;
  vol->de_copy.de_BlocksPerTrack = 1;
  vol->de_copy.de_LowCyl = 0;
  vol->de_copy.de_HighCyl = sectors != 0 ? sectors - 1 : 0;
  vol->de_copy.de_NumBuffers = 30;
  vol->de_copy.de_BufMemType = MEMF_PUBLIC;
  vol->de_copy.de_MaxTransfer = 0x1fe00UL;
  vol->de_copy.de_Mask = 0x7ffffffeUL;
  vol->de_copy.de_DosType = FATSO_RDB_DOSTYPE;
  vol->de_copy.de_Control = FATSO_CONTROL_ALLOW_HYBRID;
  vol->de = &vol->de_copy;
  return fatso_disk_open(vol);
}

static int rdbm_find_rdb(UBYTE *selected, ULONG media_blocks,
                         struct RdbmBounds *bounds, ULONG *rdb_block) {
  UBYTE block[512];
  ULONG scan_count = media_blocks < RDB_LOCATION_LIMIT
                         ? media_blocks
                         : (ULONG)RDB_LOCATION_LIMIT;
  ULONG found = 0;
  ULONG i;
  ULONG minimum =
      (offsetof(struct RigidDiskBlock, rdb_HighRDSKBlock) + 4UL) / 4UL;

  for (i = 0; i < scan_count; i++) {
    ULONG id;
    ULONG summed;

    if (!rdbm_read_block(i, block, "scan"))
      return 0;
    id = rdbm_field(block, offsetof(struct RigidDiskBlock, rdb_ID));
    if (id != IDNAME_RIGIDDISK)
      continue;
    summed =
        rdbm_field(block, offsetof(struct RigidDiskBlock, rdb_SummedLongs));
    if (!rdbm_checksum_ok(block, summed, minimum)) {
      printf("rdb: ignore RDSK block %lu with invalid checksum/size\n", i);
      continue;
    }
    if (rdbm_field(block, offsetof(struct RigidDiskBlock, rdb_BlockBytes)) !=
        512) {
      printf("rdb: ignore RDSK block %lu with non-512 block size\n", i);
      continue;
    }
    if (found != 0) {
      printf("rdb: multiple valid RDSK blocks in first 16 blocks\n");
      return 0;
    }
    memcpy(selected, block, 512);
    *rdb_block = i;
    found = 1;
  }

  if (found == 0)
    return -1;

  bounds->low =
      rdbm_field(selected, offsetof(struct RigidDiskBlock, rdb_RDBBlocksLo));
  bounds->high =
      rdbm_field(selected, offsetof(struct RigidDiskBlock, rdb_RDBBlocksHi));
  bounds->high_used =
      rdbm_field(selected, offsetof(struct RigidDiskBlock, rdb_HighRDSKBlock));
  bounds->media_blocks = media_blocks;
  if (bounds->low > bounds->high || bounds->high >= media_blocks ||
      bounds->high_used < bounds->low || bounds->high_used > bounds->high ||
      *rdb_block < bounds->low || *rdb_block > bounds->high_used) {
    printf("rdb: invalid hardblock bounds %lu..%lu high-used=%lu media=%lu\n",
           bounds->low, bounds->high, bounds->high_used, media_blocks);
    return 0;
  }
  return 1;
}

static int rdbm_validate_rdb_geometry(const UBYTE *rdb,
                                      struct RdbmBounds *bounds,
                                      int provisional) {
  ULONG cylinders =
      rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_Cylinders));
  ULONG heads = rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_Heads));
  ULONG sectors = rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_Sectors));
  ULONG cylinder_blocks =
      rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_CylBlocks));
  ULONG low_cylinder =
      rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_LoCylinder));
  ULONG high_cylinder =
      rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_HiCylinder));
  ULONG calculated_cylinder_blocks;
  ULONG declared_blocks;
  ULONG high_plus_one;
  ULONG partition_end;

  if (cylinders == 0 || heads == 0 || sectors == 0 ||
      !rdbm_mul_ok(heads, sectors, &calculated_cylinder_blocks) ||
      cylinder_blocks != calculated_cylinder_blocks ||
      !rdbm_mul_ok(cylinders, cylinder_blocks, &declared_blocks) ||
      declared_blocks == 0 || low_cylinder > high_cylinder ||
      high_cylinder >= cylinders ||
      !rdbm_mul_ok(low_cylinder, cylinder_blocks, &bounds->partition_low) ||
      !rdbm_add_ok(high_cylinder, 1, &high_plus_one) ||
      !rdbm_mul_ok(high_plus_one, cylinder_blocks, &partition_end) ||
      partition_end == 0 || partition_end > declared_blocks) {
    printf("rdb: invalid RDSK geometry cyl=%lu heads=%lu sectors=%lu "
           "cylblocks=%lu partition-cyl=%lu..%lu\n",
           cylinders, heads, sectors, cylinder_blocks, low_cylinder,
           high_cylinder);
    return 0;
  }
  if ((!provisional && declared_blocks > bounds->media_blocks) ||
      bounds->high >= declared_blocks || bounds->high >= bounds->media_blocks ||
      bounds->high >= bounds->partition_low) {
    printf("rdb: RDB reserved/partitionable ranges exceed declared media\n");
    return 0;
  }
  if (provisional)
    bounds->media_blocks = declared_blocks;
  bounds->partition_high = partition_end - 1;
  return 1;
}

static int rdbm_partition_range(const ULONG *env, ULONG table_size,
                                ULONG media_blocks, ULONG *first, ULONG *last) {
  ULONG blocks_per_cylinder;
  ULONG high_plus_one;
  ULONG end;

  if (table_size < DE_DOSTYPE || env[DE_SIZEBLOCK] != 128 ||
      env[DE_SECORG] != 0 || env[DE_SECSPERBLK] != 1 || env[DE_NUMHEADS] == 0 ||
      env[DE_BLKSPERTRACK] == 0 || env[DE_UPPERCYL] < env[DE_LOWCYL])
    return 0;
  if (!rdbm_mul_ok(env[DE_NUMHEADS], env[DE_BLKSPERTRACK],
                   &blocks_per_cylinder) ||
      !rdbm_mul_ok(env[DE_LOWCYL], blocks_per_cylinder, first) ||
      !rdbm_add_ok(env[DE_UPPERCYL], 1, &high_plus_one) ||
      !rdbm_mul_ok(high_plus_one, blocks_per_cylinder, &end) || end == 0 ||
      end <= *first || end > media_blocks)
    return 0;
  *last = end - 1;
  return 1;
}

static int rdbm_collect_partitions(ULONG first_block,
                                   const struct RdbmBounds *bounds,
                                   struct RdbmScanResult *scan) {
  ULONG *visited;
  ULONG block = first_block;
  ULONG depth = 0;
  ULONG ordinal = 0;
  UBYTE raw[512];

  if (block == RDBM_NULL_BLOCK)
    return 1;
  visited = AllocMem(sizeof(*visited) * RDBM_MAX_PARTS, MEMF_PUBLIC);
  if (visited == NULL) {
    printf("rdb: no memory for PART chain\n");
    return 0;
  }

  while (block != RDBM_NULL_BLOCK) {
    ULONG summed;
    ULONG next;
    ULONG flags;
    ULONG table_size;
    ULONG checksum_bytes;
    ULONG env_end;
    const UBYTE *raw_env;
    struct RdbmPartition *part;
    ULONG env[RDBM_MAX_ENV_INDEX + 1];
    ULONG range_first;
    ULONG range_last;
    ULONG dos_type;
    ULONG i;

    if (depth >= RDBM_MAX_PARTS) {
      printf("rdb: PART chain exceeds %lu blocks\n", (ULONG)RDBM_MAX_PARTS);
      goto fail;
    }
    if (!rdbm_metadata_block_valid(bounds, block)) {
      printf("rdb: PART block %lu outside used hardblocks %lu..%lu\n", block,
             bounds->low, bounds->high_used);
      goto fail;
    }
    if (rdbm_seen(visited, depth, block)) {
      printf("rdb: PART cycle at block %lu\n", block);
      goto fail;
    }
    visited[depth++] = block;
    if (!rdbm_read_block(block, raw, "PART"))
      goto fail;
    if (rdbm_field(raw, offsetof(struct PartitionBlock, pb_ID)) !=
        IDNAME_PARTITION) {
      printf("rdb: expected PART at block %lu\n", block);
      goto fail;
    }
    summed = rdbm_field(raw, offsetof(struct PartitionBlock, pb_SummedLongs));
    if (!rdbm_checksum_ok(raw, summed,
                          (offsetof(struct PartitionBlock, pb_Next) + 4UL) /
                              4UL)) {
      printf("rdb: invalid PART checksum/size at block %lu\n", block);
      goto fail;
    }
    next = rdbm_field(raw, offsetof(struct PartitionBlock, pb_Next));
    checksum_bytes = summed * 4UL;
    raw_env = raw + offsetof(struct PartitionBlock, pb_Environment);
    if (checksum_bytes <
        offsetof(struct PartitionBlock, pb_Environment) + 4UL) {
      printf("rdb: PART %lu checksum does not cover TableSize\n", block);
      goto fail;
    }
    table_size = rdbm_be32(raw_env + DE_TABLESIZE * 4UL);
    if (table_size < DE_DOSTYPE || table_size > RDBM_MAX_ENV_INDEX) {
      printf("rdb: PART %lu has invalid environment index %lu\n", block,
             table_size);
      goto fail;
    }
    env_end = offsetof(struct PartitionBlock, pb_Environment) +
              (table_size + 1UL) * 4UL;
    if (env_end > 512 || checksum_bytes < env_end) {
      printf("rdb: PART %lu environment is not fully checksummed\n", block);
      goto fail;
    }
    memset(env, 0, sizeof(env));
    for (i = 0; i <= table_size; i++)
      env[i] = rdbm_be32(raw_env + i * 4UL);
    if (!rdbm_partition_range(env, table_size, bounds->media_blocks,
                              &range_first, &range_last) ||
        range_first < bounds->partition_low ||
        range_last > bounds->partition_high) {
      printf("rdb: PART %lu has invalid or non-partitionable geometry\n",
             block);
      goto fail;
    }
    if (scan->range_count >= RDBM_MAX_PARTS) {
      printf("rdb: too many PART ranges\n");
      goto fail;
    }
    scan->ranges[scan->range_count].rdb_block = block;
    scan->ranges[scan->range_count].first_block = range_first;
    scan->ranges[scan->range_count].last_block = range_last;
    scan->range_count++;

    flags = rdbm_field(raw, offsetof(struct PartitionBlock, pb_Flags));
    dos_type = env[DE_DOSTYPE];
    if (dos_type == FATSO_RDB_DOSTYPE && (flags & PBFF_NOMOUNT) == 0) {
      if (scan->part_count >= RDBM_MAX_PARTS) {
        printf("rdb: too many mountable FTSO partitions\n");
        goto fail;
      }
      if ((UBYTE)raw[offsetof(struct PartitionBlock, pb_DriveName)] > 31) {
        printf("rdb: FTSO PART %lu has an invalid drive-name BSTR\n", block);
        goto fail;
      }
      part = &scan->parts[scan->part_count];
      memset(part, 0, sizeof(*part));
      part->table_size = table_size;
      part->ordinal = ordinal;
      part->rdb_block = block;
      part->dev_flags =
          rdbm_field(raw, offsetof(struct PartitionBlock, pb_DevFlags));
      memcpy(part->env, env, sizeof(part->env));
      part->first_block = range_first;
      part->last_block = range_last;
      rdbm_copy_part_name(part->preferred_name,
                          raw + offsetof(struct PartitionBlock, pb_DriveName));
      scan->part_count++;
    } else if (dos_type == FATSO_RDB_DOSTYPE) {
      printf("rdb: skip FTSO PART %lu (PBFF_NOMOUNT)\n", block);
    }

    ordinal++;
    block = next;
  }

  FreeMem(visited, sizeof(*visited) * RDBM_MAX_PARTS);
  return 1;

fail:
  FreeMem(visited, sizeof(*visited) * RDBM_MAX_PARTS);
  return 0;
}

static int rdbm_stack_priority_valid(ULONG stack_size, LONG priority) {
  return stack_size >= RDBM_MIN_STACK && stack_size <= RDBM_MAX_STACK &&
         (stack_size & 3UL) == 0 && priority >= -128 && priority <= 127;
}

static int rdbm_fshd_is_safe(const UBYTE *raw, ULONG summed,
                             struct RdbmFsChoice *choice, ULONG block) {
  ULONG required =
      (offsetof(struct FileSysHeaderBlock, fhb_GlobalVec) + 4UL) / 4UL;
  ULONG stack_size;
  LONG priority;

  if (summed < required)
    return 0;
  stack_size =
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_StackSize));
  priority =
      rdbm_sbe32(raw + offsetof(struct FileSysHeaderBlock, fhb_Priority));
  if (rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_PatchFlags)) !=
          FATSO_FS_PATCHFLAGS ||
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_Type)) != 0 ||
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_Task)) != 0 ||
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_Lock)) != 0 ||
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_Handler)) != 0 ||
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_Startup)) != 0 ||
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_GlobalVec)) !=
          RDBM_NULL_BLOCK ||
      !rdbm_stack_priority_valid(stack_size, priority))
    return 0;

  choice->block = block;
  choice->version =
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_Version));
  if (choice->version == 0)
    return 0;
  choice->stack_size = stack_size;
  choice->priority = priority;
  choice->first_lseg =
      rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_SegListBlocks));
  return choice->first_lseg != RDBM_NULL_BLOCK;
}

static int rdbm_choose_fshd(ULONG first_block, const struct RdbmBounds *bounds,
                            struct RdbmScanResult *scan) {
  ULONG visited[RDBM_MAX_FSHD];
  ULONG depth = 0;
  ULONG block = first_block;
  int ambiguous = 0;
  UBYTE raw[512];

  if (block == RDBM_NULL_BLOCK)
    return 1;

  while (block != RDBM_NULL_BLOCK) {
    ULONG summed;
    ULONG next;
    ULONG dos_type;
    struct RdbmFsChoice candidate;

    if (depth >= RDBM_MAX_FSHD) {
      printf("rdb: FSHD chain exceeds %lu blocks\n", (ULONG)RDBM_MAX_FSHD);
      return 0;
    }
    if (!rdbm_metadata_block_valid(bounds, block)) {
      printf("rdb: FSHD block %lu outside used hardblocks %lu..%lu\n", block,
             bounds->low, bounds->high_used);
      return 0;
    }
    if (rdbm_seen(visited, depth, block)) {
      printf("rdb: FSHD cycle at block %lu\n", block);
      return 0;
    }
    visited[depth++] = block;
    if (!rdbm_read_block(block, raw, "FSHD"))
      return 0;
    if (rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_ID)) !=
        IDNAME_FILESYSHEADER) {
      printf("rdb: expected FSHD at block %lu\n", block);
      return 0;
    }
    summed =
        rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_SummedLongs));
    if (!rdbm_checksum_ok(
            raw, summed,
            (offsetof(struct FileSysHeaderBlock, fhb_Next) + 4UL) / 4UL)) {
      printf("rdb: invalid FSHD checksum/size at block %lu\n", block);
      return 0;
    }
    next = rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_Next));
    if (summed <
        (offsetof(struct FileSysHeaderBlock, fhb_DosType) + 4UL) / 4UL) {
      printf("rdb: FSHD %lu checksum does not cover DosType\n", block);
      return 0;
    }
    dos_type =
        rdbm_field(raw, offsetof(struct FileSysHeaderBlock, fhb_DosType));
    if (dos_type == FATSO_RDB_DOSTYPE) {
      if (!rdbm_fshd_is_safe(raw, summed, &candidate, block)) {
        printf("rdb: ignore FTSO FSHD %lu with unsafe patch contract\n", block);
      } else if (!scan->have_fs || candidate.version > scan->fs.version) {
        scan->fs = candidate;
        scan->have_fs = 1;
        ambiguous = 0;
      } else if (candidate.version == scan->fs.version) {
        ambiguous = 1;
      }
    }
    block = next;
  }

  if (ambiguous) {
    printf("rdb: highest FTSO FSHD version is ambiguous\n");
    return 0;
  }
  return 1;
}

static int rdbm_validate_lseg(const struct RdbmBounds *bounds,
                              struct RdbmScanResult *scan) {
  struct RdbmLsegInfo *info;
  ULONG capacity;
  ULONG count = 0;
  ULONG block = scan->fs.first_lseg;
  ULONG total = 0;
  UBYTE raw[512];
  ULONG i;

  capacity = bounds->high_used - bounds->low + 1UL;
  if (capacity > RDBM_MAX_LSEG)
    capacity = RDBM_MAX_LSEG;
  if (capacity == 0)
    return 0;
  info = AllocMem(sizeof(*info) * capacity, MEMF_PUBLIC | MEMF_CLEAR);
  if (info == NULL) {
    printf("rdb: no memory for LSEG validation\n");
    return 0;
  }

  while (block != RDBM_NULL_BLOCK) {
    ULONG summed;
    ULONG payload_size;
    ULONG new_total;

    if (count >= capacity) {
      printf("rdb: LSEG chain exceeds bound of %lu blocks\n", capacity);
      goto fail;
    }
    if (!rdbm_metadata_block_valid(bounds, block)) {
      printf("rdb: LSEG block %lu outside used hardblocks %lu..%lu\n", block,
             bounds->low, bounds->high_used);
      goto fail;
    }
    for (i = 0; i < count; i++) {
      if (info[i].block == block) {
        printf("rdb: LSEG cycle at block %lu\n", block);
        goto fail;
      }
    }
    if (!rdbm_read_block(block, raw, "LSEG"))
      goto fail;
    if (rdbm_field(raw, offsetof(struct LoadSegBlock, lsb_ID)) !=
        IDNAME_LOADSEG) {
      printf("rdb: expected LSEG at block %lu\n", block);
      goto fail;
    }
    summed = rdbm_field(raw, offsetof(struct LoadSegBlock, lsb_SummedLongs));
    if (!rdbm_checksum_ok(raw, summed,
                          offsetof(struct LoadSegBlock, lsb_LoadData) / 4UL)) {
      printf("rdb: invalid LSEG checksum/size at block %lu\n", block);
      goto fail;
    }
    payload_size = summed * 4UL - offsetof(struct LoadSegBlock, lsb_LoadData);
    if (!rdbm_add_ok(total, payload_size, &new_total) ||
        new_total > RDBM_MAX_PAYLOAD) {
      printf("rdb: LSEG payload exceeds %lu bytes\n", (ULONG)RDBM_MAX_PAYLOAD);
      goto fail;
    }
    info[count].block = block;
    info[count].next = rdbm_field(raw, offsetof(struct LoadSegBlock, lsb_Next));
    info[count].summed_longs = summed;
    info[count].payload_size = payload_size;
    total = new_total;
    block = info[count].next;
    count++;
  }

  if (count == 0 || total == 0) {
    printf("rdb: empty LSEG payload\n");
    goto fail;
  }
  scan->payload = AllocMem(total, MEMF_PUBLIC);
  if (scan->payload == NULL) {
    printf("rdb: no memory for %lu-byte LSEG payload\n", total);
    goto fail;
  }
  scan->payload_size = total;

  total = 0;
  for (i = 0; i < count; i++) {
    if (!rdbm_read_block(info[i].block, raw, "LSEG recheck") ||
        rdbm_field(raw, offsetof(struct LoadSegBlock, lsb_ID)) !=
            IDNAME_LOADSEG ||
        rdbm_field(raw, offsetof(struct LoadSegBlock, lsb_SummedLongs)) !=
            info[i].summed_longs ||
        rdbm_field(raw, offsetof(struct LoadSegBlock, lsb_Next)) !=
            info[i].next ||
        !rdbm_checksum_ok(raw, info[i].summed_longs,
                          offsetof(struct LoadSegBlock, lsb_LoadData) / 4UL)) {
      printf("rdb: LSEG %lu changed during validation\n", info[i].block);
      FreeMem(scan->payload, scan->payload_size);
      scan->payload = NULL;
      scan->payload_size = 0;
      goto fail;
    }
    memcpy(scan->payload + total,
           raw + offsetof(struct LoadSegBlock, lsb_LoadData),
           info[i].payload_size);
    total += info[i].payload_size;
  }

  FreeMem(info, sizeof(*info) * capacity);
  return rdbm_trim_hunk_padding(scan);

fail:
  FreeMem(info, sizeof(*info) * capacity);
  return 0;
}

static int rdbm_trim_hunk_padding(struct RdbmScanResult *scan) {
  UBYTE *exact;
  ULONG exact_size = scan->payload_size;

  while (exact_size != 0 && scan->payload[exact_size - 1] == 0)
    exact_size--;
  if (exact_size < 4 || (exact_size & 3UL) != 0 ||
      rdbm_be32(scan->payload + exact_size - 4) != 0x000003f2UL) {
    printf("rdb: reconstructed LSEG does not end with HUNK_END\n");
    return 0;
  }
  if (exact_size == scan->payload_size)
    return 1;

  exact = AllocMem(exact_size, MEMF_PUBLIC);
  if (exact == NULL) {
    printf("rdb: no memory for trimmed %lu-byte hunk file\n", exact_size);
    return 0;
  }
  memcpy(exact, scan->payload, exact_size);
  FreeMem(scan->payload, scan->payload_size);
  scan->payload = exact;
  scan->payload_size = exact_size;
  return 1;
}

static int rdbm_ranges_overlap(ULONG first_a, ULONG last_a, ULONG first_b,
                               ULONG last_b) {
  return first_a <= last_b && first_b <= last_a;
}

static int rdbm_validate_overlaps(const struct RdbmScanResult *scan,
                                  const struct RdbmBounds *bounds) {
  ULONG i;
  ULONG j;

  for (i = 0; i < scan->part_count; i++) {
    const struct RdbmPartition *part = &scan->parts[i];

    if (rdbm_ranges_overlap(part->first_block, part->last_block, bounds->low,
                            bounds->high)) {
      printf("rdb: FTSO PART block %lu overlaps RDB reserved blocks %lu..%lu\n",
             part->rdb_block, bounds->low, bounds->high);
      return 0;
    }
    for (j = 0; j < scan->range_count; j++) {
      const struct RdbmRange *other = &scan->ranges[j];

      if (other->rdb_block == part->rdb_block)
        continue;
      if (rdbm_ranges_overlap(part->first_block, part->last_block,
                              other->first_block, other->last_block)) {
        printf("rdb: FTSO PART block %lu range %lu..%lu overlaps PART block "
               "%lu range %lu..%lu\n",
               part->rdb_block, part->first_block, part->last_block,
               other->rdb_block, other->first_block, other->last_block);
        return 0;
      }
    }
  }
  return 1;
}

static void rdbm_free_scan(struct RdbmScanResult *scan) {
  if (scan->payload != NULL)
    FreeMem(scan->payload, scan->payload_size);
  if (scan->parts != NULL)
    FreeMem(scan->parts, sizeof(*scan->parts) * RDBM_MAX_PARTS);
  if (scan->ranges != NULL)
    FreeMem(scan->ranges, sizeof(*scan->ranges) * RDBM_MAX_PARTS);
  memset(scan, 0, sizeof(*scan));
}

/* Returns 1 for a valid RDB, -1 for no RDB, -2 for an absent unit, and 0
   for invalid input. */
static int rdbm_scan_open_unit(struct FatsoVolume *vol, const char *device,
                               ULONG unit, ULONG flags, ULONG sectors,
                               struct RdbmScanResult *scan) {
  UBYTE rdb[512];
  struct RdbmBounds bounds;
  ULONG rdb_block = 0;
  ULONG part_list;
  ULONG fs_list;
  LONG error;
  int found;
  int result = 0;

  memset(scan, 0, sizeof(*scan));
  scan->parts =
      AllocMem(sizeof(*scan->parts) * RDBM_MAX_PARTS, MEMF_PUBLIC | MEMF_CLEAR);
  scan->ranges = AllocMem(sizeof(*scan->ranges) * RDBM_MAX_PARTS,
                          MEMF_PUBLIC | MEMF_CLEAR);
  if (scan->parts == NULL || scan->ranges == NULL) {
    printf("rdb: no memory for partition table\n");
    rdbm_free_scan(scan);
    return 0;
  }

  error = rdbm_setup_volume(vol, device, unit, flags, sectors);
  if (error != 0) {
    printf("rdb: unit %lu open failed err=%ld\n", unit, error);
    rdbm_free_scan(scan);
    return -2;
  }
  printf("rdb: unit=%lu blocks=%lu block-size=%lu\n", unit, vol->block_count,
         vol->block_size);

  error = fatso_disk_begin_partition_probe(vol);
  if (error != 0) {
    printf("rdb: unit %lu partition probe refused err=%ld\n", unit, error);
    goto close;
  }
  if (vol->block_size != 512 || vol->block_count == 0) {
    printf("rdb: unit %lu requires 512-byte non-empty media\n", unit);
    goto close;
  }

  found = rdbm_find_rdb(rdb, vol->block_count, &bounds, &rdb_block);
  if (found < 0) {
    result = -1;
    goto close;
  }
  if (found == 0)
    goto close;
  {
    int provisional = vol->geometry_provisional;

    if (!rdbm_validate_rdb_geometry(rdb, &bounds, provisional))
      goto close;
    if (provisional) {
      vol->block_count = bounds.media_blocks;
      vol->geometry_provisional = FALSE;
      printf("rdb: using RDSK-declared media size %lu blocks\n",
             bounds.media_blocks);
    }
  }

  printf("rdb: RDSK block=%lu reserved=%lu..%lu high-used=%lu "
         "partitionable=%lu..%lu\n",
         rdb_block, bounds.low, bounds.high, bounds.high_used,
         bounds.partition_low, bounds.partition_high);
  part_list =
      rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_PartitionList));
  fs_list =
      rdbm_field(rdb, offsetof(struct RigidDiskBlock, rdb_FileSysHeaderList));
  if (!rdbm_collect_partitions(part_list, &bounds, scan) ||
      !rdbm_validate_overlaps(scan, &bounds) ||
      !rdbm_choose_fshd(fs_list, &bounds, scan))
    goto close;
  if (scan->have_fs && !rdbm_validate_lseg(&bounds, scan))
    goto close;
  result = 1;

close:
  fatso_disk_close(vol);
  if (result <= 0)
    rdbm_free_scan(scan);
  return result;
}

static int rdbm_resource_entry_compatible(const struct FileSysEntry *entry) {
  return entry != NULL && entry->fse_DosType == FATSO_RDB_DOSTYPE &&
         entry->fse_PatchFlags == FATSO_FS_PATCHFLAGS && entry->fse_Type == 0 &&
         entry->fse_Task == 0 && entry->fse_Lock == 0 &&
         entry->fse_Handler == 0 && entry->fse_Startup == 0 &&
         entry->fse_SegList != 0 && entry->fse_GlobalVec == (BPTR)-1 &&
         rdbm_stack_priority_valid(entry->fse_StackSize, entry->fse_Priority);
}

/* Caller holds Forbid(). */
static struct FileSysEntry *
rdbm_highest_entry(struct FileSysResource *resource) {
  struct FileSysEntry *entry;
  struct FileSysEntry *best = NULL;

  if (resource == NULL)
    return NULL;
  for (entry = (struct FileSysEntry *)resource->fsr_FileSysEntries.lh_Head;
       entry != NULL && entry->fse_Node.ln_Succ != NULL;
       entry = (struct FileSysEntry *)entry->fse_Node.ln_Succ) {
    if (rdbm_resource_entry_compatible(entry) &&
        (best == NULL || entry->fse_Version > best->fse_Version))
      best = entry;
  }
  return best;
}

static void rdbm_snapshot_entry(const struct FileSysEntry *entry,
                                struct RdbmFsTemplate *out) {
  out->version = entry->fse_Version;
  out->stack_size = entry->fse_StackSize;
  out->priority = entry->fse_Priority;
  out->seglist = entry->fse_SegList;
  out->global_vec = entry->fse_GlobalVec;
}

/* Caller holds Forbid(). */
static struct FileSysResource *rdbm_ensure_resource(void) {
  struct FileSysResource *resource;

  resource = (struct FileSysResource *)OpenResource((CONST_STRPTR)FSRNAME);
  if (resource != NULL)
    return resource;
  resource = AllocMem(sizeof(*resource), MEMF_PUBLIC | MEMF_CLEAR);
  if (resource == NULL)
    return NULL;
  resource->fsr_Node.ln_Type = NT_RESOURCE;
  resource->fsr_Node.ln_Name = FSRNAME;
  resource->fsr_Creator = "fatso-rdb";
  resource->fsr_FileSysEntries.lh_Head =
      (struct Node *)&resource->fsr_FileSysEntries.lh_Tail;
  resource->fsr_FileSysEntries.lh_Tail = NULL;
  resource->fsr_FileSysEntries.lh_TailPred =
      (struct Node *)&resource->fsr_FileSysEntries.lh_Head;
  AddResource((struct Node *)resource);
  return resource;
}

static int rdbm_make_temp_name(char *path, ULONG path_size, ULONG unit,
                               ULONG version, ULONG fs_block) {
  struct DateStamp date;
  ULONG attempt;
  ULONG task_value = (ULONG)FindTask(NULL);

  DateStamp(&date);
  for (attempt = 0; attempt < RDBM_TEMP_TRIES; attempt++) {
    BPTR lock;
    ULONG serial = ++rdbm_temp_serial;

    sprintf(path, "T:fatso-rdb-%08lx-%08lx-%08lx-%08lx-%08lx", task_value,
            (ULONG)date.ds_Days, (ULONG)date.ds_Minute, (ULONG)date.ds_Tick,
            serial ^ unit ^ version ^ fs_block ^ attempt);
    if (strlen(path) >= path_size)
      return 0;
    lock = Lock((STRPTR)path, ACCESS_READ);
    if (lock == 0)
      return 1;
    UnLock(lock);
  }
  return 0;
}

static int rdbm_write_exact(BPTR file, const UBYTE *data, ULONG size) {
  ULONG offset = 0;

  while (offset < size) {
    ULONG remaining = size - offset;
    LONG chunk =
        (LONG)(remaining > RDBM_WRITE_CHUNK ? RDBM_WRITE_CHUNK : remaining);
    LONG written = Write(file, (APTR)(data + offset), chunk);
    if (written != chunk)
      return 0;
    offset += (ULONG)written;
  }
  return 1;
}

static BPTR rdbm_load_payload(const struct RdbmScanResult *scan, ULONG unit) {
  char path[96];
  BPTR file;
  BPTR seglist;

  if (!rdbm_make_temp_name(path, sizeof(path), unit, scan->fs.version,
                           scan->fs.block)) {
    printf("rdb: could not create a unique T: name\n");
    return 0;
  }
  file = Open((STRPTR)path, MODE_NEWFILE);
  if (file == 0) {
    printf("rdb: Open('%s') failed IoErr=%ld\n", path, IoErr());
    return 0;
  }
  if (!rdbm_write_exact(file, scan->payload, scan->payload_size)) {
    LONG error = IoErr();
    Close(file);
    DeleteFile((STRPTR)path);
    printf("rdb: exact write to '%s' failed IoErr=%ld\n", path, error);
    return 0;
  }
  if (!Close(file)) {
    LONG error = IoErr();
    DeleteFile((STRPTR)path);
    printf("rdb: Close('%s') failed IoErr=%ld\n", path, error);
    return 0;
  }

  seglist = LoadSeg((STRPTR)path);
  {
    LONG load_error = IoErr();
    if (!DeleteFile((STRPTR)path))
      printf("rdb: warning: could not delete '%s' IoErr=%ld\n", path, IoErr());
    if (seglist == 0)
      printf("rdb: LoadSeg('%s') failed IoErr=%ld\n", path, load_error);
  }
  return seglist;
}

static int rdbm_prepare_template(const struct RdbmScanResult *scan, ULONG unit,
                                 struct RdbmFsTemplate *out) {
  struct FileSysResource *resource;
  struct FileSysEntry *existing;
  struct RdbmFsTemplate existing_copy;
  BPTR candidate_seglist = 0;
  struct RdbmPublishedEntry *allocation = NULL;

  memset(out, 0, sizeof(*out));
  memset(&existing_copy, 0, sizeof(existing_copy));

  Forbid();
  resource = (struct FileSysResource *)OpenResource((CONST_STRPTR)FSRNAME);
  existing = rdbm_highest_entry(resource);
  if (existing != NULL)
    rdbm_snapshot_entry(existing, &existing_copy);
  Permit();

  if (existing != NULL &&
      (!scan->have_fs || existing_copy.version >= scan->fs.version)) {
    *out = existing_copy;
    printf("rdb: use existing FTSO resource version %lu.%lu\n",
           out->version >> 16, out->version & 0xffffUL);
    return 1;
  }
  if (!scan->have_fs) {
    printf("rdb: no compatible FTSO FileSystem.resource entry or safe FSHD\n");
    return 0;
  }

  candidate_seglist = rdbm_load_payload(scan, unit);
  if (candidate_seglist == 0)
    return 0;
  allocation = AllocMem(sizeof(*allocation), MEMF_PUBLIC | MEMF_CLEAR);
  if (allocation == NULL) {
    UnLoadSeg(candidate_seglist);
    printf("rdb: no memory for FileSystem.resource candidate\n");
    return 0;
  }
  strcpy(allocation->creator, "fatso-rdb");
  allocation->entry.fse_Node.ln_Name = allocation->creator;
  allocation->entry.fse_DosType = FATSO_RDB_DOSTYPE;
  allocation->entry.fse_Version = scan->fs.version;
  allocation->entry.fse_PatchFlags = FATSO_FS_PATCHFLAGS;
  allocation->entry.fse_Type = 0;
  allocation->entry.fse_Task = 0;
  allocation->entry.fse_Lock = 0;
  allocation->entry.fse_Handler = 0;
  allocation->entry.fse_StackSize = scan->fs.stack_size;
  allocation->entry.fse_Priority = scan->fs.priority;
  allocation->entry.fse_Startup = 0;
  allocation->entry.fse_SegList = candidate_seglist;
  allocation->entry.fse_GlobalVec = (BPTR)-1;

  Forbid();
  resource = rdbm_ensure_resource();
  existing = rdbm_highest_entry(resource);
  if (existing != NULL && existing->fse_Version >= scan->fs.version) {
    rdbm_snapshot_entry(existing, out);
    Permit();
    FreeMem(allocation, sizeof(*allocation));
    UnLoadSeg(candidate_seglist);
    printf("rdb: concurrent FTSO resource version %lu.%lu won\n",
           out->version >> 16, out->version & 0xffffUL);
    return 1;
  }
  if (resource == NULL) {
    Permit();
    FreeMem(allocation, sizeof(*allocation));
    UnLoadSeg(candidate_seglist);
    printf("rdb: could not create FileSystem.resource\n");
    return 0;
  }

  AddTail(&resource->fsr_FileSysEntries, (struct Node *)&allocation->entry);
  rdbm_snapshot_entry(&allocation->entry, out);
  Permit();

  printf("rdb: published FTSO resource version %lu.%lu seglist=%ld\n",
         out->version >> 16, out->version & 0xffffUL, (LONG)out->seglist);
  return 1;
}

static ULONG rdbm_envec_value(const ULONG *env, ULONG offset, ULONG fallback) {
  if (env == NULL || offset > env[DE_TABLESIZE])
    return fallback;
  return env[offset];
}

static int rdbm_existing_range(const ULONG *env, ULONG *first, ULONG *last) {
  ULONG table_size;
  ULONG blocks_per_cylinder;
  ULONG high_plus_one;
  ULONG end;

  if (env == NULL)
    return 0;
  table_size = env[DE_TABLESIZE];
  if (table_size < DE_DOSTYPE ||
      rdbm_envec_value(env, DE_SIZEBLOCK, 0) != 128 ||
      rdbm_envec_value(env, DE_SECORG, 1) != 0 ||
      rdbm_envec_value(env, DE_SECSPERBLK, 0) != 1 ||
      rdbm_envec_value(env, DE_NUMHEADS, 0) == 0 ||
      rdbm_envec_value(env, DE_BLKSPERTRACK, 0) == 0 ||
      rdbm_envec_value(env, DE_UPPERCYL, 0) <
          rdbm_envec_value(env, DE_LOWCYL, 0))
    return 0;
  if (!rdbm_mul_ok(rdbm_envec_value(env, DE_NUMHEADS, 0),
                   rdbm_envec_value(env, DE_BLKSPERTRACK, 0),
                   &blocks_per_cylinder) ||
      !rdbm_mul_ok(rdbm_envec_value(env, DE_LOWCYL, 0), blocks_per_cylinder,
                   first) ||
      !rdbm_add_ok(rdbm_envec_value(env, DE_UPPERCYL, 0), 1, &high_plus_one) ||
      !rdbm_mul_ok(high_plus_one, blocks_per_cylinder, &end) || end == 0 ||
      end <= *first)
    return 0;
  *last = end - 1;
  return 1;
}

static int rdbm_partition_duplicate(const char *device, ULONG unit,
                                    const struct RdbmPartition *part) {
  struct DosList *cookie;
  struct DosList *entry;
  int found = 0;

  cookie = LockDosList(LDF_DEVICES | LDF_READ);
  if (cookie == NULL)
    return 0;
  for (entry = NextDosEntry(cookie, LDF_DEVICES); entry != NULL;
       entry = NextDosEntry(entry, LDF_DEVICES)) {
    struct DeviceNode *node = (struct DeviceNode *)entry;
    struct FileSysStartupMsg *startup;
    ULONG *env;
    ULONG first;
    ULONG last;

    if (node->dn_Startup == 0 || !rdbm_valid_bptr(node->dn_Startup))
      continue;
    startup = (struct FileSysStartupMsg *)BADDR(node->dn_Startup);
    if (startup == NULL || TypeOfMem(startup) == 0 ||
        startup->fssm_Unit != unit || startup->fssm_Flags != part->dev_flags ||
        !rdbm_bstr_case_equal(startup->fssm_Device, device) ||
        !rdbm_valid_bptr(startup->fssm_Environ))
      continue;
    env = (ULONG *)BADDR(startup->fssm_Environ);
    if (env == NULL || TypeOfMem(env) == 0 ||
        !rdbm_existing_range(env, &first, &last))
      continue;
    if (first == part->first_block && last == part->last_block) {
      found = 1;
      break;
    }
  }
  UnLockDosList(LDF_DEVICES | LDF_READ);
  return found;
}

static int rdbm_node_name_exists(const char *name) {
  struct DosList *cookie;
  struct DosList *entry;
  int found = 0;

  cookie = LockDosList(LDF_DEVICES | LDF_READ);
  if (cookie == NULL)
    return 1;
  for (entry = NextDosEntry(cookie, LDF_DEVICES); entry != NULL;
       entry = NextDosEntry(entry, LDF_DEVICES)) {
    struct DeviceNode *node = (struct DeviceNode *)entry;
    if (rdbm_bstr_case_equal(node->dn_Name, name)) {
      found = 1;
      break;
    }
  }
  UnLockDosList(LDF_DEVICES | LDF_READ);
  return found;
}

static ULONG rdbm_align4(ULONG value) { return (value + 3UL) & ~3UL; }

static void rdbm_put_bstr(UBYTE *out, const char *text) {
  ULONG length = strlen(text);

  out[0] = (UBYTE)length;
  memcpy(out + 1, text, length);
  out[length + 1] = '\0';
}

static int rdbm_choose_node_name(const struct RdbmPartition *part,
                                 const char *prefix, char *out) {
  ULONG index = part->ordinal;

  if (part->preferred_name[0] != '\0' &&
      !rdbm_node_name_exists(part->preferred_name)) {
    strcpy(out, part->preferred_name);
    return 1;
  }
  for (;;) {
    sprintf(out, "%s%lu", prefix, index);
    if (strlen(out) > 31) {
      printf("rdb: generated device name exceeds 31 characters\n");
      return 0;
    }
    if (!rdbm_node_name_exists(out))
      return 1;
    if (index == 0xffffffffUL)
      return 0;
    index++;
  }
}

static struct SignalSemaphore *rdbm_mount_semaphore(void) {
  struct SignalSemaphore *prepared;
  struct SignalSemaphore *semaphore;

  prepared = AllocMem(sizeof(*prepared), MEMF_PUBLIC | MEMF_CLEAR);
  if (prepared == NULL)
    return NULL;
  InitSemaphore(prepared);
  prepared->ss_Link.ln_Name = RDBM_SEMAPHORE_NAME;

  Forbid();
  semaphore = FindSemaphore((CONST_STRPTR)RDBM_SEMAPHORE_NAME);
  if (semaphore == NULL) {
    AddSemaphore(prepared);
    semaphore = prepared;
    prepared = NULL;
  }
  Permit();

  if (prepared != NULL)
    FreeMem(prepared, sizeof(*prepared));
  return semaphore;
}

static int rdbm_add_partition(const char *device, ULONG unit,
                              const char *prefix,
                              const struct RdbmPartition *part,
                              const struct DeviceNode *private_template,
                              ULONG *duplicate_count) {
  char name[32];
  ULONG env_bytes = (part->table_size + 1UL) * 4UL;
  ULONG device_bytes = strlen(device) + 2UL;
  ULONG name_bytes;
  ULONG startup_offset;
  ULONG env_offset;
  ULONG device_offset;
  ULONG name_offset;
  ULONG total;
  UBYTE *allocation;
  struct DeviceNode *node;
  struct FileSysStartupMsg *startup;
  ULONG *env;
  UBYTE *device_bstr;
  UBYTE *name_bstr;
  BOOL added;

  if (rdbm_partition_duplicate(device, unit, part)) {
    printf("rdb: skip duplicate unit=%lu range=%lu..%lu flags=%lu\n", unit,
           part->first_block, part->last_block, part->dev_flags);
    (*duplicate_count)++;
    return 1;
  }
  if (!rdbm_choose_node_name(part, prefix, name))
    return 0;
  name_bytes = strlen(name) + 2UL;

  startup_offset = rdbm_align4(sizeof(struct DeviceNode));
  env_offset = rdbm_align4(startup_offset + sizeof(*startup));
  device_offset = rdbm_align4(env_offset + env_bytes);
  name_offset = rdbm_align4(device_offset + device_bytes);
  total = rdbm_align4(name_offset + name_bytes);
  allocation = AllocMem(total, MEMF_PUBLIC | MEMF_CLEAR);
  if (allocation == NULL) {
    printf("rdb: %s allocation failed\n", name);
    return 0;
  }

  node = (struct DeviceNode *)allocation;
  startup = (struct FileSysStartupMsg *)(allocation + startup_offset);
  env = (ULONG *)(allocation + env_offset);
  device_bstr = allocation + device_offset;
  name_bstr = allocation + name_offset;

  *node = *private_template;
  memcpy(env, part->env, env_bytes);
  rdbm_put_bstr(device_bstr, device);
  rdbm_put_bstr(name_bstr, name);
  startup->fssm_Unit = unit;
  startup->fssm_Device = MKBADDR(device_bstr);
  startup->fssm_Environ = MKBADDR(env);
  startup->fssm_Flags = part->dev_flags;
  node->dn_Name = MKBADDR(name_bstr);
  node->dn_Startup = MKBADDR(startup);

  added = AddDosNode((LONG)rdbm_envec_value(env, DE_BOOTPRI, -10),
                     ADNF_STARTPROC, node);
  if (!added) {
    printf("rdb: AddDosNode('%s') failed\n", name);
    FreeMem(allocation, total);
    return 0;
  }
  printf("rdb: added %s: unit=%lu flags=%lu range=%lu..%lu\n", name, unit,
         part->dev_flags, part->first_block, part->last_block);
  return 1;
}

static int rdbm_mount_scan(const char *device, ULONG unit, const char *prefix,
                           struct RdbmScanResult *scan, ULONG *added_count,
                           ULONG *duplicate_count) {
  struct Library *library;
  struct ExpansionBase *saved_base = RDBM_EXPANSION_BASE;
  struct RdbmFsTemplate fs_template;
  struct DeviceNode private_template;
  struct SignalSemaphore *semaphore;
  ULONG i;
  int ok = 1;

  if (scan->part_count == 0) {
    printf("rdb: unit %lu has no mountable FTSO PART blocks\n", unit);
    return 0;
  }
  library = OpenLibrary((CONST_STRPTR)EXPANSIONNAME, 0);
  if (library == NULL) {
    printf("rdb: OpenLibrary('%s') failed\n", EXPANSIONNAME);
    return -1;
  }
  RDBM_EXPANSION_BASE = (struct ExpansionBase *)library;

  if (!rdbm_prepare_template(scan, unit, &fs_template)) {
    CloseLibrary(library);
    RDBM_EXPANSION_BASE = saved_base;
    return -1;
  }
  memset(&private_template, 0, sizeof(private_template));
  private_template.dn_Type = 0;
  private_template.dn_Task = NULL;
  private_template.dn_Lock = 0;
  private_template.dn_Handler = 0;
  private_template.dn_StackSize = fs_template.stack_size;
  private_template.dn_Priority = fs_template.priority;
  private_template.dn_Startup = 0;
  private_template.dn_SegList = fs_template.seglist;
  private_template.dn_GlobalVec = fs_template.global_vec;

  semaphore = rdbm_mount_semaphore();
  if (semaphore == NULL) {
    printf("rdb: no memory for mount serialization\n");
    CloseLibrary(library);
    RDBM_EXPANSION_BASE = saved_base;
    return -1;
  }
  ObtainSemaphore(semaphore);
  for (i = 0; i < scan->part_count; i++) {
    ULONG before = *duplicate_count;
    if (!rdbm_add_partition(device, unit, prefix, &scan->parts[i],
                            &private_template, duplicate_count)) {
      ok = 0;
    } else if (*duplicate_count == before) {
      (*added_count)++;
    }
  }
  ReleaseSemaphore(semaphore);

  CloseLibrary(library);
  RDBM_EXPANSION_BASE = saved_base;
  return ok ? 1 : 0;
}

static void rdbm_usage(void) {
  printf("usage: fatso-mount rdb <device> [unit|ALL] [sectors] [flags] "
         "[prefix]\n");
  printf("rdb defaults: unit=ALL sectors=0 flags=0 prefix=%s\n",
         RDBM_DEFAULT_PREFIX);
}

int fatso_mount_rdb(struct FatsoVolume *vol, int argc, char **argv) {
  const char *device;
  const char *prefix = RDBM_DEFAULT_PREFIX;
  ULONG first_unit = 0;
  ULONG last_unit = RDBM_UNIT_LIMIT - 1UL;
  ULONG sectors = 0;
  ULONG flags = 0;
  ULONG unit;
  ULONG added = 0;
  ULONG duplicates = 0;
  ULONG valid_rdbs = 0;
  ULONG failures = 0;
  int explicit_unit = 0;

  if (vol == NULL || argv == NULL || argc < 3 || argc > 7 || argv[1] == NULL ||
      !rdbm_cstr_case_equal(argv[1], "rdb")) {
    rdbm_usage();
    return RETURN_ERROR;
  }
  device = argv[2];
  if (device == NULL || device[0] == '\0' ||
      strlen(device) >= sizeof(vol->device_name)) {
    printf("rdb: invalid device name\n");
    return RETURN_ERROR;
  }

  if (argc > 3 && !rdbm_cstr_case_equal(argv[3], "ALL")) {
    if (!rdbm_parse_ulong(argv[3], "unit", &first_unit))
      return RETURN_ERROR;
    last_unit = first_unit;
    explicit_unit = 1;
  }
  if (argc > 4 && !rdbm_parse_ulong(argv[4], "sector count", &sectors))
    return RETURN_ERROR;
  if (argc > 5 && !rdbm_parse_ulong(argv[5], "flags", &flags))
    return RETURN_ERROR;
  if (argc > 6)
    prefix = argv[6];
  if (!rdbm_name_valid(prefix) || strlen(prefix) > 20) {
    printf("rdb: invalid prefix '%s'\n", prefix != NULL ? prefix : "");
    return RETURN_ERROR;
  }

  for (unit = first_unit;; unit++) {
    struct RdbmScanResult scan;
    int scanned = rdbm_scan_open_unit(vol, device, unit, flags, sectors, &scan);

    if (scanned > 0) {
      int mounted;
      valid_rdbs++;
      mounted =
          rdbm_mount_scan(device, unit, prefix, &scan, &added, &duplicates);
      if (mounted <= 0)
        failures++;
      rdbm_free_scan(&scan);
    } else if (scanned == 0 || (scanned == -2 && explicit_unit)) {
      failures++;
      if (explicit_unit)
        break;
    }

    if (unit == last_unit || unit == 0xffffffffUL)
      break;
  }

  printf("rdb: units=%lu..%lu valid-rdb=%lu added=%lu duplicates=%lu "
         "failures=%lu\n",
         first_unit, last_unit, valid_rdbs, added, duplicates, failures);
  if (explicit_unit && failures != 0)
    return RETURN_FAIL;
  if (added != 0 || duplicates != 0)
    return failures != 0 ? RETURN_WARN : RETURN_OK;
  if (valid_rdbs != 0 || failures != 0)
    return RETURN_WARN;
  return RETURN_WARN;
}
