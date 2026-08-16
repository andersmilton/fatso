/*
 * fatso.device media-family classifier.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * These checks deliberately track the bundled FatFs mount rules closely. The
 * device must not hide native fallback for a BPB that the handler will reject.
 */

#include "fatso_media_classify.h"

#define FATSO_MIN_FAT12_CLUSTERS 32UL
#define FATSO_MAX_FAT12_CLUSTERS 0x00000ff5UL
#define FATSO_MAX_FAT16_CLUSTERS 0x0000fff5UL
#define FATSO_MAX_FAT32_CLUSTERS 0x0ffffff5UL
#define FATSO_MIN_EXFAT_CLUSTERS 0x00000100UL
#define FATSO_MAX_EXFAT_CLUSTERS 0x7ffffffdUL
#define FATSO_MAX_FAT_SECTORS 0x00200000UL

static int bytes_equal(const uint8_t *bytes, const char *text,
                       uint32_t length) {
  uint32_t index;

  for (index = 0; index < length; index++) {
    if (bytes[index] != (uint8_t)text[index])
      return 0;
  }
  return 1;
}

static int bytes_are_zero(const uint8_t *bytes, uint32_t length) {
  uint32_t index;

  for (index = 0; index < length; index++) {
    if (bytes[index] != 0)
      return 0;
  }
  return 1;
}

static uint16_t load_le16(const uint8_t *bytes) {
  return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static uint32_t load_le32(const uint8_t *bytes) {
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
         ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static int is_power_of_two(uint32_t value) {
  return value != 0 && (value & (value - 1)) == 0;
}

static uint8_t power_of_two_shift(uint32_t value) {
  uint8_t shift = 0;

  while (value > 1) {
    value >>= 1;
    shift++;
  }
  return shift;
}

static int sector_looks_like_exfat(const uint8_t *sector,
                                   struct FatsoMediaInfo *result) {
  uint8_t sector_shift = sector[108];
  uint8_t cluster_shift = sector[109];
  uint32_t total_sectors = load_le32(sector + 72);
  uint32_t fat_offset = load_le32(sector + 80);
  uint32_t fat_length = load_le32(sector + 84);
  uint32_t data_offset = load_le32(sector + 88);
  uint32_t cluster_count = load_le32(sector + 92);
  uint32_t root_cluster = load_le32(sector + 96);
  uint32_t required_fat_sectors;
  uint32_t available_data_sectors;

  if (!bytes_equal(sector,
                   "\xeb\x76\x90"
                   "EXFAT   ",
                   11) ||
      !bytes_are_zero(sector + 11, 53)) {
    return 0;
  }
  if (load_le16(sector + 104) != 0x0100 || sector_shift != 9 ||
      cluster_shift > 15 || sector[110] != 1) {
    return 0;
  }
  if (load_le32(sector + 76) != 0 || total_sectors == 0 || fat_offset == 0 ||
      fat_length == 0 || cluster_count < FATSO_MIN_EXFAT_CLUSTERS ||
      cluster_count > FATSO_MAX_EXFAT_CLUSTERS) {
    return 0;
  }
  if (root_cluster < 2 || root_cluster >= cluster_count + 2)
    return 0;
  if (fat_offset > data_offset || fat_length > data_offset - fat_offset)
    return 0;

  required_fat_sectors = (cluster_count + 129) >> 7;
  if (fat_length < required_fat_sectors || data_offset >= total_sectors)
    return 0;
  available_data_sectors = total_sectors - data_offset;
  if (cluster_count > (available_data_sectors >> cluster_shift))
    return 0;
  result->total_sectors = total_sectors;
  result->type = FATSO_FS_EXFAT;
  return 1;
}

static int sector_looks_like_classic_fat(const uint8_t *sector,
                                         struct FatsoMediaInfo *result) {
  uint32_t sectors_per_cluster = sector[13];
  uint32_t reserved_sectors = load_le16(sector + 14);
  uint32_t fat_count = sector[16];
  uint32_t root_entries = load_le16(sector + 17);
  uint32_t total_sectors16 = load_le16(sector + 19);
  uint32_t total_sectors32 = load_le32(sector + 32);
  uint32_t fat_sectors16 = load_le16(sector + 22);
  uint32_t total_sectors = total_sectors16;
  uint32_t fat_sectors = fat_sectors16;
  uint32_t fat_area;
  uint32_t root_sectors;
  uint32_t system_sectors;
  uint32_t cluster_count;
  uint32_t fat_entries;
  uint32_t required_fat_bytes;
  uint32_t required_fat_sectors;
  uint8_t cluster_shift;
  int fat32;
  int fat32_signature = bytes_equal(sector + 82, "FAT32   ", 8);

  if (load_le16(sector + 11) != FATSO_CLASSIFY_SECTOR_SIZE ||
      !is_power_of_two(sectors_per_cluster) || sectors_per_cluster > 128 ||
      reserved_sectors == 0 || (fat_count != 1 && fat_count != 2)) {
    return 0;
  }
  if ((root_entries & 15) != 0)
    return 0;
  if (!fat32_signature &&
      (root_entries == 0 || fat_sectors16 == 0 ||
       (total_sectors16 < 64 && total_sectors32 < 0x10000UL))) {
    return 0;
  }
  if (total_sectors == 0)
    total_sectors = total_sectors32;
  if (fat_sectors == 0 && fat32_signature)
    fat_sectors = load_le32(sector + 36);
  if (total_sectors == 0 || fat_sectors == 0 ||
      fat_sectors >= FATSO_MAX_FAT_SECTORS) {
    return 0;
  }

  fat_area = fat_count == 2 ? fat_sectors << 1 : fat_sectors;
  if (fat_count == 2 && (fat_area >> 1) != fat_sectors)
    return 0;
  root_sectors = root_entries >> 4;
  if (reserved_sectors > total_sectors || fat_area > total_sectors ||
      root_sectors > total_sectors)
    return 0;
  system_sectors = reserved_sectors + fat_area;
  if (system_sectors < reserved_sectors ||
      root_sectors > total_sectors - system_sectors) {
    return 0;
  }
  system_sectors += root_sectors;
  if (system_sectors >= total_sectors)
    return 0;

  cluster_shift = power_of_two_shift(sectors_per_cluster);
  cluster_count = (total_sectors - system_sectors) >> cluster_shift;
  if (cluster_count <= FATSO_MIN_FAT12_CLUSTERS ||
      cluster_count > FATSO_MAX_FAT32_CLUSTERS) {
    return 0;
  }
  fat32 = cluster_count > FATSO_MAX_FAT16_CLUSTERS;
  if ((fat32 && (root_entries != 0 || load_le16(sector + 42) != 0 ||
                 !fat32_signature || load_le32(sector + 44) < 2 ||
                 load_le32(sector + 44) >= cluster_count + 2)) ||
      (!fat32 && root_entries == 0)) {
    return 0;
  }

  fat_entries = cluster_count + 2;
  if (fat32) {
    required_fat_bytes = fat_entries << 2;
  } else if (cluster_count > FATSO_MAX_FAT12_CLUSTERS) {
    required_fat_bytes = fat_entries << 1;
  } else {
    required_fat_bytes = fat_entries + (fat_entries >> 1) + (fat_entries & 1);
  }
  required_fat_sectors = (required_fat_bytes + 511) >> 9;
  if (fat_sectors < required_fat_sectors)
    return 0;

  result->total_sectors = total_sectors;
  result->sectors_per_track = load_le16(sector + 24);
  result->heads = load_le16(sector + 26);
  result->has_chs = result->heads != 0 && result->sectors_per_track != 0;
  result->type =
      fat32 ? FATSO_FS_FAT32
            : (cluster_count > FATSO_MAX_FAT12_CLUSTERS ? FATSO_FS_FAT16
                                                        : FATSO_FS_FAT12);
  return 1;
}

static void clear_media_info(struct FatsoMediaInfo *result) {
  result->total_sectors = 0;
  result->heads = 0;
  result->sectors_per_track = 0;
  result->has_chs = 0;
  result->type = FATSO_FS_UNKNOWN;
}

static void clear_logical_geometry(struct FatsoLogicalGeometry *result) {
  result->sector_size = 0;
  result->total_sectors = 0;
  result->cylinders = 0;
  result->cylinder_sectors = 0;
  result->heads = 0;
  result->track_sectors = 0;
}

static int divide_exact_u32(uint32_t dividend, uint32_t divisor,
                            uint32_t *quotient) {
  uint32_t result = 0;
  uint32_t remainder = 0;
  uint8_t bit = 32;

  if (divisor == 0 || divisor > 0x80000000UL)
    return 0;
  while (bit-- != 0) {
    remainder = (remainder << 1) | ((dividend >> bit) & 1U);
    if (remainder >= divisor) {
      remainder -= divisor;
      result |= 1UL << bit;
    }
  }
  if (remainder != 0)
    return 0;
  *quotient = result;
  return result != 0;
}

int fatso_classify_sector(const uint8_t *sector,
                          struct FatsoMediaInfo *result) {
  struct FatsoMediaInfo parsed;
  int valid = 0;

  clear_media_info(&parsed);
  if (result != 0)
    clear_media_info(result);
  if (sector == 0 || sector[510] != 0x55 || sector[511] != 0xaa)
    return 0;
  if (bytes_equal(sector,
                  "\xeb\x76\x90"
                  "EXFAT   ",
                  11)) {
    valid = sector_looks_like_exfat(sector, &parsed);
  } else if (sector[0] == 0xeb || sector[0] == 0xe9 || sector[0] == 0xe8) {
    valid = sector_looks_like_classic_fat(sector, &parsed);
  }
  if (valid && result != 0)
    *result = parsed;
  return valid;
}

int fatso_sector_is_fat(const uint8_t *sector) {
  return fatso_classify_sector(sector, 0);
}

int fatso_build_logical_geometry(const struct FatsoMediaInfo *media,
                                 uint32_t physical_sector_size,
                                 uint32_t physical_total_sectors,
                                 struct FatsoLogicalGeometry *result) {
  uint32_t cylinder_sectors;

  if (result == 0)
    return 0;
  clear_logical_geometry(result);
  if (media == 0 || media->total_sectors == 0 ||
      media->total_sectors > FATSO_CLASSIC_MAX_SECTORS ||
      physical_sector_size != FATSO_CLASSIFY_SECTOR_SIZE ||
      physical_total_sectors < media->total_sectors) {
    return 0;
  }

  result->sector_size = FATSO_CLASSIFY_SECTOR_SIZE;
  result->total_sectors = media->total_sectors;
  if (media->has_chs && media->heads != 0 && media->sectors_per_track != 0) {
    cylinder_sectors = media->heads * media->sectors_per_track;
    if (cylinder_sectors != 0 &&
        divide_exact_u32(media->total_sectors, cylinder_sectors,
                         &result->cylinders)) {
      result->heads = media->heads;
      result->track_sectors = media->sectors_per_track;
      result->cylinder_sectors = cylinder_sectors;
      return 1;
    }
  }

  result->heads = 1;
  result->track_sectors = 1;
  result->cylinder_sectors = 1;
  result->cylinders = media->total_sectors;
  return 1;
}

int fatso_logical_byte_range_valid(uint32_t total_sectors, uint32_t offset,
                                   uint32_t length) {
  uint32_t last;

  if (length == 0)
    return 1;
  if (total_sectors == 0 || length - 1 > UINT32_MAX - offset)
    return 0;
  last = offset + length - 1;
  return (last / FATSO_CLASSIFY_SECTOR_SIZE) < total_sectors;
}
