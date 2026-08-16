/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Queue/lifecycle probe for the experimental fatso.device proxy.
 */

#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <exec/errors.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#define REQUEST_COUNT 3
#define SECTOR_SIZE 512
#define OPEN_CLOSE_PASSES 16

static void prepare_read(struct IOExtTD *io, APTR buffer) {
  io->iotd_Req.io_Command = CMD_READ;
  io->iotd_Req.io_Flags = 0;
  io->iotd_Req.io_Error = 0;
  io->iotd_Req.io_Actual = 0;
  io->iotd_Req.io_Length = SECTOR_SIZE;
  io->iotd_Req.io_Data = buffer;
  io->iotd_Req.io_Offset = 0;
  io->iotd_Count = 0;
  io->iotd_SecLabel = NULL;
}

static void prepare_forwarded_status(struct IOExtTD *io) {
  io->iotd_Req.io_Command = TD_GETDRIVETYPE;
  io->iotd_Req.io_Flags = 0;
  io->iotd_Req.io_Error = 0;
  io->iotd_Req.io_Actual = 0;
  io->iotd_Req.io_Length = 0;
  io->iotd_Req.io_Data = NULL;
  io->iotd_Req.io_Offset = 0;
}

static int test_repeated_open_close(const char *device, struct MsgPort *port) {
  struct IOExtTD *io;
  int pass;
  int failures = 0;

  io = (struct IOExtTD *)CreateIORequest(port, sizeof(*io));
  if (io == NULL) {
    printf("FAIL repeated-open CreateIORequest\n");
    return 1;
  }

  for (pass = 0; pass < OPEN_CLOSE_PASSES; pass++) {
    LONG error = OpenDevice((CONST_STRPTR)device, 0, (struct IORequest *)io, 0);
    if (error != 0) {
      printf("FAIL repeated-open pass=%ld error=%ld\n", (LONG)pass, error);
      failures++;
      break;
    }
    CloseDevice((struct IORequest *)io);
  }
  if (failures == 0)
    printf("PASS repeated open/close (%ld passes)\n", (LONG)OPEN_CLOSE_PASSES);

  DeleteIORequest((struct IORequest *)io);
  return failures;
}

static int test_short_requests(const char *device, struct MsgPort *port,
                               APTR buffer) {
  struct IORequest *short_io;
  struct IOStdReq *standard_io;
  LONG error;
  int failures = 0;

  short_io = CreateIORequest(port, sizeof(*short_io));
  if (short_io == NULL) {
    printf("FAIL short-open CreateIORequest\n");
    return 1;
  }
  error = OpenDevice((CONST_STRPTR)device, 0, short_io, 0);
  if (error == 0) {
    printf("FAIL short open unexpectedly succeeded\n");
    CloseDevice(short_io);
    failures++;
  } else {
    printf("PASS short open rejected error=%ld\n", error);
  }
  DeleteIORequest(short_io);

  standard_io = (struct IOStdReq *)CreateIORequest(port, sizeof(*standard_io));
  if (standard_io == NULL) {
    printf("FAIL short-extended CreateIORequest\n");
    return failures + 1;
  }
  error =
      OpenDevice((CONST_STRPTR)device, 0, (struct IORequest *)standard_io, 0);
  if (error != 0) {
    printf("FAIL short-extended OpenDevice error=%ld\n", error);
    failures++;
  } else {
    standard_io->io_Command = ETD_READ;
    standard_io->io_Flags = 0;
    standard_io->io_Error = 0;
    standard_io->io_Actual = 0;
    standard_io->io_Length = SECTOR_SIZE;
    standard_io->io_Data = buffer;
    standard_io->io_Offset = 0;
    DoIO((struct IORequest *)standard_io);
    if (standard_io->io_Error != IOERR_BADLENGTH) {
      printf("FAIL short extended request error=%ld expected=%ld\n",
             (LONG)standard_io->io_Error, (LONG)IOERR_BADLENGTH);
      failures++;
    } else {
      printf("PASS short extended request rejected error=%ld\n",
             (LONG)standard_io->io_Error);
    }
    CloseDevice((struct IORequest *)standard_io);
  }
  DeleteIORequest((struct IORequest *)standard_io);
  return failures;
}

int main(int argc, char **argv) {
  const char *device = "fatso.device";
  struct MsgPort *port;
  struct IOExtTD *requests[REQUEST_COUNT] = {NULL, NULL, NULL};
  UBYTE *buffers[REQUEST_COUNT] = {NULL, NULL, NULL};
  struct Task *self;
  BYTE old_priority;
  int opened = 0;
  int failures = 0;
  int active_abort_requested = 0;
  ULONG expected_protection = 0;
  int index;

  if (argc > 1)
    device = argv[1];
  if (argc > 2) {
    if (strcmp(argv[2], "protected") == 0)
      expected_protection = 1;
    else if (strcmp(argv[2], "writable") != 0) {
      printf("usage: fatso-devtest devicequeue [device] [writable|protected]\n");
      return RETURN_ERROR;
    }
  }

  printf("device-queue probe device=%s unit=0 expected=%s\n", device,
         expected_protection ? "protected" : "writable");
  port = CreateMsgPort();
  if (port == NULL) {
    printf("FAIL CreateMsgPort\n");
    return RETURN_FAIL;
  }

  for (index = 0; index < REQUEST_COUNT; index++) {
    requests[index] =
        (struct IOExtTD *)CreateIORequest(port, sizeof(struct IOExtTD));
    buffers[index] =
        AllocVec(SECTOR_SIZE, MEMF_PUBLIC | MEMF_CHIP | MEMF_CLEAR);
    if (requests[index] == NULL || buffers[index] == NULL) {
      printf("FAIL allocation index=%ld\n", (LONG)index);
      failures++;
      goto cleanup;
    }
    if (OpenDevice((CONST_STRPTR)device, 0, (struct IORequest *)requests[index],
                   0) != 0) {
      printf("FAIL OpenDevice index=%ld\n", (LONG)index);
      failures++;
      goto cleanup;
    }
    opened++;
    prepare_forwarded_status(requests[index]);
  }

  self = FindTask(NULL);
  old_priority = SetTaskPri(self, 1);
  SendIO((struct IORequest *)requests[0]);
  SendIO((struct IORequest *)requests[1]);
  SendIO((struct IORequest *)requests[2]);
  AbortIO((struct IORequest *)requests[1]);
  if (CheckIO((struct IORequest *)requests[1]) == NULL) {
    printf("FAIL queued abort did not complete immediately\n");
    failures++;
  }
  WaitIO((struct IORequest *)requests[1]);
  if (requests[1]->iotd_Req.io_Error != IOERR_ABORTED) {
    printf("FAIL queued abort error=%ld expected=%ld\n",
           (LONG)requests[1]->iotd_Req.io_Error, (LONG)IOERR_ABORTED);
    failures++;
  } else {
    printf("PASS queued abort error=%ld\n",
           (LONG)requests[1]->iotd_Req.io_Error);
  }
  SetTaskPri(self, old_priority);

  WaitIO((struct IORequest *)requests[0]);
  WaitIO((struct IORequest *)requests[2]);
  for (index = 0; index < REQUEST_COUNT; index += 2) {
    if (requests[index]->iotd_Req.io_Error != 0) {
      printf("FAIL concurrent status index=%ld error=%ld\n", (LONG)index,
             (LONG)requests[index]->iotd_Req.io_Error);
      failures++;
    } else {
      printf("PASS concurrent status index=%ld value=%lu\n", (LONG)index,
             requests[index]->iotd_Req.io_Actual);
    }
  }
  if (requests[0]->iotd_Req.io_Actual != requests[2]->iotd_Req.io_Actual) {
    printf("FAIL concurrent status values differ first=%lu second=%lu\n",
           requests[0]->iotd_Req.io_Actual, requests[2]->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS concurrent status values match\n");
  }

  prepare_forwarded_status(requests[1]);
  DoIO((struct IORequest *)requests[1]);
  if (requests[1]->iotd_Req.io_Error != 0 ||
      requests[1]->iotd_Req.io_Actual != requests[0]->iotd_Req.io_Actual) {
    printf("FAIL aborted request reuse error=%ld value=%lu\n",
           (LONG)requests[1]->iotd_Req.io_Error,
           requests[1]->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS aborted request reuse\n");
  }

  prepare_read(requests[1], buffers[1]);
  old_priority = SetTaskPri(self, 1);
  SendIO((struct IORequest *)requests[1]);
  SetTaskPri(self, -1);
  if (CheckIO((struct IORequest *)requests[1]) == NULL) {
    active_abort_requested = 1;
    AbortIO((struct IORequest *)requests[1]);
    printf("INFO active abort requested; physical I/O may finish normally\n");
  } else {
    printf("SKIP physical I/O completed before active abort\n");
  }
  WaitIO((struct IORequest *)requests[1]);
  SetTaskPri(self, old_priority);
  if (requests[1]->iotd_Req.io_Error != 0 ||
      requests[1]->iotd_Req.io_Actual != SECTOR_SIZE) {
    printf("FAIL active-abort completion error=%ld actual=%lu\n",
           (LONG)requests[1]->iotd_Req.io_Error,
           requests[1]->iotd_Req.io_Actual);
    failures++;
  } else if (active_abort_requested) {
    printf("PASS active-abort request completed normally\n");
  }

  prepare_forwarded_status(requests[1]);
  DoIO((struct IORequest *)requests[1]);
  if (requests[1]->iotd_Req.io_Error != 0) {
    printf("FAIL active-abort request reuse error=%ld\n",
           (LONG)requests[1]->iotd_Req.io_Error);
    failures++;
  } else {
    printf("PASS active-abort request reuse value=%lu\n",
           requests[1]->iotd_Req.io_Actual);
  }

  requests[0]->iotd_Req.io_Command = TD_PROTSTATUS;
  requests[0]->iotd_Req.io_Flags = 0;
  requests[0]->iotd_Req.io_Error = 0;
  requests[0]->iotd_Req.io_Actual = 0;
  requests[0]->iotd_Req.io_Length = 0;
  requests[0]->iotd_Req.io_Data = NULL;
  requests[0]->iotd_Req.io_Offset = 0;
  DoIO((struct IORequest *)requests[0]);
  if (requests[0]->iotd_Req.io_Error != 0 ||
      ((requests[0]->iotd_Req.io_Actual != 0) != expected_protection)) {
    printf("FAIL protection status error=%ld actual=%lu\n",
           (LONG)requests[0]->iotd_Req.io_Error,
           requests[0]->iotd_Req.io_Actual);
    failures++;
  } else {
    printf("PASS proxy reports %s\n",
           expected_protection ? "write-protected" : "writable");
  }

  failures += test_repeated_open_close(device, port);
  failures += test_short_requests(device, port, buffers[0]);

cleanup:
  for (index = opened - 1; index >= 0; index--)
    CloseDevice((struct IORequest *)requests[index]);
  for (index = 0; index < REQUEST_COUNT; index++) {
    if (buffers[index] != NULL)
      FreeVec(buffers[index]);
    if (requests[index] != NULL)
      DeleteIORequest((struct IORequest *)requests[index]);
  }
  DeleteMsgPort(port);

  if (failures != 0) {
    printf("DEVICE QUEUE TEST FAILED failures=%ld\n", (LONG)failures);
    return RETURN_FAIL;
  }
  printf("ALL DEVICE QUEUE TESTS PASSED\n");
  return RETURN_OK;
}
