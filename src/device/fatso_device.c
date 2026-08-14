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

#include "device/fatso_media_classify.h"
#include "version.h"

#define FATSO_DEVICE_NAME "fatso.device"
#define FATSO_DEVICE_VERSION 0
#define FATSO_DEVICE_REVISION 4
#define FATSO_PHYSICAL_DEVICE "trackdisk.device"
#define FATSO_PHYSICAL_UNIT 0
#define FATSO_FAT_UNIT 0
#define FATSO_NATIVE_UNIT 1
#define FATSO_UNIT_COUNT 2
#define FATSO_SECTOR_SIZE 512
#define FATSO_CLASSIFY_ATTEMPTS 3
#define FATSO_WORKER_STACK 8192
#define FATSO_WORKER_PRIORITY 0
#define FATSO_WORK_SIGNAL SIGF_SINGLE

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

struct FatsoProxy {
  struct List pending;
  struct Task *worker;
  struct MsgPort *backing_port;
  struct IOStdReq *backing;
  struct MsgPort *change_port;
  struct IOStdReq *change_request;
  struct Interrupt change_interrupt;
  struct IORequest *active_outer;
  UBYTE *sector;
  ULONG physical_change;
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

static const char device_id[] =
    "$VER: fatso.device 0.1 (14.08.2026) fatso " FATSO_VERSION;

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
  proxy->change_interrupt.is_Node.ln_Pri = 0;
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
      return error;
    if (proxy->media_valid && !proxy->media_dirty &&
        first_change == proxy->physical_change) {
      return 0;
    }

    error = query_physical_value(proxy, TD_CHANGESTATE, &absent);
    if (error != 0)
      return error;
    if (absent != 0) {
      media_class = FATSO_MEDIA_ABSENT;
    } else {
      error = read_classification_sector(proxy);
      if (error != 0)
        return error;
      media_class = fatso_sector_is_fat(proxy->sector) ? FATSO_MEDIA_FAT
                                                       : FATSO_MEDIA_NATIVE;
    }

    error = query_physical_value(proxy, TD_CHANGENUM, &second_change);
    if (error != 0)
      return error;
    if (first_change != second_change)
      continue;

    Disable();
    if (proxy->transition_serial != observed_serial) {
      Enable();
      continue;
    }
    {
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
      if (notify)
        cause_change_waiters(base);
    }
    Enable();
    return 0;
  }

  proxy->media_dirty = TRUE;
  return TDERR_DiskChanged;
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

static struct IORequest *dequeue_request(struct FatsoProxy *proxy) {
  struct IORequest *io;

  Disable();
  io = (struct IORequest *)RemHead(&proxy->pending);
  Enable();
  return io;
}

static void fail_pending_requests(struct FatsoProxy *proxy, BYTE error) {
  struct IORequest *io;

  while ((io = dequeue_request(proxy)) != NULL) {
    io->io_Error = error;
    ReplyMsg(&io->io_Message);
  }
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
    while ((outer = dequeue_request(proxy)) != NULL) {
      if (proxy->failed) {
        outer->io_Error = IOERR_OPENFAIL;
      } else {
        Disable();
        proxy->active_outer = outer;
        Enable();
        route_command(base, outer);
        Disable();
        proxy->active_outer = NULL;
        Enable();
      }
      ReplyMsg(&outer->io_Message);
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
  base->proxy.worker = NULL;
  base->proxy.backing_port = NULL;
  base->proxy.backing = NULL;
  base->proxy.change_port = NULL;
  base->proxy.change_request = NULL;
  base->proxy.active_outer = NULL;
  base->proxy.sector = NULL;
  base->proxy.physical_change = 0;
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

  if (command_is_forwarded(io->io_Command)) {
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
