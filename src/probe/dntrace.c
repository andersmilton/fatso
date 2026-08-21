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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void) {
  printf("usage: fatso-inspect devicenode <device-name>\n");
}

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

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;
  if (de == NULL || offset > table[DE_TABLESIZE])
    return fallback;
  return table[offset];
}

int main(int argc, char **argv) {
  char name[64];
  struct DosList *dl;
  struct DeviceNode *dn;
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;

  if (argc != 2) {
    usage();
    return RETURN_ERROR;
  }

  strncpy(name, argv[1], sizeof(name) - 1);
  name[sizeof(name) - 1] = '\0';
  if (strlen(name) > 0 && name[strlen(name) - 1] == ':')
    name[strlen(name) - 1] = '\0';

  dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (dl == NULL) {
    printf("LockDosList failed\n");
    return RETURN_FAIL;
  }
  dl = FindDosEntry(dl, (STRPTR)name, LDF_DEVICES);
  if (dl == NULL) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    printf("Device '%s' not found\n", name);
    return RETURN_FAIL;
  }

  dn = (struct DeviceNode *)dl;
  printf("DeviceNode %s at 0x%08lx\n", name, (ULONG)dn);
  printf("  dn_Type=%ld dn_Task=0x%08lx dn_Lock=%ld dn_Handler=%ld\n",
         (LONG)dn->dn_Type, (ULONG)dn->dn_Task, (LONG)dn->dn_Lock,
         (LONG)dn->dn_Handler);
  printf("  dn_StackSize=%ld dn_Priority=%ld dn_Startup=%ld dn_SegList=%ld "
         "dn_GlobalVec=%ld\n",
         (LONG)dn->dn_StackSize, (LONG)dn->dn_Priority, (LONG)dn->dn_Startup,
         (LONG)dn->dn_SegList, (LONG)dn->dn_GlobalVec);
  print_bstr("  dn_Name=", dn->dn_Name);

  if (dn->dn_Startup == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    printf("  no startup message\n");
    return RETURN_OK;
  }

  startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
  printf("  startup addr=0x%08lx type_of_mem=0x%lx\n", (ULONG)startup,
         startup != NULL ? TypeOfMem(startup) : 0UL);
  if (startup == NULL || TypeOfMem(startup) == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return RETURN_OK;
  }

  printf("  fssm_Unit=%lu fssm_Flags=%lu\n", startup->fssm_Unit,
         startup->fssm_Flags);
  print_bstr("  fssm_Device=", startup->fssm_Device);

  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  printf("  environ bptr=%ld addr=0x%08lx type_of_mem=0x%lx\n",
         (LONG)startup->fssm_Environ, (ULONG)de,
         de != NULL ? TypeOfMem(de) : 0UL);
  if (de != NULL && TypeOfMem(de) != 0) {
    printf("  envec table=%lu sizeblock=%lu heads=%lu secsperblk=%lu "
           "blkpertrack=%lu low=%lu high=%lu buffers=%lu dostype=0x%08lx\n",
           envec_value(de, DE_TABLESIZE, 0), envec_value(de, DE_SIZEBLOCK, 0),
           envec_value(de, DE_NUMHEADS, 0), envec_value(de, DE_SECSPERBLK, 0),
           envec_value(de, DE_BLKSPERTRACK, 0), envec_value(de, DE_LOWCYL, 0),
           envec_value(de, DE_UPPERCYL, 0), envec_value(de, DE_NUMBUFFERS, 0),
           envec_value(de, DE_DOSTYPE, 0));
    printf("  maxtransfer=0x%08lx mask=0x%08lx bootpri=%ld bootblocks=%lu\n",
           envec_value(de, DE_MAXTRANSFER, 0), envec_value(de, DE_MASK, 0),
           (LONG)envec_value(de, DE_BOOTPRI, 0),
           envec_value(de, DE_BOOTBLOCKS, 0));
    if (envec_value(de, DE_TABLESIZE, 0) >= DE_BAUD) {
      ULONG control = envec_value(de, DE_CONTROL, 0);
      const UBYTE *control_text = (const UBYTE *)BADDR((BPTR)control);
      ULONG index;

      printf("  baud=%lu control=0x%08lx addr=0x%08lx bytes=",
             envec_value(de, DE_BAUD, 0), control, (ULONG)control_text);
      if (control_text == NULL || TypeOfMem((APTR)control_text) == 0) {
        printf("<invalid>");
      } else {
        for (index = 0; index < 8; index++) {
          if (TypeOfMem((APTR)(control_text + index)) == 0)
            break;
          printf("%02lx", (ULONG)control_text[index]);
        }
      }
      printf("\n");
    }
  }

  UnLockDosList(LDF_DEVICES | LDF_READ);
  return RETURN_OK;
}
