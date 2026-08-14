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
  memcpy(sector + 54, "FAT12   ", 8);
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
  memcpy(sector + 54, "FAT16   ", 8);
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

  make_fat12(sector);
  expect_class("valid FAT12", sector, 1);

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

  make_fat32(sector);
  expect_class("valid FAT32", sector, 1);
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
