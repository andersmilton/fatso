/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#include "fatso.h"
#include "version.h"

const char fatso_probe_version_string[] =
    "$VER: fatso-probe " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

int fatso_probe_io_main(int argc, char **argv);
int fatso_probe_device_queue_main(int argc, char **argv);
int fatso_probe_device_route_main(int argc, char **argv);
int fatso_probe_device_hook_main(int argc, char **argv);
int fatso_probe_fatfs_main(struct FatsoVolume *vol, int argc, char **argv);
int fatso_probe_partscan_main(struct FatsoVolume *vol, int argc, char **argv);
int fatso_probe_rdbscan_main(struct FatsoVolume *vol, int argc, char **argv);
int fatso_probe_dntrace_main(int argc, char **argv);
int fatso_probe_fsrestrace_main(int argc, char **argv);
int fatso_probe_voltrace_main(int argc, char **argv);
int fatso_probe_dostest_main(int argc, char **argv);
int fatso_probe_epoch_main(int argc, char **argv);
int fatso_probe_wbtrace_main(int argc, char **argv);

static void usage(void) {
  printf("fatso-probe %s\n", FATSO_VERSION);
  printf("usage: fatso-probe <command> [args...]\n");
  printf("\n");
  printf("commands:\n");
  printf("  io          low-level OpenDevice/CMD_READ probe\n");
  printf("  devicequeue exercise asynchronous device request handling\n");
  printf("  devroute    verify device visibility and logical epochs\n");
  printf("  devhook     install/query experimental trackdisk hook\n");
  printf("  fatfs       FatFs mount/encoding probe\n");
  printf("  mbrscan     scan raw/VBR/MBR partitions\n");
  printf("  partscan    alias for mbrscan\n");
  printf("  rdbscan     scan RDB/PART/FSHD/LSEG blocks\n");
  printf("  dntrace     inspect a DOS DeviceNode\n");
  printf("  fsrestrace  inspect FileSystem.resource\n");
  printf("  voltrace    inspect DOS volume list\n");
  printf("  dostest     run AmigaDOS filesystem regression tests\n");
  printf("  epoch       hold objects across a host-controlled floppy swap\n");
  printf("  wbtrace     run Workbench-style trace or device identity probe\n");
  printf("\n");
  printf("examples:\n");
  printf("  fatso-probe io uaehf.device 0 0 512 0\n");
  printf("  fatso-probe devicequeue fatso.device\n");
  printf("  fatso-probe devroute fatso.device fat\n");
  printf("  fatso-probe devhook install\n");
  printf("  fatso-probe fatfs uaehf.device 2 131072 0 encoding\n");
  printf("  fatso-probe mbrscan uaehf.device 2 131072\n");
  printf("  fatso-probe rdbscan uaehf.device 2 131072 0 160\n");
  printf("  fatso-probe dntrace FAT32:\n");
  printf("  fatso-probe fsrestrace\n");
  printf("  fatso-probe voltrace\n");
  printf("  fatso-probe dostest FAT32:FS_TEST\n");
  printf("  fatso-probe epoch FAT0: eject.go insert.go\n");
  printf("  fatso-probe wbtrace FAT32:\n");
  printf("  fatso-probe wbtrace identity MBR32:\n");
}

static int dispatch(struct FatsoVolume *vol, int argc, char **argv) {
  const char *cmd;

  if (argc < 2) {
    usage();
    return RETURN_ERROR;
  }

  cmd = argv[1];
  argc--;
  argv++;

  if (strcmp(cmd, "io") == 0 || strcmp(cmd, "device") == 0 ||
      strcmp(cmd, "raw") == 0) {
    return fatso_probe_io_main(argc, argv);
  }
  if (strcmp(cmd, "devicequeue") == 0 || strcmp(cmd, "devqueue") == 0) {
    return fatso_probe_device_queue_main(argc, argv);
  }
  if (strcmp(cmd, "devroute") == 0 || strcmp(cmd, "routing") == 0) {
    return fatso_probe_device_route_main(argc, argv);
  }
  if (strcmp(cmd, "devhook") == 0 || strcmp(cmd, "hook") == 0) {
    return fatso_probe_device_hook_main(argc, argv);
  }
  if (strcmp(cmd, "fatfs") == 0 || strcmp(cmd, "fs") == 0) {
    return fatso_probe_fatfs_main(vol, argc, argv);
  }
  if (strcmp(cmd, "mbrscan") == 0 || strcmp(cmd, "partscan") == 0 ||
      strcmp(cmd, "mbr") == 0 || strcmp(cmd, "part") == 0) {
    return fatso_probe_partscan_main(vol, argc, argv);
  }
  if (strcmp(cmd, "rdbscan") == 0 || strcmp(cmd, "rdb") == 0) {
    return fatso_probe_rdbscan_main(vol, argc, argv);
  }
  if (strcmp(cmd, "dntrace") == 0 || strcmp(cmd, "dn") == 0) {
    return fatso_probe_dntrace_main(argc, argv);
  }
  if (strcmp(cmd, "fsrestrace") == 0 || strcmp(cmd, "fsres") == 0) {
    return fatso_probe_fsrestrace_main(argc, argv);
  }
  if (strcmp(cmd, "voltrace") == 0 || strcmp(cmd, "vol") == 0) {
    return fatso_probe_voltrace_main(argc, argv);
  }
  if (strcmp(cmd, "dostest") == 0 || strcmp(cmd, "test") == 0) {
    return fatso_probe_dostest_main(argc, argv);
  }
  if (strcmp(cmd, "epoch") == 0 || strcmp(cmd, "mediaepoch") == 0) {
    return fatso_probe_epoch_main(argc, argv);
  }
  if (strcmp(cmd, "wbtrace") == 0 || strcmp(cmd, "wb") == 0) {
    return fatso_probe_wbtrace_main(argc, argv);
  }
  if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
    usage();
    return RETURN_OK;
  }
  if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0) {
    printf("%s\n", fatso_probe_version_string + 6);
    return RETURN_OK;
  }

  printf("Unknown fatso-probe command '%s'.\n", cmd);
  usage();
  return RETURN_ERROR;
}

int main(int argc, char **argv) {
  struct FatsoVolume *vol;
  int result;

  vol = AllocMem(sizeof(*vol), MEMF_PUBLIC | MEMF_CLEAR);
  if (vol == NULL) {
    return RETURN_FAIL;
  }
  if (!fatso_bind_task_volume(vol)) {
    FreeMem(vol, sizeof(*vol));
    return RETURN_FAIL;
  }
  result = dispatch(vol, argc, argv);
  fatso_unbind_task_volume();
  FreeMem(vol, sizeof(*vol));
  return result;
}
