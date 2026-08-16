#include <dos/dos.h>
#include <stdio.h>
#include <string.h>

#include "version.h"

const char fatso_check_version_string[] =
    "$VER: fatso-check " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

int fatso_probe_iostatus_main(int argc, char **argv);

static void usage(void) {
  printf("fatso-check %s\n", FATSO_VERSION);
  printf("usage: fatso-check <mountname:>\n");
  printf(
      "Reports handler identity, media classification, 64-bit capabilities,\n");
  printf("the most recent block-I/O path, and fixed-media fallback count.\n");
}

int main(int argc, char **argv) {
  if (argc == 2 &&
      (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0)) {
    printf("%s\n", fatso_check_version_string + 6);
    return RETURN_OK;
  }
  if (argc != 2) {
    usage();
    return argc == 1 ? RETURN_OK : RETURN_ERROR;
  }
  return fatso_probe_iostatus_main(argc, argv);
}
