/*
 * fatso.device - experimental trackdisk routing device.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Logical unit 0 exposes FAT/exFAT media and logical unit 1 exposes all other
 * media as the native/fallback view. Forwarded requests run in a dedicated
 * worker task so BeginIO never waits on the physical device.
 *
 * This proof deliberately keeps that worker and the backing device open until
 * reboot; production shutdown and expunge handling are not implemented yet.
 */

#include <devices/trackdisk.h>
#include <exec/devices.h>
#include <exec/errors.h>
#include <exec/interrupts.h>
#include <exec/io.h>
#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/resident.h>
#include <exec/tasks.h>
#include <exec/types.h>
#include <proto/alib.h>
#include <proto/exec.h>

#include "device/fatso_device.h"
#include "device/fatso_media_classify.h"
#include "version.h"

#define FATSO_DEVICE_VERSION 0
#define FATSO_DEVICE_REVISION 6
#define FATSO_PHYSICAL_DEVICE "trackdisk.device"
#define FATSO_PHYSICAL_UNIT 0
#define FATSO_UNIT_COUNT 2
#define FATSO_SECTOR_SIZE 512
#define FATSO_CLASSIFY_ATTEMPTS 3
#define FATSO_WORKER_STACK 8192
#define FATSO_WORKER_PRIORITY 20
#define FATSO_WORK_SIGNAL SIGF_SINGLE
#define FATSO_LVO_CAUSE (-180)

struct ExecBase *SysBase;

enum FatsoMediaClass {
  FATSO_MEDIA_UNKNOWN = 0,
  FATSO_MEDIA_ABSENT,
  FATSO_MEDIA_FAT,
  FATSO_MEDIA_NATIVE
};

struct FatsoLogicalUnit {
  struct Unit unit;
  struct List change_waiters;
  ULONG change_number;
  UBYTE number;
};

typedef void (*FatsoDeviceIOVector)(struct IORequest *__asm("a1"),
                                    struct Device *__asm("a6"));
typedef void (*FatsoCauseVector)(const struct Interrupt *__asm("a1"),
                                 struct ExecBase *__asm("a6"));

struct FatsoProxy {
  struct List pending;
  struct List hook_pending;
  struct Task *worker;
  struct MsgPort *backing_port;
  struct IOStdReq *backing;
  struct MsgPort *change_port;
  struct IOStdReq *change_request;
  struct Interrupt change_interrupt;
  struct IORequest *active_outer;
  struct IORequest *active_hook;
  struct Device *physical_device;
  struct Unit *physical_unit;
  FatsoDeviceIOVector original_begin_io;
  FatsoDeviceIOVector original_abort_io;
  FatsoCauseVector original_cause;
  const struct Interrupt *native_change_interrupt;
  const struct Interrupt *pending_native_interrupt;
  const struct Interrupt *candidate_native_interrupt;
  APTR candidate_native_caller;
  struct FatsoCauseTrace cause_trace;
  UBYTE *sector;
  ULONG physical_change;
  ULONG cause_window_change;
  volatile ULONG transition_serial;
  ULONG published_serial;
  enum FatsoMediaClass media_class;
  BYTE starting;
  BYTE failed;
  BYTE backing_open;
  BYTE change_backing_open;
  BYTE change_active;
  BYTE change_failed;
  BYTE change_ready;
  BYTE hook_installed;
  BYTE cause_hook_installed;
  BYTE cause_window_monitor_seen;
  BYTE hook_failed;
  BYTE media_valid;
  volatile BYTE media_dirty;
};

struct FatsoDeviceBase {
  struct Device device;
  BPTR seg_list;
  struct FatsoProxy proxy;
  struct FatsoLogicalUnit logical[FATSO_UNIT_COUNT];
};

struct FatsoInitTable {
  ULONG size;
  APTR function_table;
  APTR data_table;
  APTR init_routine;
};

union FatsoInterruptCode {
  ULONG (*typed)(struct FatsoDeviceBase *base);
  void (*exec)(void);
};

static struct FatsoDeviceBase *worker_device;
static struct FatsoDeviceBase *hook_device;

static struct FatsoDeviceBase *__attribute__((noinline, used))
device_init(register struct FatsoDeviceBase *base __asm("d0"),
            register BPTR seg_list __asm("a0"),
            register struct ExecBase *exec_base __asm("a6"));
static LONG __attribute__((noinline, used))
device_open(register struct IORequest *io __asm("a1"),
            register ULONG unit_number __asm("d0"),
            register ULONG flags __asm("d1"),
            register struct FatsoDeviceBase *base __asm("a6"));
static BPTR __attribute__((noinline, used))
device_close(register struct IORequest *io __asm("a1"),
             register struct FatsoDeviceBase *base __asm("a6"));
static BPTR __attribute__((noinline, used))
device_expunge(register struct FatsoDeviceBase *base __asm("a6"));
static ULONG __attribute__((noinline, used)) device_reserved(void);
static void __attribute__((noinline, used))
device_begin_io(register struct IORequest *io __asm("a1"),
                register struct FatsoDeviceBase *base __asm("a6"));
static void __attribute__((noinline, used))
device_abort_io(register struct IORequest *io __asm("a1"),
                register struct FatsoDeviceBase *base __asm("a6"));
static void __attribute__((noinline, used)) device_worker(void);
static void __attribute__((noinline, used))
trackdisk_begin_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6"));
static void __attribute__((noinline, used))
trackdisk_abort_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6"));
static void __attribute__((noinline, used))
exec_cause_hook(register const struct Interrupt *interrupt __asm("a1"),
                register struct ExecBase *exec_base __asm("a6"));

static const char device_id[] =
    "$VER: fatso.device 0.3 (14.08.2026) fatso " FATSO_VERSION;

static const APTR device_vectors[]
    __attribute__((used)) = {(APTR)device_open,
                             (APTR)device_close,
                             (APTR)device_expunge,
                             (APTR)device_reserved,
                             (APTR)device_begin_io,
                             (APTR)device_abort_io,
                             (APTR)-1};

static const struct FatsoInitTable device_init_table
    __attribute__((used)) = {sizeof(struct FatsoDeviceBase),
                             (APTR)device_vectors, NULL, (APTR)device_init};

const struct Resident fatso_device_resident
    __attribute__((used, section(".text.resident"))) = {
        RTC_MATCHWORD,
        (struct Resident *)&fatso_device_resident,
        (APTR)(&fatso_device_resident + 1),
        RTF_AUTOINIT | RTF_AFTERDOS,
        FATSO_DEVICE_VERSION,
        NT_DEVICE,
        0,
        (char *)FATSO_DEVICE_NAME,
        (char *)device_id,
        (APTR)&device_init_table};

static void finish_immediate(struct IORequest *io) {
  if (!(io->io_Flags & IOF_QUICK))
    ReplyMsg(&io->io_Message);
}

static int command_is_extended(UWORD command) {
  switch (command) {
  case ETD_READ:
  case ETD_CLEAR:
  case ETD_MOTOR:
  case ETD_SEEK:
  case ETD_UPDATE:
  case ETD_WRITE:
#ifdef ETD_FORMAT
  case ETD_FORMAT:
#endif
#ifdef ETD_RAWREAD
  case ETD_RAWREAD:
#endif
#ifdef ETD_RAWWRITE
  case ETD_RAWWRITE:
#endif
    return TRUE;
  default:
    return FALSE;
  }
}

static int command_is_forwarded(UWORD command) {
  switch (command) {
  case CMD_READ:
  case ETD_READ:
  case CMD_CLEAR:
  case ETD_CLEAR:
  case ETD_UPDATE:
  case TD_GETDRIVETYPE:
  case TD_GETGEOMETRY:
  case TD_GETNUMTRACKS:
  case TD_MOTOR:
  case ETD_MOTOR:
  case TD_SEEK:
  case ETD_SEEK:
    return TRUE;
  default:
    return FALSE;
  }
}

static int command_requires_visible_media(UWORD command) {
  switch (command) {
  case CMD_READ:
  case ETD_READ:
  case ETD_UPDATE:
  case TD_MOTOR:
  case ETD_MOTOR:
  case TD_SEEK:
  case ETD_SEEK:
    return TRUE;
  default:
    return FALSE;
  }
}

static int hook_command_is_direct(UWORD command) {
  switch (command) {
  case CMD_RESET:
  case CMD_STOP:
  case CMD_START:
  case TD_REMOVE:
  case TD_ADDCHANGEINT:
  case TD_REMCHANGEINT:
    return TRUE;
  default:
    return FALSE;
  }
}

static int hook_command_is_supported(UWORD command) {
  switch (command) {
  case CMD_READ:
  case CMD_WRITE:
  case CMD_UPDATE:
  case CMD_CLEAR:
  case TD_MOTOR:
  case TD_SEEK:
  case TD_FORMAT:
  case TD_CHANGENUM:
  case TD_CHANGESTATE:
  case TD_PROTSTATUS:
  case TD_RAWREAD:
  case TD_RAWWRITE:
  case TD_GETDRIVETYPE:
  case TD_GETNUMTRACKS:
  case TD_GETGEOMETRY:
  case TD_EJECT:
  case ETD_READ:
  case ETD_WRITE:
  case ETD_UPDATE:
  case ETD_CLEAR:
  case ETD_MOTOR:
  case ETD_SEEK:
  case ETD_FORMAT:
  case ETD_RAWREAD:
  case ETD_RAWWRITE:
    return TRUE;
  default:
    return FALSE;
  }
}

static int hook_command_requires_visible_media(UWORD command) {
  switch (command) {
  case CMD_READ:
  case CMD_WRITE:
  case CMD_UPDATE:
  case TD_SEEK:
  case TD_FORMAT:
  case TD_RAWREAD:
  case TD_RAWWRITE:
  case ETD_READ:
  case ETD_WRITE:
  case ETD_UPDATE:
  case ETD_SEEK:
  case ETD_FORMAT:
  case ETD_RAWREAD:
  case ETD_RAWWRITE:
    return TRUE;
  case TD_MOTOR:
  case ETD_MOTOR:
    return TRUE;
  default:
    return FALSE;
  }
}

static UWORD hook_physical_command(UWORD command) {
  switch (command) {
  case CMD_READ:
    return ETD_READ;
  case CMD_WRITE:
    return ETD_WRITE;
  case CMD_UPDATE:
    return ETD_UPDATE;
  case CMD_CLEAR:
    return ETD_CLEAR;
  case TD_MOTOR:
    return ETD_MOTOR;
  case TD_SEEK:
    return ETD_SEEK;
  case TD_FORMAT:
    return ETD_FORMAT;
  case TD_RAWREAD:
    return ETD_RAWREAD;
  case TD_RAWWRITE:
    return ETD_RAWWRITE;
  default:
    return command;
  }
}

static int same_name(const char *left, const char *right) {
  if (left == NULL || right == NULL)
    return FALSE;
  while (*left != '\0' && *right != '\0') {
    if (*left++ != *right++)
      return FALSE;
  }
  return *left == '\0' && *right == '\0';
}

static void clear_bytes(UBYTE *bytes, ULONG length) {
  ULONG index;

  for (index = 0; index < length; index++)
    bytes[index] = 0;
}

static struct FatsoLogicalUnit *logical_from_io(struct FatsoDeviceBase *base,
                                                struct IORequest *io) {
  struct FatsoLogicalUnit *logical = (struct FatsoLogicalUnit *)io->io_Unit;

  if (logical == &base->logical[FATSO_FAT_UNIT] ||
      logical == &base->logical[FATSO_NATIVE_UNIT]) {
    return logical;
  }
  return NULL;
}

static int logical_media_visible(const struct FatsoLogicalUnit *logical,
                                 enum FatsoMediaClass media_class) {
  if (logical->number == FATSO_FAT_UNIT)
    return media_class == FATSO_MEDIA_FAT;
  return media_class == FATSO_MEDIA_NATIVE;
}

static void bump_logical_epochs(struct FatsoDeviceBase *base) {
  ULONG index;

  for (index = 0; index < FATSO_UNIT_COUNT; index++) {
    base->logical[index].change_number++;
    if (base->logical[index].change_number == 0)
      base->logical[index].change_number++;
  }
}

static int remove_change_waiter(struct FatsoLogicalUnit *logical,
                                struct IORequest *io) {
  struct Node *node;

  for (node = logical->change_waiters.lh_Head; node->ln_Succ != NULL;
       node = node->ln_Succ) {
    if (node == &io->io_Message.mn_Node) {
      Remove(node);
      return TRUE;
    }
  }
  return FALSE;
}

static void fail_change_waiters(struct FatsoDeviceBase *base, BYTE error) {
  ULONG unit;

  for (unit = 0; unit < FATSO_UNIT_COUNT; unit++) {
    struct IORequest *io;

    for (;;) {
      Disable();
      io = (struct IORequest *)RemHead(&base->logical[unit].change_waiters);
      Enable();
      if (io == NULL)
        break;
      io->io_Error = error;
      ReplyMsg(&io->io_Message);
    }
  }
}

static void cause_change_waiters(struct FatsoDeviceBase *base) {
  ULONG unit;

  for (unit = 0; unit < FATSO_UNIT_COUNT; unit++) {
    struct Node *node;

    for (node = base->logical[unit].change_waiters.lh_Head;
         node->ln_Succ != NULL; node = node->ln_Succ) {
      struct IOStdReq *io = (struct IOStdReq *)node;
      struct Interrupt *interrupt = (struct Interrupt *)io->io_Data;

      if (interrupt != NULL)
        Cause(interrupt);
    }
  }
}

static ULONG __attribute__((noinline, used))
device_change_interrupt(register struct FatsoDeviceBase *base __asm("a1")) {
  struct FatsoProxy *proxy = &base->proxy;

  proxy->media_dirty = TRUE;
  proxy->transition_serial++;
  bump_logical_epochs(base);
  if (proxy->worker != NULL)
    Signal(proxy->worker, FATSO_WORK_SIGNAL);
  cause_change_waiters(base);
  return 0;
}

static void register_change_waiter(struct FatsoDeviceBase *base,
                                   struct FatsoLogicalUnit *logical,
                                   struct IORequest *io) {
  struct FatsoProxy *proxy = &base->proxy;
  struct IOStdReq *request = (struct IOStdReq *)io;
  int failed;

  if (request->io_Data == NULL ||
      request->io_Length < sizeof(struct Interrupt)) {
    io->io_Error = IOERR_BADLENGTH;
    finish_immediate(io);
    return;
  }

  io->io_Flags &= ~IOF_QUICK;
  Disable();
  failed = proxy->failed || proxy->change_failed;
  if (!failed)
    AddTail(&logical->change_waiters, &io->io_Message.mn_Node);
  Enable();
  if (failed) {
    io->io_Error = IOERR_NOCMD;
    ReplyMsg(&io->io_Message);
  }
}

static void unregister_change_waiter(struct FatsoLogicalUnit *logical,
                                     struct IORequest *io) {
  int removed;

  Disable();
  removed = remove_change_waiter(logical, io);
  Enable();
  io->io_Error = removed ? 0 : IOERR_NOCMD;
  finish_immediate(io);
}

static LONG physical_command(struct FatsoProxy *proxy, UWORD command, APTR data,
                             ULONG length, ULONG offset) {
  struct IOStdReq *inner = proxy->backing;

  inner->io_Command = command;
  inner->io_Flags = 0;
  inner->io_Error = 0;
  inner->io_Actual = 0;
  inner->io_Length = length;
  inner->io_Data = data;
  inner->io_Offset = offset;
  DoIO((struct IORequest *)inner);
  return inner->io_Error;
}

static LONG query_physical_value(struct FatsoProxy *proxy, UWORD command,
                                 ULONG *value) {
  LONG error = physical_command(proxy, command, NULL, 0, 0);

  if (error == 0)
    *value = proxy->backing->io_Actual;
  return error;
}

static void discard_inactive_change_monitor(struct FatsoProxy *proxy) {
  if (proxy->change_backing_open) {
    CloseDevice((struct IORequest *)proxy->change_request);
    proxy->change_backing_open = FALSE;
  }
  if (proxy->change_request != NULL) {
    DeleteIORequest((struct IORequest *)proxy->change_request);
    proxy->change_request = NULL;
  }
  if (proxy->change_port != NULL) {
    DeleteMsgPort(proxy->change_port);
    proxy->change_port = NULL;
  }
}

static void setup_physical_change_monitor(struct FatsoDeviceBase *base) {
  struct FatsoProxy *proxy = &base->proxy;
  union FatsoInterruptCode code;
  ULONG ignored;

  proxy->change_port = CreateMsgPort();
  if (proxy->change_port != NULL) {
    proxy->change_request = (struct IOStdReq *)CreateIORequest(
        proxy->change_port, sizeof(struct IOExtTD));
  }
  if (proxy->change_request != NULL &&
      OpenDevice((CONST_STRPTR)FATSO_PHYSICAL_DEVICE, FATSO_PHYSICAL_UNIT,
                 (struct IORequest *)proxy->change_request, 0) == 0) {
    proxy->change_backing_open = TRUE;
  }
  if (!proxy->change_backing_open)
    goto failed;

  proxy->change_interrupt.is_Node.ln_Type = NT_INTERRUPT;
  proxy->change_interrupt.is_Node.ln_Pri = 32;
  proxy->change_interrupt.is_Node.ln_Name = (char *)"fatso.device change";
  proxy->change_interrupt.is_Data = base;
  code.typed = device_change_interrupt;
  proxy->change_interrupt.is_Code = code.exec;

  proxy->change_request->io_Command = TD_ADDCHANGEINT;
  proxy->change_request->io_Flags = 0;
  proxy->change_request->io_Error = 0;
  proxy->change_request->io_Actual = 0;
  proxy->change_request->io_Data = &proxy->change_interrupt;
  proxy->change_request->io_Length = sizeof(proxy->change_interrupt);
  proxy->change_request->io_Offset = 0;
  proxy->change_active = TRUE;
  SendIO((struct IORequest *)proxy->change_request);

  /* A completed command on the same physical unit is a barrier proving that
     trackdisk has processed the persistent registration. */
  query_physical_value(proxy, TD_CHANGESTATE, &ignored);
  if (CheckIO((struct IORequest *)proxy->change_request) == NULL) {
    proxy->change_ready = TRUE;
    return;
  }

  WaitIO((struct IORequest *)proxy->change_request);
  proxy->change_active = FALSE;

failed:
  discard_inactive_change_monitor(proxy);
  proxy->change_failed = TRUE;
  fail_change_waiters(base, IOERR_NOCMD);
}

static LONG read_classification_sector(struct FatsoProxy *proxy) {
  LONG error = TDERR_NotSpecified;
  int attempt;

  for (attempt = 0; attempt < FATSO_CLASSIFY_ATTEMPTS; attempt++) {
    clear_bytes(proxy->sector, FATSO_SECTOR_SIZE);
    error =
        physical_command(proxy, CMD_READ, proxy->sector, FATSO_SECTOR_SIZE, 0);
    if (error == 0 && proxy->backing->io_Actual == FATSO_SECTOR_SIZE)
      return 0;
    if (error == 0)
      error = TDERR_TooFewSecs;
  }
  return error;
}

static LONG refresh_media(struct FatsoDeviceBase *base) {
  struct FatsoProxy *proxy = &base->proxy;
  ULONG first_change;
  ULONG second_change;
  ULONG observed_serial;
  ULONG absent;
  enum FatsoMediaClass media_class;
  LONG error;
  int attempt;

  for (attempt = 0; attempt < FATSO_CLASSIFY_ATTEMPTS; attempt++) {
    observed_serial = proxy->transition_serial;
    error = query_physical_value(proxy, TD_CHANGENUM, &first_change);
    if (error != 0)
      goto failed;
    if (proxy->media_valid && !proxy->media_dirty &&
        first_change == proxy->physical_change) {
      return 0;
    }

    error = query_physical_value(proxy, TD_CHANGESTATE, &absent);
    if (error != 0)
      goto failed;
    if (absent != 0) {
      media_class = FATSO_MEDIA_ABSENT;
    } else {
      error = read_classification_sector(proxy);
      if (error != 0)
        goto failed;
      media_class = fatso_sector_is_fat(proxy->sector) ? FATSO_MEDIA_FAT
                                                       : FATSO_MEDIA_NATIVE;
    }

    error = query_physical_value(proxy, TD_CHANGENUM, &second_change);
    if (error != 0)
      goto failed;
    if (first_change != second_change)
      continue;

    Disable();
    if (proxy->transition_serial != observed_serial) {
      Enable();
      continue;
    }
    {
      const struct Interrupt *deferred_native = NULL;
      int native_was_visible =
          proxy->media_valid && proxy->media_class == FATSO_MEDIA_NATIVE;
      int physical_changed =
          !proxy->media_valid || proxy->physical_change != second_change;
      int notify = proxy->media_dirty ||
                   proxy->published_serial != observed_serial ||
                   physical_changed;

      /* The physical callback already advances logical epochs. Lazy changes
         without a callback, plus initial classification, advance them here.
       */
      if (physical_changed && proxy->published_serial == observed_serial)
        bump_logical_epochs(base);
      proxy->physical_change = second_change;
      proxy->media_class = media_class;
      proxy->media_valid = TRUE;
      proxy->published_serial = observed_serial;
      proxy->media_dirty = FALSE;
      if (proxy->pending_native_interrupt != NULL) {
        if (native_was_visible || media_class == FATSO_MEDIA_NATIVE)
          deferred_native = proxy->pending_native_interrupt;
        proxy->pending_native_interrupt = NULL;
      }
      if (deferred_native != NULL && proxy->original_cause != NULL)
        proxy->original_cause(deferred_native, SysBase);
      if (notify)
        cause_change_waiters(base);
      Enable();
      return 0;
    }
  }

  error = TDERR_DiskChanged;

failed:
  proxy->media_dirty = TRUE;
  Disable();
  if (proxy->pending_native_interrupt != NULL && proxy->original_cause != NULL)
    proxy->original_cause(proxy->pending_native_interrupt, SysBase);
  proxy->pending_native_interrupt = NULL;
  Enable();
  return error;
}

static void forward_command(struct FatsoDeviceBase *base,
                            struct FatsoLogicalUnit *logical,
                            struct IOStdReq *outer) {
  struct FatsoProxy *proxy = &base->proxy;
  struct IOStdReq *inner = proxy->backing;

  inner->io_Command =
      outer->io_Command == CMD_READ ? ETD_READ : outer->io_Command;
  inner->io_Flags = 0;
  inner->io_Error = 0;
  inner->io_Actual = 0;
  inner->io_Length = outer->io_Length;
  inner->io_Data = outer->io_Data;
  inner->io_Offset = outer->io_Offset;

  if (outer->io_Command == CMD_READ) {
    struct IOExtTD *inner_ext = (struct IOExtTD *)inner;

    inner_ext->iotd_Count = proxy->physical_change;
    inner_ext->iotd_SecLabel = NULL;
  } else if (command_is_extended(outer->io_Command)) {
    struct IOExtTD *outer_ext = (struct IOExtTD *)outer;
    struct IOExtTD *inner_ext = (struct IOExtTD *)inner;
    int motor_off = (outer->io_Command == ETD_MOTOR && outer->io_Length == 0);

    /* iotd_Count is the highest logical epoch the caller will accept. Epoch
       wrap is intentionally fail-closed by skipping zero; reaching the next
       wrap would require more than four billion physical media changes. */
    if (!motor_off && logical->change_number > outer_ext->iotd_Count) {
      outer->io_Error = TDERR_DiskChanged;
      outer->io_Actual = 0;
      return;
    }
    inner_ext->iotd_Count = proxy->physical_change;
    inner_ext->iotd_SecLabel = outer_ext->iotd_SecLabel;
  }

  DoIO((struct IORequest *)inner);
  outer->io_Error = inner->io_Error;
  outer->io_Actual = inner->io_Actual;
}

static void fill_hook_status(struct FatsoDeviceBase *base,
                             struct FatsoHookStatus *status) {
  struct FatsoProxy *proxy = &base->proxy;
  ULONG flags = 0;

  Disable();
  if (proxy->backing_open && proxy->change_ready)
    flags |= FATSO_HOOKF_READY;
  if (proxy->hook_installed)
    flags |= FATSO_HOOKF_INSTALLED;
  if (proxy->cause_hook_installed)
    flags |= FATSO_HOOKF_CAUSE_HOOK;
  if (proxy->native_change_interrupt != NULL)
    flags |= FATSO_HOOKF_NATIVE_TARGET;
  if (proxy->pending_native_interrupt != NULL)
    flags |= FATSO_HOOKF_NATIVE_PENDING;
  if (proxy->hook_failed)
    flags |= FATSO_HOOKF_FAILED;
  if (proxy->media_valid)
    flags |= FATSO_HOOKF_MEDIA_VALID;
  if (proxy->media_dirty)
    flags |= FATSO_HOOKF_MEDIA_DIRTY;

  status->version = FATSO_HOOK_STATUS_VERSION;
  status->size = sizeof(*status);
  status->flags = flags;
  status->media_class = proxy->media_class;
  status->physical_change = proxy->physical_change;
  status->native_change = base->logical[FATSO_NATIVE_UNIT].change_number;
  status->native_interrupt = (APTR)proxy->native_change_interrupt;
  Enable();
}

static int cause_callers_match(APTR candidate, APTR monitor) {
  ULONG left = (ULONG)candidate;
  ULONG right = (ULONG)monitor;
  ULONG distance = left < right ? right - left : left - right;

  return (left & 0xffff0000UL) == (right & 0xffff0000UL) && distance <= 256;
}

static void
exec_cause_hook(register const struct Interrupt *interrupt __asm("a1"),
                register struct ExecBase *exec_base __asm("a6")) {
  struct FatsoDeviceBase *base = hook_device;
  FatsoCauseVector original;
  int suppress = FALSE;

  if (base == NULL)
    return;
  original = base->proxy.original_cause;
  if (original == NULL)
    return;

  /* Experimental proof only: the NDK documents direct tdu_Counter access for
     stopped units. Amiberry keeps this atomic while running, but a documented
     transition gate is required before enabling this hook on real hardware. */
  if (base->proxy.physical_unit != NULL &&
      ((struct TDU_PublicUnit *)base->proxy.physical_unit)->tdu_Counter !=
          base->proxy.physical_change) {
    struct FatsoProxy *proxy = &base->proxy;
    struct FatsoCauseTrace *trace = &proxy->cause_trace;
    struct FatsoCauseTraceEntry *entry;
    const struct Interrupt *release_candidate = NULL;
    APTR caller = __builtin_return_address(0);
    ULONG physical_change;
    ULONG index;
    UBYTE trace_flags = 0;

    Disable();
    physical_change =
        ((struct TDU_PublicUnit *)proxy->physical_unit)->tdu_Counter;
    if (physical_change != proxy->physical_change) {
      if (proxy->cause_window_change != physical_change) {
        proxy->cause_window_change = physical_change;
        proxy->cause_window_monitor_seen = FALSE;
      }

      if (interrupt == &proxy->change_interrupt) {
        proxy->cause_window_monitor_seen = TRUE;
        trace_flags |= FATSO_CAUSEF_PHYSICAL_MONITOR;
        if (proxy->candidate_native_interrupt != NULL) {
          if (cause_callers_match(proxy->candidate_native_caller, caller)) {
            proxy->native_change_interrupt = proxy->candidate_native_interrupt;
            proxy->pending_native_interrupt = proxy->candidate_native_interrupt;
          } else {
            release_candidate = proxy->candidate_native_interrupt;
          }
          proxy->candidate_native_interrupt = NULL;
          proxy->candidate_native_caller = NULL;
        }
      } else if (interrupt == proxy->native_change_interrupt) {
        proxy->pending_native_interrupt = interrupt;
        suppress = TRUE;
        trace_flags |= FATSO_CAUSEF_NATIVE_CANDIDATE | FATSO_CAUSEF_SUPPRESSED;
      } else if (proxy->native_change_interrupt == NULL &&
                 proxy->candidate_native_interrupt == NULL &&
                 !proxy->cause_window_monitor_seen && interrupt != NULL &&
                 interrupt->is_Node.ln_Type == NT_INTERRUPT &&
                 interrupt->is_Node.ln_Pri == 0 &&
                 interrupt->is_Node.ln_Name == NULL) {
        /* Confirm the unnamed priority-zero candidate only when our known
           monitor follows from the same small trackdisk call site. A mismatch
           is released immediately and leaves routing fail-open. */
        proxy->candidate_native_interrupt = interrupt;
        proxy->candidate_native_caller = caller;
        suppress = TRUE;
        trace_flags |= FATSO_CAUSEF_NATIVE_CANDIDATE | FATSO_CAUSEF_SUPPRESSED;
      }

      index = trace->total & (FATSO_CAUSE_TRACE_MAX - 1);
      entry = &trace->entries[index];
      entry->interrupt = (APTR)interrupt;
      entry->code = interrupt != NULL ? (APTR)interrupt->is_Code : NULL;
      entry->data = interrupt != NULL ? interrupt->is_Data : NULL;
      entry->name = interrupt != NULL ? (APTR)interrupt->is_Node.ln_Name : NULL;
      entry->caller = caller;
      entry->physical_change = physical_change;
      entry->published_change = proxy->physical_change;
      entry->transition_serial = proxy->transition_serial;
      entry->priority = interrupt != NULL ? interrupt->is_Node.ln_Pri : 0;
      entry->node_type = interrupt != NULL ? interrupt->is_Node.ln_Type : 0;
      entry->flags = trace_flags;
      entry->reserved = 0;
      trace->total++;
      if (trace->count < FATSO_CAUSE_TRACE_MAX)
        trace->count++;
      if (release_candidate != NULL)
        original(release_candidate, exec_base);
    }
    Enable();
  }

  if (!suppress)
    original(interrupt, exec_base);
}

static void fill_cause_trace(struct FatsoDeviceBase *base,
                             struct FatsoCauseTraceRead *read) {
  struct FatsoCauseTrace *trace = &base->proxy.cause_trace;
  struct FatsoCauseTraceEntry *source = NULL;
  ULONG requested = read->index;
  ULONG count;
  ULONG start;

  Disable();
  count = trace->count;
  start = (trace->total - count) & (FATSO_CAUSE_TRACE_MAX - 1);
  if (requested < count)
    source = &trace->entries[(start + requested) & (FATSO_CAUSE_TRACE_MAX - 1)];

  read->version = FATSO_CAUSE_TRACE_VERSION;
  read->size = sizeof(*read);
  read->index = requested;
  read->total = trace->total;
  read->count = count;
  if (source != NULL) {
    read->entry.interrupt = source->interrupt;
    read->entry.code = source->code;
    read->entry.data = source->data;
    read->entry.name = source->name;
    read->entry.caller = source->caller;
    read->entry.physical_change = source->physical_change;
    read->entry.published_change = source->published_change;
    read->entry.transition_serial = source->transition_serial;
    read->entry.priority = source->priority;
    read->entry.node_type = source->node_type;
    read->entry.flags = source->flags;
    read->entry.reserved = 0;
  }
  Enable();
}

static LONG install_trackdisk_hook(struct FatsoDeviceBase *base) {
  struct FatsoProxy *proxy = &base->proxy;
  FatsoDeviceIOVector old_begin;
  FatsoDeviceIOVector old_abort;
  FatsoCauseVector old_cause;
  LONG result = IOERR_OPENFAIL;

  if (proxy->hook_installed)
    return 0;
  if (!proxy->media_valid || proxy->media_dirty ||
      proxy->media_class != FATSO_MEDIA_ABSENT)
    return TDERR_DiskChanged;
  if (proxy->hook_failed || !proxy->backing_open || !proxy->change_ready ||
      proxy->backing == NULL || proxy->change_request == NULL ||
      proxy->backing->io_Device == NULL || proxy->backing->io_Unit == NULL ||
      proxy->change_request->io_Device != proxy->backing->io_Device ||
      proxy->change_request->io_Unit != proxy->backing->io_Unit ||
      !same_name(proxy->backing->io_Device->dd_Library.lib_Node.ln_Name,
                 FATSO_PHYSICAL_DEVICE)) {
    proxy->hook_failed = TRUE;
    return IOERR_OPENFAIL;
  }

  proxy->physical_device = proxy->backing->io_Device;
  proxy->physical_unit = proxy->backing->io_Unit;

  Forbid();
  Disable();
  /* Close the gap between the worker's classification and vector publication.
     A pending hardware insertion interrupt will run after publication and is
     therefore safe; an already-observed transition makes this attempt fail. */
  if (!proxy->media_valid || proxy->media_dirty ||
      proxy->media_class != FATSO_MEDIA_ABSENT) {
    result = TDERR_DiskChanged;
    goto finished;
  }

  /* Existing physical clients may have cached any value up to the current
     physical epoch. Start both virtual views strictly above every current
     epoch so no pre-hook ETD request can become valid for a later disk. */
  {
    ULONG next_epoch = proxy->physical_change;

    if (next_epoch < base->logical[FATSO_FAT_UNIT].change_number)
      next_epoch = base->logical[FATSO_FAT_UNIT].change_number;
    if (next_epoch < base->logical[FATSO_NATIVE_UNIT].change_number)
      next_epoch = base->logical[FATSO_NATIVE_UNIT].change_number;
    if (next_epoch == 0xffffffffUL) {
      proxy->hook_failed = TRUE;
      goto finished;
    }
    next_epoch++;
    base->logical[FATSO_FAT_UNIT].change_number = next_epoch;
    base->logical[FATSO_NATIVE_UNIT].change_number = next_epoch;
  }

  hook_device = base;
  old_begin = (FatsoDeviceIOVector)SetFunction(
      &proxy->physical_device->dd_Library, DEV_BEGINIO,
      (ULONG (*)())trackdisk_begin_io_hook);
  proxy->original_begin_io = old_begin;
  old_abort = (FatsoDeviceIOVector)SetFunction(
      &proxy->physical_device->dd_Library, DEV_ABORTIO,
      (ULONG (*)())trackdisk_abort_io_hook);
  proxy->original_abort_io = old_abort;
  old_cause = (FatsoCauseVector)SetFunction(
      (struct Library *)SysBase, FATSO_LVO_CAUSE, (ULONG (*)())exec_cause_hook);
  proxy->original_cause = old_cause;
  if (old_begin != NULL && old_abort != NULL && old_cause != NULL) {
    proxy->hook_installed = TRUE;
    proxy->cause_hook_installed = TRUE;
    result = 0;
  } else {
    SetFunction((struct Library *)SysBase, FATSO_LVO_CAUSE,
                (ULONG (*)())old_cause);
    SetFunction(&proxy->physical_device->dd_Library, DEV_ABORTIO,
                (ULONG (*)())old_abort);
    SetFunction(&proxy->physical_device->dd_Library, DEV_BEGINIO,
                (ULONG (*)())old_begin);
    proxy->original_begin_io = NULL;
    proxy->original_abort_io = NULL;
    proxy->original_cause = NULL;
    hook_device = NULL;
    proxy->hook_failed = TRUE;
  }

finished:
  Enable();
  Permit();
  return result;
}

static void forward_hook_command(struct FatsoDeviceBase *base,
                                 struct IOStdReq *outer) {
  struct FatsoProxy *proxy = &base->proxy;
  struct IOStdReq *inner = proxy->backing;
  UWORD physical = hook_physical_command(outer->io_Command);

  inner->io_Command = physical;
  inner->io_Flags = outer->io_Flags & ~IOF_QUICK;
  inner->io_Error = 0;
  inner->io_Actual = 0;
  inner->io_Length = outer->io_Length;
  inner->io_Data = outer->io_Data;
  inner->io_Offset = outer->io_Offset;

  if (command_is_extended(physical)) {
    struct IOExtTD *inner_ext = (struct IOExtTD *)inner;
    int motor_off = (physical == ETD_MOTOR && outer->io_Length == 0);

    inner_ext->iotd_Count = proxy->physical_change;
    inner_ext->iotd_SecLabel = NULL;
    if (command_is_extended(outer->io_Command)) {
      struct IOExtTD *outer_ext = (struct IOExtTD *)outer;

      if (!motor_off && base->logical[FATSO_NATIVE_UNIT].change_number >
                            outer_ext->iotd_Count) {
        outer->io_Error = TDERR_DiskChanged;
        outer->io_Actual = 0;
        return;
      }
      inner_ext->iotd_SecLabel = outer_ext->iotd_SecLabel;
    }
  }

  DoIO((struct IORequest *)inner);
  outer->io_Error = inner->io_Error;
  outer->io_Actual = inner->io_Actual;
}

static void route_hook_command(struct FatsoDeviceBase *base,
                               struct IORequest *io) {
  struct FatsoProxy *proxy = &base->proxy;
  struct IOStdReq *outer = (struct IOStdReq *)io;
  LONG error = refresh_media(base);
  int visible;

  if (error != 0) {
    io->io_Error = error;
    return;
  }

  visible = logical_media_visible(&base->logical[FATSO_NATIVE_UNIT],
                                  proxy->media_class);
  if (io->io_Command == TD_CHANGENUM) {
    outer->io_Actual = base->logical[FATSO_NATIVE_UNIT].change_number;
    return;
  }
  if (io->io_Command == TD_CHANGESTATE) {
    outer->io_Actual = visible ? 0 : 1;
    return;
  }
  if (!visible && io->io_Command == TD_PROTSTATUS) {
    outer->io_Actual = 1;
    return;
  }
  if (!visible && hook_command_requires_visible_media(io->io_Command) &&
      !((io->io_Command == TD_MOTOR || io->io_Command == ETD_MOTOR) &&
        outer->io_Length == 0)) {
    io->io_Error = TDERR_DiskChanged;
    return;
  }

  forward_hook_command(base, outer);
}

static void route_command(struct FatsoDeviceBase *base, struct IORequest *io) {
  struct FatsoProxy *proxy = &base->proxy;
  struct FatsoLogicalUnit *logical = logical_from_io(base, io);
  struct IOStdReq *outer = (struct IOStdReq *)io;
  LONG error;
  int visible;

  if (logical == NULL) {
    io->io_Error = IOERR_OPENFAIL;
    return;
  }
  if (io->io_Command == FATSO_CMD_INSTALL_HOOK) {
    error = refresh_media(base);
    io->io_Error = error != 0 ? error : install_trackdisk_hook(base);
    return;
  }

  error = refresh_media(base);
  if (error != 0) {
    io->io_Error = error;
    return;
  }

  visible = logical_media_visible(logical, proxy->media_class);
  switch (io->io_Command) {
  case TD_CHANGENUM:
    outer->io_Actual = logical->change_number;
    return;
  case TD_CHANGESTATE:
    outer->io_Actual = visible ? 0 : 1;
    return;
  default:
    break;
  }

  if (!visible && command_requires_visible_media(io->io_Command) &&
      !((io->io_Command == TD_MOTOR || io->io_Command == ETD_MOTOR) &&
        outer->io_Length == 0)) {
    io->io_Error = TDERR_DiskChanged;
    return;
  }
  forward_command(base, logical, outer);
}

static struct IORequest *claim_request(struct List *list,
                                       struct IORequest **active) {
  struct IORequest *io;

  Disable();
  io = (struct IORequest *)RemHead(list);
  if (io != NULL)
    *active = io;
  Enable();
  return io;
}

static void complete_claimed_request(struct IORequest *io,
                                     struct IORequest **active) {
  Disable();
  if (*active == io)
    *active = NULL;
  ReplyMsg(&io->io_Message);
  Enable();
}

static void fail_request_list(struct List *list, BYTE error) {
  struct IORequest *io;

  for (;;) {
    Disable();
    io = (struct IORequest *)RemHead(list);
    if (io != NULL) {
      io->io_Error = error;
      ReplyMsg(&io->io_Message);
    }
    Enable();
    if (io == NULL)
      break;
  }
}

static void fail_pending_requests(struct FatsoProxy *proxy, BYTE error) {
  fail_request_list(&proxy->pending, error);
  fail_request_list(&proxy->hook_pending, error);
}

static void signal_worker(struct FatsoProxy *proxy) {
  struct Task *worker;

  Disable();
  worker = proxy->worker;
  Enable();
  if (worker != NULL)
    Signal(worker, FATSO_WORK_SIGNAL);
}

static int start_worker(struct FatsoDeviceBase *base) {
  struct FatsoProxy *proxy = &base->proxy;
  struct Task *worker;
  int create = FALSE;

  Disable();
  worker = proxy->worker;
  if (worker == NULL && !proxy->starting && !proxy->failed) {
    proxy->starting = TRUE;
    create = TRUE;
  }
  Enable();

  if (create) {
    worker_device = base;
    worker =
        CreateTask((CONST_STRPTR) "fatso.device worker", FATSO_WORKER_PRIORITY,
                   (APTR)device_worker, FATSO_WORKER_STACK);
    Disable();
    if (worker != NULL) {
      proxy->worker = worker;
    } else {
      proxy->failed = TRUE;
    }
    proxy->starting = FALSE;
    Enable();
    if (worker == NULL)
      fail_pending_requests(proxy, IOERR_OPENFAIL);
  }

  signal_worker(proxy);
  return worker != NULL && !proxy->failed;
}

static void free_failed_backing(struct FatsoProxy *proxy) {
  if (proxy->backing_open) {
    CloseDevice((struct IORequest *)proxy->backing);
    proxy->backing_open = FALSE;
  }
  if (proxy->sector != NULL) {
    FreeMem(proxy->sector, FATSO_SECTOR_SIZE);
    proxy->sector = NULL;
  }
  if (proxy->backing != NULL) {
    DeleteIORequest((struct IORequest *)proxy->backing);
    proxy->backing = NULL;
  }
  if (proxy->backing_port != NULL) {
    DeleteMsgPort(proxy->backing_port);
    proxy->backing_port = NULL;
  }
}

static void device_worker(void) {
  struct FatsoDeviceBase *base = worker_device;
  struct FatsoProxy *proxy = &base->proxy;
  struct IORequest *outer;

  Disable();
  proxy->worker = FindTask(NULL);
  Enable();

  proxy->backing_port = CreateMsgPort();
  if (proxy->backing_port != NULL) {
    proxy->backing = (struct IOStdReq *)CreateIORequest(proxy->backing_port,
                                                        sizeof(struct IOExtTD));
  }
  if (proxy->backing != NULL &&
      OpenDevice((CONST_STRPTR)FATSO_PHYSICAL_DEVICE, FATSO_PHYSICAL_UNIT,
                 (struct IORequest *)proxy->backing, 0) == 0) {
    proxy->backing_open = TRUE;
    proxy->physical_device = proxy->backing->io_Device;
    proxy->physical_unit = proxy->backing->io_Unit;
    proxy->sector = AllocMem(FATSO_SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP);
  }
  if (!proxy->backing_open || proxy->sector == NULL) {
    free_failed_backing(proxy);
    proxy->failed = TRUE;
    proxy->change_failed = TRUE;
    fail_change_waiters(base, IOERR_OPENFAIL);
  } else {
    setup_physical_change_monitor(base);
  }

  for (;;) {
    if (!proxy->failed && proxy->media_dirty)
      refresh_media(base);
    while ((outer = claim_request(&proxy->pending, &proxy->active_outer)) !=
           NULL) {
      if (proxy->failed)
        outer->io_Error = IOERR_OPENFAIL;
      else
        route_command(base, outer);
      complete_claimed_request(outer, &proxy->active_outer);
    }
    while ((outer = claim_request(&proxy->hook_pending, &proxy->active_hook)) !=
           NULL) {
      if (proxy->failed)
        outer->io_Error = IOERR_OPENFAIL;
      else
        route_hook_command(base, outer);
      complete_claimed_request(outer, &proxy->active_hook);
    }
    Wait(FATSO_WORK_SIGNAL);
  }
}

static struct FatsoDeviceBase *
device_init(register struct FatsoDeviceBase *base __asm("d0"),
            register BPTR seg_list __asm("a0"),
            register struct ExecBase *exec_base __asm("a6")) {
  ULONG index;

  SysBase = exec_base;
  base->seg_list = seg_list;
  base->device.dd_Library.lib_Revision = FATSO_DEVICE_REVISION;
  NewList(&base->proxy.pending);
  NewList(&base->proxy.hook_pending);
  base->proxy.worker = NULL;
  base->proxy.backing_port = NULL;
  base->proxy.backing = NULL;
  base->proxy.change_port = NULL;
  base->proxy.change_request = NULL;
  base->proxy.active_outer = NULL;
  base->proxy.active_hook = NULL;
  base->proxy.physical_device = NULL;
  base->proxy.physical_unit = NULL;
  base->proxy.original_begin_io = NULL;
  base->proxy.original_abort_io = NULL;
  base->proxy.original_cause = NULL;
  base->proxy.native_change_interrupt = NULL;
  base->proxy.pending_native_interrupt = NULL;
  base->proxy.candidate_native_interrupt = NULL;
  base->proxy.candidate_native_caller = NULL;
  base->proxy.cause_trace.version = FATSO_CAUSE_TRACE_VERSION;
  base->proxy.cause_trace.size = sizeof(base->proxy.cause_trace);
  base->proxy.cause_trace.total = 0;
  base->proxy.cause_trace.count = 0;
  base->proxy.sector = NULL;
  base->proxy.physical_change = 0;
  base->proxy.cause_window_change = 0;
  base->proxy.transition_serial = 0;
  base->proxy.published_serial = 0;
  base->proxy.media_class = FATSO_MEDIA_UNKNOWN;
  base->proxy.starting = FALSE;
  base->proxy.failed = FALSE;
  base->proxy.backing_open = FALSE;
  base->proxy.change_backing_open = FALSE;
  base->proxy.change_active = FALSE;
  base->proxy.change_failed = FALSE;
  base->proxy.change_ready = FALSE;
  base->proxy.hook_installed = FALSE;
  base->proxy.cause_hook_installed = FALSE;
  base->proxy.cause_window_monitor_seen = FALSE;
  base->proxy.hook_failed = FALSE;
  base->proxy.media_valid = FALSE;
  base->proxy.media_dirty = TRUE;
  for (index = 0; index < FATSO_UNIT_COUNT; index++) {
    NewList(&base->logical[index].change_waiters);
    base->logical[index].change_number = 0;
    base->logical[index].number = index;
  }
  return base;
}

static LONG device_open(register struct IORequest *io __asm("a1"),
                        register ULONG unit_number __asm("d0"),
                        register ULONG flags __asm("d1"),
                        register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoLogicalUnit *logical;

  (void)flags;
  if (unit_number >= FATSO_UNIT_COUNT ||
      io->io_Message.mn_Length < sizeof(struct IOStdReq) ||
      !start_worker(base)) {
    io->io_Device = NULL;
    io->io_Unit = NULL;
    io->io_Error = IOERR_OPENFAIL;
    return IOERR_OPENFAIL;
  }

  logical = &base->logical[unit_number];
  base->device.dd_Library.lib_OpenCnt++;
  logical->unit.unit_OpenCnt++;
  io->io_Unit = &logical->unit;
  io->io_Error = 0;
  io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
  base->device.dd_Library.lib_Flags &= ~LIBF_DELEXP;
  return 0;
}

static BPTR device_close(register struct IORequest *io __asm("a1"),
                         register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoLogicalUnit *logical = logical_from_io(base, io);

  io->io_Unit = NULL;
  io->io_Device = NULL;
  if (logical != NULL && logical->unit.unit_OpenCnt != 0)
    logical->unit.unit_OpenCnt--;
  if (base->device.dd_Library.lib_OpenCnt != 0)
    base->device.dd_Library.lib_OpenCnt--;
  if (base->device.dd_Library.lib_OpenCnt == 0 &&
      (base->device.dd_Library.lib_Flags & LIBF_DELEXP)) {
    return device_expunge(base);
  }
  return 0;
}

static BPTR device_expunge(register struct FatsoDeviceBase *base __asm("a6")) {
  struct Library *library = &base->device.dd_Library;
  BPTR seg_list;
  ULONG size;
  UBYTE *allocation;

  if (library->lib_OpenCnt != 0 || base->proxy.worker != NULL ||
      base->proxy.starting) {
    library->lib_Flags |= LIBF_DELEXP;
    return 0;
  }

  seg_list = base->seg_list;
  size = library->lib_NegSize + library->lib_PosSize;
  allocation = (UBYTE *)base - library->lib_NegSize;
  Remove(&library->lib_Node);
  FreeMem(allocation, size);
  return seg_list;
}

static ULONG device_reserved(void) { return 0; }

static void device_begin_io(register struct IORequest *io __asm("a1"),
                            register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoProxy *proxy = &base->proxy;
  struct FatsoLogicalUnit *logical;
  struct IOStdReq *std;
  int queue = FALSE;

  io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
  io->io_Error = 0;
  if (io->io_Message.mn_Length < sizeof(struct IOStdReq)) {
    io->io_Error = IOERR_BADLENGTH;
    finish_immediate(io);
    return;
  }
  std = (struct IOStdReq *)io;
  std->io_Actual = 0;
  logical = logical_from_io(base, io);
  if (io->io_Device != (struct Device *)base || logical == NULL) {
    io->io_Error = IOERR_OPENFAIL;
    finish_immediate(io);
    return;
  }
  if (command_is_extended(io->io_Command) &&
      io->io_Message.mn_Length < sizeof(struct IOExtTD)) {
    io->io_Error = IOERR_BADLENGTH;
    finish_immediate(io);
    return;
  }
  if (io->io_Command == FATSO_CMD_HOOK_STATUS) {
    if (std->io_Data == NULL ||
        std->io_Length < sizeof(struct FatsoHookStatus)) {
      io->io_Error = IOERR_BADLENGTH;
    } else {
      fill_hook_status(base, (struct FatsoHookStatus *)std->io_Data);
      std->io_Actual = sizeof(struct FatsoHookStatus);
    }
    finish_immediate(io);
    return;
  }
  if (io->io_Command == FATSO_CMD_CAUSE_TRACE) {
    if (std->io_Data == NULL ||
        std->io_Length < sizeof(struct FatsoCauseTraceRead)) {
      io->io_Error = IOERR_BADLENGTH;
    } else {
      fill_cause_trace(base, (struct FatsoCauseTraceRead *)std->io_Data);
      std->io_Actual = sizeof(struct FatsoCauseTraceRead);
    }
    finish_immediate(io);
    return;
  }

  if (io->io_Command == TD_CHANGENUM) {
    std->io_Actual = logical->change_number;
    finish_immediate(io);
    return;
  }
  if (io->io_Command == TD_CHANGESTATE) {
    std->io_Actual = proxy->media_valid && !proxy->media_dirty &&
                             logical_media_visible(logical, proxy->media_class)
                         ? 0
                         : 1;
    finish_immediate(io);
    return;
  }
  if (io->io_Command == TD_ADDCHANGEINT) {
    register_change_waiter(base, logical, io);
    return;
  }
  if (io->io_Command == TD_REMCHANGEINT) {
    unregister_change_waiter(logical, io);
    return;
  }

  if (command_is_forwarded(io->io_Command) ||
      io->io_Command == FATSO_CMD_INSTALL_HOOK) {
    queue = TRUE;
  } else {
    switch (io->io_Command) {
    case TD_PROTSTATUS:
      std->io_Actual = 1;
      break;
    case CMD_UPDATE:
#ifdef CMD_FLUSH
    case CMD_FLUSH:
#endif
      break;
    case CMD_WRITE:
    case ETD_WRITE:
    case TD_FORMAT:
#ifdef ETD_FORMAT
    case ETD_FORMAT:
#endif
#ifdef TD_RAWWRITE
    case TD_RAWWRITE:
#endif
#ifdef ETD_RAWWRITE
    case ETD_RAWWRITE:
#endif
      io->io_Error = TDERR_WriteProt;
      break;
    default:
      io->io_Error = IOERR_NOCMD;
      break;
    }
  }

  if (!queue) {
    finish_immediate(io);
    return;
  }

  io->io_Flags &= ~IOF_QUICK;
  Disable();
  if (proxy->failed) {
    Enable();
    io->io_Error = IOERR_OPENFAIL;
    ReplyMsg(&io->io_Message);
    return;
  }
  AddTail(&proxy->pending, &io->io_Message.mn_Node);
  Enable();
  signal_worker(proxy);
}

static void
trackdisk_begin_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6")) {
  struct FatsoDeviceBase *base = hook_device;
  struct FatsoProxy *proxy;
  struct IOStdReq *std;

  if (base == NULL)
    return;
  proxy = &base->proxy;
  if (proxy->original_begin_io == NULL)
    return;

  if (device != proxy->physical_device || io == NULL ||
      io->io_Device != device || io->io_Unit != proxy->physical_unit ||
      io == (struct IORequest *)proxy->backing ||
      io == (struct IORequest *)proxy->change_request) {
    proxy->original_begin_io(io, device);
    return;
  }
  if (hook_command_is_direct(io->io_Command)) {
    if (io->io_Command == TD_REMCHANGEINT &&
        io->io_Message.mn_Length >= sizeof(struct IOStdReq)) {
      APTR removed = ((struct IOStdReq *)io)->io_Data;

      /* Keep removal and any deferred Cause delivery mutually exclusive. The
         physical BeginIO is nonblocking and TD_REMCHANGEINT is safe here. */
      Disable();
      if (removed == proxy->native_change_interrupt) {
        proxy->native_change_interrupt = NULL;
        proxy->pending_native_interrupt = NULL;
      }
      if (removed == proxy->candidate_native_interrupt) {
        proxy->candidate_native_interrupt = NULL;
        proxy->candidate_native_caller = NULL;
      }
      proxy->original_begin_io(io, device);
      Enable();
      return;
    }
    proxy->original_begin_io(io, device);
    return;
  }
  if (io->io_Message.mn_Length < sizeof(struct IOStdReq)) {
    proxy->original_begin_io(io, device);
    return;
  }
  if (io->io_Command == CMD_FLUSH) {
    fail_request_list(&proxy->hook_pending, IOERR_ABORTED);
    proxy->original_begin_io(io, device);
    return;
  }

  io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
  io->io_Error = 0;
  std = (struct IOStdReq *)io;
  std->io_Actual = 0;

  if (!hook_command_is_supported(io->io_Command)) {
    io->io_Error = IOERR_NOCMD;
    finish_immediate(io);
    return;
  }
  if (command_is_extended(io->io_Command) &&
      io->io_Message.mn_Length < sizeof(struct IOExtTD)) {
    io->io_Error = IOERR_BADLENGTH;
    finish_immediate(io);
    return;
  }
  if (io->io_Command == TD_CHANGENUM) {
    std->io_Actual = base->logical[FATSO_NATIVE_UNIT].change_number;
    finish_immediate(io);
    return;
  }
  if (io->io_Command == TD_CHANGESTATE) {
    std->io_Actual =
        proxy->media_valid && !proxy->media_dirty &&
                logical_media_visible(&base->logical[FATSO_NATIVE_UNIT],
                                      proxy->media_class)
            ? 0
            : 1;
    finish_immediate(io);
    return;
  }

  io->io_Flags &= ~IOF_QUICK;
  Disable();
  if (proxy->failed) {
    Enable();
    io->io_Error = IOERR_OPENFAIL;
    ReplyMsg(&io->io_Message);
    return;
  }
  AddTail(&proxy->hook_pending, &io->io_Message.mn_Node);
  Enable();
  signal_worker(proxy);
}

static void
trackdisk_abort_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6")) {
  struct FatsoDeviceBase *base = hook_device;
  struct FatsoProxy *proxy;
  struct Node *node;
  int queued = FALSE;
  int active = FALSE;

  if (base == NULL)
    return;
  proxy = &base->proxy;
  if (proxy->original_abort_io == NULL)
    return;

  if (device != proxy->physical_device || io == NULL ||
      io->io_Device != device || io->io_Unit != proxy->physical_unit ||
      io == (struct IORequest *)proxy->backing ||
      io == (struct IORequest *)proxy->change_request) {
    proxy->original_abort_io(io, device);
    return;
  }

  Disable();
  for (node = proxy->hook_pending.lh_Head; node->ln_Succ != NULL;
       node = node->ln_Succ) {
    if (node == &io->io_Message.mn_Node) {
      Remove(node);
      queued = TRUE;
      break;
    }
  }
  active = proxy->active_hook == io;
  if (queued) {
    io->io_Error = IOERR_ABORTED;
    ReplyMsg(&io->io_Message);
  }
  Enable();

  if (!queued && !active)
    proxy->original_abort_io(io, device);
}

static void device_abort_io(register struct IORequest *io __asm("a1"),
                            register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoProxy *proxy = &base->proxy;
  struct FatsoLogicalUnit *logical = logical_from_io(base, io);
  struct Node *node;
  int queued = FALSE;

  if (io->io_Device != (struct Device *)base || logical == NULL)
    return;

  Disable();
  if (remove_change_waiter(logical, io)) {
    queued = TRUE;
  }
  for (node = proxy->pending.lh_Head; !queued && node->ln_Succ != NULL;
       node = node->ln_Succ) {
    if (node == &io->io_Message.mn_Node) {
      Remove(node);
      queued = TRUE;
      break;
    }
  }
  Enable();

  if (queued) {
    io->io_Error = IOERR_ABORTED;
    ReplyMsg(&io->io_Message);
  }
  /* Active physical I/O is allowed to complete normally. AbortIO is a
     request, not a guarantee, and this avoids aborting a reused backing
     request. */
}
