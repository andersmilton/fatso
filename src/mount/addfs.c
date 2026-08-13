/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <resources/filesysres.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FATSO_RDB_DOSTYPE 0x4654534fUL /* 'FTSO' */
#define FATSO_FS_VERSION 0x00010000UL
#define FATSO_FS_PATCHFLAGS                                                    \
  0x000001b0UL /* StackSize + Priority + SegList + GlobalVec */

static void usage(void) {
  printf("usage: fatso-addfs [handler-path] [dostype]\n");
  printf("example: fatso-addfs L:fatso 0x4654534f\n");
}

static struct FileSysResource *ensure_filesys_resource(void) {
  struct FileSysResource *fsr;

  fsr = (struct FileSysResource *)OpenResource("FileSystem.resource");
  if (fsr != NULL)
    return fsr;

  fsr = AllocMem(sizeof(*fsr), MEMF_PUBLIC | MEMF_CLEAR);
  if (fsr == NULL)
    return NULL;

  fsr->fsr_Node.ln_Name = "FileSystem.resource";
  fsr->fsr_Creator = "fatso-addfs";
  fsr->fsr_FileSysEntries.lh_Head =
      (struct Node *)&fsr->fsr_FileSysEntries.lh_Tail;
  fsr->fsr_FileSysEntries.lh_Tail = NULL;
  fsr->fsr_FileSysEntries.lh_TailPred =
      (struct Node *)&fsr->fsr_FileSysEntries.lh_Head;
  AddResource((struct Node *)fsr);
  return fsr;
}

static struct FileSysEntry *find_entry(struct FileSysResource *fsr,
                                       ULONG dostype) {
  struct FileSysEntry *fse;

  for (fse = (struct FileSysEntry *)fsr->fsr_FileSysEntries.lh_Head;
       fse != NULL && fse->fse_Node.ln_Succ != NULL;
       fse = (struct FileSysEntry *)fse->fse_Node.ln_Succ) {
    if (fse->fse_DosType == dostype)
      return fse;
  }
  return NULL;
}

int main(int argc, char **argv) {
  const char *path = "L:fatso";
  ULONG dostype = FATSO_RDB_DOSTYPE;
  BPTR seglist;
  struct FileSysResource *fsr;
  struct FileSysEntry *existing;
  struct FileSysEntry *fse;
  char *name;

  if (argc > 3) {
    usage();
    return RETURN_ERROR;
  }
  if (argc > 1)
    path = argv[1];
  if (argc > 2)
    dostype = strtoul(argv[2], NULL, 0);

  seglist = LoadSeg((STRPTR)path);
  if (seglist == 0) {
    printf("LoadSeg('%s') failed IoErr=%ld\n", path, IoErr());
    return RETURN_FAIL;
  }

  Forbid();
  fsr = ensure_filesys_resource();
  if (fsr == NULL) {
    Permit();
    UnLoadSeg(seglist);
    printf("Could not allocate FileSystem.resource\n");
    return RETURN_FAIL;
  }

  existing = find_entry(fsr, dostype);
  if (existing != NULL) {
    Permit();
    UnLoadSeg(seglist);
    printf("FileSystem.resource already has DosType 0x%08lx\n", dostype);
    printf("existing patch_flags=0x%08lx seglist=%ld globalvec=%ld\n",
           existing->fse_PatchFlags, (LONG)existing->fse_SegList,
           (LONG)existing->fse_GlobalVec);
    return RETURN_OK;
  }

  fse = AllocMem(sizeof(*fse), MEMF_PUBLIC | MEMF_CLEAR);
  name = AllocMem(16, MEMF_PUBLIC | MEMF_CLEAR);
  if (fse == NULL || name == NULL) {
    if (fse != NULL)
      FreeMem(fse, sizeof(*fse));
    if (name != NULL)
      FreeMem(name, 16);
    Permit();
    UnLoadSeg(seglist);
    printf("Could not allocate FileSysEntry\n");
    return RETURN_FAIL;
  }

  strcpy(name, "fatso-addfs");
  fse->fse_Node.ln_Name = name;
  fse->fse_DosType = dostype;
  fse->fse_Version = FATSO_FS_VERSION;
  fse->fse_PatchFlags = FATSO_FS_PATCHFLAGS;
  fse->fse_Type = 0;
  fse->fse_Task = 0;
  fse->fse_Lock = 0;
  fse->fse_Handler = 0;
  fse->fse_StackSize = 16384;
  fse->fse_Priority = 10;
  fse->fse_Startup = 0;
  fse->fse_SegList = seglist;
  fse->fse_GlobalVec = (BPTR)-1;

  AddTail(&fsr->fsr_FileSysEntries, (struct Node *)fse);
  Permit();

  printf(
      "Added FileSystem.resource entry DosType=0x%08lx path=%s seglist=%ld\n",
      dostype, path, (LONG)seglist);
  printf("patch_flags=0x%08lx stack=16384 priority=10 globalvec=-1\n",
         FATSO_FS_PATCHFLAGS);
  return RETURN_OK;
}
