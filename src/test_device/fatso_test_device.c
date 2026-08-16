/*
 * fatso-test.device - test-only NSD64/ETD64 fault-injection proxy.
 * SPDX-License-Identifier: MIT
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
#include <proto/alib.h>
#include <proto/exec.h>

#include "test_device/fatso_test_device.h"
#include "version.h"

#define TEST_DEVICE_VERSION 0
#define TEST_DEVICE_REVISION 1
#define TEST_WORKER_STACK 8192
#define TEST_WORKER_PRIORITY 20
#define TEST_WORK_SIGNAL SIGF_SINGLE

struct ExecBase *SysBase;

struct TestNSQuery {
  ULONG format;
  ULONG size_available;
  UWORD device_type;
  UWORD device_subtype;
  UWORD *supported_commands;
};

struct TestDeviceBase {
  struct Device device;
  BPTR seg_list;
  struct Unit unit;
  struct List pending;
  struct List change_waiters;
  struct Task *worker;
  struct IORequest *active;
  struct MsgPort *backing_port;
  struct IOExtTD *backing;
  struct FatsoTestStatus status;
  BYTE worker_starting;
  BYTE worker_failed;
};

struct TestInitTable {
  ULONG size;
  APTR function_table;
  APTR data_table;
  APTR init_routine;
};

static struct TestDeviceBase *worker_base;

static struct TestDeviceBase *__attribute__((noinline, used))
device_init(register struct TestDeviceBase *base __asm("d0"),
            register BPTR seg_list __asm("a0"),
            register struct ExecBase *exec_base __asm("a6"));
static LONG __attribute__((noinline, used))
device_open(register struct IORequest *io __asm("a1"),
            register ULONG unit_number __asm("d0"),
            register ULONG flags __asm("d1"),
            register struct TestDeviceBase *base __asm("a6"));
static BPTR __attribute__((noinline, used))
device_close(register struct IORequest *io __asm("a1"),
             register struct TestDeviceBase *base __asm("a6"));
static BPTR __attribute__((noinline, used))
device_expunge(register struct TestDeviceBase *base __asm("a6"));
static ULONG __attribute__((noinline, used)) device_reserved(void);
static void __attribute__((noinline, used))
device_begin_io(register struct IORequest *io __asm("a1"),
                register struct TestDeviceBase *base __asm("a6"));
static void __attribute__((noinline, used))
device_abort_io(register struct IORequest *io __asm("a1"),
                register struct TestDeviceBase *base __asm("a6"));
static void __attribute__((noinline, used)) device_worker(void);

static const char device_id[] =
    "$VER: fatso-test.device 0.1 (16.08.2026) fatso " FATSO_VERSION;

static const APTR device_vectors[]
    __attribute__((used)) = {(APTR)device_open,
                             (APTR)device_close,
                             (APTR)device_expunge,
                             (APTR)device_reserved,
                             (APTR)device_begin_io,
                             (APTR)device_abort_io,
                             (APTR)-1};

static const struct TestInitTable device_init_table
    __attribute__((used)) = {sizeof(struct TestDeviceBase),
                             (APTR)device_vectors, NULL, (APTR)device_init};

const struct Resident fatso_test_device_resident
    __attribute__((used, section(".text.resident"))) = {
        RTC_MATCHWORD,
        (struct Resident *)&fatso_test_device_resident,
        (APTR)(&fatso_test_device_resident + 1),
        RTF_AUTOINIT | RTF_AFTERDOS,
        TEST_DEVICE_VERSION,
        NT_DEVICE,
        0,
        (char *)FATSO_TEST_DEVICE_NAME,
        (char *)device_id,
        (APTR)&device_init_table};

static UWORD fixed_commands[] = {CMD_READ,
                                 CMD_WRITE,
                                 CMD_UPDATE,
                                 CMD_CLEAR,
                                 TD_CHANGENUM,
                                 TD_CHANGESTATE,
                                 TD_PROTSTATUS,
                                 TD_GETDRIVETYPE,
                                 TD_GETGEOMETRY,
                                 TD_GETNUMTRACKS,
                                 FATSO_TEST_NSCMD_TD_READ64,
                                 FATSO_TEST_NSCMD_TD_WRITE64,
                                 0};
static UWORD removable_commands[] = {CMD_READ,
                                     CMD_WRITE,
                                     CMD_UPDATE,
                                     CMD_CLEAR,
                                     ETD_READ,
                                     ETD_WRITE,
                                     ETD_UPDATE,
                                     ETD_CLEAR,
                                     TD_CHANGENUM,
                                     TD_CHANGESTATE,
                                     TD_ADDCHANGEINT,
                                     TD_REMCHANGEINT,
                                     TD_PROTSTATUS,
                                     TD_GETDRIVETYPE,
                                     TD_GETGEOMETRY,
                                     TD_GETNUMTRACKS,
                                     FATSO_TEST_NSCMD_ETD_READ64,
                                     FATSO_TEST_NSCMD_ETD_WRITE64,
                                     0};

static void finish_immediate(struct IORequest *io) {
  if (!(io->io_Flags & IOF_QUICK))
    ReplyMsg(&io->io_Message);
}

static int is_etd_command(UWORD command) {
  return command == ETD_READ || command == ETD_WRITE || command == ETD_UPDATE ||
         command == ETD_CLEAR || command == FATSO_TEST_NSCMD_ETD_READ64 ||
         command == FATSO_TEST_NSCMD_ETD_WRITE64;
}

static int is_forwarded(UWORD command) {
  switch (command) {
  case CMD_READ:
  case CMD_WRITE:
  case CMD_UPDATE:
  case CMD_CLEAR:
  case ETD_READ:
  case ETD_WRITE:
  case ETD_UPDATE:
  case ETD_CLEAR:
  case TD_PROTSTATUS:
  case TD_GETDRIVETYPE:
  case TD_GETGEOMETRY:
  case TD_GETNUMTRACKS:
  case TD_READ64:
  case TD_WRITE64:
  case FATSO_TEST_NSCMD_TD_READ64:
  case FATSO_TEST_NSCMD_TD_WRITE64:
  case FATSO_TEST_NSCMD_ETD_READ64:
  case FATSO_TEST_NSCMD_ETD_WRITE64:
    return TRUE;
  default:
    return FALSE;
  }
}

static UWORD backing_command(UWORD command) {
  switch (command) {
  case ETD_READ:
    return CMD_READ;
  case ETD_WRITE:
    return CMD_WRITE;
  case ETD_UPDATE:
    return CMD_UPDATE;
  case ETD_CLEAR:
    return CMD_CLEAR;
  case FATSO_TEST_NSCMD_TD_READ64:
  case FATSO_TEST_NSCMD_ETD_READ64:
    return TD_READ64;
  case FATSO_TEST_NSCMD_TD_WRITE64:
  case FATSO_TEST_NSCMD_ETD_WRITE64:
    return TD_WRITE64;
  default:
    return command;
  }
}

static void count_command(struct FatsoTestStatus *status, UWORD command) {
  status->requests_total++;
  switch (command) {
  case FATSO_TEST_NSCMD_TD_READ64:
    status->nsd_read64_count++;
    break;
  case FATSO_TEST_NSCMD_TD_WRITE64:
    status->nsd_write64_count++;
    break;
  case FATSO_TEST_NSCMD_ETD_READ64:
    status->etd_read64_count++;
    break;
  case FATSO_TEST_NSCMD_ETD_WRITE64:
    status->etd_write64_count++;
    break;
  case TD_READ64:
    status->legacy_read64_count++;
    break;
  case TD_WRITE64:
    status->legacy_write64_count++;
    break;
  }
}

static int injection_matches(struct FatsoTestStatus *status, UWORD command) {
  if (status->armed_action == FATSO_TEST_INJECT_NONE ||
      status->armed_command != command)
    return FALSE;
  if (status->armed_countdown > 1) {
    status->armed_countdown--;
    return FALSE;
  }
  status->armed_countdown = 0;
  status->injections_fired++;
  return TRUE;
}

static void cause_change_waiters(struct TestDeviceBase *base) {
  struct Node *node;
  for (node = base->change_waiters.lh_Head; node->ln_Succ != NULL;
       node = node->ln_Succ) {
    struct IOStdReq *waiter = (struct IOStdReq *)node;
    if (waiter->io_Data != NULL)
      Cause((struct Interrupt *)waiter->io_Data);
  }
}

static int remove_change_waiter(struct TestDeviceBase *base,
                                struct IORequest *wanted) {
  struct Node *node;
  for (node = base->change_waiters.lh_Head; node->ln_Succ != NULL;
       node = node->ln_Succ) {
    if (node == &wanted->io_Message.mn_Node) {
      Remove(node);
      return TRUE;
    }
  }
  return FALSE;
}

static void unregister_change_waiter(struct TestDeviceBase *base,
                                     struct IOStdReq *remove_request) {
  struct Node *node;
  struct IORequest *waiter = NULL;
  Disable();
  for (node = base->change_waiters.lh_Head; node->ln_Succ != NULL;
       node = node->ln_Succ) {
    struct IOStdReq *candidate = (struct IOStdReq *)node;
    if (candidate->io_Data == remove_request->io_Data) {
      waiter = (struct IORequest *)candidate;
      Remove(node);
      break;
    }
  }
  if (waiter != NULL) {
    waiter->io_Error = 0;
    ReplyMsg(&waiter->io_Message);
  }
  Enable();
  remove_request->io_Actual = 0;
  finish_immediate((struct IORequest *)remove_request);
}

static void fill_status(struct TestDeviceBase *base,
                        struct FatsoTestStatus *destination) {
  const UBYTE *source = (const UBYTE *)&base->status;
  UBYTE *target = (UBYTE *)destination;
  ULONG index;

  for (index = 0; index < sizeof(*destination); index++)
    target[index] = source[index];
  destination->version = FATSO_TEST_ABI_VERSION;
  destination->size = sizeof(*destination);
  destination->backing_open = base->backing != NULL;
}

static int open_backing(struct TestDeviceBase *base) {
  if (base->backing != NULL)
    return TRUE;
  base->backing_port = CreateMsgPort();
  if (base->backing_port == NULL)
    return FALSE;
  base->backing = (struct IOExtTD *)CreateIORequest(base->backing_port,
                                                    sizeof(*base->backing));
  if (base->backing == NULL ||
      OpenDevice((CONST_STRPTR)FATSO_TEST_BACKING_NAME, FATSO_TEST_BACKING_UNIT,
                 (struct IORequest *)base->backing, 0) != 0) {
    if (base->backing != NULL)
      DeleteIORequest((struct IORequest *)base->backing);
    DeleteMsgPort(base->backing_port);
    base->backing = NULL;
    base->backing_port = NULL;
    return FALSE;
  }
  return TRUE;
}

static void forward_request(struct TestDeviceBase *base,
                            struct IOExtTD *outer) {
  struct IOExtTD *inner = base->backing;
  struct FatsoTestStatus *status = &base->status;
  UWORD command = outer->iotd_Req.io_Command;
  UWORD physical = backing_command(command);
  ULONG offset_high = outer->iotd_Req.io_Actual;
  int injected = injection_matches(status, command);

  status->last_command = command;
  status->last_forwarded_command = 0;
  status->last_offset_low = outer->iotd_Req.io_Offset;
  status->last_offset_high = offset_high;
  status->last_length = outer->iotd_Req.io_Length;
  status->last_generation = is_etd_command(command) ? outer->iotd_Count : 0;
  count_command(status, command);

  if (injected && status->armed_action == FATSO_TEST_INJECT_NOCMD) {
    status->armed_action = FATSO_TEST_INJECT_NONE;
    outer->iotd_Req.io_Error = IOERR_NOCMD;
    outer->iotd_Req.io_Actual = 0;
    status->last_error = IOERR_NOCMD;
    return;
  }
  if (injected && status->armed_action == FATSO_TEST_INJECT_BUMP_GENERATION) {
    status->armed_action = FATSO_TEST_INJECT_NONE;
    status->generation++;
    if (status->generation == 0)
      status->generation = 1;
    cause_change_waiters(base);
  }

  if (is_etd_command(command) && outer->iotd_Count != status->generation) {
    outer->iotd_Req.io_Error = TDERR_DiskChanged;
    outer->iotd_Req.io_Actual = 0;
    status->last_error = TDERR_DiskChanged;
    return;
  }

  inner->iotd_Req.io_Command = physical;
  inner->iotd_Req.io_Flags = outer->iotd_Req.io_Flags & ~IOF_QUICK;
  inner->iotd_Req.io_Error = 0;
  inner->iotd_Req.io_Actual = offset_high;
  inner->iotd_Req.io_Length = outer->iotd_Req.io_Length;
  inner->iotd_Req.io_Data = outer->iotd_Req.io_Data;
  inner->iotd_Req.io_Offset = outer->iotd_Req.io_Offset;
  inner->iotd_Count = outer->iotd_Count;
  inner->iotd_SecLabel = outer->iotd_SecLabel;
  status->last_forwarded_command = physical;
  status->backing_requests++;
  DoIO((struct IORequest *)inner);
  outer->iotd_Req.io_Error = inner->iotd_Req.io_Error;
  outer->iotd_Req.io_Actual = inner->iotd_Req.io_Actual;
  if (command == TD_GETGEOMETRY && inner->iotd_Req.io_Error == 0 &&
      outer->iotd_Req.io_Data != NULL &&
      outer->iotd_Req.io_Length >= sizeof(struct DriveGeometry)) {
    struct DriveGeometry *geometry =
        (struct DriveGeometry *)outer->iotd_Req.io_Data;
    if (status->mode != FATSO_TEST_MODE_FIXED)
      geometry->dg_Flags |= (1UL << DGB_REMOVABLE);
    else
      geometry->dg_Flags &= ~(1UL << DGB_REMOVABLE);
  }
  status->last_error = outer->iotd_Req.io_Error;
}

static struct IORequest *claim_request(struct TestDeviceBase *base) {
  struct IORequest *io;
  Disable();
  io = (struct IORequest *)RemHead(&base->pending);
  base->active = io;
  Enable();
  return io;
}

static void complete_request(struct TestDeviceBase *base,
                             struct IORequest *io) {
  Disable();
  base->active = NULL;
  ReplyMsg(&io->io_Message);
  Enable();
}

static void device_worker(void) {
  struct TestDeviceBase *base = worker_base;
  struct IORequest *io;
  Disable();
  base->worker = FindTask(NULL);
  Enable();
  for (;;) {
    while ((io = claim_request(base)) != NULL) {
      if (!open_backing(base))
        io->io_Error = IOERR_OPENFAIL;
      else
        forward_request(base, (struct IOExtTD *)io);
      complete_request(base, io);
    }
    Wait(TEST_WORK_SIGNAL);
  }
}

static void signal_worker(struct TestDeviceBase *base) {
  struct Task *worker;
  Disable();
  worker = base->worker;
  Enable();
  if (worker != NULL)
    Signal(worker, TEST_WORK_SIGNAL);
}

static int start_worker(struct TestDeviceBase *base) {
  struct Task *worker;
  Forbid();
  worker = base->worker;
  if (worker == NULL && !base->worker_failed) {
    base->worker_starting = TRUE;
    worker_base = base;
    worker = CreateTask((CONST_STRPTR) "fatso-test.device worker",
                        TEST_WORKER_PRIORITY, (APTR)device_worker,
                        TEST_WORKER_STACK);
    if (worker != NULL)
      base->worker = worker;
    else
      base->worker_failed = TRUE;
    base->worker_starting = FALSE;
  }
  Permit();
  return worker != NULL && !base->worker_failed;
}

static struct TestDeviceBase *
device_init(register struct TestDeviceBase *base __asm("d0"),
            register BPTR seg_list __asm("a0"),
            register struct ExecBase *exec_base __asm("a6")) {
  SysBase = exec_base;
  struct FatsoTestStatus cleared = {0};

  base->seg_list = seg_list;
  base->device.dd_Library.lib_Revision = TEST_DEVICE_REVISION;
  base->unit.unit_OpenCnt = 0;
  NewList(&base->pending);
  NewList(&base->change_waiters);
  base->worker = NULL;
  base->active = NULL;
  base->backing_port = NULL;
  base->backing = NULL;
  base->worker_starting = FALSE;
  base->worker_failed = FALSE;
  base->status = cleared;
  base->status.version = FATSO_TEST_ABI_VERSION;
  base->status.size = sizeof(base->status);
  base->status.mode = FATSO_TEST_MODE_FIXED;
  base->status.generation = 1;
  return base;
}

static LONG device_open(register struct IORequest *io __asm("a1"),
                        register ULONG unit_number __asm("d0"),
                        register ULONG flags __asm("d1"),
                        register struct TestDeviceBase *base __asm("a6")) {
  (void)flags;
  if (unit_number != 0 || io->io_Message.mn_Length < sizeof(struct IOExtTD)) {
    io->io_Device = NULL;
    io->io_Unit = NULL;
    io->io_Error = IOERR_OPENFAIL;
    return IOERR_OPENFAIL;
  }
  base->device.dd_Library.lib_OpenCnt++;
  base->unit.unit_OpenCnt++;
  io->io_Unit = &base->unit;
  io->io_Error = 0;
  io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
  base->device.dd_Library.lib_Flags &= ~LIBF_DELEXP;
  return 0;
}

static BPTR device_close(register struct IORequest *io __asm("a1"),
                         register struct TestDeviceBase *base __asm("a6")) {
  io->io_Unit = NULL;
  io->io_Device = NULL;
  if (base->unit.unit_OpenCnt != 0)
    base->unit.unit_OpenCnt--;
  if (base->device.dd_Library.lib_OpenCnt != 0)
    base->device.dd_Library.lib_OpenCnt--;
  return 0;
}

static BPTR device_expunge(register struct TestDeviceBase *base __asm("a6")) {
  if (base->device.dd_Library.lib_OpenCnt != 0 || base->worker != NULL ||
      base->worker_starting) {
    base->device.dd_Library.lib_Flags |= LIBF_DELEXP;
    return 0;
  }
  return base->seg_list;
}

static ULONG device_reserved(void) { return 0; }

static void device_begin_io(register struct IORequest *request __asm("a1"),
                            register struct TestDeviceBase *base __asm("a6")) {
  struct IOStdReq *io = (struct IOStdReq *)request;
  UWORD command = request->io_Command;

  request->io_Message.mn_Node.ln_Type = NT_MESSAGE;
  request->io_Error = 0;
  if (request->io_Message.mn_Length < sizeof(struct IOStdReq) ||
      request->io_Device != (struct Device *)base ||
      request->io_Unit != &base->unit) {
    request->io_Error = IOERR_BADLENGTH;
    finish_immediate(request);
    return;
  }

  if (command == FATSO_TEST_NSCMD_DEVICEQUERY) {
    struct TestNSQuery *query = (struct TestNSQuery *)io->io_Data;
    if (query == NULL || io->io_Length < sizeof(*query)) {
      request->io_Error = IOERR_BADLENGTH;
    } else {
      query->format = 0;
      query->size_available = sizeof(*query);
      query->device_type = FATSO_TEST_NSDEVTYPE_TRACKDISK;
      query->device_subtype = 0;
      query->supported_commands =
          base->status.mode == FATSO_TEST_MODE_REMOVABLE_ETD64
              ? removable_commands
              : fixed_commands;
      io->io_Actual = sizeof(*query);
    }
    finish_immediate(request);
    return;
  }
  if (command == FATSO_TEST_CMD_CONFIG) {
    struct FatsoTestConfig *config = (struct FatsoTestConfig *)io->io_Data;
    if (config == NULL || io->io_Length < sizeof(*config) ||
        config->version != FATSO_TEST_ABI_VERSION ||
        config->size < sizeof(*config) || base->backing != NULL ||
        config->mode > FATSO_TEST_MODE_REMOVABLE_NO_ETD64) {
      request->io_Error = IOERR_BADLENGTH;
    } else {
      base->status.mode = config->mode;
      io->io_Actual = sizeof(*config);
    }
    finish_immediate(request);
    return;
  }
  if (command == FATSO_TEST_CMD_ARM) {
    struct FatsoTestArm *arm = (struct FatsoTestArm *)io->io_Data;
    if (arm == NULL || io->io_Length < sizeof(*arm) ||
        arm->version != FATSO_TEST_ABI_VERSION || arm->size < sizeof(*arm) ||
        arm->action > FATSO_TEST_INJECT_BUMP_GENERATION ||
        arm->countdown == 0) {
      request->io_Error = IOERR_BADLENGTH;
    } else {
      base->status.armed_action = arm->action;
      base->status.armed_command = arm->command;
      base->status.armed_countdown = arm->countdown;
      io->io_Actual = sizeof(*arm);
    }
    finish_immediate(request);
    return;
  }
  if (command == FATSO_TEST_CMD_STATUS) {
    if (io->io_Data == NULL || io->io_Length < sizeof(struct FatsoTestStatus)) {
      request->io_Error = IOERR_BADLENGTH;
    } else {
      fill_status(base, (struct FatsoTestStatus *)io->io_Data);
      io->io_Actual = sizeof(struct FatsoTestStatus);
    }
    finish_immediate(request);
    return;
  }
  if (command == FATSO_TEST_CMD_RESET) {
    ULONG mode = base->status.mode;
    ULONG generation = base->status.generation;
    struct FatsoTestStatus cleared = {0};
    base->status = cleared;
    base->status.version = FATSO_TEST_ABI_VERSION;
    base->status.size = sizeof(base->status);
    base->status.mode = mode;
    base->status.generation = generation;
    finish_immediate(request);
    return;
  }
  if (command == FATSO_TEST_CMD_BUMP) {
    base->status.generation++;
    if (base->status.generation == 0)
      base->status.generation = 1;
    cause_change_waiters(base);
    io->io_Actual = base->status.generation;
    finish_immediate(request);
    return;
  }
  if (command == TD_CHANGENUM) {
    io->io_Actual = base->status.generation;
    finish_immediate(request);
    return;
  }
  if (command == TD_CHANGESTATE) {
    io->io_Actual = 0;
    finish_immediate(request);
    return;
  }
  if (command == TD_ADDCHANGEINT) {
    request->io_Flags &= ~IOF_QUICK;
    Disable();
    AddTail(&base->change_waiters, &request->io_Message.mn_Node);
    Enable();
    return;
  }
  if (command == TD_REMCHANGEINT) {
    unregister_change_waiter(base, io);
    return;
  }
  if (!is_forwarded(command) ||
      (is_etd_command(command) &&
       request->io_Message.mn_Length < sizeof(struct IOExtTD))) {
    request->io_Error = IOERR_NOCMD;
    finish_immediate(request);
    return;
  }

  if (!start_worker(base)) {
    request->io_Error = IOERR_OPENFAIL;
    finish_immediate(request);
    return;
  }
  request->io_Flags &= ~IOF_QUICK;
  Disable();
  AddTail(&base->pending, &request->io_Message.mn_Node);
  Enable();
  signal_worker(base);
}

static void device_abort_io(register struct IORequest *io __asm("a1"),
                            register struct TestDeviceBase *base __asm("a6")) {
  struct Node *node;
  int queued = FALSE;
  Disable();
  if (remove_change_waiter(base, io)) {
    queued = TRUE;
  } else {
    for (node = base->pending.lh_Head; node->ln_Succ != NULL;
         node = node->ln_Succ) {
      if (node == &io->io_Message.mn_Node) {
        Remove(node);
        queued = TRUE;
        break;
      }
    }
  }
  if (queued) {
    io->io_Error = IOERR_ABORTED;
    ReplyMsg(&io->io_Message);
  }
  Enable();
}
