/*
 * fatso.device media-family classifier.
 * SPDX-License-Identifier: MIT
 */
#ifndef FATSO_MEDIA_CLASSIFY_H
#define FATSO_MEDIA_CLASSIFY_H

#include <stdint.h>

#define FATSO_CLASSIFY_SECTOR_SIZE 512U
#define FATSO_CLASSIC_MAX_SECTORS 0x00800000UL

enum FatsoFilesystemType {
  FATSO_FS_UNKNOWN = 0,
  FATSO_FS_FAT12,
  FATSO_FS_FAT16,
  FATSO_FS_FAT32,
  FATSO_FS_EXFAT
};

struct FatsoMediaInfo {
  uint32_t total_sectors;
  uint32_t heads;
  uint32_t sectors_per_track;
  uint8_t has_chs;
  uint8_t type;
};

struct FatsoLogicalGeometry {
  uint32_t sector_size;
  uint32_t total_sectors;
  uint32_t cylinders;
  uint32_t cylinder_sectors;
  uint32_t heads;
  uint32_t track_sectors;
};

int fatso_classify_sector(const uint8_t *sector,
                          struct FatsoMediaInfo *result);
int fatso_sector_is_fat(const uint8_t *sector);
int fatso_build_logical_geometry(const struct FatsoMediaInfo *media,
                                 uint32_t physical_sector_size,
                                 uint32_t physical_total_sectors,
                                 struct FatsoLogicalGeometry *result);
int fatso_logical_byte_range_valid(uint32_t total_sectors, uint32_t offset,
                                   uint32_t length);

#endif
