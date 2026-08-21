/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <devices/trackdisk.h>
#include <exec/errors.h>
#include <exec/interrupts.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <exec/types.h>
#include <proto/exec.h>
#include <stddef.h>
#include <string.h>

#include "fatso.h"
#include "io_limits.h"
#include "trace.h"

struct FatsoTaskBinding {
  struct FatsoTaskBinding *next;
  struct Task *task;
  struct FatsoVolume *volume;
};

struct FatsoChangeMonitor {
  struct MsgPort *port;
  struct IOStdReq *io;
  struct Interrupt interrupt;
  struct Task *task;
  volatile ULONG transition_serial;
  volatile ULONG notified_serial;
  volatile BYTE pending;
  volatile BYTE stopping;
  BYTE active;
  BYTE opened;
  BYTE remove_safe;
};

static struct FatsoTaskBinding *fatso_task_bindings;

/* RDB partitions can have separate handler tasks while sharing the same
   physical device/unit. Serialize synchronous requests because not every
   device driver or hardfile backend safely queues requests from both tasks. */
static struct SignalSemaphore fatso_io_semaphore;
static BYTE fatso_io_semaphore_ready = FALSE;

#define FATSO_NSCMD_DEVICEQUERY 0x4000
#define FATSO_NSDEVTYPE_TRACKDISK 5

struct FatsoNSDeviceQueryResult {
  ULONG format;
  ULONG size_available;
  UWORD device_type;
  UWORD device_subtype;
  UWORD *supported_commands;
};

static ULONG __attribute__((noinline, used)) fatso_change_interrupt(
    register struct FatsoChangeMonitor *monitor __asm("a1")) {
  if (monitor != NULL && !monitor->stopping) {
    monitor->notified_serial = monitor->transition_serial;
    monitor->pending = TRUE;
    Signal(monitor->task, 1UL << monitor->port->mp_SigBit);
  }
  return 0;
}

static void free_change_monitor(struct FatsoVolume *vol) {
  struct FatsoChangeMonitor *monitor = vol->change_monitor;

  if (monitor == NULL)
    return;
  vol->change_monitor = NULL;
  if (monitor->opened)
    CloseDevice((struct IORequest *)monitor->io);
  if (monitor->io != NULL)
    DeleteIORequest((struct IORequest *)monitor->io);
  if (monitor->port != NULL)
    DeleteMsgPort(monitor->port);
  FreeVec(monitor);
}

static void fatso_do_io(struct IORequest *request) {
  Forbid();
  if (!fatso_io_semaphore_ready) {
    InitSemaphore(&fatso_io_semaphore);
    fatso_io_semaphore_ready = TRUE;
  }
  Permit();

  ObtainSemaphore(&fatso_io_semaphore);
  DoIO(request);
  ReleaseSemaphore(&fatso_io_semaphore);
}

int fatso_disk_has_change_number(struct FatsoVolume *vol) {
  return vol->change_number_support == FATSO_CAP_SUPPORTED;
}

ULONG fatso_disk_change_signal_mask(struct FatsoVolume *vol) {
  struct FatsoChangeMonitor *monitor = vol->change_monitor;

  return monitor != NULL && monitor->active ? 1UL << monitor->port->mp_SigBit
                                            : 0;
}

int fatso_disk_take_change(struct FatsoVolume *vol) {
  struct FatsoChangeMonitor *monitor = vol->change_monitor;
  BYTE pending;
  BYTE current;

  if (monitor == NULL)
    return FALSE;

  Disable();
  pending = monitor->pending;
  current = monitor->notified_serial == monitor->transition_serial;
  if (!vol->inhibited)
    monitor->pending = FALSE;
  Enable();

  if (monitor->active && CheckIO((struct IORequest *)monitor->io) != NULL) {
    WaitIO((struct IORequest *)monitor->io);
    monitor->active = FALSE;
    free_change_monitor(vol);
  }
  return !vol->inhibited && pending != FALSE && current != FALSE;
}

void fatso_disk_note_reidentify(struct FatsoVolume *vol) {
  struct FatsoChangeMonitor *monitor = vol->change_monitor;

  if (monitor == NULL)
    return;
  Disable();
  monitor->transition_serial++;
  Enable();
}

LONG fatso_disk_stop_change_monitor(struct FatsoVolume *vol) {
  struct FatsoChangeMonitor *monitor = vol->change_monitor;
  struct IORequest *request;
  int completed;

  if (monitor == NULL)
    return 0;
  request = (struct IORequest *)monitor->io;

  Disable();
  completed = monitor->active && CheckIO(request) != NULL;
  if (completed) {
    monitor->active = FALSE;
  } else if (monitor->active && monitor->remove_safe) {
    monitor->stopping = TRUE;
    monitor->io->io_Command = TD_REMCHANGEINT;
    monitor->io->io_Flags = 0;
    monitor->io->io_Data = &monitor->interrupt;
    monitor->io->io_Length = sizeof(monitor->interrupt);
    monitor->io->io_Offset = 0;
    monitor->io->io_Actual = 0;
  }
  Enable();

  if (completed) {
    WaitIO(request);
  } else if (monitor->active) {
    if (!monitor->remove_safe)
      return ERROR_OBJECT_IN_USE;
    fatso_do_io(request);
    if (monitor->io->io_Error != 0) {
      monitor->stopping = FALSE;
      return ERROR_OBJECT_IN_USE;
    }
    monitor->active = FALSE;
  }

  free_change_monitor(vol);
  return 0;
}

static struct FatsoTaskBinding *find_task_binding(struct Task *task) {
  struct FatsoTaskBinding *binding;

  for (binding = fatso_task_bindings; binding != NULL;
       binding = binding->next) {
    if (binding->task == task) {
      return binding;
    }
  }
  return NULL;
}

static struct FatsoVolume *find_current_task_volume(void) {
  struct Task *task = FindTask(NULL);
  struct FatsoTaskBinding *binding;

  Forbid();
  binding = find_task_binding(task);
  Permit();
  return binding != NULL ? binding->volume : NULL;
}

struct FatsoFatFsState *fatso_current_fatfs_state(void) {
  struct FatsoVolume *vol = find_current_task_volume();

  return vol != NULL ? &vol->fatfs_state : NULL;
}

LONG fatso_current_media_error(void) {
  struct FatsoVolume *vol = find_current_task_volume();

  return vol != NULL ? vol->media_error : 0;
}

int fatso_bind_task_volume(struct FatsoVolume *vol) {
  struct Task *task = FindTask(NULL);
  struct FatsoTaskBinding *binding;

  if (task == NULL || vol == NULL) {
    return 0;
  }

  /* Always create a fresh head binding. If a task died before normal cleanup
     and Exec later reuses its Task address, an older leaked entry must never
     become the state of the new handler/tool instance. */
  binding = AllocMem(sizeof(*binding), MEMF_PUBLIC | MEMF_CLEAR);
  if (binding == NULL) {
    return 0;
  }

  binding->task = task;
  binding->volume = vol;
  Forbid();
  binding->next = fatso_task_bindings;
  fatso_task_bindings = binding;
  Permit();
  return 1;
}

void fatso_unbind_task_volume(void) {
  struct Task *task = FindTask(NULL);
  struct FatsoTaskBinding **link;
  struct FatsoTaskBinding *binding = NULL;

  if (task == NULL) {
    return;
  }

  Forbid();
  for (link = &fatso_task_bindings; *link != NULL; link = &(*link)->next) {
    if ((*link)->task == task) {
      binding = *link;
      *link = binding->next;
      break;
    }
  }
  Permit();

  if (binding != NULL) {
    FreeMem(binding, sizeof(*binding));
  }
}

static int same_device_name(const char *a, const char *b) {
  while (*a != '\0' && *b != '\0') {
    char ca = *a++;
    char cb = *b++;
    if (ca >= 'A' && ca <= 'Z')
      ca = ca - 'A' + 'a';
    if (cb >= 'A' && cb <= 'Z')
      cb = cb - 'A' + 'a';
    if (ca != cb)
      return 0;
  }

  return *a == '\0' && *b == '\0';
}

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;

  if (de == NULL || offset > table[DE_TABLESIZE]) {
    return fallback;
  }

  return table[offset];
}

static int envec_has_value(struct DosEnvec *de, ULONG offset) {
  ULONG *table = (ULONG *)de;

  return de != NULL && offset <= table[DE_TABLESIZE];
}

static LONG query_media_value(struct FatsoVolume *vol, UWORD command,
                              ULONG *value) {
  struct IOStdReq *io = vol->io;

  if (io == NULL)
    return IOERR_OPENFAIL;
  io->io_Command = command;
  io->io_Flags = 0;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  if (io->io_Error == 0 && value != NULL)
    *value = io->io_Actual;
  return io->io_Error;
}

static void latch_media_error(struct FatsoVolume *vol, LONG error) {
  if (vol->media_error == 0)
    vol->media_error = error;
  else if (error == ERROR_NO_DISK)
    vol->media_error = ERROR_NO_DISK;
  else if (vol->media_error == ERROR_NO_DISK)
    vol->media_error = ERROR_DISK_NOT_VALIDATED;
  vol->status |= STA_NOINIT;
  if (vol->media_error == ERROR_NO_DISK)
    vol->status |= STA_NODISK;
  else
    vol->status &= ~STA_NODISK;
}

static void latch_media_change(struct FatsoVolume *vol, LONG error) {
  vol->media_change_pending = TRUE;
  latch_media_error(vol, error);
}

static LONG classify_disk_changed(struct FatsoVolume *vol,
                                  int generation_changed) {
  ULONG absent;
  LONG io_error;

  if (vol->change_state_support != FATSO_CAP_UNSUPPORTED) {
    io_error = query_media_value(vol, TD_CHANGESTATE, &absent);
    if (io_error == 0) {
      vol->change_state_support = FATSO_CAP_SUPPORTED;
      if (absent != 0 || generation_changed)
        latch_media_change(vol, absent != 0 ? ERROR_NO_DISK
                                            : ERROR_DISK_NOT_VALIDATED);
      else
        latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
      return vol->media_error;
    }
    if (vol->change_state_support == FATSO_CAP_UNKNOWN)
      vol->change_state_support = FATSO_CAP_UNSUPPORTED;
  }
  if (generation_changed)
    latch_media_change(vol, ERROR_DISK_NOT_VALIDATED);
  else
    latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
  return vol->media_error;
}

static LONG initialize_media_tracking(struct FatsoVolume *vol) {
  ULONG first_count = 0;
  ULONG second_count = 0;
  ULONG absent = 0;
  LONG first_error;
  LONG state_error;
  LONG second_error;
  int attempt;

  for (attempt = 0; attempt < 2; attempt++) {
    first_error = query_media_value(vol, TD_CHANGENUM, &first_count);
    state_error = query_media_value(vol, TD_CHANGESTATE, &absent);
    second_error = query_media_value(vol, TD_CHANGENUM, &second_count);

    vol->change_number_support = first_error == 0 && second_error == 0
                                     ? FATSO_CAP_SUPPORTED
                                     : FATSO_CAP_UNSUPPORTED;
    vol->change_state_support =
        state_error == 0 ? FATSO_CAP_SUPPORTED : FATSO_CAP_UNSUPPORTED;
    if (state_error == 0 && absent != 0 && vol->media_removable) {
      latch_media_error(vol, ERROR_NO_DISK);
      return vol->media_error;
    }
    if (vol->change_number_support != FATSO_CAP_SUPPORTED ||
        first_count == second_count) {
      if (vol->change_number_support == FATSO_CAP_SUPPORTED)
        vol->change_number = second_count;
      return 0;
    }
  }

  latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
  return vol->media_error;
}

LONG fatso_disk_check_media(struct FatsoVolume *vol) {
  ULONG value;
  LONG io_error;

  if (vol == NULL || vol->io == NULL)
    return ERROR_DEVICE_NOT_MOUNTED;

  if (vol->media_error != 0) {
    if (vol->change_state_support == FATSO_CAP_SUPPORTED) {
      io_error = query_media_value(vol, TD_CHANGESTATE, &value);
      if (io_error == 0) {
        if (value != 0)
          latch_media_change(vol, ERROR_NO_DISK);
        else
          latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
      }
    }
    return vol->media_error;
  }

  if (vol->change_number_support == FATSO_CAP_SUPPORTED) {
    io_error = query_media_value(vol, TD_CHANGENUM, &value);
    if (io_error != 0) {
      return classify_disk_changed(vol, FALSE);
    }
    if (value != vol->change_number) {
      return classify_disk_changed(vol, TRUE);
    }
    return 0;
  }

  if (vol->change_state_support == FATSO_CAP_SUPPORTED &&
      vol->media_removable) {
    io_error = query_media_value(vol, TD_CHANGESTATE, &value);
    if (io_error != 0) {
      latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
      return vol->media_error;
    }
    if (value != 0) {
      latch_media_change(vol, ERROR_NO_DISK);
      return vol->media_error;
    }
  }
  return 0;
}

static void probe_write_protect(struct FatsoVolume *vol) {
#ifdef TD_PROTSTATUS
  struct IOStdReq *io = vol->io;

  if (io == NULL) {
    return;
  }

  io->io_Command = TD_PROTSTATUS;
  io->io_Flags = 0;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  if (io->io_Error == 0 && io->io_Actual != 0) {
    vol->read_only = TRUE;
  }
#endif
}

static int control_text_matches(const UBYTE *text, const char *expected,
                                ULONG length) {
  ULONG index;

  if (text == NULL)
    return FALSE;
  for (index = 0; index <= length + 2; index++) {
    if (TypeOfMem((APTR)(text + index)) == 0)
      return FALSE;
  }

  if (text[0] == length) {
    for (index = 0; index < length; index++) {
      if (text[index + 1] != (UBYTE)expected[index])
        break;
    }
    if (index == length)
      return TRUE;
  }
  if (text[0] == length + 2 && text[1] == '"' && text[length + 2] == '"') {
    for (index = 0; index < length; index++) {
      if (text[index + 2] != (UBYTE)expected[index])
        break;
    }
    if (index == length)
      return TRUE;
  }
  for (index = 0; index < length; index++) {
    if (text[index] != (UBYTE)expected[index])
      break;
  }
  return index == length && text[length] == '\0';
}

static ULONG decode_mount_control(struct DosEnvec *de) {
  ULONG control = envec_value(de, DE_CONTROL, 0);
  const UBYTE *text;

  if (control == FATSO_CONTROL_LEGACY_REMOVABLE ||
      control == FATSO_CONTROL_STRICT_REMOVABLE ||
      control == FATSO_CONTROL_ALLOW_HYBRID)
    return control;
  if (control == 0)
    return 0;

  text = (const UBYTE *)BADDR((BPTR)control);
  if (control_text_matches(text, "FTLR", 4))
    return FATSO_CONTROL_LEGACY_REMOVABLE;
  if (control_text_matches(text, "FTSTRICT", 8) ||
      control_text_matches(text, "FTST", 4))
    return FATSO_CONTROL_STRICT_REMOVABLE;
  if (control_text_matches(text, "FTHYBRID", 8) ||
      control_text_matches(text, "FTHY", 4))
    return FATSO_CONTROL_ALLOW_HYBRID;
  return 0;
}

static enum FatsoGeometryResult
init_geometry_from_envec(struct FatsoVolume *vol) {
  ULONG size_block_longs;
  ULONG surfaces;
  ULONG blocks_per_track;
  ULONG low_cyl;
  ULONG high_cyl;
  struct FatsoGeometryValues geometry;
  enum FatsoGeometryResult result;

  size_block_longs = envec_value(vol->de, DE_SIZEBLOCK, 128);
  surfaces = envec_value(vol->de, DE_NUMHEADS, 1);
  blocks_per_track = envec_value(vol->de, DE_BLKSPERTRACK, 1);
  low_cyl = envec_value(vol->de, DE_LOWCYL, 0);
  high_cyl = envec_value(vol->de, DE_UPPERCYL, 0);

  result =
      fatso_calculate_geometry(size_block_longs, surfaces, blocks_per_track,
                               low_cyl, high_cyl, &geometry);
  vol->block_size = geometry.block_size;
  vol->first_block = geometry.first_block;
  vol->block_count = geometry.block_count;
  vol->max_transfer = envec_value(vol->de, DE_MAXTRANSFER, 0x1fe00UL);
  vol->mask = envec_value(vol->de, DE_MASK, 0xffffffffUL);
  vol->buf_mem_type_explicit = envec_has_value(vol->de, DE_BUFMEMTYPE);
  vol->buf_mem_type = envec_value(vol->de, DE_BUFMEMTYPE, MEMF_PUBLIC);
  vol->mount_control = decode_mount_control(vol->de);
  vol->allow_hybrid_mbr = vol->mount_control == FATSO_CONTROL_ALLOW_HYBRID;
  vol->geometry_provisional = FALSE;
  return result;
}

static int legacy_removable_io_enabled(const struct FatsoVolume *vol) {
  return vol->legacy_removable_mode != FATSO_LEGACY_REMOVABLE_NONE;
}

static int selected_range_is_classic(const struct FatsoVolume *vol) {
  const ULONG last_classic_sector = 0x007fffffUL;

  if (vol->block_size != 512 || vol->block_count == 0 ||
      vol->first_block > last_classic_sector)
    return FALSE;
  return vol->block_count - 1 <= last_classic_sector - vol->first_block;
}

static void configure_legacy_removable_mode(struct FatsoVolume *vol) {
  vol->legacy_removable_mode = FATSO_LEGACY_REMOVABLE_NONE;
  if (!vol->media_removable ||
      vol->mount_control == FATSO_CONTROL_STRICT_REMOVABLE ||
      vol->change_state_support != FATSO_CAP_SUPPORTED ||
      !selected_range_is_classic(vol))
    return;

  vol->legacy_removable_mode =
      vol->mount_control == FATSO_CONTROL_LEGACY_REMOVABLE
          ? FATSO_LEGACY_REMOVABLE_EXPLICIT
          : FATSO_LEGACY_REMOVABLE_AUTOMATIC;
}

LONG fatso_disk_begin_partition_probe(struct FatsoVolume *vol) {
  if (vol == NULL || vol->io == NULL)
    return ERROR_DEVICE_NOT_MOUNTED;
  if (!vol->media_removable)
    return 0;
  if (vol->mount_control == FATSO_CONTROL_STRICT_REMOVABLE)
    return vol->change_number_support == FATSO_CAP_SUPPORTED
               ? 0
               : ERROR_DISK_NOT_VALIDATED;
  if (vol->change_state_support == FATSO_CAP_SUPPORTED) {
    vol->legacy_removable_mode =
        vol->mount_control == FATSO_CONTROL_LEGACY_REMOVABLE
            ? FATSO_LEGACY_REMOVABLE_EXPLICIT
            : FATSO_LEGACY_REMOVABLE_AUTOMATIC;
    return 0;
  }
  return vol->change_number_support == FATSO_CAP_SUPPORTED
             ? 0
             : ERROR_DISK_NOT_VALIDATED;
}

LONG fatso_disk_finalize_removable_policy(struct FatsoVolume *vol) {
  if (vol == NULL || vol->io == NULL)
    return ERROR_DEVICE_NOT_MOUNTED;
  configure_legacy_removable_mode(vol);
  if (vol->media_removable &&
      vol->change_number_support != FATSO_CAP_SUPPORTED &&
      !legacy_removable_io_enabled(vol))
    return ERROR_DISK_NOT_VALIDATED;
  return 0;
}

static void probe_device_flags(struct FatsoVolume *vol) {
#ifdef TD_GETGEOMETRY
  struct DriveGeometry dg;
  struct IOStdReq *io = vol->io;

  if (io == NULL)
    return;
  memset(&dg, 0, sizeof(dg));
  io->io_Command = TD_GETGEOMETRY;
  io->io_Flags = 0;
  io->io_Data = &dg;
  io->io_Length = sizeof(dg);
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  if (io->io_Error == 0)
    vol->media_removable = (dg.dg_Flags & DGF_REMOVABLE) != 0;
#endif
}

static int complete_change_monitor_barrier(struct FatsoVolume *vol) {
  struct IOStdReq *io = vol->io;
  ULONG state;
  LONG err;

  err = query_media_value(vol, TD_CHANGESTATE, &state);
  if (err != IOERR_NOCMD)
    return TRUE;

  io->io_Command = CMD_UPDATE;
  io->io_Flags = 0;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  return io->io_Error != IOERR_NOCMD;
}

static void start_change_monitor(struct FatsoVolume *vol) {
  struct FatsoChangeMonitor *monitor;

  if (vol->change_monitor != NULL || !vol->media_removable ||
      vol->handler_port == NULL) {
    return;
  }

  monitor = AllocVec(sizeof(*monitor), MEMF_PUBLIC | MEMF_CLEAR);
  if (monitor == NULL)
    return;
  vol->change_monitor = monitor;

  monitor->port = CreateMsgPort();
  if (monitor->port == NULL) {
    free_change_monitor(vol);
    return;
  }
  monitor->io =
      (struct IOStdReq *)CreateIORequest(monitor->port, sizeof(struct IOExtTD));
  if (monitor->io == NULL) {
    free_change_monitor(vol);
    return;
  }
  if (OpenDevice((CONST_STRPTR)vol->device_name, vol->unit,
                 (struct IORequest *)monitor->io, vol->flags) != 0) {
    free_change_monitor(vol);
    return;
  }
  monitor->opened = TRUE;
  monitor->task = FindTask(NULL);
  if (monitor->task == NULL) {
    free_change_monitor(vol);
    return;
  }

  monitor->interrupt.is_Node.ln_Type = NT_INTERRUPT;
  monitor->interrupt.is_Node.ln_Pri = 0;
  monitor->interrupt.is_Node.ln_Name = (char *)"fatso change";
  monitor->interrupt.is_Data = monitor;
  monitor->interrupt.is_Code = (void (*)())fatso_change_interrupt;

  monitor->io->io_Command = TD_ADDCHANGEINT;
  monitor->io->io_Flags = 0;
  monitor->io->io_Data = &monitor->interrupt;
  monitor->io->io_Length = sizeof(monitor->interrupt);
  monitor->io->io_Offset = 0;
  monitor->io->io_Actual = 0;
  monitor->active = TRUE;
  SendIO((struct IORequest *)monitor->io);

  /* TD_ADDCHANGEINT remained racy with an immediate remove before V47. A
     completed queued command on the same device guarantees that the add was
     processed before a later TD_REMCHANGEINT reuses this request. */
  monitor->remove_safe = complete_change_monitor_barrier(vol);
  if (CheckIO((struct IORequest *)monitor->io) != NULL) {
    WaitIO((struct IORequest *)monitor->io);
    monitor->active = FALSE;
    free_change_monitor(vol);
  }
}

static LONG query_device_geometry(struct FatsoVolume *vol) {
#ifdef TD_GETGEOMETRY
  struct DriveGeometry dg;
  struct IOStdReq *io = vol->io;

  if (io == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  memset(&dg, 0, sizeof(dg));
  io->io_Command = TD_GETGEOMETRY;
  io->io_Flags = 0;
  io->io_Data = &dg;
  io->io_Length = sizeof(dg);
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  if (io->io_Error != 0 || dg.dg_TotalSectors == 0 || dg.dg_SectorSize == 0) {
    return ERROR_BAD_NUMBER;
  }

  vol->block_size = dg.dg_SectorSize;
  vol->first_block = 0;
  vol->block_count = dg.dg_TotalSectors;
  if (!vol->buf_mem_type_explicit && dg.dg_BufMemType != 0) {
    vol->buf_mem_type = dg.dg_BufMemType;
  }
  vol->de_copy.de_SizeBlock = dg.dg_SectorSize / sizeof(ULONG);
  vol->de_copy.de_Surfaces = 1;
  vol->de_copy.de_BlocksPerTrack = 1;
  vol->de_copy.de_SectorPerBlock = 1;
  vol->de_copy.de_LowCyl = 0;
  vol->de_copy.de_HighCyl = dg.dg_TotalSectors - 1;
  vol->media_removable = (dg.dg_Flags & DGF_REMOVABLE) != 0;
  vol->geometry_provisional = FALSE;
  return 0;
#else
  return ERROR_BAD_NUMBER;
#endif
}

LONG fatso_disk_refresh_geometry(struct FatsoVolume *vol) {
  return query_device_geometry(vol);
}

static int mask_needs_24bit_dma(ULONG mask) {
  return (mask & 0xff000000UL) == 0;
}

static void free_bounce_buffer(struct FatsoVolume *vol) {
  if (vol->io_bounce_allocation != NULL) {
    FreeMem(vol->io_bounce_allocation, vol->io_bounce_allocation_size);
    vol->io_bounce_allocation = NULL;
  }
  vol->io_bounce_allocation_size = 0;
  vol->io_bounce = NULL;
  vol->io_bounce_size = 0;
  vol->io_bounce_mem_type = 0;
}

static int try_allocate_bounce(struct FatsoVolume *vol, ULONG size,
                               ULONG flags) {
  ULONG alignment = fatso_mask_alignment(vol->mask);
  ULONG allocation_size;
  UBYTE *allocation;
  ULONG aligned;

  if (!fatso_u32_add(size, alignment - 1, &allocation_size))
    return 0;
  allocation = AllocMem(allocation_size, flags);
  if (allocation == NULL)
    return 0;
  if (!fatso_u32_add((ULONG)allocation, alignment - 1, &aligned)) {
    FreeMem(allocation, allocation_size);
    return 0;
  }
  aligned &= ~(alignment - 1);
  if (!fatso_mask_range_valid(aligned, size, vol->mask)) {
    FreeMem(allocation, allocation_size);
    return 0;
  }
  vol->io_bounce_allocation = allocation;
  vol->io_bounce_allocation_size = allocation_size;
  vol->io_bounce = (UBYTE *)aligned;
  vol->io_bounce_size = size;
  vol->io_bounce_mem_type = flags;
  return 1;
}

static LONG allocate_bounce_buffer(struct FatsoVolume *vol) {
  ULONG flags = vol->buf_mem_type;
  ULONG size = vol->max_transfer;
  ULONG dma_flags;

  if (size == 0 || size > 65536)
    size = 65536;
  size -= size % vol->block_size;
  if (size == 0)
    size = vol->block_size;
  dma_flags = flags;
#ifdef MEMF_24BITDMA
  if (mask_needs_24bit_dma(vol->mask))
    dma_flags |= MEMF_24BITDMA;
#endif

  while (size >= vol->block_size) {
    if (try_allocate_bounce(vol, size, dma_flags))
      return 0;
#ifdef MEMF_24BITDMA
    if ((dma_flags & MEMF_24BITDMA) == 0 &&
        try_allocate_bounce(vol, size, dma_flags | MEMF_24BITDMA))
      return 0;
#endif
    if (size == vol->block_size)
      break;
    size = (size / 2) - ((size / 2) % vol->block_size);
    if (size < vol->block_size)
      size = vol->block_size;
  }
  return ERROR_NO_FREE_STORE;
}

static int nsd_command_list_has(const UWORD *commands, UWORD wanted) {
  ULONG i;

  if (commands == NULL || ((ULONG)commands & 1) != 0)
    return FALSE;
  for (i = 0; i < 256; i++) {
    UWORD command;

    if (TypeOfMem((APTR)&commands[i]) == 0)
      return FALSE;
    command = commands[i];
    if (command == 0)
      return FALSE;
    if (command == wanted)
      return TRUE;
  }
  return FALSE;
}

static void probe_64bit_commands(struct FatsoVolume *vol) {
  struct FatsoNSDeviceQueryResult query;
  struct IOStdReq *io = vol->io;
  const UWORD *commands;

  vol->nsd_read64_support = FATSO_CAP_UNKNOWN;
  vol->nsd_write64_support = FATSO_CAP_UNKNOWN;
  vol->nsd_extended_read64_support = FATSO_CAP_UNKNOWN;
  vol->nsd_extended_write64_support = FATSO_CAP_UNKNOWN;
  if (io == NULL)
    return;

  memset(&query, 0, sizeof(query));
  io->io_Command = FATSO_NSCMD_DEVICEQUERY;
  io->io_Flags = 0;
  io->io_Data = &query;
  io->io_Length = sizeof(query);
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  if (io->io_Error != 0) {
    if (io->io_Error == IOERR_NOCMD) {
      vol->nsd_read64_support = FATSO_CAP_UNSUPPORTED;
      vol->nsd_write64_support = FATSO_CAP_UNSUPPORTED;
      vol->nsd_extended_read64_support = FATSO_CAP_UNSUPPORTED;
      vol->nsd_extended_write64_support = FATSO_CAP_UNSUPPORTED;
    }
    return;
  }
  if (query.format != 0 || query.size_available < sizeof(query) ||
      query.device_type != FATSO_NSDEVTYPE_TRACKDISK)
    return;

  commands = (const UWORD *)query.supported_commands;
  vol->nsd_read64_support =
      nsd_command_list_has(commands, FATSO_NSCMD_TD_READ64)
          ? FATSO_CAP_SUPPORTED
          : FATSO_CAP_UNSUPPORTED;
  vol->nsd_write64_support =
      nsd_command_list_has(commands, FATSO_NSCMD_TD_WRITE64)
          ? FATSO_CAP_SUPPORTED
          : FATSO_CAP_UNSUPPORTED;
  vol->nsd_extended_read64_support =
      nsd_command_list_has(commands, FATSO_NSCMD_ETD_READ64)
          ? FATSO_CAP_SUPPORTED
          : FATSO_CAP_UNSUPPORTED;
  vol->nsd_extended_write64_support =
      nsd_command_list_has(commands, FATSO_NSCMD_ETD_WRITE64)
          ? FATSO_CAP_SUPPORTED
          : FATSO_CAP_UNSUPPORTED;
}

static LONG validate_geometry(struct FatsoVolume *vol) {
  enum FatsoGeometryResult result = fatso_validate_mbr_geometry(
      vol->first_block, vol->block_count, vol->block_size);

  if (result == FATSO_GEOMETRY_TOO_LARGE)
    return ERROR_OBJECT_TOO_LARGE;
  return result == FATSO_GEOMETRY_OK ? 0 : ERROR_BAD_NUMBER;
}

LONG fatso_disk_open(struct FatsoVolume *vol) {
  struct MsgPort *port;
  struct IOStdReq *io;
  LONG err;
  enum FatsoGeometryResult geometry_result;

  if (vol == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  TRACE2("disk_open device=%s unit=%ld", vol->device_name, vol->unit);

  vol->status = STA_NOINIT;

  if (vol->device_name[0] == '\0' || vol->de == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  geometry_result = init_geometry_from_envec(vol);
  vol->read_only = FALSE;
  if (geometry_result == FATSO_GEOMETRY_TOO_LARGE)
    return ERROR_OBJECT_TOO_LARGE;
  if (geometry_result == FATSO_GEOMETRY_INVALID)
    return ERROR_BAD_NUMBER;

  port = CreateMsgPort();
  if (port == NULL) {
    return ERROR_NO_FREE_STORE;
  }

  io = (struct IOStdReq *)CreateIORequest(port, sizeof(struct IOExtTD));
  if (io == NULL) {
    DeleteMsgPort(port);
    return ERROR_NO_FREE_STORE;
  }

  err = OpenDevice((CONST_STRPTR)vol->device_name, vol->unit,
                   (struct IORequest *)io, vol->flags);
  TRACE1("OpenDevice err=%ld", err);
  if (err != 0) {
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  if (same_device_name(vol->device_name, "mfm.device")) {
    vol->mfm_de = *vol->de;
    vol->mfm_de.de_SectorPerBlock = 1;
    vol->mfm_de.de_SecOrg = 0;
    vol->mfm_de.de_Reserved = 1;
    vol->mfm_de.de_DosType = ID_MSDOS_DISK;

    io->io_Command = MD_SETPARMS;
    io->io_Flags = 0;
    io->io_Data = &vol->mfm_de;
    io->io_Length = 0;
    io->io_Offset = 0;
    io->io_Actual = 0;
    fatso_do_io((struct IORequest *)io);
    if (io->io_Error != 0) {
      CloseDevice((struct IORequest *)io);
      DeleteIORequest((struct IORequest *)io);
      DeleteMsgPort(port);
      return ERROR_SEEK_ERROR;
    }
  }

  vol->io_port = port;
  vol->io = io;

  if (vol->block_count == 0 || vol->block_size == 0) {
    err = query_device_geometry(vol);
    if (err != 0) {
      if (vol->mount_control != FATSO_CONTROL_ALLOW_HYBRID) {
        fatso_disk_close(vol);
        return err;
      }
      /* Some removable drivers expose raw sectors but no usable geometry.
         FTHY explicitly permits a read-only low-sector partition probe; the
         caller must replace this provisional extent with a validated MBR/RDB
         range before normal filesystem I/O. */
      vol->block_size = 512;
      vol->first_block = 0;
      vol->block_count = 0xffffffffUL;
      vol->de_copy.de_SizeBlock = 128;
      vol->de_copy.de_Surfaces = 1;
      vol->de_copy.de_BlocksPerTrack = 1;
      vol->de_copy.de_SectorPerBlock = 1;
      vol->de_copy.de_LowCyl = 0;
      vol->de_copy.de_HighCyl = 0xfffffffeUL;
      vol->geometry_provisional = TRUE;
      /* If geometry flags are unavailable too, treat the explicitly probed
         device as removable until a successful flag query proves otherwise. */
      vol->media_removable = TRUE;
    }
  }

  probe_device_flags(vol);
  probe_64bit_commands(vol);
  err = validate_geometry(vol);
  if (err != 0) {
    fatso_disk_close(vol);
    return err;
  }
  err = allocate_bounce_buffer(vol);
  if (err != 0) {
    fatso_disk_close(vol);
    return err;
  }
  start_change_monitor(vol);

  vol->status = 0;
  err = initialize_media_tracking(vol);
  if (err != 0) {
    fatso_disk_close(vol);
    return err;
  }
  configure_legacy_removable_mode(vol);
  probe_write_protect(vol);
  return 0;
}

void fatso_disk_close(struct FatsoVolume *vol) {
  if (vol == NULL) {
    return;
  }
  free_bounce_buffer(vol);
  if (vol->io != NULL) {
    CloseDevice((struct IORequest *)vol->io);
    DeleteIORequest((struct IORequest *)vol->io);
    vol->io = NULL;
  }

  if (vol->io_port != NULL) {
    DeleteMsgPort(vol->io_port);
    vol->io_port = NULL;
  }

  vol->status = STA_NOINIT;
  vol->dirty = FALSE;
  vol->write_error = 0;
  vol->media_error = 0;
  vol->media_change_pending = FALSE;
  vol->change_number = 0;
  vol->change_number_support = FATSO_CAP_UNKNOWN;
  vol->change_state_support = FATSO_CAP_UNKNOWN;
  vol->extended_read_support = FATSO_CAP_UNKNOWN;
  vol->extended_write_support = FATSO_CAP_UNKNOWN;
  vol->extended_update_support = FATSO_CAP_UNKNOWN;
  vol->nsd_read64_support = FATSO_CAP_UNKNOWN;
  vol->nsd_write64_support = FATSO_CAP_UNKNOWN;
  vol->nsd_extended_read64_support = FATSO_CAP_UNKNOWN;
  vol->nsd_extended_write64_support = FATSO_CAP_UNKNOWN;
  vol->legacy_read64_support = FATSO_CAP_UNKNOWN;
  vol->legacy_write64_support = FATSO_CAP_UNKNOWN;
  vol->media_removable = FALSE;
  vol->legacy_removable_mode = FATSO_LEGACY_REMOVABLE_NONE;
  vol->geometry_provisional = FALSE;
}

LONG fatso_disk_sync(struct FatsoVolume *vol) {
  struct IOStdReq *io;

  if (vol == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }
  io = vol->io;

  if (io == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }
  if (vol->media_error != 0)
    return vol->media_error;
  if (fatso_disk_check_media(vol) != 0)
    return vol->media_error;
  if (vol->media_removable &&
      vol->change_number_support != FATSO_CAP_SUPPORTED &&
      !legacy_removable_io_enabled(vol)) {
    latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
    vol->write_error = vol->media_error;
    return vol->write_error;
  }

  io->io_Command = vol->change_number_support == FATSO_CAP_SUPPORTED &&
                           vol->extended_update_support != FATSO_CAP_UNSUPPORTED
                       ? ETD_UPDATE
                       : CMD_UPDATE;
  io->io_Flags = 0;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  if (io->io_Command == ETD_UPDATE) {
    struct IOExtTD *ext = (struct IOExtTD *)io;
    ext->iotd_Count = vol->change_number;
    ext->iotd_SecLabel = NULL;
  }

  fatso_do_io((struct IORequest *)io);
  if (io->io_Error == IOERR_NOCMD && io->io_Command == ETD_UPDATE) {
    vol->extended_update_support = FATSO_CAP_UNSUPPORTED;
    if (vol->media_removable && !legacy_removable_io_enabled(vol)) {
      latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
      vol->write_error = vol->media_error;
      return vol->write_error;
    }
    io->io_Command = CMD_UPDATE;
    io->io_Flags = 0;
    io->io_Data = NULL;
    io->io_Length = 0;
    io->io_Offset = 0;
    io->io_Actual = 0;
    fatso_do_io((struct IORequest *)io);
  } else if (io->io_Error == 0 && io->io_Command == ETD_UPDATE) {
    vol->extended_update_support = FATSO_CAP_SUPPORTED;
  }
  if (io->io_Error == 0) {
    vol->dirty = FALSE;
    vol->write_error = 0;
    return 0;
  }

#ifdef CMD_FLUSH
  if (io->io_Error == IOERR_NOCMD) {
    io->io_Command = CMD_FLUSH;
    io->io_Flags = 0;
    io->io_Data = NULL;
    io->io_Length = 0;
    io->io_Offset = 0;
    io->io_Actual = 0;
    fatso_do_io((struct IORequest *)io);
    if (io->io_Error == 0) {
      vol->dirty = FALSE;
      vol->write_error = 0;
      return 0;
    }
  }
#endif

  if (io->io_Error == TDERR_DiskChanged) {
    vol->write_error = classify_disk_changed(vol, TRUE);
    return vol->write_error;
  }
  vol->write_error = ERROR_SEEK_ERROR;
  return ERROR_SEEK_ERROR;
}

static ULONG select_64bit_command(struct FatsoVolume *vol, ULONG command,
                                  BYTE **legacy_support,
                                  int *generation_protected) {
  BYTE nsd_support;
  BYTE nsd_extended_support;

  if ((command == CMD_WRITE &&
       (vol->nsd_write64_support == FATSO_CAP_UNKNOWN ||
        vol->nsd_extended_write64_support == FATSO_CAP_UNKNOWN)) ||
      (command != CMD_WRITE &&
       (vol->nsd_read64_support == FATSO_CAP_UNKNOWN ||
        vol->nsd_extended_read64_support == FATSO_CAP_UNKNOWN)))
    probe_64bit_commands(vol);

  if (command == CMD_WRITE) {
    nsd_support = vol->nsd_write64_support;
    nsd_extended_support = vol->nsd_extended_write64_support;
    *legacy_support = &vol->legacy_write64_support;
  } else {
    nsd_support = vol->nsd_read64_support;
    nsd_extended_support = vol->nsd_extended_read64_support;
    *legacy_support = &vol->legacy_read64_support;
  }

  *generation_protected = FALSE;
  if (vol->media_removable) {
    if (vol->change_number_support != FATSO_CAP_SUPPORTED ||
        nsd_extended_support != FATSO_CAP_SUPPORTED)
      return 0;
    *generation_protected = TRUE;
    return command == CMD_WRITE ? FATSO_NSCMD_ETD_WRITE64
                                : FATSO_NSCMD_ETD_READ64;
  }
  if (nsd_support == FATSO_CAP_SUPPORTED)
    return command == CMD_WRITE ? FATSO_NSCMD_TD_WRITE64
                                : FATSO_NSCMD_TD_READ64;
  if (**legacy_support != FATSO_CAP_UNSUPPORTED)
    return command == CMD_WRITE ? TD_WRITE64 : TD_READ64;
  return 0;
}

static void mark_64bit_command_unsupported(struct FatsoVolume *vol,
                                           ULONG command,
                                           BYTE *legacy_support) {
  switch (command) {
  case FATSO_NSCMD_TD_READ64:
    vol->nsd_read64_support = FATSO_CAP_UNSUPPORTED;
    break;
  case FATSO_NSCMD_TD_WRITE64:
    vol->nsd_write64_support = FATSO_CAP_UNSUPPORTED;
    break;
  case FATSO_NSCMD_ETD_READ64:
    vol->nsd_extended_read64_support = FATSO_CAP_UNSUPPORTED;
    break;
  case FATSO_NSCMD_ETD_WRITE64:
    vol->nsd_extended_write64_support = FATSO_CAP_UNSUPPORTED;
    break;
  default:
    if (legacy_support != NULL)
      *legacy_support = FATSO_CAP_UNSUPPORTED;
    break;
  }
}

static void note_transfer_command(struct FatsoVolume *vol, ULONG command,
                                  LONG error, ULONG offset_high,
                                  int using_64bit) {
  vol->last_io_command = command;
  vol->last_io_error = error;
  vol->last_io_offset_high = offset_high;
  vol->last_io_was_64bit = using_64bit ? TRUE : FALSE;
}

static DRESULT transfer(struct FatsoVolume *vol, ULONG command, FF_BYTE *buff,
                        LBA_t sector, UINT count) {
  struct IOStdReq *io = vol->io;
  BYTE *extended_support = command == CMD_WRITE ? &vol->extended_write_support
                                                : &vol->extended_read_support;
  ULONG io_command = command;
  ULONG sectors_left;
  ULONG current_sector;
  FF_BYTE *current_buffer;

  if (io == NULL || vol->io_bounce == NULL || (vol->status & STA_NOINIT)) {
    return RES_NOTRDY;
  }
  if (fatso_disk_check_media(vol) != 0)
    return RES_NOTRDY;
  if (vol->media_removable &&
      vol->change_number_support != FATSO_CAP_SUPPORTED &&
      !legacy_removable_io_enabled(vol)) {
    latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
    if (command == CMD_WRITE)
      vol->write_error = vol->media_error;
    return RES_NOTRDY;
  }

  if (buff == NULL || count == 0) {
    return RES_PARERR;
  }

  if (vol->block_size != 512) {
    return RES_PARERR;
  }

  if (sector > 0xffffffffUL || count > 0xffffU) {
    return RES_PARERR;
  }
  if ((ULONG)sector >= vol->block_count ||
      (ULONG)count > vol->block_count - (ULONG)sector) {
    return RES_PARERR;
  }

  sectors_left = count;
  current_sector = (ULONG)sector;
  current_buffer = buff;

  while (sectors_left > 0) {
    struct FatsoTransferChunk64 chunk;
    ULONG sectors_this_time;
    ULONG bytes_this_time;
    ULONG offset;
    ULONG offset_high;
    BYTE *legacy_64_support = NULL;
    int generation_protected = FALSE;
    int using_64bit;

    io_command = command;
    if (vol->change_number_support == FATSO_CAP_SUPPORTED &&
        *extended_support != FATSO_CAP_UNSUPPORTED)
      io_command = command == CMD_WRITE ? ETD_WRITE : ETD_READ;

    if (!fatso_plan_transfer_chunk64(vol->first_block, vol->block_count,
                                     vol->block_size, vol->max_transfer,
                                     current_sector, sectors_left, &chunk)) {
      return RES_PARERR;
    }
    if (chunk.bytes > vol->io_bounce_size) {
      if (!fatso_plan_transfer_chunk64(vol->first_block, vol->block_count,
                                       vol->block_size, vol->io_bounce_size,
                                       current_sector, sectors_left, &chunk)) {
        return RES_PARERR;
      }
    }
    sectors_this_time = chunk.sectors;
    bytes_this_time = chunk.bytes;
    offset = chunk.offset_low;
    offset_high = chunk.offset_high;
    using_64bit = chunk.requires_64;
    if (using_64bit) {
      io_command = select_64bit_command(vol, command, &legacy_64_support,
                                        &generation_protected);
      if (io_command == 0) {
        if (command == CMD_WRITE)
          vol->write_error = ERROR_OBJECT_TOO_LARGE;
        return RES_PARERR;
      }
    } else {
      generation_protected = io_command == ETD_READ || io_command == ETD_WRITE;
    }

    if (command == CMD_WRITE)
      memcpy(vol->io_bounce, current_buffer, bytes_this_time);

    io->io_Command = io_command;
    io->io_Flags = 0;
    io->io_Data = vol->io_bounce;
    io->io_Length = bytes_this_time;
    io->io_Offset = offset;
    io->io_Actual = using_64bit ? offset_high : 0;
    if (generation_protected) {
      struct IOExtTD *ext = (struct IOExtTD *)io;
      ext->iotd_Count = vol->change_number;
      ext->iotd_SecLabel = NULL;
    }

    TRACE3("io cmd=%ld off=%ld len=%ld", (LONG)io_command, offset,
           bytes_this_time);
    fatso_do_io((struct IORequest *)io);
    note_transfer_command(vol, io_command, io->io_Error, offset_high,
                          using_64bit);
    if (using_64bit && legacy_64_support != NULL &&
        fatso_should_retry_legacy_td64(
            io->io_Error == IOERR_NOCMD, vol->media_removable,
            io_command == FATSO_NSCMD_TD_READ64 ||
                io_command == FATSO_NSCMD_TD_WRITE64,
            *legacy_64_support == FATSO_CAP_UNSUPPORTED)) {
      mark_64bit_command_unsupported(vol, io_command, legacy_64_support);
      io_command = command == CMD_WRITE ? TD_WRITE64 : TD_READ64;
      io->io_Command = io_command;
      io->io_Flags = 0;
      io->io_Data = vol->io_bounce;
      io->io_Length = bytes_this_time;
      io->io_Offset = offset;
      io->io_Actual = offset_high;
      vol->io64_fallback_count++;
      fatso_do_io((struct IORequest *)io);
      note_transfer_command(vol, io_command, io->io_Error, offset_high, TRUE);
    }
    if (using_64bit && io->io_Error == IOERR_NOCMD) {
      mark_64bit_command_unsupported(vol, io_command, legacy_64_support);
      if (command == CMD_WRITE)
        vol->write_error = ERROR_OBJECT_TOO_LARGE;
      return RES_ERROR;
    }
    if (!using_64bit && io->io_Error == IOERR_NOCMD &&
        (io_command == ETD_READ || io_command == ETD_WRITE)) {
      *extended_support = FATSO_CAP_UNSUPPORTED;
      if (vol->media_removable && !legacy_removable_io_enabled(vol)) {
        latch_media_error(vol, ERROR_DISK_NOT_VALIDATED);
        if (command == CMD_WRITE)
          vol->write_error = vol->media_error;
        return RES_NOTRDY;
      }
      if (fatso_disk_check_media(vol) != 0)
        return RES_NOTRDY;
      io_command = command;
      io->io_Command = io_command;
      io->io_Flags = 0;
      io->io_Data = vol->io_bounce;
      io->io_Length = bytes_this_time;
      io->io_Offset = offset;
      io->io_Actual = 0;
      fatso_do_io((struct IORequest *)io);
      note_transfer_command(vol, io_command, io->io_Error, 0, FALSE);
    } else if (!using_64bit && io->io_Error == 0 &&
               (io_command == ETD_READ || io_command == ETD_WRITE)) {
      *extended_support = FATSO_CAP_SUPPORTED;
    } else if (using_64bit && io->io_Error == 0 && legacy_64_support != NULL &&
               (io_command == TD_READ64 || io_command == TD_WRITE64)) {
      *legacy_64_support = FATSO_CAP_SUPPORTED;
    }
    TRACE2("io done err=%ld actual=%ld", io->io_Error, io->io_Actual);
    if (io->io_Error != 0) {
      if (io->io_Error == TDERR_WriteProt) {
        vol->read_only = TRUE;
        vol->write_error = ERROR_DISK_WRITE_PROTECTED;
        return RES_WRPRT;
      }
      if (io->io_Error == TDERR_DiskChanged) {
        classify_disk_changed(vol, TRUE);
        vol->write_error = vol->media_error;
        return RES_NOTRDY;
      }
      vol->write_error = ERROR_SEEK_ERROR;
      return RES_ERROR;
    }
    if (io->io_Actual != bytes_this_time) {
      if (command == CMD_WRITE)
        vol->write_error = ERROR_SEEK_ERROR;
      return RES_ERROR;
    }
    if (!generation_protected &&
        vol->change_number_support == FATSO_CAP_SUPPORTED &&
        fatso_disk_check_media(vol) != 0)
      return RES_NOTRDY;
    if (command == CMD_READ)
      memcpy(current_buffer, vol->io_bounce, bytes_this_time);

    sectors_left -= sectors_this_time;
    current_sector += sectors_this_time;
    current_buffer += bytes_this_time;
  }

  return RES_OK;
}

static struct FatsoVolume *volume_from_fatfs(FATFS *fs) {
  if (fs == NULL) {
    return NULL;
  }
  return (struct FatsoVolume *)((UBYTE *)fs -
                                offsetof(struct FatsoVolume, fatfs));
}

DSTATUS fatso_ff_disk_initialize(FATFS *fs) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);

  if (vol == NULL)
    return STA_NOINIT;
  if (vol->io != NULL)
    fatso_disk_check_media(vol);
  return (DSTATUS)vol->status;
}

DSTATUS fatso_ff_disk_status(FATFS *fs) { return fatso_ff_disk_initialize(fs); }

DRESULT fatso_ff_disk_read(FATFS *fs, FF_BYTE *buff, LBA_t sector, UINT count) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);

  return vol != NULL ? transfer(vol, CMD_READ, buff, sector, count)
                     : RES_NOTRDY;
}

#if FF_FS_READONLY == 0
DRESULT fatso_ff_disk_write(FATFS *fs, const FF_BYTE *buff, LBA_t sector,
                            UINT count) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);
  DRESULT res;

  if (vol == NULL) {
    return RES_NOTRDY;
  }
  if (vol->read_only) {
    return RES_WRPRT;
  }

  res = transfer(vol, CMD_WRITE, (FF_BYTE *)buff, sector, count);
  if (res == RES_OK) {
    vol->dirty = TRUE;
  }
  return res;
}
#endif

DRESULT fatso_ff_disk_ioctl(FATFS *fs, FF_BYTE cmd, void *buff) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);

  if (vol == NULL || (vol->status & STA_NOINIT)) {
    return RES_NOTRDY;
  }

  switch (cmd) {
  case CTRL_SYNC:
    return fatso_disk_sync(vol) == 0 ? RES_OK : RES_ERROR;
  case GET_SECTOR_COUNT:
    if (buff == NULL)
      return RES_PARERR;
    *(LBA_t *)buff = (LBA_t)vol->block_count;
    return RES_OK;
  case GET_SECTOR_SIZE:
    if (buff == NULL)
      return RES_PARERR;
    *(WORD *)buff = (WORD)vol->block_size;
    return RES_OK;
  case GET_BLOCK_SIZE:
    if (buff == NULL)
      return RES_PARERR;
    *(DWORD *)buff = 1;
    return RES_OK;
  }
  return RES_PARERR;
}

DSTATUS disk_initialize(FF_BYTE pdrv) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0 || vol == NULL) {
    return STA_NOINIT;
  }
  return fatso_ff_disk_initialize(&vol->fatfs);
}

DSTATUS disk_status(FF_BYTE pdrv) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0 || vol == NULL) {
    return STA_NOINIT;
  }
  return fatso_ff_disk_status(&vol->fatfs);
}

DRESULT disk_read(FF_BYTE pdrv, FF_BYTE *buff, LBA_t sector, UINT count) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0) {
    return RES_PARERR;
  }
  return vol != NULL ? fatso_ff_disk_read(&vol->fatfs, buff, sector, count)
                     : RES_NOTRDY;
}

#if FF_FS_READONLY == 0
DRESULT disk_write(FF_BYTE pdrv, const FF_BYTE *buff, LBA_t sector,
                   UINT count) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0) {
    return RES_PARERR;
  }
  return vol != NULL ? fatso_ff_disk_write(&vol->fatfs, buff, sector, count)
                     : RES_NOTRDY;
}
#endif

DRESULT disk_ioctl(FF_BYTE pdrv, FF_BYTE cmd, void *buff) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0) {
    return RES_PARERR;
  }
  return vol != NULL ? fatso_ff_disk_ioctl(&vol->fatfs, cmd, buff) : RES_NOTRDY;
}
