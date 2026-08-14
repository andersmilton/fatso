/*
 * fatso.device - experimental trackdisk routing device.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Proof-of-concept scope: logical unit 0 forwards read and status commands to
 * trackdisk.device unit 0 while rejecting all writes. Forwarded requests run
 * in a dedicated worker task so BeginIO never waits on the physical device.
 * This proof deliberately keeps that worker and the backing device open until
 * reboot; production shutdown and expunge handling are not implemented yet.
 */

#include <devices/trackdisk.h>
#include <exec/devices.h>
#include <exec/errors.h>
#include <exec/io.h>
#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <exec/resident.h>
#include <exec/tasks.h>
#include <exec/types.h>
#include <proto/alib.h>
#include <proto/exec.h>

#include "version.h"

#define FATSO_DEVICE_NAME "fatso.device"
#define FATSO_DEVICE_VERSION 0
#define FATSO_DEVICE_REVISION 2
#define FATSO_PHYSICAL_DEVICE "trackdisk.device"
#define FATSO_PHYSICAL_UNIT 0
#define FATSO_WORKER_STACK 8192
#define FATSO_WORKER_PRIORITY 0
#define FATSO_WORK_SIGNAL SIGF_SINGLE

struct ExecBase *SysBase;

struct FatsoProxyUnit {
  struct Unit unit;
  struct List pending;
  struct Task *worker;
  struct MsgPort *backing_port;
  struct IOStdReq *backing;
  struct IORequest *active_outer;
  BYTE starting;
  BYTE failed;
  BYTE backing_open;
};

struct FatsoDeviceBase {
  struct Device device;
  BPTR seg_list;
  struct FatsoProxyUnit proxy;
};

struct FatsoInitTable {
  ULONG size;
  APTR function_table;
  APTR data_table;
  APTR init_routine;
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
  case TD_CHANGENUM:
  case TD_CHANGESTATE:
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

static void forward_command(struct FatsoProxyUnit *unit,
                            struct IOStdReq *outer) {
  struct IOStdReq *inner = unit->backing;

  inner->io_Command = outer->io_Command;
  inner->io_Flags = 0;
  inner->io_Error = 0;
  inner->io_Actual = 0;
  inner->io_Length = outer->io_Length;
  inner->io_Data = outer->io_Data;
  inner->io_Offset = outer->io_Offset;

  if (command_is_extended(outer->io_Command)) {
    struct IOExtTD *outer_ext = (struct IOExtTD *)outer;
    struct IOExtTD *inner_ext = (struct IOExtTD *)inner;

    inner_ext->iotd_Count = outer_ext->iotd_Count;
    inner_ext->iotd_SecLabel = outer_ext->iotd_SecLabel;
  }

  DoIO((struct IORequest *)inner);
  outer->io_Error = inner->io_Error;
  outer->io_Actual = inner->io_Actual;
}

static struct IORequest *dequeue_request(struct FatsoProxyUnit *unit) {
  struct IORequest *io;

  Disable();
  io = (struct IORequest *)RemHead(&unit->pending);
  Enable();
  return io;
}

static void fail_pending_requests(struct FatsoProxyUnit *unit, BYTE error) {
  struct IORequest *io;

  while ((io = dequeue_request(unit)) != NULL) {
    io->io_Error = error;
    ReplyMsg(&io->io_Message);
  }
}

static void signal_worker(struct FatsoProxyUnit *unit) {
  struct Task *worker;

  Disable();
  worker = unit->worker;
  Enable();
  if (worker != NULL)
    Signal(worker, FATSO_WORK_SIGNAL);
}

static int start_worker(struct FatsoDeviceBase *base) {
  struct FatsoProxyUnit *unit = &base->proxy;
  struct Task *worker;
  int create = FALSE;

  Disable();
  worker = unit->worker;
  if (worker == NULL && !unit->starting && !unit->failed) {
    unit->starting = TRUE;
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
      unit->worker = worker;
    } else {
      unit->failed = TRUE;
    }
    unit->starting = FALSE;
    Enable();
    if (worker == NULL)
      fail_pending_requests(unit, IOERR_OPENFAIL);
  }

  signal_worker(unit);
  return worker != NULL && !unit->failed;
}

static void device_worker(void) {
  struct FatsoDeviceBase *base = worker_device;
  struct FatsoProxyUnit *unit = &base->proxy;
  struct IORequest *outer;

  Disable();
  unit->worker = FindTask(NULL);
  Enable();

  unit->backing_port = CreateMsgPort();
  if (unit->backing_port != NULL) {
    unit->backing = (struct IOStdReq *)CreateIORequest(unit->backing_port,
                                                       sizeof(struct IOExtTD));
  }
  if (unit->backing != NULL &&
      OpenDevice((CONST_STRPTR)FATSO_PHYSICAL_DEVICE, FATSO_PHYSICAL_UNIT,
                 (struct IORequest *)unit->backing, 0) == 0) {
    unit->backing_open = TRUE;
  } else {
    if (unit->backing != NULL) {
      DeleteIORequest((struct IORequest *)unit->backing);
      unit->backing = NULL;
    }
    if (unit->backing_port != NULL) {
      DeleteMsgPort(unit->backing_port);
      unit->backing_port = NULL;
    }
    unit->failed = TRUE;
  }

  for (;;) {
    while ((outer = dequeue_request(unit)) != NULL) {
      if (unit->failed) {
        outer->io_Error = IOERR_OPENFAIL;
      } else {
        Disable();
        unit->active_outer = outer;
        Enable();
        forward_command(unit, (struct IOStdReq *)outer);
        Disable();
        unit->active_outer = NULL;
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
  SysBase = exec_base;
  base->seg_list = seg_list;
  base->device.dd_Library.lib_Revision = FATSO_DEVICE_REVISION;
  NewList(&base->proxy.pending);
  base->proxy.worker = NULL;
  base->proxy.backing_port = NULL;
  base->proxy.backing = NULL;
  base->proxy.active_outer = NULL;
  base->proxy.starting = FALSE;
  base->proxy.failed = FALSE;
  base->proxy.backing_open = FALSE;
  return base;
}

static LONG device_open(register struct IORequest *io __asm("a1"),
                        register ULONG unit_number __asm("d0"),
                        register ULONG flags __asm("d1"),
                        register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoProxyUnit *unit = &base->proxy;

  (void)flags;
  if (unit_number != 0 || io->io_Message.mn_Length < sizeof(struct IOStdReq) ||
      !start_worker(base)) {
    io->io_Device = NULL;
    io->io_Unit = NULL;
    io->io_Error = IOERR_OPENFAIL;
    return IOERR_OPENFAIL;
  }

  base->device.dd_Library.lib_OpenCnt++;
  unit->unit.unit_OpenCnt++;
  io->io_Unit = &unit->unit;
  io->io_Error = 0;
  io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
  base->device.dd_Library.lib_Flags &= ~LIBF_DELEXP;
  return 0;
}

static BPTR device_close(register struct IORequest *io __asm("a1"),
                         register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoProxyUnit *unit = (struct FatsoProxyUnit *)io->io_Unit;

  io->io_Unit = NULL;
  io->io_Device = NULL;
  if (unit != NULL && unit->unit.unit_OpenCnt != 0)
    unit->unit.unit_OpenCnt--;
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
  struct FatsoProxyUnit *unit = (struct FatsoProxyUnit *)io->io_Unit;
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
  if (io->io_Device != (struct Device *)base || unit != &base->proxy) {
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

  if (command_is_forwarded(io->io_Command)) {
    queue = TRUE;
  } else {
    switch (io->io_Command) {
    case TD_PROTSTATUS:
      std->io_Actual = 1;
      break;
    case CMD_UPDATE:
    case ETD_UPDATE:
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
  if (unit->failed) {
    Enable();
    io->io_Error = IOERR_OPENFAIL;
    ReplyMsg(&io->io_Message);
    return;
  }
  AddTail(&unit->pending, &io->io_Message.mn_Node);
  Enable();
  signal_worker(unit);
}

static void device_abort_io(register struct IORequest *io __asm("a1"),
                            register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoProxyUnit *unit = (struct FatsoProxyUnit *)io->io_Unit;
  struct Node *node;
  int queued = FALSE;

  if (io->io_Device != (struct Device *)base || unit != &base->proxy)
    return;

  Disable();
  for (node = unit->pending.lh_Head; node->ln_Succ != NULL;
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
  /* Active physical I/O is allowed to complete normally. AbortIO is a request,
     not a guarantee, and this avoids aborting a reused backing request. */
}
