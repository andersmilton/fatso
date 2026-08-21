#include <dos/dos.h>
#include <stdio.h>
#include <string.h>

#include "version.h"

const char fatso_devtest_version_string[] =
    "$VER: fatso-devtest " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

int fatso_probe_io_main(int argc, char **argv);
int fatso_probe_device_queue_main(int argc, char **argv);
int fatso_probe_device_route_main(int argc, char **argv);
int fatso_probe_device_hook_main(int argc, char **argv);
int fatso_probe_device_proxy_main(int argc, char **argv);
int fatso_probe_iobench_main(int argc, char **argv);

static void usage(void) {
  printf("fatso-devtest %s\n", FATSO_VERSION);
  printf("usage: fatso-devtest "
         "<io|iobench|devicequeue|devroute|devhook|devproxy> [...]\n");
  printf("  io          raw device and opt-in legacy TD64 tests\n");
  printf("  iobench     read-only transfer benchmark for a DOS device\n");
  printf("  devicequeue asynchronous device request handling\n");
  printf("  devroute    device visibility and logical epochs\n");
  printf("  devhook     experimental trackdisk hook\n");
  printf("  devproxy    test-only NSD64/ETD64 proxy control\n");
}

int main(int argc, char **argv) {
  const char *command;
  if (argc < 2) {
    usage();
    return RETURN_OK;
  }
  command = argv[1];
  if (strcmp(command, "version") == 0 || strcmp(command, "--version") == 0) {
    printf("%s\n", fatso_devtest_version_string + 6);
    return RETURN_OK;
  }
  argc--;
  argv++;
  if (strcmp(command, "io") == 0)
    return fatso_probe_io_main(argc, argv);
  if (strcmp(command, "iobench") == 0)
    return fatso_probe_iobench_main(argc, argv);
  if (strcmp(command, "devicequeue") == 0)
    return fatso_probe_device_queue_main(argc, argv);
  if (strcmp(command, "devroute") == 0)
    return fatso_probe_device_route_main(argc, argv);
  if (strcmp(command, "devhook") == 0)
    return fatso_probe_device_hook_main(argc, argv);
  if (strcmp(command, "devproxy") == 0)
    return fatso_probe_device_proxy_main(argc, argv);
  printf("Unknown fatso-devtest command '%s'.\n", command);
  usage();
  return RETURN_ERROR;
}
