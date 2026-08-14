/*
 * Public control interface for the experimental fatso.device proof.
 * SPDX-License-Identifier: MIT
 */
#ifndef FATSO_DEVICE_H
#define FATSO_DEVICE_H

#include <exec/io.h>
#include <exec/types.h>

#define FATSO_DEVICE_NAME "fatso.device"
#define FATSO_FAT_UNIT 0
#define FATSO_NATIVE_UNIT 1

#define FATSO_CMD_INSTALL_HOOK 0x7f00
#define FATSO_CMD_HOOK_STATUS 0x7f01

#define FATSO_HOOK_STATUS_VERSION 1
#define FATSO_HOOKF_READY (1UL << 0)
#define FATSO_HOOKF_INSTALLED (1UL << 1)
#define FATSO_HOOKF_FAILED (1UL << 2)
#define FATSO_HOOKF_MEDIA_VALID (1UL << 3)
#define FATSO_HOOKF_MEDIA_DIRTY (1UL << 4)

#define FATSO_MEDIA_STATUS_UNKNOWN 0
#define FATSO_MEDIA_STATUS_ABSENT 1
#define FATSO_MEDIA_STATUS_FAT 2
#define FATSO_MEDIA_STATUS_NATIVE 3

struct FatsoHookStatus {
  ULONG version;
  ULONG size;
  ULONG flags;
  ULONG media_class;
  ULONG physical_change;
  ULONG native_change;
};

#endif
