#include <dos/dos.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#include "fatso.h"
#include "version.h"

const char fatso_fstest_version_string[] =
    "$VER: fatso-fstest " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

int fatso_probe_fatfs_main(struct FatsoVolume *vol, int argc, char **argv);
int fatso_probe_dostest_main(int argc, char **argv);

static void usage(void) {
  printf("fatso-fstest %s\n", FATSO_VERSION);
  printf("usage:\n");
  printf("  fatso-fstest [mode] [volume:path]\n");
  printf("  fatso-fstest fatfs <device> <unit> <sectors> [flags] [encoding]\n");
  printf("Run without a mode for the complete ordinary AmigaDOS suite.\n");
}

int main(int argc, char **argv) {
  if (argc == 2 &&
      (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0)) {
    printf("%s\n", fatso_fstest_version_string + 6);
    return RETURN_OK;
  }
  if (argc > 1 && strcmp(argv[1], "fatfs") == 0) {
    struct FatsoVolume *vol;
    int result;
    argc--;
    argv++;
    vol = AllocMem(sizeof(*vol), MEMF_PUBLIC | MEMF_CLEAR);
    if (vol == NULL)
      return RETURN_FAIL;
    if (!fatso_bind_task_volume(vol)) {
      FreeMem(vol, sizeof(*vol));
      return RETURN_FAIL;
    }
    result = fatso_probe_fatfs_main(vol, argc, argv);
    fatso_unbind_task_volume();
    FreeMem(vol, sizeof(*vol));
    return result;
  }
  if (argc > 1 && (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "?") == 0)) {
    usage();
    return RETURN_OK;
  }
  return fatso_probe_dostest_main(argc, argv);
}
