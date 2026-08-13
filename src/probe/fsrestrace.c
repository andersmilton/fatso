/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <exec/lists.h>
#include <exec/nodes.h>
#include <proto/exec.h>
#include <resources/filesysres.h>
#include <stdio.h>

static void print_name(const char *label, const char *s) {
  printf("%s", label);
  if (s == NULL) {
    printf("<null>\n");
  } else {
    printf("%s\n", s);
  }
}

int main(int argc, char **argv) {
  struct FileSysResource *fsr;
  struct FileSysEntry *fse;
  int count = 0;

  (void)argc;
  (void)argv;

  Forbid();
  fsr = (struct FileSysResource *)OpenResource("FileSystem.resource");
  if (fsr == NULL) {
    Permit();
    printf("FileSystem.resource not found\n");
    return 0;
  }

  printf("FileSystem.resource at 0x%08lx\n", (ULONG)fsr);
  print_name("creator=", fsr->fsr_Creator);

  for (fse = (struct FileSysEntry *)fsr->fsr_FileSysEntries.lh_Head;
       fse != NULL && fse->fse_Node.ln_Succ != NULL;
       fse = (struct FileSysEntry *)fse->fse_Node.ln_Succ) {
    count++;
    printf("entry %d at 0x%08lx\n", count, (ULONG)fse);
    print_name("  node name=", fse->fse_Node.ln_Name);
    printf("  dos_type=0x%08lx version=%lu.%lu patch_flags=0x%08lx\n",
           fse->fse_DosType, fse->fse_Version >> 16, fse->fse_Version & 0xffff,
           fse->fse_PatchFlags);
    printf(
        "  type=%lu task=0x%08lx lock=%ld handler=%ld stack=%lu priority=%ld\n",
        fse->fse_Type, (ULONG)fse->fse_Task, (LONG)fse->fse_Lock,
        (LONG)fse->fse_Handler, fse->fse_StackSize, fse->fse_Priority);
    printf("  startup=%ld seglist=%ld globalvec=%ld\n", (LONG)fse->fse_Startup,
           (LONG)fse->fse_SegList, (LONG)fse->fse_GlobalVec);
  }

  Permit();
  printf("entries=%d\n", count);
  return 0;
}
