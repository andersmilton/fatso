/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Explicit installer/status tool for the reboot-scoped trackdisk hook proof.
 */

#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "device/fatso_device.h"

static const char *media_name(ULONG media_class) {
  switch (media_class) {
  case FATSO_MEDIA_STATUS_ABSENT:
    return "absent";
  case FATSO_MEDIA_STATUS_FAT:
    return "fat";
  case FATSO_MEDIA_STATUS_NATIVE:
    return "native";
  default:
    return "unknown";
  }
}

#define CHANGE_SCAN_MAX 16

static void prepare_command(struct IOExtTD *io, UWORD command, APTR data,
                            ULONG length);

struct ChangeScanEntry {
  struct IORequest *request;
  struct MsgPort *reply_port;
  struct Device *device;
  struct Unit *unit;
  APTR data;
  ULONG length;
  UWORD command;
  UBYTE flags;
  UBYTE node_type;
};

static int print_cause_trace(struct IOExtTD *io) {
  struct FatsoCauseTraceRead *read;
  ULONG expected_total = 0;
  ULONG expected_count = 0;
  ULONG index;
  int result = RETURN_FAIL;

  read = (struct FatsoCauseTraceRead *)AllocMem(sizeof(*read),
                                                MEMF_PUBLIC | MEMF_CLEAR);
  if (read == NULL) {
    printf("FAIL Cause trace AllocMem\n");
    return RETURN_FAIL;
  }

  for (index = 0; index == 0 || index < expected_count; index++) {
    memset(read, 0, sizeof(*read));
    read->index = index;
    prepare_command(io, FATSO_CMD_CAUSE_TRACE, read, sizeof(*read));
    DoIO((struct IORequest *)io);
    if (io->iotd_Req.io_Error != 0 || io->iotd_Req.io_Actual != sizeof(*read) ||
        read->version != FATSO_CAUSE_TRACE_VERSION ||
        read->size != sizeof(*read) || read->index != index ||
        read->count > FATSO_CAUSE_TRACE_MAX) {
      printf("FAIL Cause trace error=%ld actual=%lu version=%lu size=%lu "
             "index=%lu count=%lu\n",
             (LONG)io->iotd_Req.io_Error, io->iotd_Req.io_Actual, read->version,
             read->size, read->index, read->count);
      goto cleanup;
    }

    if (index == 0) {
      expected_total = read->total;
      expected_count = read->count;
      printf("Cause trace total=%lu retained=%lu\n", expected_total,
             expected_count);
    } else if (read->total != expected_total || read->count != expected_count) {
      printf("FAIL Cause trace changed during read total=%lu count=%lu\n",
             read->total, read->count);
      goto cleanup;
    }

    if (index < expected_count) {
      const struct FatsoCauseTraceEntry *entry = &read->entry;

      printf("  interrupt=%08lx code=%08lx data=%08lx name=%08lx caller=%08lx "
             "priority=%ld type=%lu flags=%02lx physical=%lu published=%lu "
             "serial=%lu\n",
             (ULONG)entry->interrupt, (ULONG)entry->code, (ULONG)entry->data,
             (ULONG)entry->name, (ULONG)entry->caller, (LONG)entry->priority,
             (ULONG)entry->node_type, (ULONG)entry->flags,
             entry->physical_change, entry->published_change,
             entry->transition_serial);
    }
  }
  result = RETURN_OK;

cleanup:
  FreeMem(read, sizeof(*read));
  return result;
}

static int scan_physical_pending(ULONG drive_number) {
  struct ChangeScanEntry *entries;
  struct MsgPort *port = NULL;
  struct IOExtTD *io = NULL;
  struct Node *node;
  int count = 0;
  int index;
  int opened = FALSE;
  int result = RETURN_FAIL;
  LONG error;

  entries = (struct ChangeScanEntry *)AllocMem(
      sizeof(*entries) * CHANGE_SCAN_MAX, MEMF_PUBLIC | MEMF_CLEAR);
  if (entries == NULL) {
    printf("FAIL physical scan AllocMem\n");
    return RETURN_FAIL;
  }
  port = CreateMsgPort();
  if (port == NULL) {
    printf("FAIL physical scan CreateMsgPort\n");
    goto cleanup;
  }
  io = (struct IOExtTD *)CreateIORequest(port, sizeof(*io));
  if (io == NULL) {
    printf("FAIL physical scan CreateIORequest\n");
    goto cleanup;
  }
  error = OpenDevice((CONST_STRPTR)TD_NAME, drive_number,
                     (struct IORequest *)io, 0);
  if (error != 0) {
    printf("FAIL physical scan OpenDevice error=%ld\n", error);
    goto cleanup;
  }
  opened = TRUE;

  Disable();
  for (node = io->iotd_Req.io_Unit->unit_MsgPort.mp_MsgList.lh_Head;
       node->ln_Succ != NULL && count < CHANGE_SCAN_MAX; node = node->ln_Succ) {
    struct IOStdReq *pending = (struct IOStdReq *)node;
    struct ChangeScanEntry *entry = &entries[count++];

    entry->request = (struct IORequest *)pending;
    entry->reply_port = pending->io_Message.mn_ReplyPort;
    entry->device = pending->io_Device;
    entry->unit = pending->io_Unit;
    entry->data = pending->io_Data;
    entry->length = pending->io_Length;
    entry->command = pending->io_Command;
    entry->flags = pending->io_Flags;
    entry->node_type = pending->io_Message.mn_Node.ln_Type;
  }
  Enable();

  printf("physical unit=%08lx pending=%ld%s\n", (ULONG)io->iotd_Req.io_Unit,
         (LONG)count, count == CHANGE_SCAN_MAX ? "+" : "");
  for (index = 0; index < count; index++) {
    struct ChangeScanEntry *entry = &entries[index];

    printf("  request=%08lx command=%lu flags=%02lx type=%lu data=%08lx "
           "length=%lu reply=%08lx device=%08lx unit=%08lx\n",
           (ULONG)entry->request, (ULONG)entry->command, (ULONG)entry->flags,
           (ULONG)entry->node_type, (ULONG)entry->data, entry->length,
           (ULONG)entry->reply_port, (ULONG)entry->device, (ULONG)entry->unit);
  }
  result = RETURN_OK;

cleanup:
  if (opened)
    CloseDevice((struct IORequest *)io);
  if (io != NULL)
    DeleteIORequest((struct IORequest *)io);
  if (port != NULL)
    DeleteMsgPort(port);
  FreeMem(entries, sizeof(*entries) * CHANGE_SCAN_MAX);
  return result;
}

static void prepare_command(struct IOExtTD *io, UWORD command, APTR data,
                            ULONG length) {
  io->iotd_Req.io_Command = command;
  io->iotd_Req.io_Flags = 0;
  io->iotd_Req.io_Error = 0;
  io->iotd_Req.io_Actual = 0;
  io->iotd_Req.io_Data = data;
  io->iotd_Req.io_Length = length;
  io->iotd_Req.io_Offset = 0;
  io->iotd_Count = 0;
  io->iotd_SecLabel = NULL;
}

int main(int argc, char **argv) {
  const char *device = FATSO_DEVICE_NAME;
  const char *action;
  ULONG drive_number = 0;
  struct FatsoHookStatus status;
  struct MsgPort *port = NULL;
  struct IOExtTD *io = NULL;
  LONG error;
  int opened = FALSE;
  int result = RETURN_FAIL;

  if (argc == 2) {
    action = argv[1];
  } else if (argc == 3) {
    device = argv[1];
    action = argv[2];
  } else if (argc == 4) {
    device = argv[1];
    action = argv[2];
    drive_number = strtoul(argv[3], NULL, 0);
  } else {
    printf("usage: fatso-probe devhook [fatso.device] "
           "<install|status|trace|scan> [drive]\n");
    return RETURN_ERROR;
  }
  if (strcmp(action, "install") != 0 && strcmp(action, "status") != 0 &&
      strcmp(action, "trace") != 0 && strcmp(action, "scan") != 0) {
    printf("unknown devhook action '%s'\n", action);
    return RETURN_ERROR;
  }
  if (drive_number >= FATSO_DRIVE_COUNT) {
    printf("invalid physical drive %lu\n", drive_number);
    return RETURN_ERROR;
  }
  if (strcmp(action, "install") == 0 && drive_number != 0) {
    printf("hook install for physical drive %lu is not enabled yet\n",
           drive_number);
    return RETURN_ERROR;
  }

  port = CreateMsgPort();
  if (port == NULL) {
    printf("FAIL CreateMsgPort\n");
    goto cleanup;
  }
  io = (struct IOExtTD *)CreateIORequest(port, sizeof(*io));
  if (io == NULL) {
    printf("FAIL CreateIORequest\n");
    goto cleanup;
  }
  error = OpenDevice((CONST_STRPTR)device, FATSO_FAT_UNIT_FIRST + drive_number,
                     (struct IORequest *)io, 0);
  if (error != 0) {
    printf("FAIL OpenDevice %s error=%ld\n", device, error);
    goto cleanup;
  }
  opened = TRUE;

  if (strcmp(action, "install") == 0) {
    printf("Installing experimental trackdisk.device unit-%lu hook.\n",
           drive_number);
    printf("The hook remains installed until the next reboot.\n");
    prepare_command(io, FATSO_CMD_INSTALL_HOOK, NULL, 0);
    DoIO((struct IORequest *)io);
    if (io->iotd_Req.io_Error != 0) {
      printf("FAIL hook install error=%ld\n", (LONG)io->iotd_Req.io_Error);
      printf("Install requires an empty DF0:. Eject the disk and retry.\n");
      goto cleanup;
    }
  }

  memset(&status, 0, sizeof(status));
  prepare_command(io, FATSO_CMD_HOOK_STATUS, &status, sizeof(status));
  DoIO((struct IORequest *)io);
  if (io->iotd_Req.io_Error != 0 || io->iotd_Req.io_Actual != sizeof(status) ||
      status.version != FATSO_HOOK_STATUS_VERSION ||
      status.size != sizeof(status)) {
    printf("FAIL hook status error=%ld actual=%lu version=%lu size=%lu\n",
           (LONG)io->iotd_Req.io_Error, io->iotd_Req.io_Actual, status.version,
           status.size);
    goto cleanup;
  }

  printf("hook drive=%lu ready=%ld installed=%ld cause=%ld target=%08lx "
         "pending=%ld failed=%ld media=%s dirty=%ld physical-change=%lu "
         "native-change=%lu\n",
         drive_number, (LONG)((status.flags & FATSO_HOOKF_READY) != 0),
         (LONG)((status.flags & FATSO_HOOKF_INSTALLED) != 0),
         (LONG)((status.flags & FATSO_HOOKF_CAUSE_HOOK) != 0),
         (ULONG)status.native_interrupt,
         (LONG)((status.flags & FATSO_HOOKF_NATIVE_PENDING) != 0),
         (LONG)((status.flags & FATSO_HOOKF_FAILED) != 0),
         media_name(status.media_class),
         (LONG)((status.flags & FATSO_HOOKF_MEDIA_DIRTY) != 0),
         status.physical_change, status.native_change);

  if (strcmp(action, "install") == 0 &&
      !(status.flags & FATSO_HOOKF_INSTALLED)) {
    printf("FAIL hook did not remain installed\n");
    goto cleanup;
  }
  if (strcmp(action, "trace") == 0 || strcmp(action, "scan") == 0)
    result = print_cause_trace(io);
  else
    result = RETURN_OK;
  if (result == RETURN_OK && strcmp(action, "scan") == 0)
    result = scan_physical_pending(drive_number);

cleanup:
  if (opened)
    CloseDevice((struct IORequest *)io);
  if (io != NULL)
    DeleteIORequest((struct IORequest *)io);
  if (port != NULL)
    DeleteMsgPort(port);
  return result;
}
