/* Native synthetic overflow regression tests for fatso I/O arithmetic. */
#include <stdint.h>
#include <stdio.h>

#include "io_limits.h"

static int failures;

static void check(int condition, const char *name) {
  if (condition) {
    printf("PASS %s\n", name);
  } else {
    printf("FAIL %s\n", name);
    failures++;
  }
}

static void test_u32_arithmetic(void) {
  uint32_t value = 0;

  check(fatso_u32_add(0, 0, &value) && value == 0, "u32 add zero");
  check(fatso_u32_add(UINT32_MAX, 0, &value) && value == UINT32_MAX,
        "u32 add maximum");
  check(!fatso_u32_add(UINT32_MAX, 1, &value), "u32 add overflow");
  check(fatso_u32_mul(0x10000, 0xffff, &value) && value == 0xffff0000,
        "u32 multiply boundary");
  check(!fatso_u32_mul(0x10000, 0x10000, &value), "u32 multiply overflow");
}

static void test_mask_ranges(void) {
  check(fatso_mask_alignment(UINT32_MAX) == 1,
        "unrestricted mask has byte alignment");
  check(fatso_mask_alignment(0xfffffffeU) == 2,
        "even mask derives two-byte alignment");
  check(fatso_mask_alignment(0xfffffff8U) == 8,
        "mask derives eight-byte alignment");
  check(fatso_mask_range_valid(0x12345679U, 512, UINT32_MAX),
        "unrestricted mask accepts arbitrary range");
  check(fatso_mask_range_valid(0x1000, 512, 0xfffffffeU),
        "even mask accepts aligned range");
  check(!fatso_mask_range_valid(0x1001, 512, 0xfffffffeU),
        "even mask rejects odd start");
  check(fatso_mask_range_valid(0x00fffe00U, 512, 0x00fffffeU),
        "24-bit mask accepts final legal sector");
  check(!fatso_mask_range_valid(0x00fffe00U, 1024, 0x00fffffeU),
        "24-bit mask rejects crossing range");
  check(!fatso_mask_range_valid(0x0ff0, 32, 0xffffefffU),
        "non-contiguous mask rejects crossing forbidden bit");
  check(!fatso_mask_range_valid(UINT32_MAX - 255, 512, UINT32_MAX),
        "mask range rejects address overflow");
  check(!fatso_mask_range_valid(0, 0, UINT32_MAX),
        "mask range rejects zero length");
}

static void test_geometry(void) {
  struct FatsoGeometryValues geometry;

  check(fatso_calculate_geometry(128, 1, 1, 0, 0, &geometry) ==
                FATSO_GEOMETRY_UNKNOWN &&
            geometry.block_size == 512 && geometry.first_block == 0 &&
            geometry.block_count == 0,
        "whole-device geometry remains unknown");
  check(fatso_calculate_geometry(128, 2, 11, 3, 7, &geometry) ==
                FATSO_GEOMETRY_OK &&
            geometry.block_size == 512 && geometry.first_block == 66 &&
            geometry.block_count == 110,
        "ordinary DosEnvec geometry");
  check(fatso_calculate_geometry(128, 1, 1, 0, UINT32_MAX, &geometry) ==
            FATSO_GEOMETRY_TOO_LARGE,
        "full cylinder range rejects plus-one wrap");
  check(fatso_calculate_geometry(128, UINT32_MAX, 2, 1, 1, &geometry) ==
            FATSO_GEOMETRY_TOO_LARGE,
        "cylinder size overflow");
  check(fatso_calculate_geometry(128, 2, 1, UINT32_MAX, UINT32_MAX,
                                 &geometry) == FATSO_GEOMETRY_TOO_LARGE,
        "first block overflow");
  check(fatso_calculate_geometry(128, 0x80000000U, 1, 0, 1, &geometry) ==
            FATSO_GEOMETRY_TOO_LARGE,
        "block count overflow");

  check(fatso_validate_classic_geometry(0, 8388608, 512) == FATSO_GEOMETRY_OK,
        "classic geometry reaches final 32-bit byte");
  check(fatso_validate_classic_geometry(0, 8388609, 512) ==
            FATSO_GEOMETRY_TOO_LARGE,
        "classic geometry rejects sector beyond 32-bit byte offset");
  check(fatso_validate_classic_geometry(UINT32_MAX, 2, 1) ==
            FATSO_GEOMETRY_TOO_LARGE,
        "classic geometry rejects block addition overflow");
  check(fatso_validate_classic_geometry(0, 0, 512) == FATSO_GEOMETRY_INVALID,
        "classic geometry rejects empty media");
}

static void test_transfer_planning(void) {
  struct FatsoTransferChunk chunk;

  check(fatso_plan_transfer_chunk(0, 8388608, 512, 0, 8388607, 1, &chunk) &&
            chunk.sectors == 1 && chunk.bytes == 512 &&
            chunk.offset == 0xfffffe00U,
        "last classic sector transfer");
  check(!fatso_plan_transfer_chunk(0, 8388609, 512, 0, 8388608, 1, &chunk),
        "transfer rejects sector beyond classic offset");
  check(!fatso_plan_transfer_chunk(UINT32_MAX, 2, 512, 0, 1, 1, &chunk),
        "transfer rejects first-block addition overflow");
  check(fatso_plan_transfer_chunk(0, 1000, 512, 0x1fe00, 0, 1000, &chunk) &&
            chunk.sectors == 255 && chunk.bytes == 0x1fe00 && chunk.offset == 0,
        "MaxTransfer splits at 0x1fe00");
  check(fatso_plan_transfer_chunk(0, 10, 512, 511, 2, 2, &chunk) &&
            chunk.sectors == 1 && chunk.bytes == 512 && chunk.offset == 1024,
        "sub-sector MaxTransfer makes forward progress");
  check(fatso_plan_transfer_chunk(0, 10, 512, 513, 2, 2, &chunk) &&
            chunk.sectors == 1 && chunk.bytes == 512,
        "unaligned MaxTransfer rounds down to sectors");
  check(!fatso_plan_transfer_chunk(0, 10, 1024, 0, 0, 1, &chunk),
        "transfer rejects unsupported block size");
  check(!fatso_plan_transfer_chunk(0, 10, 512, 0, 9, 2, &chunk),
        "transfer rejects range beyond media");
  check(!fatso_plan_transfer_chunk(0, 10, 512, 0, 0, 0, &chunk),
        "transfer rejects zero count");
}

int main(void) {
  test_u32_arithmetic();
  test_mask_ranges();
  test_geometry();
  test_transfer_planning();
  if (failures != 0) {
    printf("OVERFLOW TESTS FAILED failures=%d\n", failures);
    return 1;
  }
  printf("ALL OVERFLOW TESTS PASSED\n");
  return 0;
}
