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

static void print_bytes(const char *s) {
  const unsigned char *p = (const unsigned char *)s;

  while (*p != '\0') {
    printf(" %02lx", (ULONG)*p++);
  }
}

static void write_test_file(const char *path) {
  FIL file;
  FRESULT fr;
  UINT bw;

  fr = f_open(&file, path, FA_CREATE_ALWAYS | FA_WRITE);
  printf("create %-32s fr=%ld bytes:", path, (LONG)fr);
  print_bytes(path);
  printf("\n");
  if (fr == FR_OK) {
    f_write(&file, "fatso encoding probe\n", 21, &bw);
    f_close(&file);
  }
}

static void cleanup_encoding_probe(const char *const *paths, int count,
                                   int verbose) {
  int i;
  FRESULT fr;

  for (i = 0; i < count; i++) {
    fr = f_unlink(paths[i]);
    if (verbose) {
      printf("cleanup %-32s fr=%ld\n", paths[i], (LONG)fr);
    }
  }

  fr = f_unlink("0:/ENC_TEST");
  if (verbose) {
    printf("cleanup 0:/ENC_TEST                 fr=%ld\n", (LONG)fr);
  }
}

static void run_encoding_probe(void) {
  static const char plain_ascii[] = "0:/ENC_TEST/plain-ascii.txt";
  static const char latin1_cafe[] = "0:/ENC_TEST/caf\xe9-latin1.txt";
  static const char latin1_aao[] = "0:/ENC_TEST/\xe5\xe4\xf6-latin1.txt";
  static const char latin1_uber[] = "0:/ENC_TEST/\xfc"
                                    "ber-latin1.txt";
  static const char cp850_cafe[] = "0:/ENC_TEST/caf\x82-cp850.txt";
  static const char cp850_aao[] = "0:/ENC_TEST/\x86\x84\x94-cp850.txt";
  static const char cp850_uber[] = "0:/ENC_TEST/\x81"
                                   "ber-cp850.txt";
  static const char *const paths[] = {plain_ascii, latin1_cafe, latin1_aao,
                                      latin1_uber, cp850_cafe,  cp850_aao,
                                      cp850_uber};
  DIR dir;
  FILINFO fi;
  FRESULT fr;

  printf("encoding probe: FF_CODE_PAGE=%d FF_LFN_UNICODE=%d FF_FS_EXFAT=%d\n",
         FF_CODE_PAGE, FF_LFN_UNICODE, FF_FS_EXFAT);
  cleanup_encoding_probe(paths, sizeof(paths) / sizeof(paths[0]), 0);
  fr = f_mkdir("0:/ENC_TEST");
  printf("mkdir 0:/ENC_TEST fr=%ld\n", (LONG)fr);

  write_test_file(plain_ascii);
  write_test_file(latin1_cafe);
  write_test_file(latin1_aao);
  write_test_file(latin1_uber);
  write_test_file(cp850_cafe);
  write_test_file(cp850_aao);
  write_test_file(cp850_uber);

  fr = f_opendir(&dir, "0:/ENC_TEST");
  printf("list 0:/ENC_TEST fr=%ld\n", (LONG)fr);
  if (fr == FR_OK) {
    while ((fr = f_readdir(&dir, &fi)) == FR_OK && fi.fname[0] != '\0') {
      char amiga_name[FF_MAX_LFN + 1];
      fatso_fatfs_to_amiga(amiga_name, sizeof(amiga_name), fi.fname);
      printf("name %-32s size=%lu bytes:", fi.fname, (ULONG)fi.fsize);
      print_bytes(fi.fname);
      printf(" amiga=%s amigabytes:", amiga_name);
      print_bytes(amiga_name);
#if FF_USE_LFN
      if (fi.altname[0] != '\0') {
        printf(" alt=%s altbytes:", fi.altname);
        print_bytes(fi.altname);
      }
#endif
      printf("\n");
    }
    printf("list end fr=%ld\n", (LONG)fr);
    f_closedir(&dir);
  }

  cleanup_encoding_probe(paths, sizeof(paths) / sizeof(paths[0]), 1);
}

static void setup_volume(struct FatsoVolume *vol, const char *device,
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
}

int main(struct FatsoVolume *vol, int argc, char **argv) {
  const char *device = "uaehf.device";
  ULONG unit = 3;
  ULONG flags = 0;
  ULONG sectors = 20000;
  FRESULT fr;
  DIR dir;
  FILINFO fi;
  LONG err;
  int run_encoding = 0;

  if (argc > 1)
    device = argv[1];
  if (argc > 2)
    unit = strtoul(argv[2], NULL, 0);
  if (argc > 3)
    sectors = strtoul(argv[3], NULL, 0);
  if (argc > 4)
    flags = strtoul(argv[4], NULL, 0);
  if (argc > 5 && strcmp(argv[5], "encoding") == 0)
    run_encoding = 1;

  printf("fatso-fstest fatfs device=%s unit=%lu sectors=%lu flags=%lu\n", device,
         unit, sectors, flags);

  setup_volume(vol, device, unit, flags, sectors);

  printf("fatso_disk_open...\n");
  err = fatso_disk_open(vol);
  printf("fatso_disk_open err=%ld status=0x%02lx block_size=%lu "
         "block_count=%lu first_block=%lu\n",
         err, (ULONG)vol->status, vol->block_size, vol->block_count,
         vol->first_block);
  if (err == 0) {
    printf("transfer buffer address=0x%08lx size=%lu mask=0x%08lx "
           "BufMemType=0x%08lx allocated=0x%08lx\n",
           (ULONG)vol->io_bounce, vol->io_bounce_size, vol->mask,
           vol->buf_mem_type, vol->io_bounce_mem_type);
    printf("media change_number=%lu count_support=%lu state_support=%lu "
           "removable=%lu etd_read=%lu etd_write=%lu etd_update=%lu "
           "error=%ld\n",
           vol->change_number, (ULONG)vol->change_number_support,
           (ULONG)vol->change_state_support, (ULONG)vol->media_removable,
           (ULONG)vol->extended_read_support,
           (ULONG)vol->extended_write_support,
           (ULONG)vol->extended_update_support, vol->media_error);
  }
  if (err != 0)
    return RETURN_FAIL;

  printf("disk_read sector 0...\n");
  {
    BYTE buf[512];
    DRESULT dr = disk_read(0, buf, 0, 1);
    printf("disk_read result=%ld first16:", (LONG)dr);
    if (dr == RES_OK) {
      int i;
      for (i = 0; i < 16; i++)
        printf(" %02lx", (ULONG)(UBYTE)buf[i]);
    }
    printf("\n");
  }

  printf("f_mount begin...\n");
  fr = f_mount(&vol->fatfs, FATSO_FATFS_DRIVE, 1);
  printf("f_mount result=%ld\n", (LONG)fr);
  if (fr != FR_OK) {
    f_unmount(FATSO_FATFS_DRIVE);
    fatso_disk_close(vol);
    return RETURN_FAIL;
  }

  if (run_encoding) {
    run_encoding_probe();
  }

  printf("f_opendir root...\n");
  fr = f_opendir(&dir, FATSO_FATFS_DRIVE "/");
  printf("f_opendir result=%ld\n", (LONG)fr);
  if (fr == FR_OK) {
    while ((fr = f_readdir(&dir, &fi)) == FR_OK && fi.fname[0] != '\0') {
      printf("%s %lu\n", fi.fname, (ULONG)fi.fsize);
    }
    printf("f_readdir end result=%ld\n", (LONG)fr);
    f_closedir(&dir);
  }

  printf("media final count=%lu removable=%lu etd_read=%lu etd_write=%lu "
         "etd_update=%lu error=%ld\n",
         vol->change_number, (ULONG)vol->media_removable,
         (ULONG)vol->extended_read_support, (ULONG)vol->extended_write_support,
         (ULONG)vol->extended_update_support, vol->media_error);
  f_unmount(FATSO_FATFS_DRIVE);
  fatso_disk_close(vol);
  return RETURN_OK;
}
