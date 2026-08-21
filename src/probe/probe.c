/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <dos/filehandler.h>
#include <exec/errors.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *td_error_name(LONG err) {
  switch (err) {
  case 0:
    return "OK";
  case IOERR_OPENFAIL:
    return "IOERR_OPENFAIL";
  case IOERR_ABORTED:
    return "IOERR_ABORTED";
  case IOERR_NOCMD:
    return "IOERR_NOCMD";
  case IOERR_BADLENGTH:
    return "IOERR_BADLENGTH";
  case TDERR_NotSpecified:
    return "TDERR_NotSpecified";
  case TDERR_NoSecHdr:
    return "TDERR_NoSecHdr";
  case TDERR_BadSecPreamble:
    return "TDERR_BadSecPreamble";
  case TDERR_BadSecID:
    return "TDERR_BadSecID";
  case TDERR_BadHdrSum:
    return "TDERR_BadHdrSum";
  case TDERR_BadSecSum:
    return "TDERR_BadSecSum";
  case TDERR_TooFewSecs:
    return "TDERR_TooFewSecs";
  case TDERR_BadSecHdr:
    return "TDERR_BadSecHdr";
  case TDERR_WriteProt:
    return "TDERR_WriteProt";
  case TDERR_DiskChanged:
    return "TDERR_DiskChanged";
  case TDERR_SeekError:
    return "TDERR_SeekError";
  case TDERR_NoMem:
    return "TDERR_NoMem";
  case TDERR_BadUnitNum:
    return "TDERR_BadUnitNum";
  case TDERR_BadDriveType:
    return "TDERR_BadDriveType";
  case TDERR_DriveInUse:
    return "TDERR_DriveInUse";
  case TDERR_PostReset:
    return "TDERR_PostReset";
  default:
    return "unknown";
  }
}

#ifndef MD_SETPARMS
#define MD_SETPARMS 29
#endif

static LONG try_setparms(struct IOStdReq *io, struct DosEnvec *de,
                         UWORD command) {
  io->io_Command = command;
  io->io_Data = de;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  DoIO((struct IORequest *)io);
  printf("MD_SETPARMS candidate command=%lu io_Error=%ld (%s)\n",
         (ULONG)command, (LONG)io->io_Error, td_error_name(io->io_Error));
  return io->io_Error;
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

static LONG read_sector(const char *device, ULONG unit, ULONG open_flags,
                        ULONG offset, ULONG length, ULONG mem_flags,
                        struct DosEnvec *de) {
  struct MsgPort *port;
  struct IOStdReq *io;
  UBYTE *buffer;
  LONG open_err;
  LONG io_err;

  port = CreateMsgPort();
  if (port == NULL) {
    printf("CreateMsgPort failed\n");
    return RETURN_FAIL;
  }

  io = (struct IOStdReq *)CreateIORequest(port, sizeof(*io));
  if (io == NULL) {
    printf("CreateIORequest failed\n");
    DeleteMsgPort(port);
    return RETURN_FAIL;
  }

  buffer = (UBYTE *)AllocVec(length, mem_flags | MEMF_CLEAR);
  if (buffer == NULL) {
    printf("AllocVec(%lu, 0x%08lx) failed\n", length, mem_flags);
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
    return RETURN_FAIL;
  }

  printf("OpenDevice('%s', unit %lu, flags %lu)...\n", device, unit,
         open_flags);
  open_err = OpenDevice((CONST_STRPTR)device, unit, (struct IORequest *)io,
                        open_flags);
  printf("OpenDevice result: %ld\n", open_err);

  if (open_err == 0) {
    if (de != NULL) {
      UWORD cmd;
      LONG setparms_error = IOERR_NOCMD;

      printf("MD_SETPARMS geometry secorg=%lu surfaces=%lu bpt=%lu "
             "highcyl=%lu...\n",
             de->de_SecOrg, de->de_Surfaces, de->de_BlocksPerTrack,
             de->de_HighCyl);

      for (cmd = CMD_NONSTD + 15; cmd <= CMD_NONSTD + 31; cmd++) {
        setparms_error = try_setparms(io, de, cmd);
        if (setparms_error == 0) {
          printf("Using MD_SETPARMS command=%lu\n", (ULONG)cmd);
          break;
        }
      }

      if (setparms_error != 0) {
        printf("No MD_SETPARMS candidate succeeded; reading with device "
               "defaults.\n");
      }
    }

    io->io_Command = CMD_READ;
    io->io_Data = buffer;
    io->io_Length = length;
    io->io_Offset = offset;
    io->io_Actual = 0;

    printf(
        "CMD_READ offset=%lu length=%lu buffer=0x%08lx memflags=0x%08lx...\n",
        offset, length, (ULONG)buffer, mem_flags);
    DoIO((struct IORequest *)io);
    io_err = io->io_Error;
    printf("DoIO io_Error=%ld (%s) io_Actual=%lu\n", io_err,
           td_error_name(io_err), io->io_Actual);

    if (io_err == 0) {
      printf("First 16 bytes:");
      for (int i = 0; i < 16 && i < (int)length; i++) {
        printf(" %02lx", (ULONG)buffer[i]);
      }
      printf("\n");
    }

    CloseDevice((struct IORequest *)io);
  }

  FreeVec(buffer);
  DeleteIORequest((struct IORequest *)io);
  DeleteMsgPort(port);
  return open_err == 0 ? RETURN_OK : RETURN_FAIL;
}

static void media_value_command(struct IOStdReq *io, UWORD command,
                                const char *name) {
  io->io_Command = command;
  io->io_Flags = 0;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  DoIO((struct IORequest *)io);
  printf("%-16s command=%lu io_Error=%ld (%s) io_Actual=%lu (0x%08lx)\n", name,
         (ULONG)command, (LONG)io->io_Error, td_error_name(io->io_Error),
         io->io_Actual, io->io_Actual);
}

static int media_capability_probe(const char *device, ULONG unit,
                                  ULONG open_flags) {
  struct MsgPort *port;
  struct IOStdReq *io;
  struct DriveGeometry geometry;
  LONG open_error;
  int result = RETURN_FAIL;

  port = CreateMsgPort();
  if (port == NULL)
    return RETURN_FAIL;
  io = (struct IOStdReq *)CreateIORequest(port, sizeof(struct IOExtTD));
  if (io == NULL) {
    DeleteMsgPort(port);
    return RETURN_FAIL;
  }

  printf("fatso-devtest io media device=%s unit=%lu flags=%lu\n", device, unit,
         open_flags);
  open_error = OpenDevice((CONST_STRPTR)device, unit, (struct IORequest *)io,
                          open_flags);
  printf("OpenDevice result: %ld\n", open_error);
  if (open_error != 0)
    goto done;

  memset(&geometry, 0, sizeof(geometry));
  io->io_Command = TD_GETGEOMETRY;
  io->io_Flags = 0;
  io->io_Data = &geometry;
  io->io_Length = sizeof(geometry);
  io->io_Offset = 0;
  io->io_Actual = 0;
  DoIO((struct IORequest *)io);
  printf("TD_GETGEOMETRY   command=%lu io_Error=%ld (%s) io_Actual=%lu\n",
         (ULONG)TD_GETGEOMETRY, (LONG)io->io_Error, td_error_name(io->io_Error),
         io->io_Actual);
  if (io->io_Error == 0) {
    printf("  sector-size=%lu total-sectors=%lu cylinders=%lu heads=%lu "
           "track-sectors=%lu bufmemtype=0x%08lx type=%u flags=0x%02lx%s\n",
           geometry.dg_SectorSize, geometry.dg_TotalSectors,
           geometry.dg_Cylinders, geometry.dg_Heads, geometry.dg_TrackSectors,
           geometry.dg_BufMemType, (unsigned int)geometry.dg_DeviceType,
           (ULONG)geometry.dg_Flags,
           (geometry.dg_Flags & DGF_REMOVABLE) != 0 ? " REMOVABLE" : " FIXED");
  }

  media_value_command(io, TD_CHANGENUM, "TD_CHANGENUM #1");
  media_value_command(io, TD_CHANGESTATE, "TD_CHANGESTATE");
  media_value_command(io, TD_CHANGENUM, "TD_CHANGENUM #2");
  media_value_command(io, TD_PROTSTATUS, "TD_PROTSTATUS");
  media_value_command(io, TD_GETDRIVETYPE, "TD_GETDRIVETYPE");
  CloseDevice((struct IORequest *)io);
  result = RETURN_OK;

done:
  DeleteIORequest((struct IORequest *)io);
  DeleteMsgPort(port);
  return result;
}

static int legacy_read64_dump(const char *device, ULONG unit, ULONG offset_high,
                              ULONG offset_low, ULONG open_flags) {
  struct MsgPort *port;
  struct IOStdReq *io;
  UBYTE *data;
  LONG error;
  ULONG index;
  int result = RETURN_FAIL;

  port = CreateMsgPort();
  if (port == NULL)
    return RETURN_FAIL;
  io = (struct IOStdReq *)CreateIORequest(port, sizeof(struct IOExtTD));
  if (io == NULL) {
    DeleteMsgPort(port);
    return RETURN_FAIL;
  }
  data = AllocVec(512, MEMF_PUBLIC | MEMF_CLEAR);
  if (data == NULL)
    goto done;
  error = OpenDevice((CONST_STRPTR)device, unit, (struct IORequest *)io,
                     open_flags);
  if (error != 0) {
    printf("OpenDevice failed: %ld\n", error);
    goto free_data;
  }
  io->io_Command = TD_READ64;
  io->io_Flags = 0;
  io->io_Data = data;
  io->io_Length = 512;
  io->io_Offset = offset_low;
  io->io_Actual = offset_high;
  DoIO((struct IORequest *)io);
  printf("TD_READ64 error=%ld actual=%lu data=", (LONG)io->io_Error,
         io->io_Actual);
  for (index = 0; index < 16; index++)
    printf("%02lx", (ULONG)data[index]);
  printf("\n");
  if (io->io_Error == 0 && io->io_Actual == 512)
    result = RETURN_OK;
  CloseDevice((struct IORequest *)io);
free_data:
  FreeVec(data);
done:
  DeleteIORequest((struct IORequest *)io);
  DeleteMsgPort(port);
  return result;
}

static int legacy_write64_check(const char *device, ULONG unit,
                                ULONG offset_high, ULONG offset_low,
                                ULONG open_flags) {
  struct MsgPort *port;
  struct IOStdReq *io;
  UBYTE *original;
  UBYTE *verify;
  LONG open_error;
  LONG error;
  int result = RETURN_FAIL;

  port = CreateMsgPort();
  if (port == NULL)
    return RETURN_FAIL;
  io = (struct IOStdReq *)CreateIORequest(port, sizeof(*io));
  if (io == NULL) {
    DeleteMsgPort(port);
    return RETURN_FAIL;
  }
  original = AllocVec(512, MEMF_PUBLIC | MEMF_CLEAR);
  verify = AllocVec(512, MEMF_PUBLIC | MEMF_CLEAR);
  if (original == NULL || verify == NULL) {
    printf("Could not allocate public sector buffers.\n");
    goto done;
  }

  printf("OpenDevice('%s', unit %lu, flags %lu)...\n", device, unit,
         open_flags);
  open_error = OpenDevice((CONST_STRPTR)device, unit, (struct IORequest *)io,
                          open_flags);
  if (open_error != 0) {
    printf("OpenDevice failed: %ld\n", open_error);
    goto done;
  }

  io->io_Command = TD_READ64;
  io->io_Flags = 0;
  io->io_Data = original;
  io->io_Length = 512;
  io->io_Offset = offset_low;
  io->io_Actual = offset_high;
  printf("TD_READ64 high=0x%08lx low=0x%08lx length=512...\n", offset_high,
         offset_low);
  DoIO((struct IORequest *)io);
  error = io->io_Error;
  printf("TD_READ64 io_Error=%ld (%s) io_Actual=%lu\n", error,
         td_error_name(error), io->io_Actual);
  if (error != 0 || io->io_Actual != 512)
    goto close_device;

  io->io_Command = TD_WRITE64;
  io->io_Flags = 0;
  io->io_Data = original;
  io->io_Length = 512;
  io->io_Offset = offset_low;
  io->io_Actual = offset_high;
  printf("TD_WRITE64 same-data high=0x%08lx low=0x%08lx length=512...\n",
         offset_high, offset_low);
  DoIO((struct IORequest *)io);
  error = io->io_Error;
  printf("TD_WRITE64 io_Error=%ld (%s) io_Actual=%lu\n", error,
         td_error_name(error), io->io_Actual);
  if (error != 0 || io->io_Actual != 512)
    goto close_device;

  io->io_Command = TD_READ64;
  io->io_Flags = 0;
  io->io_Data = verify;
  io->io_Length = 512;
  io->io_Offset = offset_low;
  io->io_Actual = offset_high;
  DoIO((struct IORequest *)io);
  error = io->io_Error;
  printf("verify TD_READ64 io_Error=%ld (%s) io_Actual=%lu compare=%s\n", error,
         td_error_name(error), io->io_Actual,
         error == 0 && io->io_Actual == 512 &&
                 memcmp(original, verify, 512) == 0
             ? "MATCH"
             : "MISMATCH");
  if (error == 0 && io->io_Actual == 512 && memcmp(original, verify, 512) == 0)
    result = RETURN_OK;

close_device:
  CloseDevice((struct IORequest *)io);
done:
  if (verify != NULL)
    FreeVec(verify);
  if (original != NULL)
    FreeVec(original);
  DeleteIORequest((struct IORequest *)io);
  DeleteMsgPort(port);
  return result;
}

int main(int argc, char **argv) {
  const char *device = "mfm.device";
  ULONG unit = 0;
  ULONG offset = 0;
  ULONG length = 512;
  ULONG open_flags = 1;
  int is_mfm;

  if (argc > 1 && strcmp(argv[1], "media") == 0) {
    ULONG media_flags = 0;

    if (argc != 4 && argc != 5) {
      printf("usage: fatso-devtest io media <device> <unit> [flags]\n");
      return RETURN_ERROR;
    }
    if (argc == 5)
      media_flags = strtoul(argv[4], NULL, 0);
    return media_capability_probe(argv[2], strtoul(argv[3], NULL, 0),
                                  media_flags);
  }

  if (argc > 1 && strcmp(argv[1], "read64") == 0) {
    ULONG check_flags = 0;

    if (argc != 6 && argc != 7) {
      printf("usage: fatso-devtest io read64 <device> <unit> "
             "<offset-high> <offset-low> [flags]\n");
      return RETURN_ERROR;
    }
    if (argc == 7)
      check_flags = strtoul(argv[6], NULL, 0);
    return legacy_read64_dump(argv[2], strtoul(argv[3], NULL, 0),
                              strtoul(argv[4], NULL, 0),
                              strtoul(argv[5], NULL, 0), check_flags);
  }

  if (argc > 1 && strcmp(argv[1], "write64check") == 0) {
    ULONG high;
    ULONG low;
    ULONG check_flags = 0;

    if ((argc != 7 && argc != 8) || strcmp(argv[argc - 1], "YES") != 0) {
      printf("usage: fatso-devtest io write64check <device> <unit> "
             "<offset-high> <offset-low> [flags] YES\n");
      return RETURN_ERROR;
    }
    high = strtoul(argv[4], NULL, 0);
    low = strtoul(argv[5], NULL, 0);
    if (argc == 8)
      check_flags = strtoul(argv[6], NULL, 0);
    return legacy_write64_check(argv[2], strtoul(argv[3], NULL, 0), high, low,
                                check_flags);
  }

  if (argc > 1)
    device = argv[1];
  if (argc > 2)
    unit = strtoul(argv[2], NULL, 0);
  if (argc > 3)
    offset = strtoul(argv[3], NULL, 0);
  if (argc > 4)
    length = strtoul(argv[4], NULL, 0);
  is_mfm = same_device_name(device, "mfm.device");
  if (!is_mfm) {
    open_flags = 0;
  }
  if (argc > 5)
    open_flags = strtoul(argv[5], NULL, 0);

  printf(
      "fatso-devtest io device=%s unit=%lu offset=%lu length=%lu flags=%lu\n",
      device, unit, offset, length, open_flags);

  if (!is_mfm) {
    printf("\nHard/block-device PUBLIC buffer test:\n");
    read_sector(device, unit, open_flags, offset, length, MEMF_PUBLIC, NULL);

    printf("\nHard/block-device CHIP buffer test:\n");
    read_sector(device, unit, open_flags, offset, length,
                MEMF_CHIP | MEMF_PUBLIC, NULL);
    return RETURN_OK;
  }

  {
    struct DosEnvec de;
    ULONG bpt_values[2] = {9, 18};
    ULONG secorg_values[2] = {0, 1};
    int b;
    int s;

    memset(&de, 0, sizeof(de));
    de.de_TableSize = DE_BOOTBLOCKS;
    de.de_SizeBlock = 128;
    de.de_Surfaces = 2;
    de.de_SectorPerBlock = 1;
    de.de_LowCyl = 0;
    de.de_HighCyl = 79;
    de.de_NumBuffers = 5;
    de.de_BufMemType = MEMF_PUBLIC;
    de.de_MaxTransfer = 0x1fe00;
    de.de_Mask = 0x7ffffffe;
    de.de_Reserved = 1;
    de.de_DosType = ID_MSDOS_DISK;

    for (b = 0; b < 2; b++) {
      for (s = 0; s < 2; s++) {
        de.de_BlocksPerTrack = bpt_values[b];
        de.de_SecOrg = secorg_values[s];

        printf("\nPUBLIC buffer test:\n");
        read_sector(device, unit, open_flags, offset, length, MEMF_PUBLIC, &de);

        printf("\nCHIP buffer test:\n");
        read_sector(device, unit, open_flags, offset, length,
                    MEMF_CHIP | MEMF_PUBLIC, &de);

        printf("\nFirst-track quick sweep (PUBLIC buffer):\n");
        for (ULONG sweep = 0; sweep < de.de_BlocksPerTrack; sweep++) {
          read_sector(device, unit, open_flags, sweep * 512, 512, MEMF_PUBLIC,
                      &de);
        }
      }
    }
  }

  return RETURN_OK;
}
