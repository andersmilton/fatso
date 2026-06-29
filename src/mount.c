#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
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
#define FATSO_FS_PATCHFLAGS 0x00000190UL /* StackSize + SegList + GlobalVec */

static void usage(void) {
  printf("usage: fatso-mount [handler-path] [dostype] [device-name|ALL]\n");
  printf("defaults: fatso-mount L:fatso 0x4654534f ALL\n");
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

static struct FileSysResource *ensure_filesys_resource(void) {
  struct FileSysResource *fsr;

  fsr = (struct FileSysResource *)OpenResource("FileSystem.resource");
  if (fsr != NULL)
    return fsr;

  fsr = AllocMem(sizeof(*fsr), MEMF_PUBLIC | MEMF_CLEAR);
  if (fsr == NULL)
    return NULL;

  fsr->fsr_Node.ln_Name = "FileSystem.resource";
  fsr->fsr_Creator = "fatso-mount";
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

static struct FileSysEntry *add_entry(ULONG dostype, BPTR seglist) {
  struct FileSysResource *fsr;
  struct FileSysEntry *fse;
  char *name;

  fsr = ensure_filesys_resource();
  if (fsr == NULL)
    return NULL;

  fse = find_entry(fsr, dostype);
  if (fse != NULL)
    return fse;

  fse = AllocMem(sizeof(*fse), MEMF_PUBLIC | MEMF_CLEAR);
  name = AllocMem(16, MEMF_PUBLIC | MEMF_CLEAR);
  if (fse == NULL || name == NULL) {
    if (fse != NULL)
      FreeMem(fse, sizeof(*fse));
    if (name != NULL)
      FreeMem(name, 16);
    return NULL;
  }

  strcpy(name, "fatso-mount");
  fse->fse_Node.ln_Name = name;
  fse->fse_DosType = dostype;
  fse->fse_Version = FATSO_FS_VERSION;
  fse->fse_PatchFlags = FATSO_FS_PATCHFLAGS;
  fse->fse_Type = 0;
  fse->fse_Task = 0;
  fse->fse_Lock = 0;
  fse->fse_Handler = 0;
  fse->fse_StackSize = 16384;
  fse->fse_Priority = 0;
  fse->fse_Startup = 0;
  fse->fse_SegList = seglist;
  fse->fse_GlobalVec = (BPTR)-1;
  AddTail(&fsr->fsr_FileSysEntries, (struct Node *)fse);
  return fse;
}

static void patch_one(struct DeviceNode *dn, struct FileSysEntry *fse) {
  ULONG flags = fse->fse_PatchFlags;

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
}

static int patch_devices(const char *target, ULONG dostype,
                         struct FileSysEntry *fse) {
  struct DosList *dl;
  int all;
  int patched = 0;

  all = strcmp(target, "ALL") == 0 || strcmp(target, "all") == 0;
  dl = LockDosList(LDF_DEVICES | LDF_WRITE);
  if (dl == NULL)
    return -1;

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
    char name[64];
    struct DosList *found;

    strncpy(name, target, sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    if (strlen(name) > 0 && name[strlen(name) - 1] == ':')
      name[strlen(name) - 1] = '\0';

    found = FindDosEntry(dl, (STRPTR)name, LDF_DEVICES);
    if (found != NULL) {
      struct DeviceNode *dn = (struct DeviceNode *)found;
      if (dn_dostype(dn) == dostype) {
        patch_one(dn, fse);
        patched++;
      }
    }
  }

  UnLockDosList(LDF_DEVICES | LDF_WRITE);
  return patched;
}

int main(int argc, char **argv) {
  const char *path = "L:fatso";
  ULONG dostype = FATSO_RDB_DOSTYPE;
  const char *target = "ALL";
  struct FileSysResource *fsr;
  struct FileSysEntry *fse;
  BPTR loaded_seglist = 0;
  int patched;

  if (argc > 4) {
    usage();
    return RETURN_ERROR;
  }
  if (argc > 1)
    path = argv[1];
  if (argc > 2)
    dostype = strtoul(argv[2], NULL, 0);
  if (argc > 3)
    target = argv[3];

  Forbid();
  fsr = (struct FileSysResource *)OpenResource("FileSystem.resource");
  fse = find_entry(fsr, dostype);
  Permit();

  if (fse == NULL) {
    loaded_seglist = LoadSeg((STRPTR)path);
    if (loaded_seglist == 0) {
      printf("LoadSeg('%s') failed IoErr=%ld\n", path, IoErr());
      return RETURN_FAIL;
    }

    Forbid();
    fse = add_entry(dostype, loaded_seglist);
    if (fse == NULL) {
      Permit();
      UnLoadSeg(loaded_seglist);
      printf("Could not add FileSystem.resource entry\n");
      return RETURN_FAIL;
    }
    Permit();
    printf("added FileSystem.resource DosType=0x%08lx seglist=%ld\n", dostype,
           (LONG)loaded_seglist);
  } else {
    printf("using existing FileSystem.resource DosType=0x%08lx seglist=%ld\n",
           dostype, (LONG)fse->fse_SegList);
  }

  Forbid();
  patched = patch_devices(target, dostype, fse);
  Permit();

  if (patched < 0) {
    printf("LockDosList failed\n");
    return RETURN_FAIL;
  }

  printf("patched=%d target=%s dostype=0x%08lx\n", patched, target, dostype);
  return patched != 0 ? RETURN_OK : RETURN_WARN;
}
