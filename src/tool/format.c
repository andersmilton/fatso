/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <dos/filehandler.h>
#include <errno.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fatso.h"
#include "io_limits.h"
#include "version.h"

const char fatso_format_version_string[] =
    "$VER: fatso-format " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

#define FORMAT_WORK_SIZE 8192
#define HYBRID_PART_START 2048UL
#define RDB_NULL_BLOCK 0xffffffffUL
#define RDB_ID_RDSK 0x5244534bUL
#define RDB_ID_PART 0x50415254UL
#define RDB_ID_FSHD 0x46534844UL
#define RDB_ID_LSEG 0x4c534547UL
#define RDB_FSHD_BLOCK 2UL
#define RDB_LSEG_START 3UL
#define RDB_LSEG_PAYLOAD (123UL * 4UL)
#define FATSO_HANDLER_PATH "L:fatso"
#define MBR_TYPE_FAT12 0x01
#define MBR_TYPE_FAT16 0x06
#define MBR_TYPE_FAT32_LBA 0x0c
#define MBR_TYPE_EXFAT_NTFS 0x07

int fatso_format_mirror_rdb_main(int argc, char **argv);

static const char *inhibited_mount_name;

static LONG uninhibit_mount(void) {
  const char *mount_name;
  LONG err;

  if (inhibited_mount_name == NULL)
    return 0;
  mount_name = inhibited_mount_name;
  if (!Inhibit((CONST_STRPTR)mount_name, DOSFALSE)) {
    err = IoErr();
    printf("WARNING: could not uninhibit mounted device '%s' (IoErr=%ld).\n",
           mount_name, err);
    return err != 0 ? err : ERROR_DEVICE_NOT_MOUNTED;
  }
  inhibited_mount_name = NULL;
  return 0;
}

static void release_inhibited_mount(void) { (void)uninhibit_mount(); }

struct FormatMode {
  BYTE fmt;
  const char *want;
  BYTE hybrid_default;
  BYTE mbr_type;
  const char *rdb_name;
};

enum FormatLayout {
  FORMAT_LAYOUT_DEFAULT = 0,
  FORMAT_LAYOUT_RAW,
  FORMAT_LAYOUT_HYBRID
};

static void usage(void) {
  printf("fatso-format %s\n", FATSO_VERSION);
  printf("usage:\n");
  printf("  fatso-format action <mountname:> "
         "<fat|fat1216|fat32|exfat> <label> YES\n");
  printf("  fatso-format <mountname:> <fat|fat1216|fat32|exfat> <label> "
         "[raw|hybrid] YES\n");
  printf("  fatso-format <device> <unit> <sectors> <fat|fat1216|fat32|exfat> "
         "<label> [flags] [raw|hybrid] YES\n");
  printf(
      "  fatso-format mirror-rdb <device> <unit> <sectors> [flags] [plan]\n");
  printf("  fatso-format mirror-rdb <device> <unit> <sectors> [flags] write "
         "YES\n");
  printf("\n");
  printf("examples:\n");
  printf("  fatso-format action FAT0: exfat NEWEXFAT YES\n");
  printf("  fatso-format FAT0: fat NEWLABEL YES\n");
  printf("  fatso-format FAT32: fat32 FAT32TEST raw YES\n");
  printf("  fatso-format uaehf.device 0 2880 fat FAT12TEST YES\n");
  printf("  fatso-format uaehf.device 1 32768 fat FAT16TEST hybrid YES\n");
  printf("  fatso-format uaehf.device 2 131072 fat32 FAT32TEST raw YES\n");
  printf("  fatso-format uaehf.device 3 131072 exfat EXFATTEST raw YES\n");
  printf("  fatso-format mirror-rdb uaehf.device 2 311296\n");
  printf("\n");
  printf("mode 'fat' lets FatFs choose FAT12/FAT16/FAT32 from volume "
         "geometry.\n");
  printf("The action form sends ACTION_FORMAT and changes only the mounted "
         "volume.\n");
  printf("Raw layout is the default. The hybrid option repartitions an entire "
         "raw device and embeds L:fatso.\n");

  printf("Formatting destroys existing data.\n");
}

static const char *fs_type_name(BYTE fs_type) {
  switch (fs_type) {
  case FS_FAT12:
    return "FAT12";
  case FS_FAT16:
    return "FAT16";
  case FS_FAT32:
    return "FAT32";
  case FS_EXFAT:
    return "exFAT";
  default:
    return "unknown";
  }
}

static void put_be32(BYTE *buf, ULONG offset, ULONG value) {
  buf[offset + 0] = (BYTE)(value >> 24);
  buf[offset + 1] = (BYTE)(value >> 16);
  buf[offset + 2] = (BYTE)(value >> 8);
  buf[offset + 3] = (BYTE)value;
}

static void put_le32(BYTE *buf, ULONG offset, ULONG value) {
  buf[offset + 0] = (BYTE)value;
  buf[offset + 1] = (BYTE)(value >> 8);
  buf[offset + 2] = (BYTE)(value >> 16);
  buf[offset + 3] = (BYTE)(value >> 24);
}

static ULONG get_be32(const BYTE *buf, ULONG offset) {
  const UBYTE *ubuf = (const UBYTE *)buf;
  return ((ULONG)ubuf[offset + 0] << 24) | ((ULONG)ubuf[offset + 1] << 16) |
         ((ULONG)ubuf[offset + 2] << 8) | (ULONG)ubuf[offset + 3];
}

static void set_rdb_checksum(BYTE *buf, ULONG summed_longs) {
  ULONG i;
  ULONG sum = 0;

  put_be32(buf, 8, 0);
  for (i = 0; i < summed_longs; i++) {
    sum += get_be32(buf, i * 4);
  }
  put_be32(buf, 8, 0UL - sum);
}

static void put_bstr(BYTE *dst, ULONG size, const char *name) {
  ULONG len = strlen(name);
  if (len >= size) {
    len = size - 1;
  }
  memset(dst, 0, size);
  dst[0] = (BYTE)len;
  memcpy(&dst[1], name, len);
}

static void copy_bstr_to_c(char *dst, ULONG dst_size, BSTR bstr) {
  UBYTE *src;
  UBYTE len;

  if (dst_size == 0) {
    return;
  }
  dst[0] = '\0';
  if (bstr == 0) {
    return;
  }

  src = (UBYTE *)BADDR(bstr);
  if (src == NULL || TypeOfMem(src) == 0) {
    return;
  }

  len = src[0];
  if (len >= dst_size) {
    len = dst_size - 1;
  }
  memcpy(dst, &src[1], len);
  dst[len] = '\0';
}

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;

  if (de == NULL || offset > table[DE_TABLESIZE]) {
    return fallback;
  }

  return table[offset];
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

static int resolve_mount_name(const char *mount_name, char *device,
                              ULONG device_size, ULONG *unit, ULONG *flags,
                              ULONG *start_sector_out, ULONG *sectors,
                              ULONG *low_cyl_out) {
  char name[64];
  struct DosList *dl;
  struct DeviceNode *dn;
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;
  ULONG size_block;
  ULONG sectors_per_block;
  ULONG surfaces;
  ULONG blocks_per_track;
  ULONG low_cyl;
  ULONG high_cyl;
  struct FatsoGeometryValues geometry;
  enum FatsoGeometryResult geometry_result;

  strncpy(name, mount_name, sizeof(name) - 1);
  name[sizeof(name) - 1] = '\0';
  if (strlen(name) > 0 && name[strlen(name) - 1] == ':') {
    name[strlen(name) - 1] = '\0';
  }

  dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (dl == NULL) {
    return 0;
  }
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
  size_block = envec_value(de, DE_SIZEBLOCK, 128);
  sectors_per_block = envec_value(de, DE_SECSPERBLK, 1);
  surfaces = envec_value(de, DE_NUMHEADS, 1);
  blocks_per_track = envec_value(de, DE_BLKSPERTRACK, 1);
  low_cyl = envec_value(de, DE_LOWCYL, 0);
  high_cyl = envec_value(de, DE_UPPERCYL, 0);
  if (size_block != 128 || sectors_per_block != 1) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }
  geometry_result = fatso_calculate_geometry(
      size_block, surfaces, blocks_per_track, low_cyl, high_cyl, &geometry);
  if (geometry_result == FATSO_GEOMETRY_UNKNOWN) {
    *start_sector_out = 0;
    *sectors = 0;
  } else if (geometry_result == FATSO_GEOMETRY_OK) {
    *start_sector_out = geometry.first_block;
    *sectors = geometry.block_count;
  } else {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }
  if (low_cyl_out != NULL) {
    *low_cyl_out = low_cyl;
  }

  UnLockDosList(LDF_DEVICES | LDF_READ);
  return device[0] != '\0';
}

static int query_fatso_mount(const char *mount_name) {
  char name[64];
  struct DosList *list;
  struct DosList *entry;
  struct DeviceNode *node;
  struct MsgPort *task;
  LONG result;

  strncpy(name, mount_name, sizeof(name) - 1);
  name[sizeof(name) - 1] = '\0';
  if (strlen(name) > 0 && name[strlen(name) - 1] == ':')
    name[strlen(name) - 1] = '\0';

  list = LockDosList(LDF_DEVICES | LDF_READ);
  if (list == NULL)
    return 0;
  entry = FindDosEntry(list, (STRPTR)name, LDF_DEVICES);
  if (entry == NULL) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }
  node = (struct DeviceNode *)entry;
  task = node->dn_Task;
  UnLockDosList(LDF_DEVICES | LDF_READ);
  if (task == NULL)
    return 0;

  result = DoPkt(task, FATSO_ACTION_QUERY_HANDLER, (LONG)node,
                 FATSO_QUERY_TOKEN, 0, 0, 0);
  return result == FATSO_QUERY_RESULT;
}

static LONG setup_volume_range(struct FatsoVolume *vol, const char *device,
                               ULONG unit, ULONG flags, ULONG start_sector,
                               ULONG sectors) {
  if (sectors != 0 && !fatso_u32_add(start_sector, sectors - 1, NULL))
    return ERROR_OBJECT_TOO_LARGE;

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
  vol->de_copy.de_LowCyl = start_sector;
  vol->de_copy.de_HighCyl = sectors != 0 ? start_sector + sectors - 1 : 0;
  vol->de_copy.de_NumBuffers = 30;
  vol->de_copy.de_BufMemType = MEMF_PUBLIC;
  vol->de_copy.de_MaxTransfer = 0x1fe00;
  vol->de_copy.de_Mask = 0x7ffffffe;
  vol->de_copy.de_DosType = FATSO_DOSTYPE;
  vol->de = &vol->de_copy;

  return fatso_disk_open(vol);
}

static LONG setup_volume(struct FatsoVolume *vol, const char *device,
                         ULONG unit, ULONG flags, ULONG sectors) {
  return setup_volume_range(vol, device, unit, flags, 0, sectors);
}

static LONG read_file_to_mem(const char *path, UBYTE **out_data,
                             ULONG *out_size) {
  BPTR fh;
  UBYTE *data = NULL;
  ULONG size = 0;
  ULONG capacity = 0;
  LONG got;

  *out_data = NULL;
  *out_size = 0;

  fh = Open((CONST_STRPTR)path, MODE_OLDFILE);
  if (fh == 0) {
    return IoErr() != 0 ? IoErr() : ERROR_OBJECT_NOT_FOUND;
  }

  for (;;) {
    if (size == capacity) {
      ULONG new_capacity = capacity == 0 ? 65536UL : capacity * 2UL;
      UBYTE *new_data;

      if (new_capacity < capacity || new_capacity > 1024UL * 1024UL) {
        if (data != NULL) {
          FreeMem(data, capacity);
        }
        Close(fh);
        return ERROR_NO_FREE_STORE;
      }

      new_data = AllocMem(new_capacity, MEMF_PUBLIC);
      if (new_data == NULL) {
        if (data != NULL) {
          FreeMem(data, capacity);
        }
        Close(fh);
        return ERROR_NO_FREE_STORE;
      }

      if (data != NULL) {
        memcpy(new_data, data, size);
        FreeMem(data, capacity);
      }
      data = new_data;
      capacity = new_capacity;
    }

    got = Read(fh, data + size, capacity - size);
    if (got < 0) {
      LONG err = IoErr() != 0 ? IoErr() : ERROR_READ_PROTECTED;
      FreeMem(data, capacity);
      Close(fh);
      return err;
    }
    if (got == 0) {
      break;
    }
    size += (ULONG)got;
  }

  Close(fh);

  if (size == 0) {
    if (data != NULL) {
      FreeMem(data, capacity);
    }
    return ERROR_OBJECT_WRONG_TYPE;
  }

  if (capacity != size) {
    UBYTE *exact_data = AllocMem(size, MEMF_PUBLIC);
    if (exact_data == NULL) {
      FreeMem(data, capacity);
      return ERROR_NO_FREE_STORE;
    }
    memcpy(exact_data, data, size);
    FreeMem(data, capacity);
    data = exact_data;
  }

  *out_data = data;
  *out_size = size;
  return 0;
}

static void build_rdb_block(BYTE *buf, ULONG total_sectors,
                            ULONG high_rdsk_block) {
  memset(buf, 0, 512);
  put_be32(buf, 0, RDB_ID_RDSK);
  put_be32(buf, 4, 64);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, 512);
  put_be32(buf, 20,
           0x00000007); /* RDBFF_LAST | RDBFF_LASTLUN | RDBFF_LASTTID */
  put_be32(buf, 24, RDB_NULL_BLOCK);
  put_be32(buf, 28, 1);
  put_be32(buf, 32, RDB_FSHD_BLOCK);
  put_be32(buf, 36, RDB_NULL_BLOCK);
  put_be32(buf, 40, RDB_NULL_BLOCK);
  put_be32(buf, 44, RDB_NULL_BLOCK);
  put_be32(buf, 48, RDB_NULL_BLOCK);
  put_be32(buf, 52, RDB_NULL_BLOCK);
  put_be32(buf, 56, RDB_NULL_BLOCK);
  put_be32(buf, 60, RDB_NULL_BLOCK);
  put_be32(buf, 64, total_sectors);
  put_be32(buf, 68, 1);
  put_be32(buf, 72, 1);
  put_be32(buf, 76, 0);
  put_be32(buf, 80, total_sectors - 1);
  put_be32(buf, 128, 0);
  put_be32(buf, 132, HYBRID_PART_START - 1);
  put_be32(buf, 136, HYBRID_PART_START);
  put_be32(buf, 140, total_sectors - 1);
  put_be32(buf, 144, 1);
  put_be32(buf, 148, 0);
  put_be32(buf, 152, high_rdsk_block);
  memcpy(buf + 160, "FATSO   ", 8);
  memcpy(buf + 168, "HYBRID-FORMAT   ", 16);
  memcpy(buf + 184, "0001", 4);
  memcpy(buf + 188, "FATSO   ", 8);
  memcpy(buf + 196, "FORMAT          ", 16);
  memcpy(buf + 212, "0001", 4);
  set_rdb_checksum(buf, 64);
}

static void build_fshd_block(BYTE *buf) {
  memset(buf, 0, 512);
  put_be32(buf, 0, RDB_ID_FSHD);
  put_be32(buf, 4, 128);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, RDB_NULL_BLOCK);
  put_be32(buf, 20, 0);
  put_be32(buf, 32, FATSO_RDB_DOSTYPE);
  put_be32(buf, 36, FATSO_FS_VERSION);
  put_be32(buf, 40, FATSO_FS_PATCHFLAGS);
  put_be32(buf, 44, 0);
  put_be32(buf, 48, 0);
  put_be32(buf, 52, 0);
  put_be32(buf, 56, 0);
  put_be32(buf, 60, 16384);
  put_be32(buf, 64, 10);
  put_be32(buf, 68, 0);
  put_be32(buf, 72, RDB_LSEG_START);
  put_be32(buf, 76, 0xffffffffUL);
  set_rdb_checksum(buf, 128);
}

static void build_lseg_block(BYTE *buf, ULONG next_block, const UBYTE *payload,
                             ULONG payload_size) {
  memset(buf, 0, 512);
  put_be32(buf, 0, RDB_ID_LSEG);
  put_be32(buf, 4, 128);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, next_block);
  if (payload_size != 0) {
    memcpy(buf + 20, payload, payload_size);
  }
  set_rdb_checksum(buf, 128);
}

static void build_part_block(BYTE *buf, ULONG part_start, ULONG part_sectors,
                             const char *name) {
  ULONG high = part_start + part_sectors - 1;
  BYTE *env;

  memset(buf, 0, 512);
  put_be32(buf, 0, RDB_ID_PART);
  put_be32(buf, 4, 128);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, RDB_NULL_BLOCK);
  put_be32(buf, 20, 0); /* Data partition: automount, but not bootable. */
  put_be32(buf, 32, 0);
  put_bstr(buf + 36, 32, name);

  env = buf + 128;
  put_be32(env, DE_TABLESIZE * 4, 16);
  put_be32(env, DE_SIZEBLOCK * 4, 128);
  put_be32(env, DE_SECORG * 4, 0);
  put_be32(env, DE_NUMHEADS * 4, 1);
  put_be32(env, DE_SECSPERBLK * 4, 1);
  put_be32(env, DE_BLKSPERTRACK * 4, 1);
  put_be32(env, DE_RESERVEDBLKS * 4, 2);
  put_be32(env, DE_PREFAC * 4, 0);
  put_be32(env, DE_INTERLEAVE * 4, 0);
  put_be32(env, DE_LOWCYL * 4, part_start);
  put_be32(env, DE_UPPERCYL * 4, high);
  put_be32(env, DE_NUMBUFFERS * 4, 30);
  put_be32(env, DE_BUFMEMTYPE * 4, MEMF_PUBLIC);
  put_be32(env, DE_MAXTRANSFER * 4, 0x1fe00);
  put_be32(env, DE_MASK * 4, 0x7ffffffe);
  put_be32(env, DE_BOOTPRI * 4, 0xfffffff6UL);
  put_be32(env, DE_DOSTYPE * 4, FATSO_RDB_DOSTYPE);
  set_rdb_checksum(buf, 128);
}

static void build_mbr_partition_entry(BYTE *entry, BYTE type, ULONG start,
                                      ULONG count) {
  memset(entry, 0, 16);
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

static LONG write_hybrid_metadata(struct FatsoVolume *vol, ULONG total_sectors,
                                  ULONG part_start, ULONG part_sectors,
                                  BYTE mbr_type, const char *rdb_name) {
  BYTE block[512];
  UBYTE *handler_data;
  ULONG handler_size;
  ULONG lseg_count;
  ULONG lseg_index;
  ULONG lseg_end;
  LONG err;
  DRESULT dr;

  err = read_file_to_mem(FATSO_HANDLER_PATH, &handler_data, &handler_size);
  if (err != 0) {
    printf("Could not read %s for embedded RDB filesystem err=%ld\n",
           FATSO_HANDLER_PATH, err);
    return err;
  }

  lseg_count = (handler_size + RDB_LSEG_PAYLOAD - 1) / RDB_LSEG_PAYLOAD;
  if (lseg_count == 0) {
    FreeMem(handler_data, handler_size);
    return ERROR_OBJECT_WRONG_TYPE;
  }
  lseg_end = RDB_LSEG_START + lseg_count - 1;
  if (lseg_end >= part_start) {
    FreeMem(handler_data, handler_size);
    printf("Embedded %s is too large for the reserved RDB area.\n",
           FATSO_HANDLER_PATH);
    return ERROR_NO_FREE_STORE;
  }

  build_part_block(block, part_start, part_sectors, rdb_name);
  dr = disk_write(0, block, 1, 1);
  if (dr != RES_OK) {
    FreeMem(handler_data, handler_size);
    return ERROR_SEEK_ERROR;
  }

  build_fshd_block(block);
  dr = disk_write(0, block, RDB_FSHD_BLOCK, 1);
  if (dr != RES_OK) {
    FreeMem(handler_data, handler_size);
    return ERROR_SEEK_ERROR;
  }

  for (lseg_index = 0; lseg_index < lseg_count; lseg_index++) {
    ULONG block_no = RDB_LSEG_START + lseg_index;
    ULONG offset = lseg_index * RDB_LSEG_PAYLOAD;
    ULONG remain = handler_size - offset;
    ULONG chunk = remain > RDB_LSEG_PAYLOAD ? RDB_LSEG_PAYLOAD : remain;
    ULONG next = lseg_index + 1 < lseg_count ? block_no + 1 : RDB_NULL_BLOCK;

    build_lseg_block(block, next, handler_data + offset, chunk);
    dr = disk_write(0, block, block_no, 1);
    if (dr != RES_OK) {
      FreeMem(handler_data, handler_size);
      return ERROR_SEEK_ERROR;
    }
  }

  build_rdb_block(block, total_sectors, lseg_end);
  build_mbr_partition_entry(block + 446, mbr_type, part_start, part_sectors);
  block[510] = 0x55;
  block[511] = 0xaa;
  dr = disk_write(0, block, 0, 1);
  FreeMem(handler_data, handler_size);
  if (dr != RES_OK) {
    return ERROR_SEEK_ERROR;
  }

  return fatso_disk_sync(vol);
}

static void set_mode(struct FormatMode *out, BYTE fmt, const char *want,
                     BYTE hybrid_default, BYTE mbr_type, const char *rdb_name) {
  out->fmt = fmt;
  out->want = want;
  out->hybrid_default = hybrid_default;
  out->mbr_type = mbr_type;
  out->rdb_name = rdb_name;
}

static int is_layout_option(const char *arg, enum FormatLayout *layout) {
  if (strcmp(arg, "raw") == 0 || strcmp(arg, "sfd") == 0 ||
      strcmp(arg, "superfloppy") == 0 || strcmp(arg, "nohybrid") == 0 ||
      strcmp(arg, "no-hybrid") == 0) {
    *layout = FORMAT_LAYOUT_RAW;
    return 1;
  }
  if (strcmp(arg, "hybrid") == 0 || strcmp(arg, "mbr") == 0 ||
      strcmp(arg, "mbr-rdb") == 0 || strcmp(arg, "rdb") == 0) {
    *layout = FORMAT_LAYOUT_HYBRID;
    return 1;
  }
  return 0;
}

static BYTE mbr_type_for_fs(BYTE fs_type) {
  switch (fs_type) {
  case FS_FAT12:
    return MBR_TYPE_FAT12;
  case FS_FAT16:
    return MBR_TYPE_FAT16;
  case FS_FAT32:
    return MBR_TYPE_FAT32_LBA;
  case FS_EXFAT:
    return MBR_TYPE_EXFAT_NTFS;
  default:
    return 0;
  }
}

static const char *rdb_name_for_fs(BYTE fs_type) {
  switch (fs_type) {
  case FS_FAT12:
    return "FAT12";
  case FS_FAT16:
    return "FAT16";
  case FS_FAT32:
    return "FAT32";
  case FS_EXFAT:
    return "EXFAT";
  default:
    return "FATSO";
  }
}

static int mode_to_fmt(const char *mode, struct FormatMode *out) {
  if (strcmp(mode, "fat") == 0 || strcmp(mode, "auto") == 0) {
    set_mode(out, FM_FAT | FM_FAT32 | FM_SFD, "FAT12/FAT16/FAT32", FALSE,
             MBR_TYPE_FAT16, "FATSO");
    return 1;
  }
  if (strcmp(mode, "fat1216") == 0 || strcmp(mode, "fat12") == 0 ||
      strcmp(mode, "fat16") == 0) {
    set_mode(out, FM_FAT | FM_SFD, "FAT12/FAT16", FALSE, MBR_TYPE_FAT16,
             "FATSO");
    return 1;
  }
  if (strcmp(mode, "fat32") == 0) {
    set_mode(out, FM_FAT32 | FM_SFD, "FAT32", FALSE, MBR_TYPE_FAT32_LBA,
             "FAT32");
    return 1;
  }
  if (strcmp(mode, "exfat") == 0) {
    set_mode(out, FM_EXFAT | FM_SFD, "exFAT", FALSE, MBR_TYPE_EXFAT_NTFS,
             "EXFAT");
    return 1;
  }

  return 0;
}

static ULONG action_dostype_for_mode(const char *mode) {
  if (strcmp(mode, "fat") == 0 || strcmp(mode, "auto") == 0)
    return FATSO_FORMAT_DOSTYPE_FAT;
  if (strcmp(mode, "fat1216") == 0 || strcmp(mode, "fat12") == 0 ||
      strcmp(mode, "fat16") == 0)
    return FATSO_FORMAT_DOSTYPE_FAT1216;
  if (strcmp(mode, "fat32") == 0)
    return FATSO_FORMAT_DOSTYPE_FAT32;
  if (strcmp(mode, "exfat") == 0)
    return FATSO_FORMAT_DOSTYPE_EXFAT;
  return 0;
}

static int run_action_format(int argc, char **argv) {
  char device[256];
  ULONG unit;
  ULONG flags;
  ULONG start_sector;
  ULONG sectors;
  ULONG low_cyl;
  ULONG dostype;
  LONG format_error;
  LONG cleanup_error;
  BOOL formatted;

  if (argc != 6 || strchr(argv[2], ':') == NULL ||
      strcmp(argv[5], "YES") != 0) {
    printf("ACTION_FORMAT requires a mount name and final YES argument.\n");
    usage();
    return RETURN_ERROR;
  }

  if (DOSBase == NULL || DOSBase->dl_lib.lib_Version < 37) {
    printf("ACTION_FORMAT requires dos.library V37 or newer.\n");
    return RETURN_FAIL;
  }

  dostype = action_dostype_for_mode(argv[3]);
  if (dostype == 0) {
    printf("Unknown ACTION_FORMAT mode '%s'.\n", argv[3]);
    usage();
    return RETURN_ERROR;
  }
  if (!resolve_mount_name(argv[2], device, sizeof(device), &unit, &flags,
                          &start_sector, &sectors, &low_cyl)) {
    printf("Could not resolve mounted device '%s'.\n", argv[2]);
    return RETURN_FAIL;
  }
  if (!query_fatso_mount(argv[2])) {
    printf("Mounted device '%s' did not identify as a fatso handler.\n",
           argv[2]);
    return RETURN_FAIL;
  }

  printf("fatso-format ACTION_FORMAT mount=%s device=%s unit=%lu flags=%lu "
         "start=%lu sectors=%lu lowcyl=%lu mode=%s label=%s\n",
         argv[2], device, unit, flags, start_sector, sectors, low_cyl, argv[3],
         argv[4]);
  printf("WARNING: formatting will destroy all data in this mounted volume.\n");

  if (!Inhibit((CONST_STRPTR)argv[2], DOSTRUE)) {
    printf("Could not inhibit mounted device '%s' (IoErr=%ld).\n", argv[2],
           IoErr());
    return RETURN_FAIL;
  }
  inhibited_mount_name = argv[2];
  if (atexit(release_inhibited_mount) != 0) {
    release_inhibited_mount();
    printf("Could not register mount cleanup handler.\n");
    return RETURN_FAIL;
  }

  formatted = Format((CONST_STRPTR)argv[2], (CONST_STRPTR)argv[4], dostype);
  format_error = formatted ? 0 : IoErr();
  cleanup_error = uninhibit_mount();
  if (!formatted) {
    printf("ACTION_FORMAT failed IoErr=%ld.\n", format_error);
    return RETURN_FAIL;
  }
  if (cleanup_error != 0) {
    printf("ACTION_FORMAT completed, but uninhibit failed IoErr=%ld.\n",
           cleanup_error);
    return RETURN_FAIL;
  }

  printf("ACTION_FORMAT OK: requested %s\n", argv[3]);
  return RETURN_OK;
}

static int run_main(struct FatsoVolume *vol, int argc, char **argv) {
  char resolved_device[256];
  const char *device;
  const char *mode;
  const char *label;
  ULONG unit;
  ULONG sectors;
  ULONG mount_low_cyl = 0;
  ULONG mount_start_sector = 0;
  ULONG target_start = 0;
  ULONG target_sectors;
  ULONG flags = 0;
  BYTE device_form = FALSE;
  BYTE hybrid = FALSE;

  BYTE layout_seen = FALSE;
  enum FormatLayout layout = FORMAT_LAYOUT_DEFAULT;
  LONG err;
  struct FormatMode format_mode;
  MKFS_PARM opt;
  FRESULT fr;
  BYTE detected_fs_type = 0;
  BYTE *format_work;
  char fatfs_label[FF_MAX_LFN + 4];
  char converted_label[FF_MAX_LFN + 1];

  if (argc == 2 &&
      (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0)) {
    printf("%s\n", fatso_format_version_string + 6);
    return RETURN_OK;
  }
  if (argc > 1 && strcmp(argv[1], "action") == 0)
    return run_action_format(argc, argv);

  if (argc >= 5 && strchr(argv[1], ':') != NULL) {
    int i;

    if (strcmp(argv[argc - 1], "YES") != 0) {
      printf("Refusing to format without final YES argument.\n");
      usage();
      return RETURN_ERROR;
    }

    for (i = 4; i < argc - 1; i++) {
      if (!is_layout_option(argv[i], &layout)) {
        printf("Unknown option '%s'.\n", argv[i]);
        usage();
        return RETURN_ERROR;
      }
      if (layout_seen) {
        printf("Layout option may only be specified once.\n");
        return RETURN_ERROR;
      }
      layout_seen = TRUE;
    }

    if (!resolve_mount_name(argv[1], resolved_device, sizeof(resolved_device),
                            &unit, &flags, &mount_start_sector, &sectors,
                            &mount_low_cyl)) {
      printf("Could not resolve mounted device '%s'.\n", argv[1]);
      return RETURN_FAIL;
    }
    device = resolved_device;
    mode = argv[2];
    label = argv[3];
    target_start = mount_start_sector;
    device_form = FALSE;
  } else if (argc >= 7) {
    int i;
    BYTE flags_seen = FALSE;

    device = argv[1];
    if (!parse_ulong_arg(argv[2], "unit", &unit) ||
        !parse_ulong_arg(argv[3], "sector count", &sectors)) {
      return RETURN_ERROR;
    }
    mode = argv[4];
    label = argv[5];
    device_form = TRUE;

    if (strcmp(argv[argc - 1], "YES") != 0) {
      printf("Refusing to format without final YES argument.\n");
      usage();
      return RETURN_ERROR;
    }

    for (i = 6; i < argc - 1; i++) {
      if (is_layout_option(argv[i], &layout)) {
        if (layout_seen) {
          printf("Layout option may only be specified once.\n");
          return RETURN_ERROR;
        }
        layout_seen = TRUE;

        continue;
      }
      if (flags_seen || !parse_ulong_arg(argv[i], "flags", &flags)) {
        if (flags_seen)
          printf("Flags may only be specified once.\n");
        return RETURN_ERROR;
      }
      flags_seen = TRUE;
    }
  } else {
    usage();
    return RETURN_ERROR;
  }

  if (sectors == 0 && device_form) {
    printf("Invalid sector count.\n");
    return RETURN_ERROR;
  }

  if (!mode_to_fmt(mode, &format_mode)) {
    printf("Unknown format mode '%s'.\n", mode);
    usage();
    return RETURN_ERROR;
  }

  if (!fatso_validate_volume_label(converted_label, sizeof(converted_label),
                                   label, (format_mode.fmt & FM_EXFAT) != 0) ||
      strlen(converted_label) + 3 >= sizeof(fatfs_label)) {
    printf("Invalid label '%s'. Labels are limited to 11 characters.\n", label);
    return RETURN_ERROR;
  }
  strcpy(fatfs_label, FATSO_FATFS_DRIVE);
  strcat(fatfs_label, converted_label);

  if (layout == FORMAT_LAYOUT_HYBRID) {
    if (!device_form && mount_low_cyl != 0) {
      printf(
          "Hybrid layout requires a whole-disk mount entry with LowCyl=0.\n");
      return RETURN_ERROR;
    }
    if (!device_form) {
      ULONG device_sectors;

      if (strcmp(device, "fatso.device") == 0 ||
          strcmp(device, "mfm.device") == 0) {
        printf("Hybrid mount-name formatting is unsupported on %s.\n", device);
        return RETURN_ERROR;
      }
      err = setup_volume_range(vol, device, unit, flags, 0, 0);
      if (err != 0) {
        printf("Could not query whole-device geometry err=%ld.\n", err);
        return RETURN_FAIL;
      }
      device_sectors = vol->block_count;
      fatso_disk_close(vol);
      if (sectors != 0 && sectors != device_sectors) {
        printf("Mount range has %lu sectors but device geometry reports %lu; "
               "refusing hybrid format.\n",
               sectors, device_sectors);
        return RETURN_ERROR;
      }
      sectors = device_sectors;
      mount_start_sector = 0;
      target_start = 0;
    }
    hybrid = TRUE;
  } else if (layout == FORMAT_LAYOUT_RAW) {
    hybrid = FALSE;
  } else {
    hybrid = format_mode.hybrid_default && (device_form || mount_low_cyl == 0);
  }
  target_sectors = sectors;
  if (hybrid && sectors != 0) {
    if (sectors <= HYBRID_PART_START + 1024) {
      printf("Device is too small for hybrid MBR/RDB partition layout.\n");
      return RETURN_ERROR;
    }
    target_start = HYBRID_PART_START;
    target_sectors = sectors - HYBRID_PART_START;
  }

  if (!device_form) {
    if (!Inhibit((CONST_STRPTR)argv[1], DOSTRUE)) {
      printf("Could not inhibit mounted device '%s' (IoErr=%ld).\n", argv[1],
             IoErr());
      return RETURN_FAIL;
    }
    inhibited_mount_name = argv[1];
    if (atexit(release_inhibited_mount) != 0) {
      release_inhibited_mount();
      printf("Could not register mount cleanup handler.\n");
      return RETURN_FAIL;
    }
  }

  printf("fatso-format device=%s unit=%lu sectors=%lu flags=%lu mode=%s "
         "label=%s layout=%s\n",
         device, unit, sectors, flags, mode, label,
         hybrid ? "hybrid-mbr-rdb" : "raw");
  printf("WARNING: formatting will destroy all existing data on this %s.\n",
         hybrid ? "disk and create one partition" : "raw volume");

  err = setup_volume_range(vol, device, unit, flags,
                           hybrid ? 0 : mount_start_sector, sectors);
  printf("fatso_disk_open err=%ld block_size=%lu block_count=%lu "
         "first_block=%lu\n",
         err, vol->block_size, vol->block_count, vol->first_block);
  if (err != 0) {
    return RETURN_FAIL;
  }

  if (sectors == 0) {
    sectors = vol->block_count;
    target_sectors = sectors;
  }
  if (hybrid && target_start == 0) {
    if (sectors <= HYBRID_PART_START + 1024) {
      printf("Device is too small for hybrid MBR/RDB partition layout.\n");
      fatso_disk_close(vol);
      return RETURN_ERROR;
    }
    target_start = HYBRID_PART_START;
    target_sectors = sectors - HYBRID_PART_START;
  }

  if (hybrid) {
    err = write_hybrid_metadata(vol, sectors, target_start, target_sectors,
                                format_mode.mbr_type, format_mode.rdb_name);
    printf("write hybrid MBR/RDB metadata err=%ld part_start=%lu "
           "part_sectors=%lu\n",
           err, target_start, target_sectors);
    fatso_disk_close(vol);
    if (err != 0) {
      return RETURN_FAIL;
    }

    err = setup_volume_range(vol, device, unit, flags, target_start,
                             target_sectors);
    printf("partition open err=%ld block_size=%lu block_count=%lu "
           "first_block=%lu\n",
           err, vol->block_size, vol->block_count, vol->first_block);
    if (err != 0) {
      return RETURN_FAIL;
    }
  }

  memset(&opt, 0, sizeof(opt));
  opt.fmt = format_mode.fmt;
  opt.n_fat = 2;
  opt.align = 1;
  opt.n_root = 512;
  opt.au_size = 0;

  printf("f_mkfs begin requested=%s fmt=0x%02lx...\n", format_mode.want,
         (ULONG)opt.fmt);
  format_work = AllocMem(FORMAT_WORK_SIZE, MEMF_PUBLIC | MEMF_CLEAR);
  if (format_work == NULL) {
    printf("Could not allocate format work buffer.\n");
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }
  fr = f_mkfs(FATSO_FATFS_DRIVE, &opt, format_work, FORMAT_WORK_SIZE);
  FreeMem(format_work, FORMAT_WORK_SIZE);
  printf("f_mkfs result=%ld\n", (LONG)fr);
  if (fr != FR_OK) {
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  memset(&vol->fatfs, 0, sizeof(vol->fatfs));
  fr = f_mount(&vol->fatfs, FATSO_FATFS_DRIVE, 1);
  printf("f_mount result=%ld\n", (LONG)fr);
  if (fr != FR_OK) {
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  fr = f_setlabel(fatfs_label);
  printf("f_setlabel result=%ld\n", (LONG)fr);
  if (fr != FR_OK) {
    f_unmount(FATSO_FATFS_DRIVE);
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  err = fatso_disk_sync(vol);
  printf("fatso_disk_sync err=%ld\n", err);

  f_unmount(FATSO_FATFS_DRIVE);
  fatso_disk_close(vol);

  if (err != 0) {
    return RETURN_FAIL;
  }

  err = setup_volume_range(vol, device, unit, flags, target_start,
                           target_sectors);
  if (err != 0) {
    printf("verify open err=%ld\n", err);
    return RETURN_FAIL;
  }
  memset(&vol->fatfs, 0, sizeof(vol->fatfs));
  fr = f_mount(&vol->fatfs, FATSO_FATFS_DRIVE, 1);
  if (fr == FR_OK) {
    detected_fs_type = vol->fatfs.fs_type;
  }
  printf("verify f_mount result=%ld fs=%s csize=%lu n_fatent=%lu\n", (LONG)fr,
         fr == FR_OK ? fs_type_name(detected_fs_type) : "(none)",
         fr == FR_OK ? (ULONG)vol->fatfs.csize : 0,
         fr == FR_OK ? (ULONG)vol->fatfs.n_fatent : 0);
  f_unmount(FATSO_FATFS_DRIVE);
  fatso_disk_close(vol);

  if (fr != FR_OK) {
    return RETURN_FAIL;
  }

  if (hybrid) {
    BYTE final_mbr_type = mbr_type_for_fs(detected_fs_type);
    const char *final_rdb_name = rdb_name_for_fs(detected_fs_type);

    if (final_mbr_type == 0) {
      printf("Could not map detected filesystem to an MBR partition type.\n");
      return RETURN_FAIL;
    }

    err = setup_volume(vol, device, unit, flags, sectors);
    if (err != 0) {
      printf("metadata refresh open err=%ld\n", err);
      return RETURN_FAIL;
    }
    err = write_hybrid_metadata(vol, sectors, target_start, target_sectors,
                                final_mbr_type, final_rdb_name);
    fatso_disk_close(vol);
    printf("refresh hybrid MBR/RDB metadata err=%ld type=0x%02lx name=%s\n",
           err, (ULONG)final_mbr_type, final_rdb_name);
    if (err != 0) {
      return RETURN_FAIL;
    }
  }

  printf("FORMAT OK: %s\n", fs_type_name(detected_fs_type));
  return RETURN_OK;
}

int main(int argc, char **argv) {
  struct FatsoVolume *vol;
  int result;

  if (argc > 1 && strcmp(argv[1], "mirror-rdb") == 0)
    return fatso_format_mirror_rdb_main(argc - 1, argv + 1);

  vol = AllocMem(sizeof(*vol), MEMF_PUBLIC | MEMF_CLEAR);
  if (vol == NULL) {
    return RETURN_FAIL;
  }
  if (!fatso_bind_task_volume(vol)) {
    FreeMem(vol, sizeof(*vol));
    return RETURN_FAIL;
  }
  result = run_main(vol, argc, argv);
  if (uninhibit_mount() != 0 && result == RETURN_OK)
    result = RETURN_FAIL;
  fatso_unbind_task_volume();
  FreeMem(vol, sizeof(*vol));
  return result;
}
