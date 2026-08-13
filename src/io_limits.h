/*
 * Portable 32-bit geometry and classic block-I/O arithmetic for fatso.
 * SPDX-License-Identifier: MIT
 */
#ifndef FATSO_IO_LIMITS_H
#define FATSO_IO_LIMITS_H

#include <stdint.h>

#define FATSO_CLASSIC_IO_MAX_OFFSET UINT32_MAX
#define FATSO_CLASSIC_IO_SECTOR_SIZE 512U
#define FATSO_CLASSIC_IO_MAX_SECTOR                                         \
  (FATSO_CLASSIC_IO_MAX_OFFSET / FATSO_CLASSIC_IO_SECTOR_SIZE)

struct FatsoGeometryValues {
  uint32_t block_size;
  uint32_t first_block;
  uint32_t block_count;
};

struct FatsoTransferChunk {
  uint32_t sectors;
  uint32_t bytes;
  uint32_t offset;
};

enum FatsoGeometryResult {
  FATSO_GEOMETRY_OK = 0,
  FATSO_GEOMETRY_UNKNOWN,
  FATSO_GEOMETRY_INVALID,
  FATSO_GEOMETRY_TOO_LARGE
};

int fatso_u32_add(uint32_t a, uint32_t b, uint32_t *result);
int fatso_u32_mul(uint32_t a, uint32_t b, uint32_t *result);
uint32_t fatso_mask_alignment(uint32_t mask);
int fatso_mask_range_valid(uint32_t address, uint32_t length, uint32_t mask);

enum FatsoGeometryResult fatso_calculate_geometry(
    uint32_t size_block_longs, uint32_t surfaces,
    uint32_t blocks_per_track, uint32_t low_cyl, uint32_t high_cyl,
    struct FatsoGeometryValues *result);

enum FatsoGeometryResult fatso_validate_classic_geometry(
    uint32_t first_block, uint32_t block_count, uint32_t block_size);

int fatso_plan_transfer_chunk(uint32_t first_block, uint32_t block_count,
                              uint32_t block_size, uint32_t max_transfer,
                              uint32_t sector, uint32_t sectors_left,
                              struct FatsoTransferChunk *result);

#endif /* FATSO_IO_LIMITS_H */
