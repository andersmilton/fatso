/*
 * fatso.device - experimental trackdisk routing device.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Public units 0..3 expose FAT/exFAT media from physical units 0..3, while
 * public units 4..7 expose the corresponding native/fallback views. Forwarded
 * requests run in a shared worker task so BeginIO never waits on a physical
 * device.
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
#define FATSO_DEVICE_REVISION 12
#define FATSO_PHYSICAL_DEVICE "trackdisk.device"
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

enum FatsoMonitorProofState {
  FATSO_MONITOR_PROOF_NONE = 0,
  FATSO_MONITOR_PROOF_FRESH,
  FATSO_MONITOR_PROOF_PRECLAIMED,
  FATSO_MONITOR_PROOF_CONSUMED
};

struct FatsoDeviceBase;
struct FatsoDrive;
struct FatsoCauseGate;

enum FatsoLogicalView {
  FATSO_VIEW_FAT = 0,
  FATSO_VIEW_NATIVE,
  FATSO_VIEW_COUNT
};

struct FatsoLogicalUnit {
  struct Unit unit;
  struct List change_waiters;
  ULONG change_number;
  struct FatsoDrive *drive;
  enum FatsoLogicalView view;
  UBYTE number;
};

typedef void (*FatsoDeviceIOVector)(struct IORequest *__asm("a1"),
                                    struct Device *__asm("a6"));
typedef void (*FatsoCauseVector)(const struct Interrupt *__asm("a1"),
                                 struct ExecBase *__asm("a6"));

struct FatsoDrive {
  struct FatsoDeviceBase *base;
  struct FatsoLogicalUnit logical[FATSO_VIEW_COUNT];
  struct List pending;
  struct List hook_pending;
  struct MsgPort *backing_port;
  struct IOStdReq *backing;
  struct MsgPort *change_port;
  struct IOStdReq *change_request;
  struct MsgPort *quick_port;
  struct IOStdReq *quick_request;
  struct Interrupt change_interrupt;
  struct IORequest *active_outer;
  struct IORequest *active_hook;
  struct Unit *physical_unit;
  const struct Interrupt *native_change_interrupt;
  const struct Interrupt *pending_native_interrupt;
  const struct Interrupt *provisional_native_interrupt;
  const struct Interrupt *monitor_proof_interrupt;
  APTR provisional_native_caller;
  APTR scheduled_monitor_caller;
  APTR monitor_proof_caller;
  struct FatsoCauseTrace cause_trace;
  struct DriveGeometry fat_geometry;
  UBYTE *sector;
  ULONG physical_change;
  ULONG provisional_native_change;
  ULONG provisional_native_serial;
  ULONG monitor_change;
  ULONG monitor_serial;
  volatile ULONG transition_serial;
  ULONG published_serial;
  enum FatsoMediaClass media_class;
  UBYTE physical_number;
  volatile BYTE start_requested;
  BYTE initialization_attempted;
  BYTE initialized;
  BYTE failed;
  BYTE hook_failed;
  BYTE backing_open;
  BYTE change_backing_open;
  BYTE quick_open;
  volatile BYTE quick_inflight;
  BYTE quick_failed;
  BYTE change_active;
  BYTE change_failed;
  BYTE change_ready;
  BYTE monitor_proof_state;
  BYTE fat_geometry_valid;
  BYTE media_valid;
  volatile BYTE media_dirty;
};

struct FatsoWorkerState {
  struct Task *task;
  BYTE starting;
  BYTE failed;
};

struct FatsoCauseGate {
  struct Interrupt interrupt;
  struct FatsoDeviceBase *base;
  const struct Interrupt *candidate;
  APTR caller;
  volatile BYTE active;
  volatile BYTE conflicted;
};

struct FatsoHookState {
  struct Device *physical_device;
  FatsoDeviceIOVector original_begin_io;
  FatsoDeviceIOVector original_abort_io;
  FatsoCauseVector original_cause;
  struct FatsoCauseGate gate;
  ULONG active_mask;
  BYTE installed;
  BYTE cause_installed;
  BYTE failed;
};

struct FatsoDeviceBase {
  struct Device device;
  BPTR seg_list;
  struct FatsoDrive drives[FATSO_DRIVE_COUNT];
  struct FatsoWorkerState worker;
  struct FatsoHookState hook;
};

struct FatsoInitTable {
  ULONG size;
  APTR function_table;
  APTR data_table;
  APTR init_routine;
};

union FatsoInterruptCode {
  ULONG (*typed)(struct FatsoDrive *drive);
  void (*exec)(void);
};

union FatsoGateInterruptCode {
  ULONG (*typed)(struct FatsoCauseGate *gate);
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
static void signal_worker(struct FatsoDeviceBase *base);
static ULONG next_transition_serial(ULONG serial);
static const struct Interrupt *detach_provisional(struct FatsoDrive *drive,
                                                  int consume_monitor);
static int quick_change_number(struct FatsoDrive *drive, ULONG *value);
static int native_candidate_owned_elsewhere(struct FatsoDeviceBase *base,
                                            struct FatsoDrive *drive,
                                            const struct Interrupt *candidate);
static int cause_callers_match(APTR candidate, APTR monitor);
static void __attribute__((noinline, used))
trackdisk_begin_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6"));
static void __attribute__((noinline, used))
trackdisk_abort_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6"));
static void __attribute__((noinline, used))
exec_cause_hook(register const struct Interrupt *interrupt __asm("a1"),
                register struct ExecBase *exec_base __asm("a6"));
static ULONG __attribute__((noinline, used))
cause_gate_interrupt(register struct FatsoCauseGate *gate __asm("a1"));

static const char device_id[] =
    "$VER: fatso.device 0.9 (16.08.2026) fatso " FATSO_VERSION;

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
  case CMD_WRITE:
  case ETD_WRITE:
  case CMD_UPDATE:
  case ETD_UPDATE:
  case CMD_CLEAR:
  case ETD_CLEAR:
  case TD_PROTSTATUS:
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
  case CMD_WRITE:
  case ETD_WRITE:
  case CMD_UPDATE:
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

static void __attribute__((noinline)) copy_bytes(volatile UBYTE *destination,
                                                 const volatile UBYTE *source,
                                                 ULONG length) {
  while (length-- != 0)
    *destination++ = *source++;
}

static int map_public_unit(ULONG unit_number, ULONG *drive_number,
                           enum FatsoLogicalView *view) {
  if (unit_number <= FATSO_FAT_UNIT_LAST) {
    *drive_number = unit_number - FATSO_FAT_UNIT_FIRST;
    *view = FATSO_VIEW_FAT;
  } else if (unit_number >= FATSO_NATIVE_UNIT_FIRST &&
             unit_number <= FATSO_NATIVE_UNIT_LAST) {
    *drive_number = unit_number - FATSO_NATIVE_UNIT_FIRST;
    *view = FATSO_VIEW_NATIVE;
  } else {
    return FALSE;
  }
  return *drive_number < FATSO_DRIVE_COUNT;
}

static struct FatsoLogicalUnit *
logical_from_public_unit(struct FatsoDeviceBase *base, ULONG unit_number) {
  enum FatsoLogicalView view;
  ULONG drive_number;

  if (!map_public_unit(unit_number, &drive_number, &view))
    return NULL;
  return &base->drives[drive_number].logical[view];
}

static struct FatsoLogicalUnit *logical_from_unit(struct FatsoDeviceBase *base,
                                                  const struct Unit *unit) {
  ULONG drive_number;
  ULONG view;

  if (unit == NULL)
    return NULL;
  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    struct FatsoDrive *drive = &base->drives[drive_number];

    for (view = 0; view < FATSO_VIEW_COUNT; view++) {
      struct FatsoLogicalUnit *logical = &drive->logical[view];

      if (unit == &logical->unit && logical->drive == drive &&
          logical->view == (enum FatsoLogicalView)view)
        return logical;
    }
  }
  return NULL;
}

static struct FatsoDrive *
drive_from_io(struct FatsoDeviceBase *base, const struct IORequest *io,
              struct FatsoLogicalUnit **logical_result) {
  struct FatsoLogicalUnit *logical =
      io != NULL ? logical_from_unit(base, io->io_Unit) : NULL;

  if (logical_result != NULL)
    *logical_result = logical;
  return logical != NULL ? logical->drive : NULL;
}

static int logical_media_visible(const struct FatsoLogicalUnit *logical,
                                 enum FatsoMediaClass media_class) {
  if (logical->view == FATSO_VIEW_FAT)
    return media_class == FATSO_MEDIA_FAT;
  return media_class == FATSO_MEDIA_NATIVE;
}

static void bump_logical_epochs(struct FatsoDrive *drive) {
  ULONG index;

  for (index = 0; index < FATSO_VIEW_COUNT; index++) {
    drive->logical[index].change_number++;
    if (drive->logical[index].change_number == 0)
      drive->logical[index].change_number++;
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

static void fail_change_waiters(struct FatsoDrive *drive, BYTE error) {
  ULONG unit;

  for (unit = 0; unit < FATSO_VIEW_COUNT; unit++) {
    struct IORequest *io;

    for (;;) {
      Disable();
      io = (struct IORequest *)RemHead(&drive->logical[unit].change_waiters);
      Enable();
      if (io == NULL)
        break;
      io->io_Error = error;
      ReplyMsg(&io->io_Message);
    }
  }
}

static void cause_change_waiters(struct FatsoDrive *drive) {
  ULONG unit;

  for (unit = 0; unit < FATSO_VIEW_COUNT; unit++) {
    struct Node *node;

    for (node = drive->logical[unit].change_waiters.lh_Head;
         node->ln_Succ != NULL; node = node->ln_Succ) {
      struct IOStdReq *io = (struct IOStdReq *)node;
      struct Interrupt *interrupt = (struct Interrupt *)io->io_Data;

      if (interrupt != NULL)
        Cause(interrupt);
    }
  }
}

static ULONG __attribute__((noinline, used))
device_change_interrupt(register struct FatsoDrive *drive __asm("a1")) {
  struct FatsoDeviceBase *base = drive->base;
  const struct Interrupt *release = NULL;
  FatsoCauseVector original = base->hook.original_cause;
  ULONG change = 0;
  ULONG serial;
  int quick_valid = quick_change_number(drive, &change);

  Disable();
  serial = next_transition_serial(drive->transition_serial);
  drive->transition_serial = serial;
  drive->media_dirty = TRUE;

  if (quick_valid &&
      drive->monitor_proof_state == FATSO_MONITOR_PROOF_PRECLAIMED &&
      drive->monitor_serial == serial && drive->monitor_change == change) {
    drive->monitor_proof_state = FATSO_MONITOR_PROOF_CONSUMED;
    drive->monitor_proof_interrupt = NULL;
    drive->monitor_proof_caller = NULL;
  } else if (quick_valid) {
    drive->monitor_proof_state = FATSO_MONITOR_PROOF_FRESH;
    drive->monitor_proof_interrupt = NULL;
    drive->monitor_proof_caller = drive->scheduled_monitor_caller;
    drive->monitor_serial = serial;
    drive->monitor_change = change;
  } else {
    drive->monitor_proof_state = FATSO_MONITOR_PROOF_NONE;
    drive->monitor_proof_interrupt = NULL;
    drive->monitor_proof_caller = NULL;
  }

  if (drive->provisional_native_interrupt != NULL) {
    const struct Interrupt *candidate = drive->provisional_native_interrupt;

    if (quick_valid && drive->provisional_native_serial == serial &&
        drive->provisional_native_change == change &&
        drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH &&
        drive->scheduled_monitor_caller != NULL &&
        cause_callers_match(drive->provisional_native_caller,
                            drive->scheduled_monitor_caller) &&
        !native_candidate_owned_elsewhere(base, drive, candidate) &&
        drive->native_change_interrupt == NULL) {
      drive->native_change_interrupt = candidate;
      drive->pending_native_interrupt = candidate;
      drive->monitor_proof_state = FATSO_MONITOR_PROOF_CONSUMED;
      drive->monitor_proof_caller = NULL;
    } else {
      release = candidate;
    }
    drive->provisional_native_interrupt = NULL;
    drive->provisional_native_caller = NULL;
    drive->provisional_native_change = 0;
    drive->provisional_native_serial = 0;
  }

  bump_logical_epochs(drive);
  if (release != NULL && original != NULL)
    original(release, SysBase);
  Enable();

  if (base->worker.task != NULL)
    Signal(base->worker.task, FATSO_WORK_SIGNAL);
  cause_change_waiters(drive);
  return 0;
}

static void register_change_waiter(struct FatsoLogicalUnit *logical,
                                   struct IORequest *io) {
  struct FatsoDrive *drive = logical->drive;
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
  failed = drive->failed || drive->change_failed;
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

static LONG physical_command(struct FatsoDrive *drive, UWORD command, APTR data,
                             ULONG length, ULONG offset) {
  struct IOStdReq *inner = drive->backing;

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

static LONG query_physical_value(struct FatsoDrive *drive, UWORD command,
                                 ULONG *value) {
  LONG error = physical_command(drive, command, NULL, 0, 0);

  if (error == 0)
    *value = drive->backing->io_Actual;
  return error;
}

static void discard_inactive_change_monitor(struct FatsoDrive *drive) {
  if (drive->change_backing_open) {
    CloseDevice((struct IORequest *)drive->change_request);
    drive->change_backing_open = FALSE;
  }
  if (drive->change_request != NULL) {
    DeleteIORequest((struct IORequest *)drive->change_request);
    drive->change_request = NULL;
  }
  if (drive->change_port != NULL) {
    DeleteMsgPort(drive->change_port);
    drive->change_port = NULL;
  }
}

static void setup_quick_change_query(struct FatsoDrive *drive) {
  drive->quick_port = CreateMsgPort();
  if (drive->quick_port != NULL) {
    drive->quick_request = (struct IOStdReq *)CreateIORequest(
        drive->quick_port, sizeof(struct IOExtTD));
  }
  if (drive->quick_request != NULL &&
      OpenDevice((CONST_STRPTR)FATSO_PHYSICAL_DEVICE, drive->physical_number,
                 (struct IORequest *)drive->quick_request, 0) == 0) {
    drive->quick_open = TRUE;
  }
  if (drive->quick_open &&
      drive->quick_request->io_Device == drive->backing->io_Device &&
      drive->quick_request->io_Unit == drive->physical_unit)
    return;

  if (drive->quick_open) {
    CloseDevice((struct IORequest *)drive->quick_request);
    drive->quick_open = FALSE;
  }
  if (drive->quick_request != NULL) {
    DeleteIORequest((struct IORequest *)drive->quick_request);
    drive->quick_request = NULL;
  }
  if (drive->quick_port != NULL) {
    DeleteMsgPort(drive->quick_port);
    drive->quick_port = NULL;
  }
  drive->quick_failed = TRUE;
  drive->hook_failed = TRUE;
}

static void recover_async_quick_query(struct FatsoDrive *drive) {
  int inflight;

  Disable();
  inflight = drive->quick_inflight;
  Enable();
  if (!inflight)
    return;

  WaitIO((struct IORequest *)drive->quick_request);
  Disable();
  drive->quick_inflight = FALSE;
  drive->quick_failed = TRUE;
  drive->hook_failed = TRUE;
  Enable();
}

static void setup_physical_change_monitor(struct FatsoDrive *drive) {
  union FatsoInterruptCode code;
  ULONG ignored;

  drive->change_port = CreateMsgPort();
  if (drive->change_port != NULL) {
    drive->change_request = (struct IOStdReq *)CreateIORequest(
        drive->change_port, sizeof(struct IOExtTD));
  }
  if (drive->change_request != NULL &&
      OpenDevice((CONST_STRPTR)FATSO_PHYSICAL_DEVICE, drive->physical_number,
                 (struct IORequest *)drive->change_request, 0) == 0) {
    drive->change_backing_open = TRUE;
  }
  if (!drive->change_backing_open)
    goto failed;

  drive->change_interrupt.is_Node.ln_Type = NT_INTERRUPT;
  drive->change_interrupt.is_Node.ln_Pri = 32;
  drive->change_interrupt.is_Node.ln_Name = (char *)"fatso.device change";
  drive->change_interrupt.is_Data = drive;
  code.typed = device_change_interrupt;
  drive->change_interrupt.is_Code = code.exec;

  drive->change_request->io_Command = TD_ADDCHANGEINT;
  drive->change_request->io_Flags = 0;
  drive->change_request->io_Error = 0;
  drive->change_request->io_Actual = 0;
  drive->change_request->io_Data = &drive->change_interrupt;
  drive->change_request->io_Length = sizeof(drive->change_interrupt);
  drive->change_request->io_Offset = 0;
  drive->change_active = TRUE;
  SendIO((struct IORequest *)drive->change_request);

  /* A completed command on the same physical unit is a barrier proving that
     trackdisk has processed the persistent registration. */
  query_physical_value(drive, TD_CHANGESTATE, &ignored);
  if (CheckIO((struct IORequest *)drive->change_request) == NULL) {
    drive->change_ready = TRUE;
    return;
  }

  WaitIO((struct IORequest *)drive->change_request);
  drive->change_active = FALSE;

failed:
  discard_inactive_change_monitor(drive);
  drive->change_failed = TRUE;
  fail_change_waiters(drive, IOERR_NOCMD);
}

static LONG read_classification_sector(struct FatsoDrive *drive) {
  LONG error = TDERR_NotSpecified;
  int attempt;

  for (attempt = 0; attempt < FATSO_CLASSIFY_ATTEMPTS; attempt++) {
    clear_bytes(drive->sector, FATSO_SECTOR_SIZE);
    error =
        physical_command(drive, CMD_READ, drive->sector, FATSO_SECTOR_SIZE, 0);
    if (error == 0 && drive->backing->io_Actual == FATSO_SECTOR_SIZE)
      return 0;
    if (error == 0)
      error = TDERR_TooFewSecs;
  }
  return error;
}

static LONG refresh_media(struct FatsoDrive *drive) {
  ULONG first_change;
  ULONG second_change;
  ULONG observed_serial;
  ULONG absent;
  struct DriveGeometry fat_geometry;
  struct DriveGeometry physical_geometry;
  struct FatsoLogicalGeometry logical_geometry;
  struct FatsoMediaInfo media_info;
  enum FatsoMediaClass media_class;
  LONG error;
  int fat_geometry_valid;
  int attempt;

  for (attempt = 0; attempt < FATSO_CLASSIFY_ATTEMPTS; attempt++) {
    Disable();
    observed_serial = drive->transition_serial;
    Enable();
    error = query_physical_value(drive, TD_CHANGENUM, &first_change);
    if (error != 0)
      goto failed;
    Disable();
    if (drive->transition_serial != observed_serial) {
      Enable();
      continue;
    }
    if (drive->media_valid && !drive->media_dirty &&
        first_change == drive->physical_change &&
        drive->pending_native_interrupt == NULL &&
        drive->provisional_native_interrupt == NULL) {
      Enable();
      return 0;
    }
    Enable();
    if (!drive->media_valid || first_change != drive->physical_change) {
      /* Do not rely on a DOS handler to invalidate trackdisk's cached track.
         A drive without an active FDn: client must still classify replacement
         media from the newly inserted disk rather than the previous sector 0.
       */
      error = physical_command(drive, CMD_CLEAR, NULL, 0, 0);
      if (error != 0)
        goto failed;
    }

    error = query_physical_value(drive, TD_CHANGESTATE, &absent);
    if (error != 0)
      goto failed;
    fat_geometry_valid = FALSE;
    clear_bytes((UBYTE *)&fat_geometry, sizeof(fat_geometry));
    if (absent != 0) {
      media_class = FATSO_MEDIA_ABSENT;
    } else {
      LONG geometry_error;

      clear_bytes((UBYTE *)&physical_geometry, sizeof(physical_geometry));
      geometry_error =
          physical_command(drive, TD_GETGEOMETRY, &physical_geometry,
                           sizeof(physical_geometry), 0);
      if (geometry_error != 0 && geometry_error != IOERR_NOCMD) {
        error = geometry_error;
        goto failed;
      }
      error = read_classification_sector(drive);
      if (error != 0)
        goto failed;
      if (fatso_classify_sector(drive->sector, &media_info) &&
          geometry_error == 0 &&
          fatso_build_logical_geometry(
              &media_info, physical_geometry.dg_SectorSize,
              physical_geometry.dg_TotalSectors, &logical_geometry)) {
        copy_bytes((UBYTE *)&fat_geometry, (const UBYTE *)&physical_geometry,
                   sizeof(fat_geometry));
        fat_geometry.dg_SectorSize = logical_geometry.sector_size;
        fat_geometry.dg_TotalSectors = logical_geometry.total_sectors;
        fat_geometry.dg_Cylinders = logical_geometry.cylinders;
        fat_geometry.dg_CylSectors = logical_geometry.cylinder_sectors;
        fat_geometry.dg_Heads = logical_geometry.heads;
        fat_geometry.dg_TrackSectors = logical_geometry.track_sectors;
        fat_geometry_valid = TRUE;
        media_class = FATSO_MEDIA_FAT;
      } else {
        media_class = FATSO_MEDIA_NATIVE;
      }
    }

    error = query_physical_value(drive, TD_CHANGENUM, &second_change);
    if (error != 0)
      goto failed;
    if (first_change != second_change)
      continue;

    Disable();
    if (drive->transition_serial != observed_serial) {
      Enable();
      continue;
    }
    {
      const struct Interrupt *deferred_native = NULL;
      const struct Interrupt *release_provisional = NULL;
      int native_was_visible =
          drive->media_valid && drive->media_class == FATSO_MEDIA_NATIVE;
      int physical_changed =
          !drive->media_valid || drive->physical_change != second_change;
      int notify = drive->media_dirty ||
                   drive->published_serial != observed_serial ||
                   physical_changed;

      /* The physical callback already advances logical epochs. Lazy changes
         without a callback, plus initial classification, advance them here.
       */
      if (physical_changed && drive->published_serial == observed_serial)
        bump_logical_epochs(drive);
      drive->physical_change = second_change;
      drive->media_class = media_class;
      if (fat_geometry_valid) {
        copy_bytes((UBYTE *)&drive->fat_geometry, (const UBYTE *)&fat_geometry,
                   sizeof(drive->fat_geometry));
      }
      drive->fat_geometry_valid = fat_geometry_valid;
      drive->media_valid = TRUE;
      drive->published_serial = observed_serial;
      drive->media_dirty = FALSE;
      if (drive->pending_native_interrupt != NULL) {
        if (native_was_visible || media_class == FATSO_MEDIA_NATIVE)
          deferred_native = drive->pending_native_interrupt;
        drive->pending_native_interrupt = NULL;
      }
      if (drive->provisional_native_interrupt != NULL)
        release_provisional = detach_provisional(drive, TRUE);
      if (deferred_native != NULL && drive->base->hook.original_cause != NULL)
        drive->base->hook.original_cause(deferred_native, SysBase);
      if (release_provisional != NULL &&
          release_provisional != deferred_native &&
          drive->base->hook.original_cause != NULL)
        drive->base->hook.original_cause(release_provisional, SysBase);
      if (notify)
        cause_change_waiters(drive);
      Enable();
      return 0;
    }
  }

  error = TDERR_DiskChanged;

failed:
  Disable();
  drive->media_dirty = TRUE;
  drive->fat_geometry_valid = FALSE;
  if (drive->pending_native_interrupt != NULL &&
      drive->base->hook.original_cause != NULL)
    drive->base->hook.original_cause(drive->pending_native_interrupt, SysBase);
  if (drive->provisional_native_interrupt != NULL &&
      drive->provisional_native_interrupt != drive->pending_native_interrupt &&
      drive->base->hook.original_cause != NULL)
    drive->base->hook.original_cause(drive->provisional_native_interrupt,
                                     SysBase);
  drive->pending_native_interrupt = NULL;
  detach_provisional(drive, TRUE);
  if (drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH) {
    drive->monitor_proof_state = FATSO_MONITOR_PROOF_CONSUMED;
    drive->monitor_proof_caller = NULL;
  }
  Enable();
  return error;
}

static void validate_forwarded_protection(struct FatsoDrive *drive,
                                          UWORD physical,
                                          ULONG transition_serial,
                                          struct IOStdReq *outer) {
  ULONG protection;
  ULONG physical_change;
  LONG error;

  if (physical != TD_PROTSTATUS || outer->io_Error != 0)
    return;

  protection = outer->io_Actual;
  error = query_physical_value(drive, TD_CHANGENUM, &physical_change);
  if (error != 0) {
    outer->io_Error = error;
    outer->io_Actual = 0;
  } else if (physical_change != drive->physical_change ||
             drive->transition_serial != transition_serial) {
    drive->media_dirty = TRUE;
    outer->io_Error = TDERR_DiskChanged;
    outer->io_Actual = 0;
  } else {
    outer->io_Actual = protection;
  }
}

static void forward_command(struct FatsoDrive *drive,
                            struct FatsoLogicalUnit *logical,
                            struct IOStdReq *outer) {
  struct IOStdReq *inner = drive->backing;
  ULONG transition_serial = drive->transition_serial;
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

    inner_ext->iotd_Count = drive->physical_change;
    inner_ext->iotd_SecLabel = NULL;
    if (command_is_extended(outer->io_Command)) {
      struct IOExtTD *outer_ext = (struct IOExtTD *)outer;

      /* iotd_Count is the highest logical epoch the caller will accept. Epoch
         wrap is intentionally fail-closed by skipping zero. */
      if (!motor_off && logical->change_number > outer_ext->iotd_Count) {
        outer->io_Error = TDERR_DiskChanged;
        outer->io_Actual = 0;
        return;
      }
      inner_ext->iotd_SecLabel = outer_ext->iotd_SecLabel;
    }
  }

  if (logical->view == FATSO_VIEW_FAT &&
      (physical == ETD_READ || physical == ETD_WRITE)) {
    if (!drive->fat_geometry_valid) {
      outer->io_Error = TDERR_DiskChanged;
      outer->io_Actual = 0;
      return;
    }
    if (!fatso_logical_byte_range_valid(drive->fat_geometry.dg_TotalSectors,
                                        outer->io_Offset, outer->io_Length)) {
      outer->io_Error = TDERR_BadSecPreamble;
      outer->io_Actual = 0;
      return;
    }
  }

  DoIO((struct IORequest *)inner);
  outer->io_Error = inner->io_Error;
  outer->io_Actual = inner->io_Actual;
  validate_forwarded_protection(drive, physical, transition_serial, outer);
}

static void fill_hook_status(struct FatsoDeviceBase *base,
                             struct FatsoDrive *drive,
                             struct FatsoHookStatus *status) {
  ULONG flags = 0;

  Disable();
  if (drive->initialized && drive->backing_open && drive->change_ready &&
      drive->quick_open && !drive->quick_failed)
    flags |= FATSO_HOOKF_READY;
  if (base->hook.active_mask & (1UL << drive->physical_number))
    flags |= FATSO_HOOKF_INSTALLED;
  if (base->hook.cause_installed)
    flags |= FATSO_HOOKF_CAUSE_HOOK;
  if (drive->native_change_interrupt != NULL)
    flags |= FATSO_HOOKF_NATIVE_TARGET;
  if (drive->pending_native_interrupt != NULL)
    flags |= FATSO_HOOKF_NATIVE_PENDING;
  if (drive->failed || drive->hook_failed || base->hook.failed)
    flags |= FATSO_HOOKF_FAILED;
  if (drive->media_valid)
    flags |= FATSO_HOOKF_MEDIA_VALID;
  if (drive->media_dirty)
    flags |= FATSO_HOOKF_MEDIA_DIRTY;

  status->version = FATSO_HOOK_STATUS_VERSION;
  status->size = sizeof(*status);
  status->flags = flags;
  status->media_class = drive->media_class;
  status->physical_change = drive->physical_change;
  status->native_change = drive->logical[FATSO_VIEW_NATIVE].change_number;
  status->native_interrupt = (APTR)drive->native_change_interrupt;
  Enable();
}

static int cause_callers_match(APTR candidate, APTR monitor) {
  ULONG left = (ULONG)candidate;
  ULONG right = (ULONG)monitor;
  ULONG distance = left < right ? right - left : left - right;

  return (left & 0xffff0000UL) == (right & 0xffff0000UL) && distance <= 256;
}

static void record_cause_trace(struct FatsoDrive *drive,
                               const struct Interrupt *interrupt, APTR caller,
                               ULONG physical_change, UBYTE flags) {
  struct FatsoCauseTrace *trace;
  struct FatsoCauseTraceEntry *entry;
  ULONG index;

  if (drive == NULL)
    return;
  Disable();
  trace = &drive->cause_trace;
  index = trace->total & (FATSO_CAUSE_TRACE_MAX - 1);
  entry = &trace->entries[index];
  entry->interrupt = (APTR)interrupt;
  entry->code = interrupt != NULL ? (APTR)interrupt->is_Code : NULL;
  entry->data = interrupt != NULL ? interrupt->is_Data : NULL;
  entry->name = interrupt != NULL ? (APTR)interrupt->is_Node.ln_Name : NULL;
  entry->caller = caller;
  entry->physical_change = physical_change;
  entry->published_change = drive->physical_change;
  entry->transition_serial = drive->transition_serial;
  entry->priority = interrupt != NULL ? interrupt->is_Node.ln_Pri : 0;
  entry->node_type = interrupt != NULL ? interrupt->is_Node.ln_Type : 0;
  entry->flags = flags;
  entry->reserved = 0;
  trace->total++;
  if (trace->count < FATSO_CAUSE_TRACE_MAX)
    trace->count++;
  Enable();
}

static ULONG next_transition_serial(ULONG serial) {
  serial++;
  if (serial == 0)
    serial++;
  return serial;
}

static const struct Interrupt *detach_provisional(struct FatsoDrive *drive,
                                                  int consume_monitor) {
  const struct Interrupt *candidate = drive->provisional_native_interrupt;

  if (candidate != NULL && consume_monitor) {
    drive->monitor_proof_state = FATSO_MONITOR_PROOF_PRECLAIMED;
    drive->monitor_proof_interrupt = NULL;
    drive->monitor_proof_caller = NULL;
    drive->monitor_serial = drive->provisional_native_serial;
    drive->monitor_change = drive->provisional_native_change;
  }
  drive->provisional_native_interrupt = NULL;
  drive->provisional_native_caller = NULL;
  drive->provisional_native_change = 0;
  drive->provisional_native_serial = 0;
  return candidate;
}

static int quick_change_number(struct FatsoDrive *drive, ULONG *value) {
  struct FatsoDeviceBase *base = drive->base;
  struct IOStdReq *io = drive->quick_request;

  Disable();
  if (!drive->quick_open || drive->quick_failed || drive->quick_inflight ||
      io == NULL || base->hook.physical_device == NULL) {
    Enable();
    return FALSE;
  }
  drive->quick_inflight = TRUE;
  Enable();

  io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
  io->io_Command = TD_CHANGENUM;
  io->io_Flags = IOF_QUICK;
  io->io_Error = 0;
  io->io_Actual = 0;
  io->io_Length = 0;
  io->io_Data = NULL;
  io->io_Offset = 0;
  /* TD_CHANGENUM explicitly supports quick I/O from a trackdisk change
     software interrupt. The BeginIO hook recognizes this dedicated request and
     forwards it without routing or queuing. */
  BeginIO((struct IORequest *)io);
  if (!(io->io_Flags & IOF_QUICK)) {
    signal_worker(base);
    return FALSE;
  }

  Disable();
  drive->quick_inflight = FALSE;
  Enable();
  if (io->io_Error != 0)
    return FALSE;
  *value = io->io_Actual;
  return TRUE;
}

static int native_candidate_owned_elsewhere(struct FatsoDeviceBase *base,
                                            struct FatsoDrive *drive,
                                            const struct Interrupt *candidate) {
  ULONG drive_number;

  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    struct FatsoDrive *owner = &base->drives[drive_number];

    if (owner != drive && (owner->native_change_interrupt == candidate ||
                           owner->pending_native_interrupt == candidate ||
                           owner->provisional_native_interrupt == candidate))
      return TRUE;
  }
  return FALSE;
}

static ULONG __attribute__((noinline, used))
cause_gate_interrupt(register struct FatsoCauseGate *gate __asm("a1")) {
  struct FatsoDeviceBase *base;
  struct FatsoDrive *changed_drive = NULL;
  const struct Interrupt *candidate;
  FatsoCauseVector original;
  APTR caller;
  ULONG changes[FATSO_DRIVE_COUNT];
  ULONG verification[FATSO_DRIVE_COUNT];
  ULONG serials[FATSO_DRIVE_COUNT];
  ULONG published_changes[FATSO_DRIVE_COUNT];
  ULONG active_mask;
  ULONG queried_mask = 0;
  ULONG delta_mask = 0;
  ULONG token_mask = 0;
  ULONG eligible_mask = 0;
  ULONG drive_number;
  int eligible_count = 0;
  int provisional = FALSE;
  int promoted = FALSE;
  int query_failed = FALSE;
  int suppress = FALSE;
  int gate_owned = FALSE;

  if (gate == NULL || gate->base == NULL)
    return 0;
  base = gate->base;
  candidate = gate->candidate;
  caller = gate->caller;
  original = base->hook.original_cause;
  active_mask = base->hook.active_mask;
  if (candidate == NULL || original == NULL)
    goto finished;

  Disable();
  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    struct FatsoDrive *drive = &base->drives[drive_number];

    changes[drive_number] = drive->physical_change;
    verification[drive_number] = drive->physical_change;
    published_changes[drive_number] = drive->physical_change;
    serials[drive_number] = drive->transition_serial;
  }
  Enable();

  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    if (!(active_mask & (1UL << drive_number)))
      continue;
    if (!quick_change_number(&base->drives[drive_number],
                             &changes[drive_number])) {
      query_failed = TRUE;
      break;
    }
  }
  for (drive_number = 0; !query_failed && drive_number < FATSO_DRIVE_COUNT;
       drive_number++) {
    struct FatsoDrive *drive = &base->drives[drive_number];

    if (!(active_mask & (1UL << drive_number)))
      continue;
    if (!quick_change_number(drive, &verification[drive_number]) ||
        verification[drive_number] != changes[drive_number]) {
      query_failed = TRUE;
      break;
    }
    queried_mask |= 1UL << drive_number;
  }

  Disable();
  gate_owned = gate->active && gate->candidate == candidate;
  if (gate_owned && !gate->conflicted &&
      base->hook.active_mask == active_mask && !query_failed) {
    int snapshots_valid = TRUE;

    for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
      struct FatsoDrive *drive = &base->drives[drive_number];
      ULONG bit = 1UL << drive_number;

      if (!(active_mask & bit))
        continue;
      if (drive->transition_serial != serials[drive_number] ||
          drive->physical_change != published_changes[drive_number]) {
        snapshots_valid = FALSE;
        break;
      }
      if (changes[drive_number] != published_changes[drive_number])
        delta_mask |= bit;
      if ((drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH ||
           drive->monitor_proof_state == FATSO_MONITOR_PROOF_CONSUMED) &&
          drive->monitor_serial == serials[drive_number] &&
          drive->monitor_change == changes[drive_number] &&
          (candidate == drive->native_change_interrupt ||
           (drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH &&
            drive->monitor_proof_caller != NULL &&
            cause_callers_match(caller, drive->monitor_proof_caller))))
        token_mask |= bit;
    }

    if (snapshots_valid) {
      eligible_mask = delta_mask | token_mask;
      for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
        if (eligible_mask & (1UL << drive_number)) {
          changed_drive = &base->drives[drive_number];
          eligible_count++;
        }
      }
    }
  }

  if (eligible_count == 1 && changed_drive != NULL &&
      !native_candidate_owned_elsewhere(base, changed_drive, candidate)) {
    ULONG number = changed_drive->physical_number;
    ULONG bit = 1UL << number;
    ULONG expected_serial = next_transition_serial(serials[number]);
    int physical_changed = (delta_mask & bit) != 0;
    int fresh_monitor = (token_mask & bit) != 0;
    int known = changed_drive->native_change_interrupt == candidate;
    int proof_current =
        (changed_drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH ||
         changed_drive->monitor_proof_state == FATSO_MONITOR_PROOF_CONSUMED) &&
        changed_drive->monitor_serial == serials[number] &&
        changed_drive->monitor_change == changes[number];
    int proof_same_event =
        changed_drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH &&
        proof_current;
    int matching_preclaim =
        changed_drive->monitor_proof_state == FATSO_MONITOR_PROOF_PRECLAIMED &&
        changed_drive->monitor_proof_interrupt == candidate &&
        changed_drive->monitor_serial == expected_serial &&
        changed_drive->monitor_change == changes[number];
    int promote = FALSE;

    if (known) {
      promote =
          fresh_monitor ||
          (physical_changed &&
           (changed_drive->monitor_proof_state == FATSO_MONITOR_PROOF_NONE ||
            changed_drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH ||
            changed_drive->monitor_proof_state ==
                FATSO_MONITOR_PROOF_CONSUMED ||
            matching_preclaim));
    } else if (changed_drive->native_change_interrupt == NULL &&
               fresh_monitor) {
      promote = TRUE;
    }

    if (promote) {
      changed_drive->native_change_interrupt = candidate;
      changed_drive->pending_native_interrupt = candidate;
      changed_drive->media_dirty = TRUE;
      if (fresh_monitor || proof_same_event) {
        changed_drive->monitor_proof_state = FATSO_MONITOR_PROOF_CONSUMED;
        changed_drive->monitor_proof_interrupt = NULL;
        changed_drive->monitor_proof_caller = NULL;
      } else if (physical_changed) {
        changed_drive->monitor_proof_state = FATSO_MONITOR_PROOF_PRECLAIMED;
        changed_drive->monitor_proof_interrupt = candidate;
        changed_drive->monitor_proof_caller = NULL;
        changed_drive->monitor_serial = expected_serial;
        changed_drive->monitor_change = changes[number];
      }
      promoted = TRUE;
      suppress = TRUE;
    } else if (changed_drive->native_change_interrupt == NULL &&
               physical_changed &&
               (changed_drive->monitor_proof_state ==
                    FATSO_MONITOR_PROOF_NONE ||
                ((changed_drive->monitor_proof_state ==
                      FATSO_MONITOR_PROOF_FRESH ||
                  changed_drive->monitor_proof_state ==
                      FATSO_MONITOR_PROOF_CONSUMED) &&
                 !proof_current)) &&
               (changed_drive->provisional_native_interrupt == NULL ||
                (changed_drive->provisional_native_interrupt == candidate &&
                 changed_drive->provisional_native_serial == expected_serial &&
                 changed_drive->provisional_native_change ==
                     changes[number]))) {
      changed_drive->monitor_proof_state = FATSO_MONITOR_PROOF_NONE;
      changed_drive->monitor_proof_caller = NULL;
      changed_drive->provisional_native_interrupt = candidate;
      changed_drive->provisional_native_caller = caller;
      changed_drive->provisional_native_serial = expected_serial;
      changed_drive->provisional_native_change = changes[number];
      provisional = TRUE;
      suppress = TRUE;
    }
    if (suppress) {
      record_cause_trace(changed_drive, candidate, caller, changes[number],
                         FATSO_CAUSEF_NATIVE_CANDIDATE |
                             FATSO_CAUSEF_SUPPRESSED | FATSO_CAUSEF_GATED |
                             (provisional ? FATSO_CAUSEF_PROVISIONAL : 0));
    }
  }

  if (!suppress && gate_owned) {
    int current_released = FALSE;

    for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
      struct FatsoDrive *drive = &base->drives[drive_number];
      const struct Interrupt *release;

      if (drive->monitor_proof_state == FATSO_MONITOR_PROOF_FRESH) {
        drive->monitor_proof_state = FATSO_MONITOR_PROOF_CONSUMED;
        drive->monitor_proof_caller = NULL;
      }
      release = detach_provisional(drive, TRUE);
      if (release != NULL) {
        if (release == candidate)
          current_released = TRUE;
        original(release, SysBase);
      }
      if ((queried_mask & (1UL << drive_number)) &&
          (eligible_mask & (1UL << drive_number))) {
        record_cause_trace(drive, candidate, caller, changes[drive_number],
                           FATSO_CAUSEF_GATED | FATSO_CAUSEF_GATE_FAILED);
      }
    }
    if (!current_released)
      original(candidate, SysBase);
  }

  gate->candidate = NULL;
  gate->caller = NULL;
  gate->active = FALSE;
  gate->conflicted = FALSE;
  Enable();

  if (promoted)
    signal_worker(base);
  return 0;

finished:
  Disable();
  gate->candidate = NULL;
  gate->caller = NULL;
  gate->active = FALSE;
  gate->conflicted = FALSE;
  Enable();
  return 0;
}

static void
exec_cause_hook(register const struct Interrupt *interrupt __asm("a1"),
                register struct ExecBase *exec_base __asm("a6")) {
  struct FatsoDeviceBase *base = hook_device;
  struct FatsoDrive *monitor_drive = NULL;
  struct FatsoDrive *native_drive = NULL;
  struct FatsoCauseGate *gate;
  FatsoCauseVector original;
  APTR caller = __builtin_return_address(0);
  ULONG drive_number;
  int candidate_signature;

  if (base == NULL)
    return;
  original = base->hook.original_cause;
  if (original == NULL)
    return;

  Disable();
  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    struct FatsoDrive *drive = &base->drives[drive_number];

    if (!(base->hook.active_mask & (1UL << drive_number)))
      continue;
    if (interrupt == &drive->change_interrupt)
      monitor_drive = drive;
    if (interrupt != NULL && interrupt == drive->native_change_interrupt)
      native_drive = drive;
  }
  if (monitor_drive != NULL)
    monitor_drive->scheduled_monitor_caller = caller;
  Enable();

  if (monitor_drive != NULL) {
    record_cause_trace(monitor_drive, interrupt, caller,
                       monitor_drive->physical_change,
                       FATSO_CAUSEF_PHYSICAL_MONITOR);
    original(interrupt, exec_base);
    return;
  }

  candidate_signature =
      interrupt != NULL && interrupt->is_Node.ln_Type == NT_INTERRUPT &&
      interrupt->is_Node.ln_Pri == 0 && interrupt->is_Node.ln_Name == NULL;
  if (native_drive == NULL && !candidate_signature) {
    original(interrupt, exec_base);
    return;
  }

  gate = &base->hook.gate;
  Disable();
  if (gate->active) {
    int coalesced = gate->candidate == interrupt;

    if (!coalesced)
      gate->conflicted = TRUE;
    Enable();
    if (!coalesced)
      original(interrupt, exec_base);
    return;
  }
  gate->candidate = interrupt;
  gate->caller = caller;
  gate->conflicted = FALSE;
  gate->active = TRUE;
  Enable();
  original(&gate->interrupt, exec_base);
}

static void fill_cause_trace(struct FatsoDrive *drive,
                             struct FatsoCauseTraceRead *read) {
  struct FatsoCauseTrace *trace = &drive->cause_trace;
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

static LONG install_trackdisk_hook(struct FatsoDrive *drive) {
  struct FatsoDeviceBase *base = drive->base;
  struct Device *physical_device;
  FatsoDeviceIOVector old_begin;
  FatsoDeviceIOVector old_abort;
  FatsoCauseVector old_cause;
  ULONG drive_number;
  ULONG active_bit = 1UL << drive->physical_number;
  LONG result = IOERR_OPENFAIL;

  if (base->hook.active_mask & active_bit)
    return 0;
  if (!drive->media_valid || drive->media_dirty ||
      drive->media_class != FATSO_MEDIA_ABSENT)
    return TDERR_DiskChanged;
  if (base->hook.failed)
    return IOERR_OPENFAIL;
  if (drive->hook_failed || !drive->initialized || !drive->backing_open ||
      !drive->change_ready || !drive->quick_open || drive->quick_failed ||
      drive->backing == NULL || drive->change_request == NULL ||
      drive->quick_request == NULL || drive->backing->io_Device == NULL ||
      drive->backing->io_Unit == NULL ||
      drive->physical_unit != drive->backing->io_Unit ||
      drive->change_request->io_Device != drive->backing->io_Device ||
      drive->change_request->io_Unit != drive->backing->io_Unit ||
      drive->quick_request->io_Device != drive->backing->io_Device ||
      drive->quick_request->io_Unit != drive->backing->io_Unit ||
      !same_name(drive->backing->io_Device->dd_Library.lib_Node.ln_Name,
                 FATSO_PHYSICAL_DEVICE)) {
    drive->hook_failed = TRUE;
    return IOERR_OPENFAIL;
  }
  physical_device = drive->backing->io_Device;
  if (base->hook.installed && physical_device != base->hook.physical_device) {
    drive->hook_failed = TRUE;
    return IOERR_OPENFAIL;
  }
  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    if ((base->hook.active_mask & (1UL << drive_number)) &&
        base->drives[drive_number].physical_unit == drive->physical_unit) {
      drive->hook_failed = TRUE;
      return IOERR_OPENFAIL;
    }
  }

  Forbid();
  Disable();
  if (base->hook.active_mask & active_bit) {
    result = 0;
    goto finished;
  }
  /* Close the gap between the worker's classification and activation. A
     pending insertion interrupt runs after publication; an already-observed
     transition makes only this drive's attempt fail. */
  if (!drive->media_valid || drive->media_dirty ||
      drive->media_class != FATSO_MEDIA_ABSENT) {
    result = TDERR_DiskChanged;
    goto finished;
  }
  if (base->hook.failed)
    goto finished;
  if (base->hook.installed && physical_device != base->hook.physical_device) {
    drive->hook_failed = TRUE;
    goto finished;
  }
  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    if ((base->hook.active_mask & (1UL << drive_number)) &&
        base->drives[drive_number].physical_unit == drive->physical_unit) {
      drive->hook_failed = TRUE;
      goto finished;
    }
  }

  /* Existing physical clients may have cached any value up to this drive's
     current physical epoch. Seed only the selected virtual views above it. */
  {
    ULONG next_epoch = drive->physical_change;

    if (next_epoch < drive->logical[FATSO_VIEW_FAT].change_number)
      next_epoch = drive->logical[FATSO_VIEW_FAT].change_number;
    if (next_epoch < drive->logical[FATSO_VIEW_NATIVE].change_number)
      next_epoch = drive->logical[FATSO_VIEW_NATIVE].change_number;
    if (next_epoch == 0xffffffffUL) {
      drive->hook_failed = TRUE;
      goto finished;
    }
    next_epoch++;
    drive->logical[FATSO_VIEW_FAT].change_number = next_epoch;
    drive->logical[FATSO_VIEW_NATIVE].change_number = next_epoch;
  }

  if (!base->hook.installed) {
    base->hook.physical_device = physical_device;
    hook_device = base;
    old_begin = (FatsoDeviceIOVector)SetFunction(
        &physical_device->dd_Library, DEV_BEGINIO,
        (ULONG (*)())trackdisk_begin_io_hook);
    base->hook.original_begin_io = old_begin;
    old_abort = (FatsoDeviceIOVector)SetFunction(
        &physical_device->dd_Library, DEV_ABORTIO,
        (ULONG (*)())trackdisk_abort_io_hook);
    base->hook.original_abort_io = old_abort;
    old_cause = (FatsoCauseVector)SetFunction((struct Library *)SysBase,
                                              FATSO_LVO_CAUSE,
                                              (ULONG (*)())exec_cause_hook);
    base->hook.original_cause = old_cause;
    if (old_begin == NULL || old_abort == NULL || old_cause == NULL) {
      SetFunction((struct Library *)SysBase, FATSO_LVO_CAUSE,
                  (ULONG (*)())old_cause);
      SetFunction(&physical_device->dd_Library, DEV_ABORTIO,
                  (ULONG (*)())old_abort);
      SetFunction(&physical_device->dd_Library, DEV_BEGINIO,
                  (ULONG (*)())old_begin);
      base->hook.original_begin_io = NULL;
      base->hook.original_abort_io = NULL;
      base->hook.original_cause = NULL;
      base->hook.physical_device = NULL;
      hook_device = NULL;
      base->hook.failed = TRUE;
      goto finished;
    }
    base->hook.installed = TRUE;
    base->hook.cause_installed = TRUE;
  }
  base->hook.active_mask |= active_bit;
  result = 0;

finished:
  Enable();
  Permit();
  return result;
}

static void forward_hook_command(struct FatsoDrive *drive,
                                 struct IOStdReq *outer) {
  struct IOStdReq *inner = drive->backing;
  ULONG transition_serial = drive->transition_serial;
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

    inner_ext->iotd_Count = drive->physical_change;
    inner_ext->iotd_SecLabel = NULL;
    if (command_is_extended(outer->io_Command)) {
      struct IOExtTD *outer_ext = (struct IOExtTD *)outer;

      if (!motor_off && drive->logical[FATSO_VIEW_NATIVE].change_number >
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
  validate_forwarded_protection(drive, physical, transition_serial, outer);
}

static void route_hook_command(struct FatsoDrive *drive, struct IORequest *io) {
  struct IOStdReq *outer = (struct IOStdReq *)io;
  LONG error = refresh_media(drive);
  int visible;

  if (error != 0) {
    io->io_Error = error;
    return;
  }

  visible = logical_media_visible(&drive->logical[FATSO_VIEW_NATIVE],
                                  drive->media_class);
  if (io->io_Command == TD_CHANGENUM) {
    outer->io_Actual = drive->logical[FATSO_VIEW_NATIVE].change_number;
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

  forward_hook_command(drive, outer);
}

static void route_command(struct FatsoDrive *drive, struct IORequest *io) {
  struct FatsoLogicalUnit *logical = NULL;
  struct IOStdReq *outer = (struct IOStdReq *)io;
  LONG error;
  int visible;

  if (drive_from_io(drive->base, io, &logical) != drive) {
    io->io_Error = IOERR_OPENFAIL;
    return;
  }
  if (io->io_Command == FATSO_CMD_INSTALL_HOOK) {
    error = refresh_media(drive);
    io->io_Error = error != 0 ? error : install_trackdisk_hook(drive);
    return;
  }

  error = refresh_media(drive);
  if (error != 0) {
    io->io_Error = error;
    return;
  }

  visible = logical_media_visible(logical, drive->media_class);
  switch (io->io_Command) {
  case TD_CHANGENUM:
    outer->io_Actual = logical->change_number;
    return;
  case TD_CHANGESTATE:
    outer->io_Actual = visible ? 0 : 1;
    return;
  case TD_PROTSTATUS:
    if (!visible) {
      outer->io_Actual = 1;
      return;
    }
    break;
  case TD_GETGEOMETRY:
    if (logical->view == FATSO_VIEW_FAT && visible) {
      if (!drive->fat_geometry_valid) {
        io->io_Error = TDERR_DiskChanged;
      } else if (outer->io_Data == NULL ||
                 outer->io_Length < sizeof(struct DriveGeometry)) {
        io->io_Error = IOERR_BADLENGTH;
      } else {
        copy_bytes((UBYTE *)outer->io_Data, (const UBYTE *)&drive->fat_geometry,
                   sizeof(struct DriveGeometry));
        outer->io_Actual = sizeof(struct DriveGeometry);
      }
      return;
    }
    break;
  default:
    break;
  }

  if (!visible && command_requires_visible_media(io->io_Command) &&
      !((io->io_Command == TD_MOTOR || io->io_Command == ETD_MOTOR) &&
        outer->io_Length == 0)) {
    io->io_Error = TDERR_DiskChanged;
    return;
  }
  forward_command(drive, logical, outer);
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

static void signal_worker(struct FatsoDeviceBase *base) {
  struct Task *worker;

  Disable();
  worker = base->worker.task;
  Enable();
  if (worker != NULL)
    Signal(worker, FATSO_WORK_SIGNAL);
}

static int start_worker(struct FatsoDeviceBase *base) {
  struct Task *worker;

  /* Serialize the static task-entry handoff. Forbid also prevents the newly
     created worker from running until its pointer has been published. */
  Forbid();
  worker = base->worker.task;
  if (worker == NULL && !base->worker.failed) {
    base->worker.starting = TRUE;
    worker_device = base;
    worker =
        CreateTask((CONST_STRPTR) "fatso.device worker", FATSO_WORKER_PRIORITY,
                   (APTR)device_worker, FATSO_WORKER_STACK);
    if (worker != NULL)
      base->worker.task = worker;
    else
      base->worker.failed = TRUE;
    base->worker.starting = FALSE;
  }
  Permit();

  signal_worker(base);
  return worker != NULL && !base->worker.failed;
}

static void free_failed_backing(struct FatsoDrive *drive) {
  if (drive->backing_open) {
    CloseDevice((struct IORequest *)drive->backing);
    drive->backing_open = FALSE;
  }
  if (drive->sector != NULL) {
    FreeMem(drive->sector, FATSO_SECTOR_SIZE);
    drive->sector = NULL;
  }
  if (drive->backing != NULL) {
    DeleteIORequest((struct IORequest *)drive->backing);
    drive->backing = NULL;
  }
  if (drive->backing_port != NULL) {
    DeleteMsgPort(drive->backing_port);
    drive->backing_port = NULL;
  }
  drive->physical_unit = NULL;
}

static void initialize_drive(struct FatsoDrive *drive) {
  drive->initialization_attempted = TRUE;
  drive->backing_port = CreateMsgPort();
  if (drive->backing_port != NULL) {
    drive->backing = (struct IOStdReq *)CreateIORequest(drive->backing_port,
                                                        sizeof(struct IOExtTD));
  }
  if (drive->backing != NULL &&
      OpenDevice((CONST_STRPTR)FATSO_PHYSICAL_DEVICE, drive->physical_number,
                 (struct IORequest *)drive->backing, 0) == 0) {
    drive->backing_open = TRUE;
    drive->physical_unit = drive->backing->io_Unit;
    drive->sector = AllocMem(FATSO_SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP);
  }
  if (!drive->backing_open || drive->sector == NULL) {
    free_failed_backing(drive);
    drive->failed = TRUE;
    drive->change_failed = TRUE;
    fail_change_waiters(drive, IOERR_OPENFAIL);
    return;
  }

  setup_quick_change_query(drive);
  setup_physical_change_monitor(drive);
  drive->initialized = TRUE;
}

static void device_worker(void) {
  struct FatsoDeviceBase *base = worker_device;
  struct IORequest *outer;
  ULONG drive_number;

  Disable();
  base->worker.task = FindTask(NULL);
  Enable();

  for (;;) {
    for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
      struct FatsoDrive *drive = &base->drives[drive_number];

      if (drive->start_requested && !drive->initialization_attempted)
        initialize_drive(drive);
      if (drive->quick_inflight)
        recover_async_quick_query(drive);
      if (!drive->failed && drive->initialized && drive->media_dirty)
        refresh_media(drive);
      if (!drive->initialized && !drive->failed)
        continue;

      while ((outer = claim_request(&drive->pending, &drive->active_outer)) !=
             NULL) {
        if (drive->failed)
          outer->io_Error = IOERR_OPENFAIL;
        else
          route_command(drive, outer);
        complete_claimed_request(outer, &drive->active_outer);
      }
      while ((outer = claim_request(&drive->hook_pending,
                                    &drive->active_hook)) != NULL) {
        if (drive->failed)
          outer->io_Error = IOERR_OPENFAIL;
        else
          route_hook_command(drive, outer);
        complete_claimed_request(outer, &drive->active_hook);
      }
    }
    Wait(FATSO_WORK_SIGNAL);
  }
}

static struct FatsoDeviceBase *
device_init(register struct FatsoDeviceBase *base __asm("d0"),
            register BPTR seg_list __asm("a0"),
            register struct ExecBase *exec_base __asm("a6")) {
  union FatsoGateInterruptCode gate_code;
  ULONG drive_number;
  ULONG view;

  SysBase = exec_base;
  base->seg_list = seg_list;
  base->device.dd_Library.lib_Revision = FATSO_DEVICE_REVISION;
  base->worker.task = NULL;
  base->worker.starting = FALSE;
  base->worker.failed = FALSE;
  base->hook.physical_device = NULL;
  base->hook.original_begin_io = NULL;
  base->hook.original_abort_io = NULL;
  base->hook.original_cause = NULL;
  gate_code.typed = cause_gate_interrupt;
  base->hook.gate.interrupt.is_Node.ln_Type = NT_INTERRUPT;
  base->hook.gate.interrupt.is_Node.ln_Pri = 32;
  base->hook.gate.interrupt.is_Node.ln_Name = (char *)"fatso.device cause gate";
  base->hook.gate.interrupt.is_Data = &base->hook.gate;
  base->hook.gate.interrupt.is_Code = gate_code.exec;
  base->hook.gate.base = base;
  base->hook.gate.candidate = NULL;
  base->hook.gate.caller = NULL;
  base->hook.gate.active = FALSE;
  base->hook.gate.conflicted = FALSE;
  base->hook.active_mask = 0;
  base->hook.installed = FALSE;
  base->hook.cause_installed = FALSE;
  base->hook.failed = FALSE;

  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    struct FatsoDrive *drive = &base->drives[drive_number];

    drive->base = base;
    drive->physical_number = drive_number;
    NewList(&drive->pending);
    NewList(&drive->hook_pending);
    drive->backing_port = NULL;
    drive->backing = NULL;
    drive->change_port = NULL;
    drive->change_request = NULL;
    drive->quick_port = NULL;
    drive->quick_request = NULL;
    drive->active_outer = NULL;
    drive->active_hook = NULL;
    drive->physical_unit = NULL;
    drive->native_change_interrupt = NULL;
    drive->pending_native_interrupt = NULL;
    drive->provisional_native_interrupt = NULL;
    drive->monitor_proof_interrupt = NULL;
    drive->provisional_native_caller = NULL;
    drive->scheduled_monitor_caller = NULL;
    drive->monitor_proof_caller = NULL;
    drive->cause_trace.version = FATSO_CAUSE_TRACE_VERSION;
    drive->cause_trace.size = sizeof(drive->cause_trace);
    drive->cause_trace.total = 0;
    drive->cause_trace.count = 0;
    clear_bytes((UBYTE *)&drive->fat_geometry, sizeof(drive->fat_geometry));
    drive->sector = NULL;
    drive->physical_change = 0;
    drive->provisional_native_change = 0;
    drive->provisional_native_serial = 0;
    drive->monitor_change = 0;
    drive->monitor_serial = 0;
    drive->transition_serial = 0;
    drive->published_serial = 0;
    drive->media_class = FATSO_MEDIA_UNKNOWN;
    drive->start_requested = FALSE;
    drive->initialization_attempted = FALSE;
    drive->initialized = FALSE;
    drive->failed = FALSE;
    drive->hook_failed = FALSE;
    drive->backing_open = FALSE;
    drive->change_backing_open = FALSE;
    drive->quick_open = FALSE;
    drive->quick_inflight = FALSE;
    drive->quick_failed = FALSE;
    drive->change_active = FALSE;
    drive->change_failed = FALSE;
    drive->change_ready = FALSE;
    drive->monitor_proof_state = FATSO_MONITOR_PROOF_NONE;
    drive->fat_geometry_valid = FALSE;
    drive->media_valid = FALSE;
    drive->media_dirty = TRUE;
    for (view = 0; view < FATSO_VIEW_COUNT; view++) {
      struct FatsoLogicalUnit *logical = &drive->logical[view];

      NewList(&logical->change_waiters);
      logical->change_number = 0;
      logical->drive = drive;
      logical->view = (enum FatsoLogicalView)view;
      logical->number = view == FATSO_VIEW_FAT
                            ? FATSO_FAT_UNIT_FIRST + drive_number
                            : FATSO_NATIVE_UNIT_FIRST + drive_number;
    }
  }
  return base;
}

static LONG device_open(register struct IORequest *io __asm("a1"),
                        register ULONG unit_number __asm("d0"),
                        register ULONG flags __asm("d1"),
                        register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoDrive *drive;
  struct FatsoLogicalUnit *logical;
  int failed;

  (void)flags;
  logical = logical_from_public_unit(base, unit_number);
  if (logical == NULL || unit_number >= FATSO_PUBLIC_UNIT_COUNT ||
      io->io_Message.mn_Length < sizeof(struct IOStdReq)) {
    io->io_Device = NULL;
    io->io_Unit = NULL;
    io->io_Error = IOERR_OPENFAIL;
    return IOERR_OPENFAIL;
  }

  drive = logical->drive;
  Disable();
  failed = drive->failed || base->worker.failed;
  if (!failed)
    drive->start_requested = TRUE;
  Enable();
  if (failed || !start_worker(base)) {
    io->io_Device = NULL;
    io->io_Unit = NULL;
    io->io_Error = IOERR_OPENFAIL;
    return IOERR_OPENFAIL;
  }

  /* Physical initialization stays asynchronous. Once a public unit has been
     accepted, any missing-drive failure is reported by its I/O requests. */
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
  struct FatsoLogicalUnit *logical = logical_from_unit(base, io->io_Unit);

  io->io_Unit = NULL;
  io->io_Device = NULL;
  if (logical != NULL) {
    if (logical->unit.unit_OpenCnt != 0)
      logical->unit.unit_OpenCnt--;
    if (base->device.dd_Library.lib_OpenCnt != 0)
      base->device.dd_Library.lib_OpenCnt--;
  }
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

  if (library->lib_OpenCnt != 0 || base->worker.task != NULL ||
      base->worker.starting) {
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
  struct FatsoDrive *drive;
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
  drive = drive_from_io(base, io, &logical);
  if (io->io_Device != (struct Device *)base || drive == NULL) {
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
      fill_hook_status(base, drive, (struct FatsoHookStatus *)std->io_Data);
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
      fill_cause_trace(drive, (struct FatsoCauseTraceRead *)std->io_Data);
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
    std->io_Actual = drive->media_valid && !drive->media_dirty &&
                             logical_media_visible(logical, drive->media_class)
                         ? 0
                         : 1;
    finish_immediate(io);
    return;
  }
  if (io->io_Command == TD_ADDCHANGEINT) {
    register_change_waiter(logical, io);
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
#ifdef CMD_FLUSH
    case CMD_FLUSH:
      break;
#endif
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
  if (drive->failed) {
    Enable();
    io->io_Error = IOERR_OPENFAIL;
    ReplyMsg(&io->io_Message);
    return;
  }
  AddTail(&drive->pending, &io->io_Message.mn_Node);
  Enable();
  signal_worker(base);
}

static struct FatsoDrive *
active_drive_from_physical_io(struct FatsoDeviceBase *base,
                              struct Device *device, struct IORequest *io) {
  ULONG drive_number;

  if (device != base->hook.physical_device || io == NULL ||
      io->io_Device != device)
    return NULL;
  for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
    struct FatsoDrive *drive = &base->drives[drive_number];

    if ((base->hook.active_mask & (1UL << drive_number)) &&
        io->io_Unit == drive->physical_unit)
      return drive;
  }
  return NULL;
}

static void
trackdisk_begin_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6")) {
  struct FatsoDeviceBase *base = hook_device;
  struct FatsoDrive *drive;
  struct IOStdReq *std;

  if (base == NULL)
    return;
  if (base->hook.original_begin_io == NULL)
    return;
  drive = active_drive_from_physical_io(base, device, io);
  if (device == base->hook.physical_device && io != NULL &&
      io->io_Device == device && io->io_Command == TD_REMCHANGEINT &&
      io->io_Message.mn_Length >= sizeof(struct IOStdReq)) {
    APTR removed = ((struct IOStdReq *)io)->io_Data;
    const struct Interrupt *release = NULL;
    const struct Interrupt *release_pending = NULL;

    if (removed == NULL) {
      base->hook.original_begin_io(io, device);
      return;
    }

    /* Revoke every delayed reference before the owner may reclaim its
       Interrupt structure, then serialize that revocation with removal. */
    Disable();
    if (removed == base->hook.gate.candidate) {
      base->hook.gate.candidate = NULL;
      base->hook.gate.conflicted = TRUE;
    }
    {
      ULONG drive_number;

      for (drive_number = 0; drive_number < FATSO_DRIVE_COUNT; drive_number++) {
        struct FatsoDrive *owner = &base->drives[drive_number];
        int native_removed = removed == owner->native_change_interrupt ||
                             removed == owner->pending_native_interrupt ||
                             removed == owner->provisional_native_interrupt;

        if (removed == &owner->change_interrupt) {
          release = detach_provisional(owner, FALSE);
          release_pending = owner->pending_native_interrupt;
          owner->pending_native_interrupt = NULL;
          owner->monitor_proof_state = FATSO_MONITOR_PROOF_NONE;
          owner->monitor_proof_interrupt = NULL;
          owner->scheduled_monitor_caller = NULL;
          owner->monitor_proof_caller = NULL;
          owner->change_ready = FALSE;
          owner->change_active = FALSE;
          owner->hook_failed = TRUE;
          base->hook.active_mask &= ~(1UL << owner->physical_number);
        }
        if (removed == owner->provisional_native_interrupt)
          detach_provisional(owner, FALSE);
        if (removed == owner->pending_native_interrupt)
          owner->pending_native_interrupt = NULL;
        if (removed == owner->native_change_interrupt)
          owner->native_change_interrupt = NULL;
        if (native_removed || removed == owner->monitor_proof_interrupt) {
          owner->monitor_proof_state = FATSO_MONITOR_PROOF_NONE;
          owner->monitor_proof_interrupt = NULL;
          owner->monitor_proof_caller = NULL;
        }
      }
    }
    if (release != NULL && release != removed &&
        base->hook.original_cause != NULL)
      base->hook.original_cause(release, SysBase);
    if (release_pending != NULL && release_pending != removed &&
        release_pending != release && base->hook.original_cause != NULL)
      base->hook.original_cause(release_pending, SysBase);
    base->hook.original_begin_io(io, device);
    Enable();
    return;
  }
  if (drive == NULL || io == (struct IORequest *)drive->backing ||
      io == (struct IORequest *)drive->change_request ||
      io == (struct IORequest *)drive->quick_request) {
    base->hook.original_begin_io(io, device);
    return;
  }
  if (hook_command_is_direct(io->io_Command)) {
    base->hook.original_begin_io(io, device);
    return;
  }
  if (io->io_Message.mn_Length < sizeof(struct IOStdReq)) {
    base->hook.original_begin_io(io, device);
    return;
  }
  if (io->io_Command == CMD_FLUSH) {
    fail_request_list(&drive->hook_pending, IOERR_ABORTED);
    base->hook.original_begin_io(io, device);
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
    std->io_Actual = drive->logical[FATSO_VIEW_NATIVE].change_number;
    finish_immediate(io);
    return;
  }
  if (io->io_Command == TD_CHANGESTATE) {
    std->io_Actual =
        drive->media_valid && !drive->media_dirty &&
                logical_media_visible(&drive->logical[FATSO_VIEW_NATIVE],
                                      drive->media_class)
            ? 0
            : 1;
    finish_immediate(io);
    return;
  }

  io->io_Flags &= ~IOF_QUICK;
  Disable();
  if (drive->failed) {
    Enable();
    io->io_Error = IOERR_OPENFAIL;
    ReplyMsg(&io->io_Message);
    return;
  }
  AddTail(&drive->hook_pending, &io->io_Message.mn_Node);
  Enable();
  signal_worker(base);
}

static void
trackdisk_abort_io_hook(register struct IORequest *io __asm("a1"),
                        register struct Device *device __asm("a6")) {
  struct FatsoDeviceBase *base = hook_device;
  struct FatsoDrive *drive;
  struct Node *node;
  int queued = FALSE;
  int active = FALSE;

  if (base == NULL)
    return;
  if (base->hook.original_abort_io == NULL)
    return;
  drive = active_drive_from_physical_io(base, device, io);
  if (drive == NULL || io == (struct IORequest *)drive->backing ||
      io == (struct IORequest *)drive->change_request ||
      io == (struct IORequest *)drive->quick_request) {
    base->hook.original_abort_io(io, device);
    return;
  }

  Disable();
  for (node = drive->hook_pending.lh_Head; node->ln_Succ != NULL;
       node = node->ln_Succ) {
    if (node == &io->io_Message.mn_Node) {
      Remove(node);
      queued = TRUE;
      break;
    }
  }
  active = drive->active_hook == io;
  if (queued) {
    io->io_Error = IOERR_ABORTED;
    ReplyMsg(&io->io_Message);
  }
  Enable();

  if (!queued && !active)
    base->hook.original_abort_io(io, device);
}

static void device_abort_io(register struct IORequest *io __asm("a1"),
                            register struct FatsoDeviceBase *base __asm("a6")) {
  struct FatsoLogicalUnit *logical;
  struct FatsoDrive *drive = drive_from_io(base, io, &logical);
  struct Node *node;
  int queued = FALSE;

  if (io->io_Device != (struct Device *)base || logical == NULL)
    return;

  Disable();
  if (remove_change_waiter(logical, io)) {
    queued = TRUE;
  }
  for (node = drive->pending.lh_Head; !queued && node->ln_Succ != NULL;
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
