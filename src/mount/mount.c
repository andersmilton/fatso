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
#include <exec/libraries.h>
#include <exec/lists.h>
#include <exec/memory.h>
#include <libraries/expansion.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/expansion.h>
#include <proto/icon.h>
#include <resources/filesysres.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>

#include "fatso.h"
#include "version.h"

const char fatso_mount_version_string[] =
    "$VER: fatso-mount " FATSO_AMIGA_VERSION " (" FATSO_VERSION_DATE
    ") fatso " FATSO_VERSION;

#define DEFAULT_HANDLER_PATH "L:fatso"
#define DEFAULT_PREFIX "FAT"
#define SCAN_DEPTH_LIMIT 16
#define SCAN_UNIT_LIMIT 16

#define CLEAN_MAX_ENTRIES 32
#define CLEAN_MAX_NAMES 128
#define CLEAN_NAME_SIZE 64

struct CleanPrefs {
  char alias_prefix[32];
};

struct CleanEntry {
  struct MsgPort *task;
  struct DeviceNode *device_node;
  char device_name[CLEAN_NAME_SIZE];
  char volume_name[CLEAN_NAME_SIZE];
  char presentation_name[CLEAN_NAME_SIZE];
  char alias[CLEAN_NAME_SIZE];
  BOOL has_volume;
};

struct ExpansionBase *ExpansionBase;
struct Library *IconBase;
static const char *g_scan_handler_path = DEFAULT_HANDLER_PATH;

int fatso_mount_rdb(struct FatsoVolume *vol, int argc, char **argv);

struct MbrMountContext {
  const char *handler_path;
  const char *device;
  ULONG unit;
  ULONG flags;
  ULONG total_sectors;
  const char *prefix;
  ULONG next_index;
  ULONG added;
  ULONG existing;
  BPTR seglist;
};

static UWORD ld_le16(const BYTE *p) {
  return (UWORD)((UBYTE)p[0] | ((UWORD)(UBYTE)p[1] << 8));
}

static int text_equals_ci(const char *left, const char *right) {
  while (*left != '\0' && *right != '\0') {
    UBYTE a = (UBYTE)*left++;
    UBYTE b = (UBYTE)*right++;

    if (a >= 'A' && a <= 'Z')
      a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z')
      b += 'a' - 'A';
    if (a != b)
      return 0;
  }
  return *left == *right;
}

static ULONG ld_le32(const BYTE *p) {
  return (ULONG)(UBYTE)p[0] | ((ULONG)(UBYTE)p[1] << 8) |
         ((ULONG)(UBYTE)p[2] << 16) | ((ULONG)(UBYTE)p[3] << 24);
}

static void usage(void) {
  printf("fatso-mount %s\n", FATSO_VERSION);
  printf("usage:\n");
  printf("  fatso-mount [handler-path] [dostype] [device-name|ALL]\n");
  printf("  fatso-mount scan <mbr|rdb> <device> [unit|ALL] [sectors] "
         "[flags] [prefix]\n");
  printf("  fatso-mount icon-cleanup [APPLY] [alias-prefix]\n");
  printf("defaults: fatso-mount L:fatso 0x4654534f ALL\n");
  printf("scan defaults: unit=ALL, sectors=0 (TD_GETGEOMETRY), flags=0, "
         "prefix=FAT\n");
}

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;
  if (de == NULL || offset > table[DE_TABLESIZE])
    return fallback;
  return table[offset];
}

static int valid_bptr(BPTR value) {
  return value > 1024 && (((ULONG)value & 0xc0000000UL) == 0);
}

static ULONG dn_dostype(struct DeviceNode *dn) {
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;

  /* Device nodes are not uniformly filesystem nodes.  TypeOfMem() accepts
     any address inside an allocation, including odd addresses, so validate
     the BPTR chain before reading longword fields on a 68000. */
  if (dn == NULL || ((ULONG)dn & 1UL) != 0 || TypeOfMem(dn) == 0 ||
      !valid_bptr(dn->dn_Startup))
    return 0;
  startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
  if (startup == NULL || ((ULONG)startup & 1UL) != 0 ||
      TypeOfMem(startup) == 0 || !valid_bptr(startup->fssm_Environ))
    return 0;
  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de == NULL || ((ULONG)de & 1UL) != 0 || TypeOfMem(de) == 0)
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

static int entry_compatible(struct FileSysEntry *fse, ULONG dostype) {
  if (fse == NULL || fse->fse_DosType != dostype)
    return 0;
  if (dostype != FATSO_RDB_DOSTYPE)
    return 1;
  return fse->fse_PatchFlags == FATSO_FS_PATCHFLAGS && fse->fse_Type == 0 &&
         fse->fse_Task == 0 && fse->fse_Lock == 0 && fse->fse_Handler == 0 &&
         fse->fse_Startup == 0 && fse->fse_SegList != 0 &&
         fse->fse_GlobalVec == (BPTR)-1;
}

static struct FileSysEntry *find_entry(struct FileSysResource *fsr,
                                       ULONG dostype) {
  struct FileSysEntry *fse;
  struct FileSysEntry *best = NULL;

  if (fsr == NULL)
    return NULL;

  for (fse = (struct FileSysEntry *)fsr->fsr_FileSysEntries.lh_Head;
       fse != NULL && fse->fse_Node.ln_Succ != NULL;
       fse = (struct FileSysEntry *)fse->fse_Node.ln_Succ) {
    if (entry_compatible(fse, dostype) &&
        (best == NULL || fse->fse_Version > best->fse_Version))
      best = fse;
  }
  return best;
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
  fse->fse_Priority = 10;
  fse->fse_Startup = 0;
  fse->fse_SegList = seglist;
  fse->fse_GlobalVec = (BPTR)-1;
  AddTail(&fsr->fsr_FileSysEntries, (struct Node *)fse);
  return fse;
}

static struct FileSysEntry *ensure_fatso_entry(const char *path, ULONG dostype,
                                               BPTR *loaded_seglist) {
  struct FileSysResource *fsr;
  struct FileSysEntry *fse;
  BPTR seglist;

  Forbid();
  fsr = (struct FileSysResource *)OpenResource("FileSystem.resource");
  fse = find_entry(fsr, dostype);
  Permit();

  if (fse != NULL) {
    printf("using existing FileSystem.resource DosType=0x%08lx seglist=%ld\n",
           dostype, (LONG)fse->fse_SegList);
    return fse;
  }

  seglist = LoadSeg((STRPTR)path);
  if (seglist == 0) {
    printf("LoadSeg('%s') failed IoErr=%ld\n", path, IoErr());
    return NULL;
  }

  Forbid();
  fse = add_entry(dostype, seglist);
  Permit();
  if (fse == NULL) {
    UnLoadSeg(seglist);
    printf("Could not add FileSystem.resource entry\n");
    return NULL;
  }
  if (fse->fse_SegList != seglist) {
    UnLoadSeg(seglist);
    seglist = 0;
  }

  if (loaded_seglist != NULL)
    *loaded_seglist = seglist;
  printf("added FileSystem.resource DosType=0x%08lx seglist=%ld\n", dostype,
         (LONG)seglist);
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

static int sector_has_sig(const BYTE *buf) {
  return (UBYTE)buf[510] == 0x55 && (UBYTE)buf[511] == 0xaa;
}

static int looks_exfat_vbr(const BYTE *buf) {
  return memcmp(buf + 3, "EXFAT   ", 8) == 0 && sector_has_sig(buf);
}

static int looks_fat_vbr(const BYTE *buf) {
  if (!sector_has_sig(buf))
    return 0;
  if (memcmp(buf + 54, "FAT12   ", 8) == 0 ||
      memcmp(buf + 54, "FAT16   ", 8) == 0 ||
      memcmp(buf + 82, "FAT32   ", 8) == 0)
    return 1;
  if (ld_le16(buf + 11) == 512 && buf[13] != 0 && buf[16] != 0)
    return 1;
  return 0;
}

static int is_supported_fat_type(BYTE type) {
  return type == 0x01 || type == 0x04 || type == 0x06 || type == 0x0b ||
         type == 0x0c || type == 0x0e || type == 0x07;
}

static int is_extended_type(BYTE type) {
  return type == 0x05 || type == 0x0f || type == 0x85;
}

static BPTR make_bstr(const char *text) {
  ULONG len = strlen(text);
  UBYTE *bstr;

  if (len > 255)
    return 0;
  bstr = AllocMem(len + 2, MEMF_PUBLIC | MEMF_CLEAR);
  if (bstr == NULL)
    return 0;
  bstr[0] = (UBYTE)len;
  memcpy(&bstr[1], text, len);
  bstr[len + 1] = '\0';
  return MKBADDR(bstr);
}

static struct DeviceNode *find_device_node(const char *name) {
  char node_name[64];
  struct DosList *dl;
  struct DosList *found;

  strncpy(node_name, name, sizeof(node_name) - 1);
  node_name[sizeof(node_name) - 1] = '\0';
  if (strlen(node_name) > 0 && node_name[strlen(node_name) - 1] == ':')
    node_name[strlen(node_name) - 1] = '\0';

  dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (dl == NULL)
    return NULL;
  found = FindDosEntry(dl, (STRPTR)node_name, LDF_DEVICES);
  UnLockDosList(LDF_DEVICES | LDF_READ);
  return (struct DeviceNode *)found;
}

static int bstr_equals_c(BSTR bstr, const char *text) {
  UBYTE *src;
  UBYTE len;

  if (bstr == 0 || text == NULL)
    return 0;
  src = (UBYTE *)BADDR(bstr);
  if (src == NULL || TypeOfMem(src) == 0)
    return 0;
  len = src[0];
  return strlen(text) == len && memcmp(&src[1], text, len) == 0;
}

static const char *device_node_name(struct DeviceNode *dn) {
  static char name[64];
  UBYTE *src;
  UBYTE len;

  name[0] = '\0';
  if (dn == NULL || dn->dn_Name == 0)
    return name;
  src = (UBYTE *)BADDR(dn->dn_Name);
  if (src == NULL || TypeOfMem(src) == 0)
    return name;
  len = src[0];
  if (len >= sizeof(name))
    len = sizeof(name) - 1;
  memcpy(name, &src[1], len);
  name[len] = '\0';
  return name;
}

static void dos_list_name(struct DosList *entry, char *name, ULONG name_size) {
  UBYTE *src;
  UBYTE len;

  if (name_size == 0)
    return;
  name[0] = '\0';
  if (entry == NULL || entry->dol_Name == 0)
    return;
  src = (UBYTE *)BADDR(entry->dol_Name);
  if (src == NULL || TypeOfMem(src) == 0)
    return;
  len = src[0];
  if (len >= name_size)
    len = name_size - 1;
  memcpy(name, &src[1], len);
  name[len] = '\0';
}

static int name_equals(const char *left, const char *right) {
  UBYTE a;
  UBYTE b;

  do {
    a = (UBYTE)*left++;
    b = (UBYTE)*right++;
    if (a >= 'a' && a <= 'z')
      a -= 'a' - 'A';
    if (b >= 'a' && b <= 'z')
      b -= 'a' - 'A';
    if (a != b)
      return 0;
  } while (a != '\0');
  return 1;
}

static ULONG name_count(const char names[][CLEAN_NAME_SIZE], ULONG count,
                        const char *wanted) {
  ULONG i;
  ULONG matches = 0;

  for (i = 0; i < count; i++) {
    if (name_equals(names[i], wanted))
      matches++;
  }
  return matches;
}

static int remember_name(char names[][CLEAN_NAME_SIZE], ULONG *count,
                         const char *name) {
  if (name[0] == '\0')
    return 1;
  if (*count >= CLEAN_MAX_NAMES)
    return 0;
  strncpy(names[*count], name, CLEAN_NAME_SIZE - 1);
  names[*count][CLEAN_NAME_SIZE - 1] = '\0';
  (*count)++;
  return 1;
}

static ULONG target_current_name_count(const struct CleanEntry *entries,
                                       ULONG entry_count, const char *name) {
  ULONG i;
  ULONG matches = 0;

  for (i = 0; i < entry_count; i++) {
    if (name_equals(entries[i].device_name, name))
      matches++;
    if (entries[i].has_volume && name_equals(entries[i].volume_name, name))
      matches++;
  }
  return matches;
}

static ULONG planned_presentation_count(const struct CleanEntry *entries,
                                        ULONG entry_count, const char *name) {
  ULONG i;
  ULONG matches = 0;

  for (i = 0; i < entry_count; i++) {
    if (name_equals(entries[i].presentation_name, name))
      matches++;
  }
  return matches;
}

static ULONG planned_alias_count(const struct CleanEntry *entries,
                                 ULONG entry_count, const char *name) {
  ULONG i;
  ULONG matches = 0;

  for (i = 0; i < entry_count; i++) {
    if (name_equals(entries[i].alias, name))
      matches++;
  }
  return matches;
}

static int presentation_name_available(const char all_names[][CLEAN_NAME_SIZE],
                                       ULONG all_name_count,
                                       const struct CleanEntry *entries,
                                       ULONG target_count, ULONG planned_count,
                                       const char *name) {
  return name_count(all_names, all_name_count, name) ==
             target_current_name_count(entries, target_count, name) &&
         planned_presentation_count(entries, planned_count, name) == 0;
}

static void name_with_suffix(char *result, const char *base, ULONG suffix) {
  char suffix_text[16];
  ULONG base_length;

  if (suffix == 1) {
    strncpy(result, base, CLEAN_NAME_SIZE - 1);
    result[CLEAN_NAME_SIZE - 1] = '\0';
    return;
  }
  sprintf(suffix_text, "-%lu", suffix);
  base_length = strlen(base);
  if (base_length + strlen(suffix_text) >= CLEAN_NAME_SIZE)
    base_length = CLEAN_NAME_SIZE - 1 - strlen(suffix_text);
  memcpy(result, base, base_length);
  strcpy(result + base_length, suffix_text);
}

static struct DosList *dos_list_head(void) {
  struct RootNode *root;
  struct DosInfo *info;

  if (DOSBase == NULL || DOSBase->dl_Root == NULL)
    return NULL;
  root = DOSBase->dl_Root;
  if (!valid_bptr(root->rn_Info))
    return NULL;
  info = (struct DosInfo *)BADDR(root->rn_Info);
  if (info == NULL || ((ULONG)info & 1UL) != 0 || TypeOfMem(info) == 0 ||
      !valid_bptr(info->di_DevInfo))
    return NULL;
  return (struct DosList *)BADDR(info->di_DevInfo);
}

static struct DosList *dos_list_next(struct DosList *entry) {
  if (entry == NULL || !valid_bptr(entry->dol_Next))
    return NULL;
  return (struct DosList *)BADDR(entry->dol_Next);
}

static int clean_collect_entries(struct CleanEntry *entries, ULONG *entry_count,
                                 char all_names[][CLEAN_NAME_SIZE],
                                 ULONG *all_name_count) {
  struct DosList *list;
  struct DosList *entry;
  ULONG count = 0;
  ULONG names = 0;

  memset(entries, 0, sizeof(struct CleanEntry) * CLEAN_MAX_ENTRIES);
  memset(all_names, 0, sizeof(char[CLEAN_NAME_SIZE]) * CLEAN_MAX_NAMES);

  /* On DOS 2.0, NextDosEntry() is unavailable and LockDosList() returns an
     opaque cursor. Read the real DOS chain while task switching is forbidden.
   */
  Forbid();
  list = dos_list_head();
  if (list == NULL) {
    Permit();
    return 0;
  }
  for (entry = list; entry != NULL; entry = dos_list_next(entry)) {
    struct DeviceNode *dn;
    ULONG dostype;
    char name[CLEAN_NAME_SIZE];

    if (entry->dol_Type != DLT_DEVICE)
      continue;
    dos_list_name(entry, name, sizeof(name));
    if (!remember_name(all_names, &names, name)) {
      Permit();
      printf("Too many DOS names for icon-cleanup planner (maximum %lu)\n",
             (ULONG)CLEAN_MAX_NAMES);
      return 0;
    }
    dn = (struct DeviceNode *)entry;
    dostype = dn_dostype(dn);
    if (dostype != FATSO_RDB_DOSTYPE || dn->dn_Task == NULL ||
        dn->dn_SegList == 0)
      continue;
    if (count >= CLEAN_MAX_ENTRIES) {
      Permit();
      printf("Too many FATSO devices for icon-cleanup planner (maximum %lu)\n",
             (ULONG)CLEAN_MAX_ENTRIES);
      return 0;
    }
    entries[count].task = dn->dn_Task;
    entries[count].device_node = dn;
    dos_list_name(entry, entries[count].device_name,
                  sizeof(entries[count].device_name));
    count++;
  }
  Permit();

  Forbid();
  list = dos_list_head();
  if (list == NULL) {
    Permit();
    return 0;
  }
  for (entry = list; entry != NULL; entry = dos_list_next(entry)) {
    ULONG i;
    char name[CLEAN_NAME_SIZE];

    if (entry->dol_Type != DLT_VOLUME && entry->dol_Type != DLT_DIRECTORY &&
        entry->dol_Type != DLT_LATE && entry->dol_Type != DLT_NONBINDING)
      continue;
    dos_list_name(entry, name, sizeof(name));
    if (!remember_name(all_names, &names, name)) {
      Permit();
      printf("Too many DOS names for icon-cleanup planner (maximum %lu)\n",
             (ULONG)CLEAN_MAX_NAMES);
      return 0;
    }
    if (entry->dol_Type != DLT_VOLUME)
      continue;
    for (i = 0; i < count; i++) {
      if (entry->dol_Task == entries[i].task) {
        strncpy(entries[i].volume_name, name,
                sizeof(entries[i].volume_name) - 1);
        entries[i].volume_name[sizeof(entries[i].volume_name) - 1] = '\0';
        entries[i].has_volume = TRUE;
      }
    }
  }
  Permit();

  *entry_count = count;
  *all_name_count = names;
  return 1;
}

static int apply_clean_entry(struct CleanEntry *entry) {
  char device_path[CLEAN_NAME_SIZE + 2];
  BPTR root;
  struct FileLock *lock;
  LONG result;

  sprintf(device_path, "%s:", entry->device_name);
  root = Lock(device_path, SHARED_LOCK);
  if (root == 0) {
    printf("  %s: could not lock %s IoErr=%ld\n", entry->device_name,
           device_path, IoErr());
    return 0;
  }
  lock = (struct FileLock *)BADDR(root);
  if (lock == NULL || ((ULONG)lock & 1UL) != 0 || TypeOfMem(lock) == 0 ||
      (struct MsgPort *)lock->fl_Task != entry->task) {
    printf("  %s: device path resolved to a different handler\n",
           entry->device_name);
    UnLock(root);
    return 0;
  }
  if (!AssignLock(entry->alias, root)) {
    printf("  %s: AssignLock %s: failed IoErr=%ld\n", entry->device_name,
           entry->alias, IoErr());
    UnLock(root);
    return 0;
  }

  result = DoPkt(entry->task, FATSO_ACTION_SET_PRESENTATION_NAME,
                 (LONG)entry->device_node, FATSO_PRESENTATION_TOKEN,
                 (LONG)entry->presentation_name, 0, 0);
  if (result == DOSFALSE) {
    LONG packet_error = IoErr();
    LONG alias_removed = AssignLock(entry->alias, 0);
    printf("  %s: presentation update failed IoErr=%ld; %s\n",
           entry->device_name, packet_error,
           alias_removed ? "alias removed" : "alias removal failed");
    return 0;
  }
  result = DoPkt(entry->task, FATSO_ACTION_DETACH_RDB_NODE,
                 (LONG)entry->device_node, FATSO_DETACH_RDB_TOKEN, 0, 0, 0);
  if (result == DOSFALSE) {
    LONG packet_error = IoErr();
    LONG restore_result =
        DoPkt(entry->task, FATSO_ACTION_SET_PRESENTATION_NAME,
              (LONG)entry->device_node, FATSO_PRESENTATION_TOKEN,
              (LONG)entry->volume_name, 0, 0);
    LONG alias_removed = AssignLock(entry->alias, 0);
    printf(
        "  %s: RDB node detach failed IoErr=%ld; %s%s\n", entry->device_name,
        packet_error, alias_removed ? "alias removed" : "alias removal failed",
        restore_result == DOSFALSE ? "; presentation restore also failed" : "");
    return 0;
  }
  printf("  %s: applied presentation=%s alias=%s:\n", entry->device_name,
         entry->presentation_name, entry->alias);
  return 1;
}

static int run_icon_cleanup(int argc, char **argv) {
  struct CleanPrefs prefs;
  struct CleanEntry *entries;
  char (*all_names)[CLEAN_NAME_SIZE];
  BOOL apply = FALSE;
  ULONG entry_count = 0;
  ULONG all_name_count = 0;
  ULONG i;
  ULONG alias_index = 0;
  ULONG eligible = 0;
  ULONG applied = 0;

  memset(&prefs, 0, sizeof(prefs));
  strcpy(prefs.alias_prefix, DEFAULT_PREFIX);
  if (argc == 3) {
    if (strcmp(argv[2], "APPLY") == 0)
      apply = TRUE;
    else {
      strncpy(prefs.alias_prefix, argv[2], sizeof(prefs.alias_prefix) - 1);
      prefs.alias_prefix[sizeof(prefs.alias_prefix) - 1] = '\0';
    }
  } else if (argc == 4 && strcmp(argv[2], "APPLY") == 0) {
    apply = TRUE;
    strncpy(prefs.alias_prefix, argv[3], sizeof(prefs.alias_prefix) - 1);
    prefs.alias_prefix[sizeof(prefs.alias_prefix) - 1] = '\0';
  } else if (argc != 2) {
    usage();
    return RETURN_ERROR;
  }
  if (prefs.alias_prefix[0] == '\0' ||
      strcmp(prefs.alias_prefix, "APPLY") == 0) {
    printf("Invalid alias prefix '%s'\n", prefs.alias_prefix);
    return RETURN_ERROR;
  }

  entries =
      AllocMem(sizeof(*entries) * CLEAN_MAX_ENTRIES, MEMF_PUBLIC | MEMF_CLEAR);
  all_names =
      AllocMem(sizeof(*all_names) * CLEAN_MAX_NAMES, MEMF_PUBLIC | MEMF_CLEAR);
  if (entries == NULL || all_names == NULL) {
    if (entries != NULL)
      FreeMem(entries, sizeof(*entries) * CLEAN_MAX_ENTRIES);
    if (all_names != NULL)
      FreeMem(all_names, sizeof(*all_names) * CLEAN_MAX_NAMES);
    printf("Could not allocate clean Workbench planner buffers\n");
    return RETURN_FAIL;
  }

  if (!clean_collect_entries(entries, &entry_count, all_names,
                             &all_name_count)) {
    FreeMem(all_names, sizeof(*all_names) * CLEAN_MAX_NAMES);
    FreeMem(entries, sizeof(*entries) * CLEAN_MAX_ENTRIES);
    printf("Could not collect DOS entries\n");
    return RETURN_FAIL;
  }

  printf("icon-cleanup %s: AliasPrefix=%s\n",
         apply ? "live apply" : "planning only", prefs.alias_prefix);
  for (i = 0; i < entry_count; i++) {
    const char *base;
    ULONG suffix;

    if (!entries[i].has_volume) {
      printf("  %s: skipped (no live FATSO volume yet)\n",
             entries[i].device_name);
      continue;
    }
    base = entries[i].volume_name[0] != '\0' ? entries[i].volume_name
                                             : entries[i].device_name;
    for (suffix = 1;; suffix++) {
      name_with_suffix(entries[i].presentation_name, base, suffix);
      if (presentation_name_available(all_names, all_name_count, entries,
                                      entry_count, i,
                                      entries[i].presentation_name))
        break;
    }

    do {
      sprintf(entries[i].alias, "%s%lu", prefs.alias_prefix, alias_index++);
    } while (name_count(all_names, all_name_count, entries[i].alias) != 0 ||
             planned_alias_count(entries, i, entries[i].alias) != 0);

    printf(
        "  %s: volume=%s presentation=%s alias=%s:\n", entries[i].device_name,
        entries[i].volume_name[0] != '\0' ? entries[i].volume_name : "(empty)",
        entries[i].presentation_name, entries[i].alias);
    eligible++;
    if (apply)
      applied += apply_clean_entry(&entries[i]);
  }
  if (apply)
    printf("Applied clean Workbench mode to %lu of %lu eligible volumes.\n",
           applied, eligible);
  else
    printf("No nodes or aliases were changed; use APPLY for live mode.\n");
  FreeMem(all_names, sizeof(*all_names) * CLEAN_MAX_NAMES);
  FreeMem(entries, sizeof(*entries) * CLEAN_MAX_ENTRIES);
  return apply && applied != eligible ? RETURN_WARN : RETURN_OK;
}

static int partition_already_mounted(struct MbrMountContext *ctx, ULONG start,
                                     ULONG count) {
  struct DosList *dl;
  struct DosList *cur;
  ULONG high;
  int found = 0;

  if (count == 0 || start + count - 1 < start)
    return 0;
  high = start + count - 1;

  dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (dl == NULL)
    return 0;

  for (cur = dl; cur != NULL; cur = NextDosEntry(cur, LDF_DEVICES)) {
    struct DeviceNode *dn = (struct DeviceNode *)cur;
    struct FileSysStartupMsg *startup;
    struct DosEnvec *de;

    if (dn == NULL || dn->dn_Startup == 0)
      continue;
    startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
    if (startup == NULL || TypeOfMem(startup) == 0 ||
        startup->fssm_Environ == 0)
      continue;
    if (startup->fssm_Unit != ctx->unit || startup->fssm_Flags != ctx->flags)
      continue;
    if (!bstr_equals_c(startup->fssm_Device, ctx->device))
      continue;

    de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
    if (de == NULL || TypeOfMem(de) == 0)
      continue;
    if (envec_value(de, DE_LOWCYL, 0) == start &&
        envec_value(de, DE_UPPERCYL, 0) == high) {
      printf(
          "skip partition unit=%lu low=%lu high=%lu: already mounted as %s:\n",
          ctx->unit, start, high, device_node_name(dn));
      ctx->existing++;
      found = 1;
      break;
    }
  }

  UnLockDosList(LDF_DEVICES | LDF_READ);
  return found;
}

static LONG setup_scan_volume(struct FatsoVolume *vol, const char *device,
                              ULONG unit, ULONG flags, ULONG sectors) {
  memset(vol, 0, sizeof(*vol));
  strncpy(vol->device_name, device, sizeof(vol->device_name) - 1);
  vol->unit = unit;
  vol->flags = flags;
  memset(&vol->de_copy, 0, sizeof(vol->de_copy));
  vol->de_copy.de_TableSize = DE_BOOTBLOCKS;
  vol->de_copy.de_SizeBlock = 128;
  vol->de_copy.de_Surfaces = 1;
  vol->de_copy.de_SectorPerBlock = 1;
  vol->de_copy.de_BlocksPerTrack = 1;
  vol->de_copy.de_LowCyl = 0;
  vol->de_copy.de_HighCyl = sectors != 0 ? sectors - 1 : 0;
  vol->de_copy.de_NumBuffers = 30;
  vol->de_copy.de_BufMemType = MEMF_PUBLIC;
  vol->de_copy.de_MaxTransfer = 0x1fe00;
  vol->de_copy.de_Mask = 0x7ffffffe;
  vol->de_copy.de_DosType = FATSO_DOSTYPE;
  /* scan is an explicit read-only partition-discovery request. Permit the
     same guarded low-sector fallback used by the generic CF0 profile when a
     raw removable driver cannot report usable TD_GETGEOMETRY data. */
  vol->de_copy.de_Control = FATSO_CONTROL_ALLOW_HYBRID;
  vol->de = &vol->de_copy;
  return fatso_disk_open(vol);
}

static int add_partition_device(struct MbrMountContext *ctx, ULONG start,
                                ULONG count) {
  char name[32];
  struct DeviceNode *dn;
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;
  BOOL ok;

  if (count == 0)
    return 0;
  if (partition_already_mounted(ctx, start, count))
    return 0;

  for (;;) {
    sprintf(name, "%s%lu", ctx->prefix, ctx->next_index++);
    if (find_device_node(name) == NULL)
      break;
  }

  dn = AllocMem(sizeof(*dn), MEMF_PUBLIC | MEMF_CLEAR);
  startup = AllocMem(sizeof(*startup), MEMF_PUBLIC | MEMF_CLEAR);
  de = AllocMem(sizeof(*de), MEMF_PUBLIC | MEMF_CLEAR);
  if (dn == NULL || startup == NULL || de == NULL) {
    printf("%s: allocation failed\n", name);
    return 0;
  }

  de->de_TableSize = DE_BOOTBLOCKS;
  de->de_SizeBlock = 128;
  de->de_SecOrg = 0;
  de->de_Surfaces = 1;
  de->de_SectorPerBlock = 1;
  de->de_BlocksPerTrack = 1;
  de->de_Reserved = 0;
  de->de_PreAlloc = 0;
  de->de_Interleave = 0;
  de->de_LowCyl = start;
  de->de_HighCyl = start + count - 1;
  de->de_NumBuffers = 30;
  de->de_BufMemType = MEMF_PUBLIC;
  de->de_MaxTransfer = 0x1fe00;
  de->de_Mask = 0x7ffffffe;
  de->de_BootPri = -10;
  de->de_DosType = FATSO_RDB_DOSTYPE;
  de->de_BootBlocks = 0;

  startup->fssm_Unit = ctx->unit;
  startup->fssm_Device = make_bstr(ctx->device);
  startup->fssm_Environ = MKBADDR(de);
  startup->fssm_Flags = ctx->flags;

  dn->dn_Type = 0;
  dn->dn_Task = NULL;
  dn->dn_Lock = 0;
  dn->dn_Handler = make_bstr(ctx->handler_path);
  dn->dn_StackSize = 16384;
  dn->dn_Priority = 10;
  dn->dn_Startup = MKBADDR(startup);
  /* Do not reuse one FileSystem.resource seglist for multiple live handlers:
     that shares the handler's data/BSS, including its volume context.  Let DOS
     LoadSeg the handler separately for each dynamically added partition. */
  dn->dn_SegList = 0;
  dn->dn_GlobalVec = (BPTR)-1;
  dn->dn_Name = make_bstr(name);

  if (startup->fssm_Device == 0 || dn->dn_Handler == 0 || dn->dn_Name == 0) {
    printf("%s: BSTR allocation failed\n", name);
    return 0;
  }

  ok = AddDosNode(-10, ADNF_STARTPROC, dn);
  if (!ok) {
    printf("%s: AddDosNode failed\n", name);
    return 0;
  }

  printf("added %s: device=%s unit=%lu flags=%lu low=%lu high=%lu\n", name,
         ctx->device, ctx->unit, ctx->flags, start, start + count - 1);
  ctx->added++;
  return 1;
}

static void maybe_add_partition(struct MbrMountContext *ctx, BYTE type,
                                ULONG start, ULONG count, ULONG limit) {
  BYTE vbr[512];

  if (!is_supported_fat_type(type) || count == 0)
    return;
  if (start + count - 1 < start || start >= limit ||
      start + count - 1 >= limit) {
    printf("skip partition start=%lu sectors=%lu: outside media\n", start,
           count);
    return;
  }
  if (disk_read(0, vbr, start, 1) != RES_OK) {
    printf("skip partition start=%lu: VBR read failed\n", start);
    return;
  }
  if (!looks_fat_vbr(vbr) && !looks_exfat_vbr(vbr)) {
    printf("skip partition start=%lu: not FAT/exFAT\n", start);
    return;
  }
  add_partition_device(ctx, start, count);
}

static void scan_extended(struct MbrMountContext *ctx, ULONG ext_start,
                          ULONG ext_sectors) {
  ULONG ebr_lba = ext_start;
  ULONG ext_end;
  int depth;

  if (ext_sectors == 0 || ext_start + ext_sectors - 1 < ext_start)
    return;
  ext_end = ext_start + ext_sectors - 1;

  for (depth = 0; depth < SCAN_DEPTH_LIMIT; depth++) {
    BYTE ebr[512];
    const BYTE *p0;
    const BYTE *p1;
    BYTE type0;
    BYTE type1;
    ULONG rel0;
    ULONG cnt0;
    ULONG rel1;
    ULONG cnt1;
    ULONG data_start;
    ULONG next_ebr;

    if (ebr_lba < ext_start || ebr_lba > ext_end ||
        ebr_lba >= ctx->total_sectors)
      return;
    if (disk_read(0, ebr, ebr_lba, 1) != RES_OK || !sector_has_sig(ebr))
      return;

    p0 = ebr + 446;
    p1 = ebr + 446 + 16;
    type0 = p0[4];
    type1 = p1[4];
    rel0 = ld_le32(p0 + 8);
    cnt0 = ld_le32(p0 + 12);
    rel1 = ld_le32(p1 + 8);
    cnt1 = ld_le32(p1 + 12);

    if (type0 != 0 && cnt0 != 0) {
      data_start = ebr_lba + rel0;
      maybe_add_partition(ctx, type0, data_start, cnt0, ctx->total_sectors);
    }

    if (!is_extended_type(type1) || cnt1 == 0)
      return;
    next_ebr = ext_start + rel1;
    if (next_ebr == ebr_lba)
      return;
    ebr_lba = next_ebr;
  }
}

static int scan_mbr_devices(struct MbrMountContext *ctx) {
  BYTE mbr[512];
  int i;

  if (disk_read(0, mbr, 0, 1) != RES_OK) {
    printf("MBR read failed\n");
    return 0;
  }
  if (!sector_has_sig(mbr)) {
    printf("MBR signature missing\n");
    return 0;
  }

  for (i = 0; i < 4; i++) {
    const BYTE *p = mbr + 446 + i * 16;
    BYTE type = p[4];
    ULONG start = ld_le32(p + 8);
    ULONG count = ld_le32(p + 12);

    if (type == 0 || count == 0)
      continue;
    if (is_extended_type(type))
      scan_extended(ctx, start, count);
    else
      maybe_add_partition(ctx, type, start, count, ctx->total_sectors);
  }

  return ctx->added != 0;
}

static int scan_one_unit(struct FatsoVolume *vol, struct MbrMountContext *ctx,
                         ULONG unit, ULONG requested_sectors,
                         int explicit_unit) {
  LONG err;

  ctx->unit = unit;
  ctx->total_sectors = requested_sectors;
  err = setup_scan_volume(vol, ctx->device, ctx->unit, ctx->flags,
                          ctx->total_sectors);
  printf("scan unit=%lu open err=%ld block_size=%lu block_count=%lu "
         "first_block=%lu\n",
         ctx->unit, err, vol->block_size, vol->block_count, vol->first_block);
  if (err != 0)
    return explicit_unit ? -1 : 0;

  err = fatso_disk_begin_partition_probe(vol);
  if (err != 0) {
    printf("scan unit=%lu partition probe refused err=%ld\n", ctx->unit, err);
    fatso_disk_close(vol);
    return explicit_unit ? -1 : 0;
  }

  ctx->total_sectors = vol->block_count;
  scan_mbr_devices(ctx);
  fatso_disk_close(vol);
  return 1;
}

static int run_scan(struct FatsoVolume *vol, int argc, char **argv) {
  struct MbrMountContext ctx;
  struct FileSysEntry *fse;
  struct Library *expansion_base;
  BPTR loaded_seglist = 0;
  ULONG requested_sectors = 0;
  ULONG first_unit = 0;
  ULONG last_unit = SCAN_UNIT_LIMIT - 1;
  int explicit_unit = 0;
  int opened = 0;
  int result;

  if (argc < 3 || argc > 7) {
    usage();
    return RETURN_ERROR;
  }

  memset(&ctx, 0, sizeof(ctx));
  ctx.handler_path = g_scan_handler_path;
  ctx.device = argv[2];
  ctx.flags = 0;
  ctx.prefix = DEFAULT_PREFIX;

  if (argc > 3 && strcmp(argv[3], "ALL") != 0 && strcmp(argv[3], "all") != 0) {
    first_unit = strtoul(argv[3], NULL, 0);
    last_unit = first_unit;
    explicit_unit = 1;
    requested_sectors = argc > 4 ? strtoul(argv[4], NULL, 0) : 0;
    ctx.flags = argc > 5 ? strtoul(argv[5], NULL, 0) : 0;
    ctx.prefix = argc > 6 ? argv[6] : DEFAULT_PREFIX;
  } else {
    requested_sectors = argc > 4 ? strtoul(argv[4], NULL, 0) : 0;
    ctx.flags = argc > 5 ? strtoul(argv[5], NULL, 0) : 0;
    ctx.prefix = argc > 6 ? argv[6] : DEFAULT_PREFIX;
  }

  expansion_base = OpenLibrary(EXPANSIONNAME, 0);
  if (expansion_base == NULL) {
    printf("OpenLibrary('%s') failed\n", EXPANSIONNAME);
    return RETURN_FAIL;
  }
  ExpansionBase = (struct ExpansionBase *)expansion_base;

  /* Keep registering FileSystem.resource so existing RDB-created FTSO nodes
     can be patched by the default mode, but dynamic scan nodes use dn_Handler
     so each partition gets an independent handler data segment. */
  fse =
      ensure_fatso_entry(ctx.handler_path, FATSO_RDB_DOSTYPE, &loaded_seglist);
  if (fse == NULL) {
    CloseLibrary(expansion_base);
    return RETURN_FAIL;
  }
  ctx.seglist = fse->fse_SegList;

  for (ctx.unit = first_unit; ctx.unit <= last_unit; ctx.unit++) {
    int one =
        scan_one_unit(vol, &ctx, ctx.unit, requested_sectors, explicit_unit);
    if (one < 0) {
      CloseLibrary(expansion_base);
      return RETURN_FAIL;
    }
    if (one > 0)
      opened++;
    if (ctx.unit == 0xffffffffUL)
      break;
  }

  printf("scan units=%lu..%lu opened=%d added=%lu existing=%lu prefix=%s\n",
         first_unit, last_unit, opened, ctx.added, ctx.existing, ctx.prefix);
  result = (ctx.added != 0 || ctx.existing != 0) ? RETURN_OK : RETURN_WARN;
  CloseLibrary(expansion_base);
  return result;
}

static int run_patch(int argc, char **argv) {
  const char *path = DEFAULT_HANDLER_PATH;
  ULONG dostype = FATSO_RDB_DOSTYPE;
  const char *target = "ALL";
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

  fse = ensure_fatso_entry(path, dostype, &loaded_seglist);
  if (fse == NULL)
    return RETURN_FAIL;

  patched = patch_devices(target, dostype, fse);

  if (patched < 0) {
    printf("LockDosList failed\n");
    return RETURN_FAIL;
  }

  printf("patched=%d target=%s dostype=0x%08lx\n", patched, target, dostype);
  return patched != 0 ? RETURN_OK : RETURN_WARN;
}

static const char *tooltype_value(struct DiskObject *dobj, const char *name,
                                  const char *fallback) {
  UBYTE *value;

  if (dobj == NULL || dobj->do_ToolTypes == NULL)
    return fallback;
  value = FindToolType((CONST_STRPTR *)dobj->do_ToolTypes, (CONST_STRPTR)name);
  return value != NULL ? (const char *)value : fallback;
}

static int run_workbench(struct FatsoVolume *vol, struct WBStartup *wbs) {
  struct DiskObject *dobj;
  BPTR old_dir;
  const char *mode;
  const char *scan_type;
  int result;

  char *scan_argv[7];
  char *patch_argv[4];

  if (wbs == NULL || wbs->sm_NumArgs < 1 || wbs->sm_ArgList == NULL)
    return RETURN_ERROR;

  IconBase = OpenLibrary("icon.library", 0);
  if (IconBase == NULL)
    return RETURN_FAIL;

  old_dir = CurrentDir(wbs->sm_ArgList[0].wa_Lock);
  dobj = GetDiskObject((STRPTR)wbs->sm_ArgList[0].wa_Name);
  CurrentDir(old_dir);

  if (dobj == NULL) {
    CloseLibrary(IconBase);
    return RETURN_FAIL;
  }

  mode = tooltype_value(dobj, "MODE", "SCAN");
  if (text_equals_ci(mode, "PATCH")) {
    patch_argv[0] = "fatso-mount";
    patch_argv[1] =
        (char *)tooltype_value(dobj, "HANDLER", DEFAULT_HANDLER_PATH);
    patch_argv[2] = (char *)tooltype_value(dobj, "DOSTYPE", "0x4654534f");
    patch_argv[3] = (char *)tooltype_value(dobj, "TARGET", "ALL");
    result = run_patch(4, patch_argv);
  } else if (text_equals_ci(mode, "SCAN") || text_equals_ci(mode, "RDB")) {
    int rdb_mode;

    scan_type = tooltype_value(dobj, "TYPE", "MBR");
    if (!text_equals_ci(mode, "RDB") && !text_equals_ci(scan_type, "MBR") &&
        !text_equals_ci(scan_type, "RDB")) {
      printf("invalid fatso-mount TYPE '%s'; expected MBR or RDB\n", scan_type);
      result = RETURN_ERROR;
    } else {
      rdb_mode =
          text_equals_ci(mode, "RDB") || text_equals_ci(scan_type, "RDB");
      g_scan_handler_path =
          tooltype_value(dobj, "HANDLER", DEFAULT_HANDLER_PATH);
      scan_argv[0] = "fatso-mount";
      scan_argv[1] = rdb_mode ? "rdb" : "scan";
      scan_argv[2] = (char *)tooltype_value(dobj, "DEVICE", "uaehf.device");
      scan_argv[3] = (char *)tooltype_value(dobj, "UNIT", "ALL");
      scan_argv[4] = (char *)tooltype_value(dobj, "SECTORS", "0");
      scan_argv[5] = (char *)tooltype_value(dobj, "FLAGS", "0");
      scan_argv[6] = (char *)tooltype_value(dobj, "PREFIX", DEFAULT_PREFIX);
      result = rdb_mode ? fatso_mount_rdb(vol, 7, scan_argv)
                        : run_scan(vol, 7, scan_argv);
    }
  } else {
    printf("invalid fatso-mount MODE '%s'; expected SCAN or PATCH\n", mode);
    result = RETURN_ERROR;
  }

  FreeDiskObject(dobj);
  CloseLibrary(IconBase);
  return result;
}

static int run_scan_command(struct FatsoVolume *vol, int argc, char **argv) {
  char *normalized[7];
  int normalized_argc;
  int i;

  if (argc >= 3 &&
      (text_equals_ci(argv[2], "mbr") || text_equals_ci(argv[2], "rdb"))) {
    if (argc < 4 || argc > 8) {
      usage();
      return RETURN_ERROR;
    }
    normalized[0] = argv[0];
    normalized[1] = text_equals_ci(argv[2], "rdb") ? "rdb" : "scan";
    for (i = 3; i < argc; i++)
      normalized[i - 1] = argv[i];
    normalized_argc = argc - 1;
    return text_equals_ci(argv[2], "rdb")
               ? fatso_mount_rdb(vol, normalized_argc, normalized)
               : run_scan(vol, normalized_argc, normalized);
  }

  printf("warning: 'fatso-mount scan <device>' is deprecated; use "
         "'fatso-mount scan mbr <device>'\n");
  return run_scan(vol, argc, argv);
}

static int run_main(struct FatsoVolume *vol, int argc, char **argv) {
  if (argc == 0)
    return run_workbench(vol, (struct WBStartup *)argv);

  if (argc > 1 &&
      (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0)) {
    printf("%s\n", fatso_mount_version_string + 6);
    return RETURN_OK;
  }

  if (argc > 1 && strcmp(argv[1], "scan") == 0)
    return run_scan_command(vol, argc, argv);
  if (argc > 1 && strcmp(argv[1], "rdb") == 0) {
    printf("warning: 'fatso-mount rdb' is deprecated; use "
           "'fatso-mount scan rdb'\n");
    return fatso_mount_rdb(vol, argc, argv);
  }
  if (argc > 1 && strcmp(argv[1], "icon-cleanup") == 0)
    return run_icon_cleanup(argc, argv);

  return run_patch(argc, argv);
}

int main(int argc, char **argv) {
  struct FatsoVolume *vol;
  int result;

  vol = AllocMem(sizeof(*vol), MEMF_PUBLIC | MEMF_CLEAR);
  if (vol == NULL) {
    return RETURN_FAIL;
  }
  if (!fatso_bind_task_volume(vol)) {
    FreeMem(vol, sizeof(*vol));
    return RETURN_FAIL;
  }
  result = run_main(vol, argc, argv);
  fatso_unbind_task_volume();
  FreeMem(vol, sizeof(*vol));
  return result;
}
