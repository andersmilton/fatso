/*
 * fatso - host-side deterministic FatFs image formatter.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * This development tool formats ordinary files through the same patched FatFs
 * core used by the Amiga handler. It is intentionally separate from the
 * Amiga-side fatso-format device tool.
 */

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fatso_ff_diskio.h"
#include "fatso_ff_state.h"

#define SECTOR_SIZE 512U
#define WORK_SIZE (64U * 1024U)

struct HostDisk {
  FILE *file;
  uint32_t sectors;
  int ready;
};

static struct HostDisk host_disk;
static struct FatsoFatFsState fatfs_state;

struct FatsoFatFsState *fatso_current_fatfs_state(void) { return &fatfs_state; }

/* Keep volume IDs and generated timestamps reproducible. */
DWORD get_fattime(void) {
  return ((DWORD)(2025 - 1980) << 25) | ((DWORD)1 << 21) | ((DWORD)1 << 16);
}

static int seek_sector(LBA_t sector) {
  uint64_t offset = (uint64_t)sector * SECTOR_SIZE;

  return offset <= (uint64_t)LONG_MAX &&
         fseek(host_disk.file, (long)offset, SEEK_SET) == 0;
}

static int range_valid(LBA_t sector, UINT count) {
  return host_disk.ready && count != 0 && sector < host_disk.sectors &&
         count <= host_disk.sectors - sector;
}

DSTATUS disk_initialize(BYTE pdrv) {
  return pdrv == 0 && host_disk.ready ? 0 : STA_NOINIT;
}

DSTATUS disk_status(BYTE pdrv) { return disk_initialize(pdrv); }

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
  size_t bytes;

  if (pdrv != 0 || buff == NULL || !range_valid(sector, count))
    return RES_PARERR;
  bytes = (size_t)count * SECTOR_SIZE;
  if (!seek_sector(sector) || fread(buff, 1, bytes, host_disk.file) != bytes)
    return RES_ERROR;
  return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
  size_t bytes;

  if (pdrv != 0 || buff == NULL || !range_valid(sector, count))
    return RES_PARERR;
  bytes = (size_t)count * SECTOR_SIZE;
  if (!seek_sector(sector) || fwrite(buff, 1, bytes, host_disk.file) != bytes)
    return RES_ERROR;
  return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
  if (pdrv != 0 || !host_disk.ready)
    return RES_NOTRDY;

  switch (cmd) {
  case CTRL_SYNC:
    return fflush(host_disk.file) == 0 ? RES_OK : RES_ERROR;
  case GET_SECTOR_COUNT:
    if (buff == NULL)
      return RES_PARERR;
    *(LBA_t *)buff = host_disk.sectors;
    return RES_OK;
  case GET_SECTOR_SIZE:
    if (buff == NULL)
      return RES_PARERR;
    *(WORD *)buff = SECTOR_SIZE;
    return RES_OK;
  case GET_BLOCK_SIZE:
    if (buff == NULL)
      return RES_PARERR;
    *(DWORD *)buff = 1;
    return RES_OK;
  case CTRL_TRIM:
    return RES_OK;
  default:
    return RES_PARERR;
  }
}

DSTATUS fatso_ff_disk_initialize(FATFS *fs) {
  (void)fs;
  return disk_initialize(0);
}

DSTATUS fatso_ff_disk_status(FATFS *fs) {
  (void)fs;
  return disk_status(0);
}

DRESULT fatso_ff_disk_read(FATFS *fs, BYTE *buff, LBA_t sector, UINT count) {
  (void)fs;
  return disk_read(0, buff, sector, count);
}

DRESULT fatso_ff_disk_write(FATFS *fs, const BYTE *buff, LBA_t sector,
                            UINT count) {
  (void)fs;
  return disk_write(0, buff, sector, count);
}

DRESULT fatso_ff_disk_ioctl(FATFS *fs, BYTE cmd, void *buff) {
  (void)fs;
  return disk_ioctl(0, cmd, buff);
}

static int parse_sectors(const char *text, uint32_t *out) {
  char *end;
  unsigned long long value;

  errno = 0;
  value = strtoull(text, &end, 0);
  if (errno != 0 || end == text || *end != '\0' || value == 0 ||
      value > UINT32_MAX)
    return 0;
  *out = (uint32_t)value;
  return 1;
}

static int mode_parameters(const char *mode, BYTE *fmt, BYTE *expected_type) {
  if (strcmp(mode, "fat12") == 0) {
    *fmt = FM_FAT | FM_SFD;
    *expected_type = FS_FAT12;
  } else if (strcmp(mode, "fat16") == 0) {
    *fmt = FM_FAT | FM_SFD;
    *expected_type = FS_FAT16;
  } else if (strcmp(mode, "fat32") == 0) {
    *fmt = FM_FAT32 | FM_SFD;
    *expected_type = FS_FAT32;
  } else if (strcmp(mode, "exfat") == 0) {
    *fmt = FM_EXFAT | FM_SFD;
    *expected_type = FS_EXFAT;
  } else {
    return 0;
  }
  return 1;
}

static const char *fs_name(BYTE type) {
  switch (type) {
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

static int size_image(FILE *file, uint32_t sectors) {
  uint64_t bytes = (uint64_t)sectors * SECTOR_SIZE;

  if (bytes == 0 || bytes - 1 > (uint64_t)LONG_MAX)
    return 0;
  if (fseek(file, (long)(bytes - 1), SEEK_SET) != 0 || fputc(0, file) == EOF ||
      fflush(file) != 0)
    return 0;
  return fseek(file, 0, SEEK_SET) == 0;
}

static void usage(const char *program) {
  fprintf(stderr,
          "usage: %s <output.hdf> <sectors> "
          "<fat12|fat16|fat32|exfat> <label>\n",
          program);
}

int main(int argc, char **argv) {
  MKFS_PARM options;
  FATFS fs;
  FRESULT result;
  BYTE fmt;
  BYTE expected_type;
  BYTE *work;
  char label_path[FF_MAX_LFN + 4];
  char actual_label[FF_MAX_LFN + 1];
  DWORD serial = 0;
  int exit_code = 1;

  if (argc != 5) {
    usage(argv[0]);
    return 2;
  }
  if (!parse_sectors(argv[2], &host_disk.sectors)) {
    fprintf(stderr, "invalid sector count: %s\n", argv[2]);
    return 2;
  }
  if (!mode_parameters(argv[3], &fmt, &expected_type)) {
    fprintf(stderr, "invalid filesystem mode: %s\n", argv[3]);
    return 2;
  }
  if (argv[4][0] == '\0' || strlen(argv[4]) > 11 ||
      strlen(argv[4]) + 3 >= sizeof(label_path)) {
    fprintf(stderr, "label must contain 1..11 characters\n");
    return 2;
  }

  host_disk.file = fopen(argv[1], "wb+");
  if (host_disk.file == NULL) {
    fprintf(stderr, "cannot create %s: %s\n", argv[1], strerror(errno));
    return 1;
  }
  if (!size_image(host_disk.file, host_disk.sectors)) {
    fprintf(stderr, "cannot size %s: %s\n", argv[1], strerror(errno));
    goto done;
  }
  host_disk.ready = 1;

  work = calloc(1, WORK_SIZE);
  if (work == NULL) {
    fprintf(stderr, "cannot allocate format work buffer\n");
    goto done;
  }
  memset(&options, 0, sizeof(options));
  options.fmt = fmt;
  options.n_fat = 2;
  options.align = 1;
  options.n_root = 512;
  result = f_mkfs("0:", &options, work, WORK_SIZE);
  free(work);
  if (result != FR_OK) {
    fprintf(stderr, "f_mkfs failed: %u\n", (unsigned)result);
    goto done;
  }

  memset(&fs, 0, sizeof(fs));
  result = f_mount(&fs, "0:", 1);
  if (result != FR_OK) {
    fprintf(stderr, "initial f_mount failed: %u\n", (unsigned)result);
    goto done;
  }
  snprintf(label_path, sizeof(label_path), "0:%s", argv[4]);
  result = f_setlabel(label_path);
  if (result != FR_OK) {
    fprintf(stderr, "f_setlabel failed: %u\n", (unsigned)result);
    f_unmount("0:");
    goto done;
  }
  result = f_unmount("0:");
  if (result != FR_OK || disk_ioctl(0, CTRL_SYNC, NULL) != RES_OK) {
    fprintf(stderr, "sync/unmount failed\n");
    goto done;
  }

  memset(&fs, 0, sizeof(fs));
  result = f_mount(&fs, "0:", 1);
  if (result != FR_OK) {
    fprintf(stderr, "verification f_mount failed: %u\n", (unsigned)result);
    goto done;
  }
  if (fs.fs_type != expected_type) {
    fprintf(stderr, "expected %s but FatFs detected %s\n",
            fs_name(expected_type), fs_name(fs.fs_type));
    f_unmount("0:");
    goto done;
  }
  memset(actual_label, 0, sizeof(actual_label));
  result = f_getlabel("0:", actual_label, &serial);
  if (result != FR_OK || strcmp(actual_label, argv[4]) != 0) {
    fprintf(stderr, "label verification failed: result=%u actual=%s\n",
            (unsigned)result, actual_label);
    f_unmount("0:");
    goto done;
  }
  if (f_unmount("0:") != FR_OK || disk_ioctl(0, CTRL_SYNC, NULL) != RES_OK) {
    fprintf(stderr, "verification unmount failed\n");
    goto done;
  }

  printf("wrote %s sectors=%u bytes=%llu fs=%s label=%s serial=%08x\n", argv[1],
         host_disk.sectors, (unsigned long long)host_disk.sectors * SECTOR_SIZE,
         fs_name(expected_type), actual_label, (unsigned)serial);
  exit_code = 0;

done:
  host_disk.ready = 0;
  if (host_disk.file != NULL && fclose(host_disk.file) != 0) {
    fprintf(stderr, "close failed for %s: %s\n", argv[1], strerror(errno));
    exit_code = 1;
  }
  if (exit_code != 0)
    remove(argv[1]);
  return exit_code;
}
