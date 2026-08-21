#include <dos/dos.h>
#include <stdio.h>
#include <string.h>

#include "version.h"

const char fatso_diag_version_string[] =
    "$VER: fatso-diag " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

int main(int argc, char **argv) {
  if (argc == 2 &&
      (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0)) {
    printf("%s\n", fatso_diag_version_string + 6);
    return RETURN_OK;
  }
  printf("fatso diagnostic tools %s\n\n", FATSO_VERSION);
  printf("Start here:\n");
  printf("  fatso-check [volume:]\n");
  printf("      Read-only handler, media, and 64-bit I/O-path status.\n\n");
  printf("Filesystem behavior:\n");
  printf("  fatso-fstest [mode] [volume:path]\n");
  printf("      AmigaDOS filesystem regression tests.\n\n");
  printf("Block devices and 64-bit I/O:\n");
  printf("  fatso-devtest <command> [...]\n");
  printf("      Raw I/O, read benchmarking, routing, hooks, and fault "
         "injection.\n\n");
  printf("Disk and DOS inspection:\n");
  printf("  fatso-inspect <command> [...]\n");
  printf("      MBR, RDB, DeviceNode, filesystem-resource, and volume "
         "inspection.\n\n");
  printf("Media changes and Workbench:\n");
  printf("  fatso-wbtest <command> [...]\n");
  printf("      Volume epochs, stale objects, and Workbench integration.\n\n");
  printf("Use 'help' where available for detailed usage.\n");
  return RETURN_OK;
}
