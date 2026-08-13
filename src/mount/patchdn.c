/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <resources/filesysres.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void) {
  printf("usage: fatso-patchdn <device-name|ALL> [dostype]\n");
  printf("example: fatso-patchdn MBR32: 0x4654534f\n");
  printf("example: fatso-patchdn ALL 0x4654534f\n");
}

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;
  if (de == NULL || offset > table[DE_TABLESIZE])
    return fallback;
  return table[offset];
}

static ULONG dn_dostype(struct DeviceNode *dn) {
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;

  if (dn == NULL || dn->dn_Startup == 0)
    return 0;
  startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
  if (startup == NULL || TypeOfMem(startup) == 0 || startup->fssm_Environ == 0)
    return 0;
  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de == NULL || TypeOfMem(de) == 0)
    return 0;
  return envec_value(de, DE_DOSTYPE, 0);
}

static struct FileSysEntry *find_fse(ULONG dostype) {
  struct FileSysResource *fsr;
  struct FileSysEntry *fse;

  fsr = (struct FileSysResource *)OpenResource("FileSystem.resource");
  if (fsr == NULL)
    return NULL;

  for (fse = (struct FileSysEntry *)fsr->fsr_FileSysEntries.lh_Head;
       fse != NULL && fse->fse_Node.ln_Succ != NULL;
       fse = (struct FileSysEntry *)fse->fse_Node.ln_Succ) {
    if (fse->fse_DosType == dostype)
      return fse;
  }
  return NULL;
}

static void patch_one(struct DeviceNode *dn, struct FileSysEntry *fse) {
  ULONG flags = fse->fse_PatchFlags;

  printf("patching device node at %p dostype=0x%08lx patch_flags=0x%08lx\n", dn,
         fse->fse_DosType, flags);
  printf("  before task=%p handler=%ld stack=%ld priority=%ld seglist=%ld "
         "globalvec=%ld\n",
         dn->dn_Task, (LONG)dn->dn_Handler, (LONG)dn->dn_StackSize,
         (LONG)dn->dn_Priority, (LONG)dn->dn_SegList, (LONG)dn->dn_GlobalVec);

  if (flags & 0x001)
    dn->dn_Type = fse->fse_Type;
  if (flags & 0x002)
    dn->dn_Task = (struct MsgPort *)fse->fse_Task;
  if (flags & 0x004)
    dn->dn_Lock = fse->fse_Lock;
  if (flags & 0x008)
    dn->dn_Handler = fse->fse_Handler;
  if (flags & 0x010)
    dn->dn_StackSize = fse->fse_StackSize;
  if (flags & 0x020)
    dn->dn_Priority = fse->fse_Priority;
  if (flags & 0x040)
    dn->dn_Startup = fse->fse_Startup;
  if (flags & 0x080)
    dn->dn_SegList = fse->fse_SegList;
  if (flags & 0x100)
    dn->dn_GlobalVec = fse->fse_GlobalVec;

  printf("  after  task=%p handler=%ld stack=%ld priority=%ld seglist=%ld "
         "globalvec=%ld\n",
         dn->dn_Task, (LONG)dn->dn_Handler, (LONG)dn->dn_StackSize,
         (LONG)dn->dn_Priority, (LONG)dn->dn_SegList, (LONG)dn->dn_GlobalVec);
}

int main(int argc, char **argv) {
  char target[64];
  ULONG dostype = 0x4654534fUL;
  struct FileSysEntry *fse;
  struct DosList *dl;
  int all;
  int patched = 0;

  if (argc < 2 || argc > 3) {
    usage();
    return RETURN_ERROR;
  }
  strncpy(target, argv[1], sizeof(target) - 1);
  target[sizeof(target) - 1] = '\0';
  if (strlen(target) > 0 && target[strlen(target) - 1] == ':')
    target[strlen(target) - 1] = '\0';
  all = strcmp(target, "ALL") == 0 || strcmp(target, "all") == 0;
  if (argc > 2)
    dostype = strtoul(argv[2], NULL, 0);

  Forbid();
  fse = find_fse(dostype);
  if (fse == NULL) {
    Permit();
    printf("No FileSystem.resource entry for DosType 0x%08lx\n", dostype);
    return RETURN_FAIL;
  }

  dl = LockDosList(LDF_DEVICES | LDF_WRITE);
  if (dl == NULL) {
    Permit();
    printf("LockDosList failed\n");
    return RETURN_FAIL;
  }

  if (all) {
    struct DosList *cur;
    for (cur = dl; cur != NULL; cur = NextDosEntry(cur, LDF_DEVICES)) {
      struct DeviceNode *dn = (struct DeviceNode *)cur;
      if (dn_dostype(dn) == dostype) {
        patch_one(dn, fse);
        patched++;
      }
    }
  } else {
    struct DosList *found = FindDosEntry(dl, (STRPTR)target, LDF_DEVICES);
    if (found != NULL) {
      struct DeviceNode *dn = (struct DeviceNode *)found;
      if (dn_dostype(dn) == dostype) {
        patch_one(dn, fse);
        patched++;
      } else {
        printf("Device '%s' found, but DosType is 0x%08lx not 0x%08lx\n",
               target, dn_dostype(dn), dostype);
      }
    } else {
      printf("Device '%s' not found\n", target);
    }
  }

  UnLockDosList(LDF_DEVICES | LDF_WRITE);
  Permit();

  printf("patched=%d\n", patched);
  return patched != 0 ? RETURN_OK : RETURN_WARN;
}
