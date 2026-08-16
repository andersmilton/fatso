/*
 * Portable 32-bit geometry and classic block-I/O arithmetic for fatso.
 * SPDX-License-Identifier: MIT
 */
#include "io_limits.h"

int fatso_u32_add(uint32_t a, uint32_t b, uint32_t *result) {
  if (a > UINT32_MAX - b)
    return 0;
  if (result != 0)
    *result = a + b;
  return 1;
}

int fatso_u32_mul(uint32_t a, uint32_t b, uint32_t *result) {
  if (b != 0 && a > UINT32_MAX / b)
    return 0;
  if (result != 0)
    *result = a * b;
  return 1;
}

uint32_t fatso_mask_alignment(uint32_t mask) {
  uint32_t alignment = 1;

  while ((mask & alignment) == 0 && alignment <= (UINT32_MAX >> 1))
    alignment <<= 1;
  return alignment;
}

int fatso_mask_range_valid(uint32_t address, uint32_t length, uint32_t mask) {
  uint32_t alignment;
  uint32_t last;
  uint32_t address_mask;

  if (length == 0)
    return 0;
  alignment = fatso_mask_alignment(mask);
  if ((address & (alignment - 1)) != 0 ||
      !fatso_u32_add(address, length - 1, &last))
    return 0;
  address_mask = mask | (alignment - 1);
  if ((address & ~address_mask) != 0 || (last & ~address_mask) != 0)
    return 0;
  while (address_mask != UINT32_MAX) {
    uint32_t forbidden = (~address_mask) & (address_mask + 1);

    if ((address & forbidden) == 0 && last - address >= forbidden)
      return 0;
    address_mask |= forbidden;
  }
  return 1;
}

enum FatsoGeometryResult fatso_calculate_geometry(
    uint32_t size_block_longs, uint32_t surfaces, uint32_t blocks_per_track,
    uint32_t low_cyl, uint32_t high_cyl, struct FatsoGeometryValues *result) {
  uint32_t cylinder_size;
  uint32_t cylinders;

  if (result == 0)
    return FATSO_GEOMETRY_INVALID;
  result->block_size = FATSO_CLASSIC_IO_SECTOR_SIZE;
  result->first_block = 0;
  result->block_count = 0;

  if (size_block_longs != 0 &&
      !fatso_u32_mul(size_block_longs, sizeof(uint32_t), &result->block_size))
    return FATSO_GEOMETRY_TOO_LARGE;
  if (result->block_size == 0)
    result->block_size = FATSO_CLASSIC_IO_SECTOR_SIZE;

  if (low_cyl == 0 && high_cyl == 0)
    return FATSO_GEOMETRY_UNKNOWN;
  if (surfaces == 0 || blocks_per_track == 0 || high_cyl < low_cyl)
    return FATSO_GEOMETRY_INVALID;
  if (!fatso_u32_mul(surfaces, blocks_per_track, &cylinder_size))
    return FATSO_GEOMETRY_TOO_LARGE;
  if (!fatso_u32_mul(low_cyl, cylinder_size, &result->first_block))
    return FATSO_GEOMETRY_TOO_LARGE;
  if (!fatso_u32_add(high_cyl - low_cyl, 1, &cylinders))
    return FATSO_GEOMETRY_TOO_LARGE;
  if (!fatso_u32_mul(cylinders, cylinder_size, &result->block_count))
    return FATSO_GEOMETRY_TOO_LARGE;
  return FATSO_GEOMETRY_OK;
}

enum FatsoGeometryResult fatso_validate_mbr_geometry(uint32_t first_block,
                                                     uint32_t block_count,
                                                     uint32_t block_size) {
  if (block_count == 0 || block_size != FATSO_CLASSIC_IO_SECTOR_SIZE)
    return FATSO_GEOMETRY_INVALID;
  if (!fatso_u32_add(first_block, block_count - 1, 0))
    return FATSO_GEOMETRY_TOO_LARGE;
  return FATSO_GEOMETRY_OK;
}

enum FatsoGeometryResult fatso_validate_classic_geometry(uint32_t first_block,
                                                         uint32_t block_count,
                                                         uint32_t block_size) {
  uint32_t last_block;
  uint32_t last_offset;

  if (block_count == 0 || block_size == 0)
    return FATSO_GEOMETRY_INVALID;
  if (!fatso_u32_add(first_block, block_count - 1, &last_block) ||
      !fatso_u32_mul(last_block, block_size, &last_offset) ||
      !fatso_u32_add(last_offset, block_size - 1, 0))
    return FATSO_GEOMETRY_TOO_LARGE;
  return FATSO_GEOMETRY_OK;
}

int fatso_plan_transfer_chunk(uint32_t first_block, uint32_t block_count,
                              uint32_t block_size, uint32_t max_transfer,
                              uint32_t sector, uint32_t sectors_left,
                              struct FatsoTransferChunk *result) {
  uint32_t sectors;
  uint32_t block;

  if (result == 0 || block_size != FATSO_CLASSIC_IO_SECTOR_SIZE ||
      block_count == 0 || sectors_left == 0 || sector >= block_count ||
      sectors_left > block_count - sector)
    return 0;

  sectors = sectors_left;
  if (max_transfer != 0 && sectors > max_transfer / block_size) {
    sectors = max_transfer / block_size;
    if (sectors == 0)
      sectors = 1;
  }
  if (!fatso_u32_add(first_block, sector, &block) ||
      block > FATSO_CLASSIC_IO_MAX_SECTOR ||
      sectors - 1 > FATSO_CLASSIC_IO_MAX_SECTOR - block)
    return 0;

  result->sectors = sectors;
  if (!fatso_u32_mul(sectors, block_size, &result->bytes) ||
      !fatso_u32_mul(block, block_size, &result->offset))
    return 0;
  return 1;
}

int fatso_plan_transfer_chunk64(uint32_t first_block, uint32_t block_count,
                                uint32_t block_size, uint32_t max_transfer,
                                uint32_t sector, uint32_t sectors_left,
                                struct FatsoTransferChunk64 *result) {
  uint32_t sectors;
  uint32_t block;

  if (result == 0 || block_size != FATSO_CLASSIC_IO_SECTOR_SIZE ||
      block_count == 0 || sectors_left == 0 || sector >= block_count ||
      sectors_left > block_count - sector ||
      !fatso_u32_add(first_block, sector, &block) ||
      sectors_left - 1 > UINT32_MAX - block)
    return 0;

  sectors = sectors_left;
  if (max_transfer != 0 && sectors > max_transfer / block_size) {
    sectors = max_transfer / block_size;
    if (sectors == 0)
      sectors = 1;
  }

  result->requires_64 = block > FATSO_CLASSIC_IO_MAX_SECTOR;
  if (!result->requires_64) {
    uint32_t classic_sectors = FATSO_CLASSIC_IO_MAX_SECTOR - block + 1;
    if (sectors > classic_sectors)
      sectors = classic_sectors;
  }

  result->sectors = sectors;
  if (!fatso_u32_mul(sectors, block_size, &result->bytes))
    return 0;
  result->offset_low = block << 9;
  result->offset_high = block >> 23;
  return 1;
}

int fatso_should_retry_legacy_td64(int error_is_nocmd, int media_removable,
                                   int command_is_nsd_td64,
                                   int legacy_known_unsupported) {
  return error_is_nocmd && !media_removable && command_is_nsd_td64 &&
         !legacy_known_unsupported;
}
