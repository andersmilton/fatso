/*
 * Public control interface for the experimental fatso.device proof.
 * SPDX-License-Identifier: MIT
 */
#ifndef FATSO_DEVICE_H
#define FATSO_DEVICE_H

#include <exec/io.h>
#include <exec/types.h>

#define FATSO_DEVICE_NAME "fatso.device"

#define FATSO_DRIVE_COUNT 4
#define FATSO_PUBLIC_UNIT_COUNT 8
#define FATSO_FAT_UNIT_FIRST 0
#define FATSO_FAT_UNIT_LAST 3
#define FATSO_NATIVE_UNIT_FIRST 4
#define FATSO_NATIVE_UNIT_LAST 7

#define FATSO_FAT_UNIT FATSO_FAT_UNIT_FIRST
#define FATSO_NATIVE_UNIT FATSO_NATIVE_UNIT_FIRST

#define FATSO_CMD_INSTALL_HOOK 0x7f00
#define FATSO_CMD_HOOK_STATUS 0x7f01
#define FATSO_CMD_CAUSE_TRACE 0x7f02

#define FATSO_HOOK_STATUS_VERSION 2
#define FATSO_HOOKF_READY (1UL << 0)
#define FATSO_HOOKF_INSTALLED (1UL << 1)
#define FATSO_HOOKF_FAILED (1UL << 2)
#define FATSO_HOOKF_MEDIA_VALID (1UL << 3)
#define FATSO_HOOKF_MEDIA_DIRTY (1UL << 4)
#define FATSO_HOOKF_CAUSE_HOOK (1UL << 5)
#define FATSO_HOOKF_NATIVE_TARGET (1UL << 6)
#define FATSO_HOOKF_NATIVE_PENDING (1UL << 7)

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
  APTR native_interrupt;
};

#define FATSO_CAUSE_TRACE_VERSION 1
#define FATSO_CAUSE_TRACE_MAX 16
#define FATSO_CAUSEF_NATIVE_CANDIDATE (1U << 0)
#define FATSO_CAUSEF_SUPPRESSED (1U << 1)
#define FATSO_CAUSEF_PHYSICAL_MONITOR (1U << 2)
#define FATSO_CAUSEF_GATED (1U << 3)
#define FATSO_CAUSEF_GATE_FAILED (1U << 4)
#define FATSO_CAUSEF_PROVISIONAL (1U << 5)

struct FatsoCauseTraceEntry {
  APTR interrupt;
  APTR code;
  APTR data;
  APTR name;
  APTR caller;
  ULONG physical_change;
  ULONG published_change;
  ULONG transition_serial;
  BYTE priority;
  UBYTE node_type;
  UBYTE flags;
  UBYTE reserved;
};

struct FatsoCauseTrace {
  ULONG version;
  ULONG size;
  ULONG total;
  ULONG count;
  struct FatsoCauseTraceEntry entries[FATSO_CAUSE_TRACE_MAX];
};

struct FatsoCauseTraceRead {
  ULONG version;
  ULONG size;
  ULONG index;
  ULONG total;
  ULONG count;
  struct FatsoCauseTraceEntry entry;
};

#endif
