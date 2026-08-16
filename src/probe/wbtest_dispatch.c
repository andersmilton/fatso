#include <dos/dos.h>
#include <stdio.h>
#include <string.h>

#include "version.h"

const char fatso_wbtest_version_string[] =
    "$VER: fatso-wbtest " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

int fatso_probe_epoch_main(int argc, char **argv);
int fatso_probe_wbtrace_main(int argc, char **argv);

static void usage(void) {
  printf("fatso-wbtest %s\n", FATSO_VERSION);
  printf("usage: fatso-wbtest <epoch|trace> [...]\n");
  printf("  epoch  media replacement, stale-object, and volume-epoch tests\n");
  printf("  trace  Workbench-style lock/rename and identity traces\n");
}

int main(int argc, char **argv) {
  const char *command;
  if (argc < 2) {
    usage();
    return RETURN_OK;
  }
  command = argv[1];
  if (strcmp(command, "version") == 0 || strcmp(command, "--version") == 0) {
    printf("%s\n", fatso_wbtest_version_string + 6);
    return RETURN_OK;
  }
  argc--;
  argv++;
  if (strcmp(command, "epoch") == 0)
    return fatso_probe_epoch_main(argc, argv);
  if (strcmp(command, "trace") == 0)
    return fatso_probe_wbtrace_main(argc, argv);
  printf("Unknown fatso-wbtest command '%s'.\n", command);
  usage();
  return RETURN_ERROR;
}
