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
#include <proto/exec.h>
#include <stdio.h>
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
  } else {
    printf("usage: fatso-probe devhook [fatso.device] <install|status>\n");
    return RETURN_ERROR;
  }
  if (strcmp(action, "install") != 0 && strcmp(action, "status") != 0) {
    printf("unknown devhook action '%s'\n", action);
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
  error = OpenDevice((CONST_STRPTR)device, FATSO_FAT_UNIT,
                     (struct IORequest *)io, 0);
  if (error != 0) {
    printf("FAIL OpenDevice %s error=%ld\n", device, error);
    goto cleanup;
  }
  opened = TRUE;

  if (strcmp(action, "install") == 0) {
    printf("Installing experimental trackdisk.device unit-0 hook.\n");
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
      status.version != FATSO_HOOK_STATUS_VERSION) {
    printf("FAIL hook status error=%ld actual=%lu version=%lu\n",
           (LONG)io->iotd_Req.io_Error, io->iotd_Req.io_Actual, status.version);
    goto cleanup;
  }

  printf("hook ready=%ld installed=%ld failed=%ld media=%s dirty=%ld "
         "physical-change=%lu native-change=%lu\n",
         (LONG)((status.flags & FATSO_HOOKF_READY) != 0),
         (LONG)((status.flags & FATSO_HOOKF_INSTALLED) != 0),
         (LONG)((status.flags & FATSO_HOOKF_FAILED) != 0),
         media_name(status.media_class),
         (LONG)((status.flags & FATSO_HOOKF_MEDIA_DIRTY) != 0),
         status.physical_change, status.native_change);

  if (strcmp(action, "install") == 0 &&
      !(status.flags & FATSO_HOOKF_INSTALLED)) {
    printf("FAIL hook did not remain installed\n");
    goto cleanup;
  }
  result = RETURN_OK;

cleanup:
  if (opened)
    CloseDevice((struct IORequest *)io);
  if (io != NULL)
    DeleteIORequest((struct IORequest *)io);
  if (port != NULL)
    DeleteMsgPort(port);
  return result;
}
