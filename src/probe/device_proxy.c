/* Control/status tool for the test-only fatso-test.device proxy. */
#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_device/fatso_test_device.h"

static ULONG command_value(const char *name) {
  if (strcmp(name, "nsd-read64") == 0)
    return FATSO_TEST_NSCMD_TD_READ64;
  if (strcmp(name, "nsd-write64") == 0)
    return FATSO_TEST_NSCMD_TD_WRITE64;
  if (strcmp(name, "etd-read64") == 0)
    return FATSO_TEST_NSCMD_ETD_READ64;
  if (strcmp(name, "etd-write64") == 0)
    return FATSO_TEST_NSCMD_ETD_WRITE64;
  return strtoul(name, NULL, 0);
}

static void prepare(struct IOExtTD *io, UWORD command, APTR data,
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

static int print_status(struct IOExtTD *io) {
  struct FatsoTestStatus status;
  memset(&status, 0, sizeof(status));
  prepare(io, FATSO_TEST_CMD_STATUS, &status, sizeof(status));
  DoIO((struct IORequest *)io);
  if (io->iotd_Req.io_Error != 0 || io->iotd_Req.io_Actual != sizeof(status)) {
    printf("status failed error=%ld actual=%lu\n", (LONG)io->iotd_Req.io_Error,
           io->iotd_Req.io_Actual);
    return RETURN_FAIL;
  }
  printf("fatso-test.device mode=%s generation=%lu backing=%s\n",
         status.mode == FATSO_TEST_MODE_REMOVABLE_ETD64 ? "removable-etd64"
         : status.mode == FATSO_TEST_MODE_REMOVABLE_NO_ETD64
             ? "removable-no-etd64"
             : "fixed",
         status.generation, status.backing_open ? "open" : "closed");
  printf("  armed action=%lu command=0x%04lx countdown=%lu fired=%lu\n",
         status.armed_action, status.armed_command, status.armed_countdown,
         status.injections_fired);
  printf("  last command=0x%04lx forwarded=0x%04lx error=%ld "
         "high=0x%08lx low=0x%08lx length=%lu count=%lu\n",
         status.last_command, status.last_forwarded_command, status.last_error,
         status.last_offset_high, status.last_offset_low, status.last_length,
         status.last_generation);
  printf("  requests=%lu backing=%lu nsd-r=%lu nsd-w=%lu etd-r=%lu etd-w=%lu "
         "legacy-r=%lu legacy-w=%lu\n",
         status.requests_total, status.backing_requests,
         status.nsd_read64_count, status.nsd_write64_count,
         status.etd_read64_count, status.etd_write64_count,
         status.legacy_read64_count, status.legacy_write64_count);
  return RETURN_OK;
}

int main(int argc, char **argv) {
  struct MsgPort *port;
  struct IOExtTD *io;
  LONG error;
  int result = RETURN_FAIL;

  if (argc < 2) {
    printf("usage: fatso-devtest devproxy "
           "<status|fixed|removable|reset|bump|arm>\n");
    return RETURN_ERROR;
  }
  port = CreateMsgPort();
  if (port == NULL)
    return RETURN_FAIL;
  io = (struct IOExtTD *)CreateIORequest(port, sizeof(*io));
  if (io == NULL) {
    DeleteMsgPort(port);
    return RETURN_FAIL;
  }
  error = OpenDevice((CONST_STRPTR)FATSO_TEST_DEVICE_NAME, 0,
                     (struct IORequest *)io, 0);
  if (error != 0) {
    printf("OpenDevice('%s') failed error=%ld\n", FATSO_TEST_DEVICE_NAME,
           error);
    goto done;
  }

  if (strcmp(argv[1], "status") == 0) {
    result = print_status(io);
  } else if (strcmp(argv[1], "fixed") == 0 ||
             strcmp(argv[1], "removable") == 0 ||
             strcmp(argv[1], "removable-noetd") == 0) {
    struct FatsoTestConfig config;
    config.version = FATSO_TEST_ABI_VERSION;
    config.size = sizeof(config);
    config.mode = strcmp(argv[1], "removable") == 0
                      ? FATSO_TEST_MODE_REMOVABLE_ETD64
                  : strcmp(argv[1], "removable-noetd") == 0
                      ? FATSO_TEST_MODE_REMOVABLE_NO_ETD64
                      : FATSO_TEST_MODE_FIXED;
    prepare(io, FATSO_TEST_CMD_CONFIG, &config, sizeof(config));
    DoIO((struct IORequest *)io);
    result = io->iotd_Req.io_Error == 0 ? print_status(io) : RETURN_FAIL;
  } else if (strcmp(argv[1], "reset") == 0 || strcmp(argv[1], "bump") == 0) {
    prepare(io,
            strcmp(argv[1], "reset") == 0 ? FATSO_TEST_CMD_RESET
                                          : FATSO_TEST_CMD_BUMP,
            NULL, 0);
    DoIO((struct IORequest *)io);
    result = io->iotd_Req.io_Error == 0 ? print_status(io) : RETURN_FAIL;
  } else if (strcmp(argv[1], "arm") == 0 && argc == 5) {
    struct FatsoTestArm arm;
    arm.version = FATSO_TEST_ABI_VERSION;
    arm.size = sizeof(arm);
    arm.action = strcmp(argv[2], "nocmd") == 0 ? FATSO_TEST_INJECT_NOCMD
                 : strcmp(argv[2], "generation") == 0
                     ? FATSO_TEST_INJECT_BUMP_GENERATION
                     : FATSO_TEST_INJECT_NONE;
    arm.command = command_value(argv[3]);
    arm.countdown = strtoul(argv[4], NULL, 0);
    if (arm.action == FATSO_TEST_INJECT_NONE || arm.countdown == 0) {
      printf("invalid arm action/countdown\n");
      result = RETURN_ERROR;
    } else {
      prepare(io, FATSO_TEST_CMD_ARM, &arm, sizeof(arm));
      DoIO((struct IORequest *)io);
      result = io->iotd_Req.io_Error == 0 ? print_status(io) : RETURN_FAIL;
    }
  } else {
    printf("usage: fatso-devtest devproxy arm "
           "<nocmd|generation> <nsd-read64|nsd-write64|etd-read64|etd-write64> "
           "<countdown>\n");
    result = RETURN_ERROR;
  }

  CloseDevice((struct IORequest *)io);
done:
  DeleteIORequest((struct IORequest *)io);
  DeleteMsgPort(port);
  return result;
}
