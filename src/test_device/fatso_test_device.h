/* Test-only NSD64/ETD64 proxy ABI. Not part of the release device API. */
#ifndef FATSO_TEST_DEVICE_H
#define FATSO_TEST_DEVICE_H

#include <exec/types.h>

#define FATSO_TEST_DEVICE_NAME "fatso-test.device"
#define FATSO_TEST_BACKING_NAME "uaehf.device"
#define FATSO_TEST_BACKING_UNIT 3

#define FATSO_TEST_NSCMD_DEVICEQUERY 0x4000
#define FATSO_TEST_NSCMD_TD_READ64 0xc000
#define FATSO_TEST_NSCMD_TD_WRITE64 0xc001
#define FATSO_TEST_NSCMD_ETD_READ64 0xe000
#define FATSO_TEST_NSCMD_ETD_WRITE64 0xe001
#define FATSO_TEST_NSDEVTYPE_TRACKDISK 5

#define FATSO_TEST_CMD_CONFIG 0x7e00
#define FATSO_TEST_CMD_ARM 0x7e01
#define FATSO_TEST_CMD_STATUS 0x7e02
#define FATSO_TEST_CMD_BUMP 0x7e03
#define FATSO_TEST_CMD_RESET 0x7e04

#define FATSO_TEST_ABI_VERSION 1
#define FATSO_TEST_MODE_FIXED 0
#define FATSO_TEST_MODE_REMOVABLE_ETD64 1
#define FATSO_TEST_MODE_REMOVABLE_NO_ETD64 2
#define FATSO_TEST_INJECT_NONE 0
#define FATSO_TEST_INJECT_NOCMD 1
#define FATSO_TEST_INJECT_BUMP_GENERATION 2

struct FatsoTestConfig {
  ULONG version;
  ULONG size;
  ULONG mode;
};

struct FatsoTestArm {
  ULONG version;
  ULONG size;
  ULONG action;
  ULONG command;
  ULONG countdown;
};

struct FatsoTestStatus {
  ULONG version;
  ULONG size;
  ULONG mode;
  ULONG generation;
  ULONG backing_open;
  ULONG armed_action;
  ULONG armed_command;
  ULONG armed_countdown;
  ULONG last_command;
  ULONG last_forwarded_command;
  ULONG last_offset_low;
  ULONG last_offset_high;
  ULONG last_length;
  ULONG last_generation;
  LONG last_error;
  ULONG requests_total;
  ULONG nsd_read64_count;
  ULONG nsd_write64_count;
  ULONG etd_read64_count;
  ULONG etd_write64_count;
  ULONG legacy_read64_count;
  ULONG legacy_write64_count;
  ULONG injections_fired;
  ULONG backing_requests;
};

#endif
