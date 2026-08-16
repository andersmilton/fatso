/* Host tests for fatso.device media-family classification. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "device/fatso_media_classify.h"

static int failures;

static void put_le16(uint8_t *bytes, unsigned value) {
  bytes[0] = (uint8_t)value;
  bytes[1] = (uint8_t)(value >> 8);
}

static void put_le32(uint8_t *bytes, uint32_t value) {
  bytes[0] = (uint8_t)value;
  bytes[1] = (uint8_t)(value >> 8);
  bytes[2] = (uint8_t)(value >> 16);
  bytes[3] = (uint8_t)(value >> 24);
}

static void expect_class(const char *name, const uint8_t *sector,
                         int expected) {
  int actual = fatso_sector_is_fat(sector);

  if (actual == expected) {
    printf("PASS %s\n", name);
  } else {
    printf("FAIL %s expected=%d actual=%d\n", name, expected, actual);
    failures++;
  }
}

static void expect_media(const char *name, const uint8_t *sector,
                         uint32_t total_sectors, uint32_t heads,
                         uint32_t sectors_per_track, int has_chs,
                         enum FatsoFilesystemType type) {
  struct FatsoMediaInfo info;
  int valid = fatso_classify_sector(sector, &info);

  if (valid && info.total_sectors == total_sectors && info.heads == heads &&
      info.sectors_per_track == sectors_per_track && info.has_chs == has_chs &&
      info.type == type) {
    printf("PASS %s\n", name);
  } else {
    printf("FAIL %s valid=%d total=%lu heads=%lu track=%lu chs=%d type=%u\n",
           name, valid, (unsigned long)info.total_sectors,
           (unsigned long)info.heads, (unsigned long)info.sectors_per_track,
           info.has_chs, (unsigned)info.type);
    failures++;
  }
}

static void expect_geometry(const char *name,
                            const struct FatsoMediaInfo *media,
                            uint32_t physical_sector_size,
                            uint32_t physical_total_sectors, int expected,
                            uint32_t cylinders, uint32_t heads,
                            uint32_t track_sectors) {
  struct FatsoLogicalGeometry geometry;
  int actual = fatso_build_logical_geometry(media, physical_sector_size,
                                            physical_total_sectors, &geometry);

  if (actual == expected &&
      (!expected ||
       (geometry.total_sectors == media->total_sectors &&
        geometry.cylinders == cylinders && geometry.heads == heads &&
        geometry.track_sectors == track_sectors &&
        geometry.cylinder_sectors == heads * track_sectors))) {
    printf("PASS %s\n", name);
  } else {
    printf("FAIL %s valid=%d total=%lu cylinders=%lu heads=%lu track=%lu\n",
           name, actual, (unsigned long)geometry.total_sectors,
           (unsigned long)geometry.cylinders, (unsigned long)geometry.heads,
           (unsigned long)geometry.track_sectors);
    failures++;
  }
}

static void expect_range(const char *name, uint32_t sectors, uint32_t offset,
                         uint32_t length, int expected) {
  int actual = fatso_logical_byte_range_valid(sectors, offset, length);

  if (actual == expected) {
    printf("PASS %s\n", name);
  } else {
    printf("FAIL %s expected=%d actual=%d\n", name, expected, actual);
    failures++;
  }
}

static void make_fat12(uint8_t *sector) {
  memset(sector, 0, FATSO_CLASSIFY_SECTOR_SIZE);
  sector[0] = 0xeb;
  sector[1] = 0x3c;
  sector[2] = 0x90;
  memcpy(sector + 3, "MSDOS5.0", 8);
  put_le16(sector + 11, 512);
  sector[13] = 1;
  put_le16(sector + 14, 1);
  sector[16] = 2;
  put_le16(sector + 17, 224);
  put_le16(sector + 19, 2880);
  sector[21] = 0xf0;
  put_le16(sector + 22, 9);
  put_le16(sector + 24, 18);
  put_le16(sector + 26, 2);
  memcpy(sector + 54, "FAT     ", 8);
  sector[510] = 0x55;
  sector[511] = 0xaa;
}

static void make_fat16(uint8_t *sector) {
  memset(sector, 0, FATSO_CLASSIFY_SECTOR_SIZE);
  sector[0] = 0xeb;
  sector[1] = 0x3c;
  sector[2] = 0x90;
  memcpy(sector + 3, "MSDOS5.0", 8);
  put_le16(sector + 11, 512);
  sector[13] = 1;
  put_le16(sector + 14, 1);
  sector[16] = 2;
  put_le16(sector + 17, 512);
  put_le16(sector + 19, 32768);
  sector[21] = 0xf8;
  put_le16(sector + 22, 128);
  memcpy(sector + 54, "FAT     ", 8);
  sector[510] = 0x55;
  sector[511] = 0xaa;
}

static void make_fat32(uint8_t *sector) {
  memset(sector, 0, FATSO_CLASSIFY_SECTOR_SIZE);
  sector[0] = 0xeb;
  sector[1] = 0x58;
  sector[2] = 0x90;
  memcpy(sector + 3, "MSDOS5.0", 8);
  put_le16(sector + 11, 512);
  sector[13] = 1;
  put_le16(sector + 14, 32);
  sector[16] = 2;
  put_le32(sector + 32, 131072);
  put_le32(sector + 36, 1100);
  put_le16(sector + 42, 0);
  put_le32(sector + 44, 2);
  memcpy(sector + 82, "FAT32   ", 8);
  sector[510] = 0x55;
  sector[511] = 0xaa;
}

static void make_exfat(uint8_t *sector) {
  memset(sector, 0, FATSO_CLASSIFY_SECTOR_SIZE);
  memcpy(sector,
         "\xeb\x76\x90"
         "EXFAT   ",
         11);
  put_le32(sector + 72, 131072);
  put_le32(sector + 80, 24);
  put_le32(sector + 84, 1024);
  put_le32(sector + 88, 2048);
  put_le32(sector + 92, 16000);
  put_le32(sector + 96, 2);
  put_le16(sector + 104, 0x0100);
  sector[108] = 9;
  sector[109] = 3;
  sector[110] = 1;
  sector[112] = 0xff;
  sector[510] = 0x55;
  sector[511] = 0xaa;
}

int main(void) {
  uint8_t sector[FATSO_CLASSIFY_SECTOR_SIZE];
  struct FatsoMediaInfo media;

  make_fat12(sector);
  expect_class("valid FAT12", sector, 1);
  expect_media("FAT12 generic-label 1,440 KiB geometry", sector, 2880, 2, 18, 1,
               FATSO_FS_FAT12);
  put_le16(sector + 19, 1440);
  put_le16(sector + 24, 9);
  expect_media("FAT12 720 KiB geometry", sector, 1440, 2, 9, 1, FATSO_FS_FAT12);
  put_le32(sector + 32, 4000);
  expect_media("classic total16 takes precedence", sector, 1440, 2, 9, 1,
               FATSO_FS_FAT12);
  put_le16(sector + 24, 0);
  expect_media("classic FAT permits missing CHS", sector, 1440, 2, 0, 0,
               FATSO_FS_FAT12);

  make_fat12(sector);

  put_le16(sector + 17, 0);
  expect_class("FAT12 rejects zero root entries", sector, 0);
  make_fat12(sector);
  put_le16(sector + 22, 1);
  expect_class("FAT12 rejects undersized FAT", sector, 0);
  make_fat12(sector);
  sector[13] = 3;
  expect_class("FAT12 rejects non-power-of-two clusters", sector, 0);
  make_fat12(sector);
  sector[16] = 1;
  put_le16(sector + 17, 16);
  put_le16(sector + 19, 36);
  put_le16(sector + 22, 1);
  expect_class("classic FAT rejects sub-minimum volume", sector, 0);
  make_fat12(sector);
  put_le16(sector + 22, 0);
  put_le32(sector + 36, 9);
  expect_class("classic FAT rejects FAT32 size fallback", sector, 0);

  make_fat16(sector);
  expect_class("valid FAT16", sector, 1);
  expect_media("FAT16 generic-label classification", sector, 32768, 0, 0, 0,
               FATSO_FS_FAT16);

  make_fat32(sector);
  expect_class("valid FAT32", sector, 1);
  expect_media("FAT32 classification", sector, 131072, 0, 0, 0, FATSO_FS_FAT32);
  memcpy(sector + 82, "NOTFAT  ", 8);
  expect_class("FAT32 rejects missing FatFs signature", sector, 0);
  make_fat32(sector);
  put_le16(sector + 17, 16);
  expect_class("FAT32 rejects classic root directory", sector, 0);
  make_fat32(sector);
  put_le32(sector + 44, 1);
  expect_class("FAT32 rejects invalid root cluster", sector, 0);

  make_exfat(sector);
  expect_class("valid exFAT", sector, 1);
  expect_media("exFAT capacity without CHS", sector, 131072, 0, 0, 0,
               FATSO_FS_EXFAT);
  sector[110] = 2;
  expect_class("exFAT rejects two FATs", sector, 0);
  make_exfat(sector);
  put_le16(sector + 104, 0x0101);
  expect_class("exFAT rejects unsupported revision", sector, 0);
  make_exfat(sector);
  put_le32(sector + 72, 4096);
  expect_class("exFAT rejects truncated data heap", sector, 0);
  make_exfat(sector);
  put_le32(sector + 84, 1);
  expect_class("exFAT rejects undersized FAT", sector, 0);
  make_exfat(sector);
  put_le32(sector + 76, 1);
  expect_class("exFAT rejects 64-bit capacity", sector, 0);

  make_fat12(sector);
  fatso_classify_sector(sector, &media);
  memset(sector, 0, sizeof(sector));
  expect_class("invalid sector clears classification", sector, 0);
  if (fatso_classify_sector(sector, &media) == 0 && media.total_sectors == 0 &&
      media.heads == 0 && media.sectors_per_track == 0 && !media.has_chs &&
      media.type == FATSO_FS_UNKNOWN) {
    printf("PASS invalid sector clears media output\n");
  } else {
    printf("FAIL invalid sector leaves media output\n");
    failures++;
  }

  media.total_sectors = 1440;
  media.heads = 2;
  media.sectors_per_track = 9;
  media.has_chs = 1;
  expect_geometry("720 KiB bounded geometry", &media, 512, 1760, 1, 80, 2, 9);
  expect_geometry("physical capacity rejects FAT", &media, 512, 1439, 0, 0, 0,
                  0);
  expect_geometry("physical sector size rejects FAT", &media, 1024, 1760, 0, 0,
                  0, 0);
  media.has_chs = 0;
  expect_geometry("missing CHS uses canonical geometry", &media, 512, 1760, 1,
                  1440, 1, 1);
  media.total_sectors = 2880;
  media.heads = 2;
  media.sectors_per_track = 18;
  media.has_chs = 1;
  expect_geometry("1,440 KiB HD bounded geometry", &media, 512, 3520, 1, 80, 2,
                  18);
  media.total_sectors = 4000;
  expect_geometry("HD physical capacity rejects FAT", &media, 512, 3520, 0, 0,
                  0, 0);
  media.total_sectors = FATSO_CLASSIC_MAX_SECTORS;
  media.has_chs = 0;
  expect_geometry("classic maximum capacity", &media, 512,
                  FATSO_CLASSIC_MAX_SECTORS, 1, FATSO_CLASSIC_MAX_SECTORS, 1,
                  1);
  media.total_sectors = FATSO_CLASSIC_MAX_SECTORS + 1;
  expect_geometry("capacity beyond classic offsets rejected", &media, 512,
                  FATSO_CLASSIC_MAX_SECTORS + 1, 0, 0, 0, 0);

  expect_range("first byte", 1440, 0, 1, 1);
  expect_range("exact final sector", 1440, 1439U * 512U, 512, 1);
  expect_range("first byte beyond media", 1440, 1440U * 512U, 1, 0);
  expect_range("request crosses media end", 1440, 1439U * 512U, 513, 0);
  expect_range("byte range wrap rejected", FATSO_CLASSIC_MAX_SECTORS,
               UINT32_MAX - 255U, 512, 0);
  expect_range("zero length preserves device behavior", 0, UINT32_MAX, 0, 1);

  memset(sector, 0, sizeof(sector));
  memcpy(sector, "DOS\1", 4);
  sector[510] = 0x55;
  sector[511] = 0xaa;
  expect_class("AmigaDOS remains native", sector, 0);

  if (failures != 0) {
    printf("DEVICE CLASSIFIER TEST FAILED failures=%d\n", failures);
    return 1;
  }
  printf("ALL DEVICE CLASSIFIER TESTS PASSED\n");
  return 0;
}
