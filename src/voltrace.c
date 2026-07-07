/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>

static void print_bstr(const char *label, BSTR bstr) {
  UBYTE *p;
  UBYTE len;
  int i;

  printf("%s", label);
  if (bstr == 0) {
    printf("<null>\n");
    return;
  }

  p = (UBYTE *)BADDR(bstr);
  printf("bptr=%ld addr=0x%08lx ", (LONG)bstr, (ULONG)p);
  if (p == NULL || TypeOfMem(p) == 0) {
    printf("invalid\n");
    return;
  }

  len = p[0];
  printf("len=%lu text=", (ULONG)len);
  for (i = 0; i < len; i++) {
    UBYTE c = p[1 + i];
    putchar((c >= 32 && c < 127) ? c : '.');
  }
  printf("\n");
}

int main(int argc, char **argv) {
  struct DosList *dl;
  ULONG count = 0;

  if (argc < 0 && argv == NULL) {
    return RETURN_ERROR;
  }

  dl = LockDosList(LDF_VOLUMES | LDF_READ);
  if (dl == NULL) {
    printf("LockDosList(LDF_VOLUMES) failed\n");
    return RETURN_FAIL;
  }

  printf("Volumes in DOS list:\n");
  for (dl = NextDosEntry(dl, LDF_VOLUMES); dl != NULL;
       dl = NextDosEntry(dl, LDF_VOLUMES)) {
    count++;
    printf("entry %lu at 0x%08lx\n", count, (ULONG)dl);
    printf("  type=%ld task=0x%08lx lock=%ld\n", (LONG)dl->dol_Type,
           (ULONG)dl->dol_Task, (LONG)dl->dol_Lock);
    print_bstr("  name=", dl->dol_Name);
    printf("  volume_date=%ld/%ld/%ld locklist=%ld disktype=0x%08lx\n",
           (LONG)dl->dol_misc.dol_volume.dol_VolumeDate.ds_Days,
           (LONG)dl->dol_misc.dol_volume.dol_VolumeDate.ds_Minute,
           (LONG)dl->dol_misc.dol_volume.dol_VolumeDate.ds_Tick,
           (LONG)dl->dol_misc.dol_volume.dol_LockList,
           (ULONG)dl->dol_misc.dol_volume.dol_DiskType);
  }

  UnLockDosList(LDF_VOLUMES | LDF_READ);
  printf("volumes=%lu\n", count);
  return RETURN_OK;
}
