#include <dos/dos.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#include "fatso.h"
#include "version.h"

const char fatso_inspect_version_string[] =
    "$VER: fatso-inspect " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

int fatso_probe_partscan_main(struct FatsoVolume *vol, int argc, char **argv);
int fatso_probe_rdbscan_main(struct FatsoVolume *vol, int argc, char **argv);
int fatso_probe_dntrace_main(int argc, char **argv);
int fatso_probe_fsrestrace_main(int argc, char **argv);
int fatso_probe_voltrace_main(int argc, char **argv);

static void usage(void) {
  printf("fatso-inspect %s\n", FATSO_VERSION);
  printf(
      "usage: fatso-inspect <mbr|rdb|devicenode|filesystems|volumes> [...]\n");
}

int main(int argc, char **argv) {
  const char *command;
  int needs_volume;
  if (argc < 2) {
    usage();
    return RETURN_OK;
  }
  command = argv[1];
  if (strcmp(command, "version") == 0 || strcmp(command, "--version") == 0) {
    printf("%s\n", fatso_inspect_version_string + 6);
    return RETURN_OK;
  }
  argc--;
  argv++;
  needs_volume = strcmp(command, "mbr") == 0 || strcmp(command, "rdb") == 0;
  if (needs_volume) {
    struct FatsoVolume *vol;
    int result;
    vol = AllocMem(sizeof(*vol), MEMF_PUBLIC | MEMF_CLEAR);
    if (vol == NULL)
      return RETURN_FAIL;
    if (!fatso_bind_task_volume(vol)) {
      FreeMem(vol, sizeof(*vol));
      return RETURN_FAIL;
    }
    result = strcmp(command, "mbr") == 0
                 ? fatso_probe_partscan_main(vol, argc, argv)
                 : fatso_probe_rdbscan_main(vol, argc, argv);
    fatso_unbind_task_volume();
    FreeMem(vol, sizeof(*vol));
    return result;
  }
  if (strcmp(command, "devicenode") == 0)
    return fatso_probe_dntrace_main(argc, argv);
  if (strcmp(command, "filesystems") == 0)
    return fatso_probe_fsrestrace_main(argc, argv);
  if (strcmp(command, "volumes") == 0)
    return fatso_probe_voltrace_main(argc, argv);
  printf("Unknown fatso-inspect command '%s'.\n", command);
  usage();
  return RETURN_ERROR;
}
