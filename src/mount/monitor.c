/*
 * fatso-monitor - watch one raw Amiga device unit and invoke fatso-mount.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 */

#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <exec/errors.h>
#include <exec/interrupts.h>
#include <exec/tasks.h>
#include <exec/types.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <utility/tagitem.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "version.h"

#define DEVICE_LIMIT 127
#define PREFIX_LIMIT 20
#define COMMAND_LIMIT 384
#define POLL_TICKS 250
#define DEBOUNCE_TICKS 10

#ifdef __m68k__
#define MONITOR_A1 __asm("a1")
#else
#define MONITOR_A1
#endif

const char fatso_monitor_version_string[] =
    "$VER: fatso-monitor " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

struct MonitorArgs {
  const char *scheme;
  const char *device;
  const char *prefix;
  ULONG unit;
  ULONG sectors;
  ULONG flags;
};

struct Monitor;

union MonitorInterruptCode {
  ULONG (*typed)(struct Monitor *monitor);
  void (*exec)(void);
};

struct Monitor {
  struct MsgPort *change_port;
  struct MsgPort *query_port;
  struct IOStdReq *change_io;
  struct IOStdReq *query_io;
  struct Interrupt interrupt;
  struct Task *task;
  volatile UBYTE pending;
  volatile UBYTE stopping;
  UBYTE query_open;
  UBYTE change_open;
  UBYTE change_active;
  UBYTE remove_failed;
  UBYTE remove_safe;
  UBYTE add_unavailable;
  UBYTE state_known;
  UBYTE media_present;
  UBYTE open_reported;
  UBYTE change_open_reported;
  UBYTE state_error_reported;
  UBYTE mount_retry;
  UWORD barrier_command;
};

static ULONG __attribute__((noinline, used))
monitor_interrupt(register struct Monitor *monitor MONITOR_A1) {
  if (monitor != NULL && !monitor->stopping) {
    monitor->pending = TRUE;
    Signal(monitor->task, 1UL << monitor->change_port->mp_SigBit);
  }
  return 0;
}

static void usage(void) {
  printf("fatso-monitor %s\n", FATSO_VERSION);
  printf("usage: fatso-monitor <mbr|rdb> <device> <unit> "
         "[sectors] [flags] [prefix]\n");
  printf("defaults: sectors=0 flags=0 prefix=FAT\n");
}

static int text_equals_ci(const char *left, const char *right) {
  while (*left != '\0' && *right != '\0') {
    UBYTE a = (UBYTE)*left++;
    UBYTE b = (UBYTE)*right++;

    if (a >= 'A' && a <= 'Z')
      a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z')
      b += 'a' - 'A';
    if (a != b)
      return 0;
  }
  return *left == *right;
}

static int parse_ulong(const char *text, ULONG *value) {
  char *end;
  unsigned long parsed;

  if (text == NULL || text[0] < '0' || text[0] > '9')
    return 0;
  errno = 0;
  parsed = strtoul(text, &end, 0);
  if (errno == ERANGE || end == text || *end != '\0' || parsed > 0xffffffffUL)
    return 0;
  *value = (ULONG)parsed;
  return 1;
}

static int safe_token(const char *text, size_t limit, int prefix) {
  size_t i;
  size_t length;

  if (text == NULL)
    return 0;
  for (length = 0; length <= limit && text[length] != '\0'; length++)
    ;
  if (length == 0 || length > limit)
    return 0;
  if (prefix && !((text[0] >= 'A' && text[0] <= 'Z') ||
                  (text[0] >= 'a' && text[0] <= 'z')))
    return 0;
  for (i = 0; i < length; i++) {
    unsigned char c = (unsigned char)text[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' ||
          (!prefix && c == '+')))
      return 0;
  }
  return 1;
}

static int parse_args(int argc, char **argv, struct MonitorArgs *args) {
  if (argc < 4 || argc > 7 ||
      (!text_equals_ci(argv[1], "mbr") && !text_equals_ci(argv[1], "rdb"))) {
    usage();
    return 0;
  }
  if (!safe_token(argv[2], DEVICE_LIMIT, 0)) {
    printf("invalid device name\n");
    return 0;
  }
  if (!parse_ulong(argv[3], &args->unit)) {
    printf("invalid numeric unit '%s'\n", argv[3]);
    return 0;
  }

  args->scheme = text_equals_ci(argv[1], "rdb") ? "rdb" : "mbr";
  args->device = argv[2];
  args->sectors = 0;
  args->flags = 0;
  args->prefix = "FAT";
  if (argc > 4 && !parse_ulong(argv[4], &args->sectors)) {
    printf("invalid sector count '%s'\n", argv[4]);
    return 0;
  }
  if (argc > 5 && !parse_ulong(argv[5], &args->flags)) {
    printf("invalid flags '%s'\n", argv[5]);
    return 0;
  }
  if (argc > 6)
    args->prefix = argv[6];
  if (!safe_token(args->prefix, PREFIX_LIMIT, 1)) {
    printf("invalid prefix\n");
    return 0;
  }
  return 1;
}

static LONG query_state(struct Monitor *monitor, ULONG *state) {
  struct IOStdReq *io = monitor->query_io;

  io->io_Command = TD_CHANGESTATE;
  io->io_Flags = 0;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  DoIO((struct IORequest *)io);
  if (io->io_Error == 0)
    *state = io->io_Actual;
  return io->io_Error;
}

static LONG run_barrier(struct Monitor *monitor, UWORD command) {
  struct IOStdReq *io = monitor->query_io;
  ULONG ignored;

  if (command == TD_CHANGESTATE)
    return query_state(monitor, &ignored);
  io->io_Command = command;
  io->io_Flags = 0;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  DoIO((struct IORequest *)io);
  return io->io_Error;
}

static UWORD select_barrier(struct Monitor *monitor) {
  LONG error = run_barrier(monitor, TD_CHANGESTATE);

  if (error != IOERR_NOCMD)
    return TD_CHANGESTATE;
  error = run_barrier(monitor, CMD_UPDATE);
  return error != IOERR_NOCMD ? CMD_UPDATE : 0;
}

static void change_request_ended(struct Monitor *monitor) {
  WaitIO((struct IORequest *)monitor->change_io);
  monitor->change_active = FALSE;
  monitor->add_unavailable = TRUE;
  if (monitor->change_open) {
    CloseDevice((struct IORequest *)monitor->change_io);
    monitor->change_open = FALSE;
  }
  printf("TD_ADDCHANGEINT ended; polling\n");
}

static void start_change_monitor(struct Monitor *monitor,
                                 const struct MonitorArgs *args) {
  union MonitorInterruptCode code;
  LONG error;

  if (!monitor->query_open || monitor->change_open || monitor->add_unavailable)
    return;
  error = OpenDevice((CONST_STRPTR)args->device, args->unit,
                     (struct IORequest *)monitor->change_io, args->flags);
  if (error != 0) {
    if (!monitor->change_open_reported) {
      printf("change monitor open failed err=%ld; polling\n", error);
      monitor->change_open_reported = TRUE;
    }
    return;
  }
  monitor->change_open = TRUE;
  monitor->change_open_reported = FALSE;
  monitor->barrier_command = select_barrier(monitor);
  if (monitor->barrier_command == 0) {
    printf("no safe change-listener barrier; polling\n");
    CloseDevice((struct IORequest *)monitor->change_io);
    monitor->change_open = FALSE;
    monitor->add_unavailable = TRUE;
    return;
  }

  monitor->interrupt.is_Node.ln_Type = NT_INTERRUPT;
  monitor->interrupt.is_Node.ln_Pri = 0;
  monitor->interrupt.is_Node.ln_Name = (char *)"fatso-monitor";
  monitor->interrupt.is_Data = monitor;
  code.typed = monitor_interrupt;
  monitor->interrupt.is_Code = code.exec;

  monitor->change_io->io_Command = TD_ADDCHANGEINT;
  monitor->change_io->io_Flags = 0;
  monitor->change_io->io_Error = 0;
  monitor->change_io->io_Data = &monitor->interrupt;
  monitor->change_io->io_Length = sizeof(monitor->interrupt);
  monitor->change_io->io_Offset = 0;
  monitor->change_io->io_Actual = 0;
  monitor->change_active = TRUE;
  SendIO((struct IORequest *)monitor->change_io);

  monitor->remove_safe =
      run_barrier(monitor, monitor->barrier_command) != IOERR_NOCMD;
  if (CheckIO((struct IORequest *)monitor->change_io) != NULL) {
    change_request_ended(monitor);
  } else {
    printf("change notifications enabled%s\n",
           monitor->remove_safe ? "" : " (no removal barrier)");
  }
}

static int try_open(struct Monitor *monitor, const struct MonitorArgs *args) {
  LONG error;

  if (!monitor->query_open) {
    error = OpenDevice((CONST_STRPTR)args->device, args->unit,
                       (struct IORequest *)monitor->query_io, args->flags);
    if (error != 0) {
      if (!monitor->open_reported) {
        printf("device unavailable err=%ld; retrying\n", error);
        monitor->open_reported = TRUE;
      }
      return 0;
    }
    monitor->query_open = TRUE;
    monitor->open_reported = FALSE;
    printf("monitoring %s unit=%lu\n", args->device, args->unit);
  }
  start_change_monitor(monitor, args);
  return 1;
}

static LONG run_mount(const struct MonitorArgs *args, const char *reason) {
  char command[COMMAND_LIMIT];
  struct TagItem tags[2];
  int length;
  LONG result;

  length = snprintf(command, sizeof(command),
                    "C:fatso-mount scan %s %s %lu %lu %lu %s", args->scheme,
                    args->device, args->unit, args->sectors, args->flags,
                    args->prefix);
  if (length < 0 || (size_t)length >= sizeof(command)) {
    printf("mount command too long\n");
    return RETURN_FAIL;
  }
  tags[0].ti_Tag = SYS_Asynch;
  tags[0].ti_Data = FALSE;
  tags[1].ti_Tag = TAG_DONE;
  tags[1].ti_Data = 0;
  printf("mount (%s): %s unit=%lu\n", reason, args->scheme, args->unit);
  result = SystemTagList((CONST_STRPTR)command, tags);
  printf("mount result=%ld\n", result);
  return result;
}

static void check_media(struct Monitor *monitor, const struct MonitorArgs *args,
                        int notification, int initial) {
  ULONG state;
  LONG error = query_state(monitor, &state);

  if (error == 0) {
    UBYTE present = state == 0;
    int transition = !monitor->state_known || present != monitor->media_present;

    monitor->state_error_reported = FALSE;
    if (transition)
      printf("media %s\n", present ? "present" : "absent");
    else if (notification && present)
      printf("media changed\n");
    if (present && (initial || notification || monitor->mount_retry ||
                    !monitor->state_known || !monitor->media_present)) {
      LONG result = run_mount(args, notification ? "change" : "present");
      monitor->mount_retry = result < 0 || result >= RETURN_ERROR;
    } else if (!present) {
      monitor->mount_retry = FALSE;
    }
    monitor->state_known = TRUE;
    monitor->media_present = present;
    return;
  }

  monitor->state_known = FALSE;
  if (!monitor->state_error_reported) {
    if (error == IOERR_NOCMD)
      printf("TD_CHANGESTATE unavailable; periodic mount retry\n");
    else
      printf("TD_CHANGESTATE failed err=%ld; periodic mount retry\n", error);
    monitor->state_error_reported = TRUE;
  }
  {
    LONG result = run_mount(args, notification ? "change" : "state unknown");
    monitor->mount_retry = result < 0 || result >= RETURN_ERROR;
  }
}

static int delay_or_break(ULONG ticks) {
  while (ticks != 0) {
    ULONG chunk = ticks > DEBOUNCE_TICKS ? DEBOUNCE_TICKS : ticks;

    Delay(chunk);
    if ((SetSignal(0, 0) & SIGBREAKF_CTRL_C) != 0)
      return 1;
    ticks -= chunk;
  }
  return 0;
}

static int take_pending(struct Monitor *monitor) {
  ULONG mask = 1UL << monitor->change_port->mp_SigBit;
  int pending;

  Disable();
  SetSignal(0, mask);
  pending = monitor->pending != FALSE;
  monitor->pending = FALSE;
  Enable();
  return pending;
}

static int stop_change_monitor(struct Monitor *monitor) {
  struct IORequest *request = (struct IORequest *)monitor->change_io;
  int completed;

  if (!monitor->change_active)
    return 1;
  Disable();
  completed = !monitor->remove_failed && CheckIO(request) != NULL;
  if (completed) {
    monitor->change_active = FALSE;
  } else if (monitor->remove_safe) {
    monitor->stopping = TRUE;
    monitor->change_io->io_Command = TD_REMCHANGEINT;
    monitor->change_io->io_Flags = 0;
    monitor->change_io->io_Error = 0;
    monitor->change_io->io_Data = &monitor->interrupt;
    monitor->change_io->io_Length = sizeof(monitor->interrupt);
    monitor->change_io->io_Offset = 0;
    monitor->change_io->io_Actual = 0;
  }
  Enable();

  if (completed) {
    WaitIO(request);
  } else if (monitor->change_active) {
    if (!monitor->remove_safe) {
      printf("cannot safely remove change interrupt: no queued barrier\n");
      return 0;
    }
    DoIO(request);
    if (monitor->change_io->io_Error != 0) {
      monitor->remove_failed = TRUE;
      monitor->stopping = FALSE;
      printf("TD_REMCHANGEINT failed err=%d\n", monitor->change_io->io_Error);
      return 0;
    }
    monitor->remove_failed = FALSE;
    monitor->change_active = FALSE;
  }
  return 1;
}

static void free_monitor(struct Monitor *monitor) {
  if (monitor->change_open)
    CloseDevice((struct IORequest *)monitor->change_io);
  if (monitor->query_open)
    CloseDevice((struct IORequest *)monitor->query_io);
  if (monitor->change_io != NULL)
    DeleteIORequest((struct IORequest *)monitor->change_io);
  if (monitor->query_io != NULL)
    DeleteIORequest((struct IORequest *)monitor->query_io);
  if (monitor->change_port != NULL)
    DeleteMsgPort(monitor->change_port);
  if (monitor->query_port != NULL)
    DeleteMsgPort(monitor->query_port);
}

int main(int argc, char **argv) {
  struct MonitorArgs args;
  struct Monitor monitor;
  ULONG change_mask;
  int opened = 0;
  int done = 0;
  int cleanup_safe;

  if (argc == 2 &&
      (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0)) {
    printf("%s\n", fatso_monitor_version_string + 6);
    return RETURN_OK;
  }
  if (!parse_args(argc, argv, &args))
    return RETURN_ERROR;
  memset(&monitor, 0, sizeof(monitor));
  monitor.task = FindTask(NULL);
  monitor.change_port = CreateMsgPort();
  monitor.query_port = CreateMsgPort();
  if (monitor.task == NULL || monitor.change_port == NULL ||
      monitor.query_port == NULL) {
    printf("monitor setup allocation failed\n");
    free_monitor(&monitor);
    return RETURN_FAIL;
  }
  monitor.change_io = (struct IOStdReq *)CreateIORequest(
      monitor.change_port, sizeof(struct IOExtTD));
  monitor.query_io = (struct IOStdReq *)CreateIORequest(monitor.query_port,
                                                        sizeof(struct IOExtTD));
  if (monitor.change_io == NULL || monitor.query_io == NULL) {
    printf("monitor I/O allocation failed\n");
    free_monitor(&monitor);
    return RETURN_FAIL;
  }
  change_mask = 1UL << monitor.change_port->mp_SigBit;

  while (!done) {
    if (!opened) {
      opened = try_open(&monitor, &args);
      if (opened)
        check_media(&monitor, &args, 0, 1);
    }

    if (monitor.change_active && !monitor.mount_retry) {
      ULONG signals = Wait(change_mask | SIGBREAKF_CTRL_C);
      if ((signals & SIGBREAKF_CTRL_C) != 0) {
        done = 1;
      } else {
        if (delay_or_break(DEBOUNCE_TICKS))
          done = 1;
        else {
          if (take_pending(&monitor))
            check_media(&monitor, &args, 1, 0);
          if (monitor.change_active &&
              CheckIO((struct IORequest *)monitor.change_io) != NULL)
            change_request_ended(&monitor);
        }
      }
    } else {
      if (delay_or_break(POLL_TICKS)) {
        done = 1;
      } else if (!monitor.query_open) {
        opened = 0;
      } else {
        start_change_monitor(&monitor, &args);
        if (!monitor.change_active || monitor.mount_retry)
          check_media(&monitor, &args, 0, 0);
      }
    }
  }

  cleanup_safe = stop_change_monitor(&monitor);
  if (!cleanup_safe) {
    /* Exiting would leave an interrupt that can signal a dead task. Refuse the
       break instead; the process must remain alive until the driver provides
       a safe removal path or the machine is shut down. */
    monitor.stopping = FALSE;
    printf("Ctrl-C ignored because the change interrupt cannot be removed "
           "safely\n");
    while (!cleanup_safe) {
      ULONG signals = Wait(change_mask | SIGBREAKF_CTRL_C);

      if ((signals & change_mask) != 0)
        take_pending(&monitor);
      if ((signals & SIGBREAKF_CTRL_C) != 0) {
        cleanup_safe = stop_change_monitor(&monitor);
        if (!cleanup_safe)
          printf("change interrupt still active; retry Ctrl-C to stop\n");
      }
    }
  }
  free_monitor(&monitor);
  printf("fatso-monitor stopped\n");
  return RETURN_OK;
}
