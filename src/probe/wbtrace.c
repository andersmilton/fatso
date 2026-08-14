/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/exall.h>
#include <dos/filehandler.h>
#include <exec/types.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#define BUF_SIZE 256
#define EXALL_BUF_SIZE 4096

static const char *base_path = "FAT0:";

static void identity_usage(void) {
  printf("usage:\n");
  printf("  fatso-probe wbtrace <volume:>\n");
  printf("  fatso-probe wbtrace identity <device:>\n");
}

static void join_path(char *dst, const char *base, const char *name) {
  ULONG len;

  strcpy(dst, base);
  len = strlen(dst);
  if (len > 0 && dst[len - 1] != ':' && dst[len - 1] != '/') {
    strcat(dst, "/");
  }
  strcat(dst, name);
}

static const char *bstr_name(BPTR bstr) {
  static char buf[128];
  UBYTE *s;
  UBYTE len;

  if (bstr == 0) {
    return "(none)";
  }
  s = (UBYTE *)BADDR(bstr);
  if (s == NULL) {
    return "(bad)";
  }
  len = s[0];
  if (len >= sizeof(buf)) {
    len = sizeof(buf) - 1;
  }
  memcpy(buf, &s[1], len);
  buf[len] = '\0';
  return buf;
}

static void print_datestamp(const char *label, const struct DateStamp *ds) {
  printf("%s days=%ld mins=%ld ticks=%ld\n", label, ds->ds_Days, ds->ds_Minute,
         ds->ds_Tick);
}

static void print_volume_identity(const char *label, BPTR volume_bptr) {
  struct DosList *volume;

  printf("%s bptr=%lx", label, (ULONG)volume_bptr);
  if (volume_bptr == 0) {
    printf(" (none)\n");
    return;
  }
  volume = (struct DosList *)BADDR(volume_bptr);
  printf(" addr=%lx", (ULONG)volume);
  if (volume == NULL || TypeOfMem(volume) == 0) {
    printf(" (invalid)\n");
    return;
  }
  printf(" type=%ld name=%s task=%lx lock=%lx locklist=%lx disktype=%08lx\n",
         volume->dol_Type, bstr_name(volume->dol_Name), (ULONG)volume->dol_Task,
         (ULONG)volume->dol_Lock,
         (ULONG)volume->dol_misc.dol_volume.dol_LockList,
         (ULONG)volume->dol_misc.dol_volume.dol_DiskType);
  print_datestamp("  volume-date", &volume->dol_misc.dol_volume.dol_VolumeDate);
}

static void print_identity_info(const char *label, const struct InfoData *info,
                                LONG packet_result, LONG packet_error) {
  printf("%s result=%ld IoErr=%ld unit=%ld state=%ld blocks=%ld used=%ld "
         "bsize=%ld type=%08lx vnode=%lx inuse=%ld\n",
         label, packet_result, packet_error, info->id_UnitNumber,
         info->id_DiskState, info->id_NumBlocks, info->id_NumBlocksUsed,
         info->id_BytesPerBlock, (ULONG)info->id_DiskType,
         (ULONG)info->id_VolumeNode, info->id_InUse);
  print_volume_identity("  returned-volume", info->id_VolumeNode);
}

static int run_identity_trace(const char *device_path) {
  char device_name[128];
  ULONG len;
  struct DosList *list;
  struct DeviceNode *device;
  struct MsgPort *task;
  struct InfoData *disk_info;
  struct InfoData *lock_info;
  BPTR current_volume;
  BPTR root;
  BPTR root_volume = 0;
  struct FileLock *root_lock;
  LONG disk_result;
  LONG disk_error;
  LONG lock_result = DOSFALSE;
  LONG lock_error = 0;
  LONG current_error;
  LONG action_disk_type;
  LONG action_disk_type_error;
  struct Process *process;
  APTR old_window;
  int identity_matches;

  if (device_path == NULL || device_path[0] == '\0') {
    identity_usage();
    return RETURN_ERROR;
  }
  strncpy(device_name, device_path, sizeof(device_name) - 1);
  device_name[sizeof(device_name) - 1] = '\0';
  len = strlen(device_name);
  if (len != 0 && device_name[len - 1] == ':')
    device_name[len - 1] = '\0';

  list = LockDosList(LDF_DEVICES | LDF_READ);
  if (list == NULL) {
    printf("identity: LockDosList failed IoErr=%ld\n", IoErr());
    return RETURN_FAIL;
  }
  list = FindDosEntry(list, (STRPTR)device_name, LDF_DEVICES);
  if (list == NULL) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    printf("identity: device '%s' not found\n", device_name);
    return RETURN_FAIL;
  }
  device = (struct DeviceNode *)list;
  task = device->dn_Task;
  printf("identity device=%s: node=%lx task=%lx lock=%lx seglist=%lx "
         "startup=%lx\n",
         device_name, (ULONG)device, (ULONG)task, (ULONG)device->dn_Lock,
         (ULONG)device->dn_SegList, (ULONG)device->dn_Startup);
  UnLockDosList(LDF_DEVICES | LDF_READ);

  if (task == NULL) {
    printf("identity: device has no running handler task\n");
    return RETURN_FAIL;
  }

  disk_info =
      (struct InfoData *)AllocVec(sizeof(*disk_info), MEMF_PUBLIC | MEMF_CLEAR);
  lock_info =
      (struct InfoData *)AllocVec(sizeof(*lock_info), MEMF_PUBLIC | MEMF_CLEAR);
  if (disk_info == NULL || lock_info == NULL) {
    if (disk_info != NULL)
      FreeVec(disk_info);
    if (lock_info != NULL)
      FreeVec(lock_info);
    printf("identity: could not allocate InfoData buffers\n");
    return RETURN_FAIL;
  }

  process = (struct Process *)FindTask(NULL);
  old_window = process != NULL ? process->pr_WindowPtr : NULL;
  if (process != NULL)
    process->pr_WindowPtr = (APTR)-1;

  disk_result =
      DoPkt(task, ACTION_DISK_INFO, (LONG)MKBADDR(disk_info), 0, 0, 0, 0);
  disk_error = IoErr();
  print_identity_info("ACTION_DISK_INFO", disk_info, disk_result, disk_error);

  action_disk_type = DoPkt(task, ACTION_DISK_TYPE, 0, 0, 0, 0, 0);
  action_disk_type_error = IoErr();
  printf("ACTION_DISK_TYPE result=%08lx IoErr=%ld\n", (ULONG)action_disk_type,
         action_disk_type_error);

  current_volume = DoPkt(task, ACTION_CURRENT_VOLUME, 0, 0, 0, 0, 0);
  current_error = IoErr();
  printf("ACTION_CURRENT_VOLUME result=%lx IoErr=%ld\n", (ULONG)current_volume,
         current_error);
  print_volume_identity("  current-volume", current_volume);

  root = Lock((STRPTR)device_path, ACCESS_READ);
  if (root == 0) {
    printf("Lock(%s) failed IoErr=%ld\n", device_path, IoErr());
  } else {
    root_lock = (struct FileLock *)BADDR(root);
    if (root_lock == NULL || TypeOfMem(root_lock) == 0) {
      printf("root lock=%lx is invalid\n", (ULONG)root);
    } else {
      root_volume = root_lock->fl_Volume;
      printf("root lock=%lx key=%ld access=%ld task=%lx volume=%lx\n",
             (ULONG)root, root_lock->fl_Key, root_lock->fl_Access,
             (ULONG)root_lock->fl_Task, (ULONG)root_volume);
      print_volume_identity("  lock-volume", root_volume);

      lock_result = DoPkt(root_lock->fl_Task, ACTION_INFO, (LONG)root,
                          (LONG)MKBADDR(lock_info), 0, 0, 0);
      lock_error = IoErr();
      print_identity_info("ACTION_INFO", lock_info, lock_result, lock_error);
    }
    UnLock(root);
  }

  if (process != NULL)
    process->pr_WindowPtr = old_window;

  printf("IDENTITY compare disk-info=%lx current=%lx root-lock=%lx "
         "action-info=%lx\n",
         (ULONG)disk_info->id_VolumeNode, (ULONG)current_volume,
         (ULONG)root_volume, (ULONG)lock_info->id_VolumeNode);
  identity_matches = disk_result != DOSFALSE && current_volume != 0 &&
                     root_volume != 0 && lock_result != DOSFALSE &&
                     disk_info->id_VolumeNode == current_volume &&
                     disk_info->id_VolumeNode == root_volume &&
                     disk_info->id_VolumeNode == lock_info->id_VolumeNode;
  if (identity_matches) {
    printf("IDENTITY MATCH: all volume pointers agree\n");
  } else {
    printf("IDENTITY MISMATCH: compare this output with a known-good "
           "filesystem\n");
  }

  FreeVec(lock_info);
  FreeVec(disk_info);
  return identity_matches ? RETURN_OK : RETURN_WARN;
}

static void print_info(const char *label, const char *path) {
  BPTR lock;
  struct InfoData *info;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("%s Info lock failed path=%s IoErr=%ld\n", label, path, IoErr());
    return;
  }

  info = (struct InfoData *)AllocVec(sizeof(*info), MEMF_PUBLIC | MEMF_CLEAR);
  if (info == NULL) {
    printf("%s AllocDosObject(DOS_INFODATA) failed\n", label);
    UnLock(lock);
    return;
  }

  if (Info(lock, info)) {
    printf("%s Info unit=%ld state=%ld blocks=%ld used=%ld bsize=%ld "
           "type=%08lx vnode=%lx inuse=%ld\n",
           label, info->id_UnitNumber, info->id_DiskState, info->id_NumBlocks,
           info->id_NumBlocksUsed, info->id_BytesPerBlock,
           (ULONG)info->id_DiskType, (ULONG)info->id_VolumeNode,
           info->id_InUse);
    if (info->id_VolumeNode != 0) {
      struct DosList *dl = (struct DosList *)BADDR(info->id_VolumeNode);
      if (dl != NULL) {
        printf(
            "%s Volume name=%s task=%lx lock=%lx disktype=%08lx locklist=%lx\n",
            label, bstr_name(dl->dol_Name), (ULONG)dl->dol_Task,
            (ULONG)dl->dol_Lock, (ULONG)dl->dol_misc.dol_volume.dol_DiskType,
            (ULONG)dl->dol_misc.dol_volume.dol_LockList);
        print_datestamp(label, &dl->dol_misc.dol_volume.dol_VolumeDate);
      }
    }
  } else {
    printf("%s Info failed IoErr=%ld\n", label, IoErr());
  }

  FreeVec(info);
  UnLock(lock);
}

static const char *fib_name_text(const char *fib_name, char *buf,
                                 ULONG buf_size) {
  UBYTE len;
  ULONG c_len;

  if (buf_size == 0) {
    return fib_name;
  }
  buf[0] = '\0';

  len = (UBYTE)fib_name[0];
  c_len = strlen(&fib_name[1]);
  if (len > 0 && len < 108 && c_len == len) {
    if (len >= buf_size) {
      len = buf_size - 1;
    }
    memcpy(buf, &fib_name[1], len);
    buf[len] = '\0';
    return buf;
  }

  strncpy(buf, fib_name, buf_size - 1);
  buf[buf_size - 1] = '\0';
  return buf;
}

static void print_lock_and_fib(const char *label, const char *path) {
  BPTR lock;
  struct FileLock *fl;
  struct FileInfoBlock *fib;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("%s Lock failed path=%s IoErr=%ld\n", label, path, IoErr());
    return;
  }

  fl = (struct FileLock *)BADDR(lock);
  if (fl != NULL) {
    printf("%s Lock path=%s bptr=%lx key=%ld access=%ld task=%lx volume=%lx\n",
           label, path, (ULONG)lock, fl->fl_Key, fl->fl_Access,
           (ULONG)fl->fl_Task, (ULONG)fl->fl_Volume);
  }

  fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
  if (fib == NULL) {
    printf("%s AllocDosObject(DOS_FIB) failed\n", label);
    UnLock(lock);
    return;
  }

  if (Examine(lock, fib)) {
    char namebuf[128];
    const char *name =
        fib_name_text(fib->fib_FileName, namebuf, sizeof(namebuf));
    printf("%s FIB name=%s entry=%ld direntry=%ld diskkey=%ld size=%ld "
           "blocks=%ld prot=%lx\n",
           label, name, fib->fib_EntryType, fib->fib_DirEntryType,
           fib->fib_DiskKey, fib->fib_Size, fib->fib_NumBlocks,
           (ULONG)fib->fib_Protection);
    print_datestamp(label, &fib->fib_Date);
  } else {
    printf("%s Examine failed IoErr=%ld\n", label, IoErr());
  }

  FreeDosObject(DOS_FIB, fib);
  UnLock(lock);
}

static LONG direct_same_lock(BPTR lock1, BPTR lock2) {
  struct FileLock *fl;

  if (lock1 == 0) {
    return LOCK_DIFFERENT;
  }
  fl = (struct FileLock *)BADDR(lock1);
  if (fl == NULL || fl->fl_Task == NULL) {
    return LOCK_DIFFERENT;
  }
  return DoPkt(fl->fl_Task, ACTION_SAME_LOCK, (LONG)lock1, (LONG)lock2, 0, 0,
               0);
}

static void print_same_lock(const char *label, const char *a, const char *b) {
  BPTR la;
  BPTR lb;
  LONG same;
  LONG direct;

  la = Lock((STRPTR)a, ACCESS_READ);
  lb = Lock((STRPTR)b, ACCESS_READ);
  if (la == 0 || lb == 0) {
    printf("%s SameLock setup failed la=%lx lb=%lx IoErr=%ld\n", label,
           (ULONG)la, (ULONG)lb, IoErr());
  } else {
    struct FileLock *fa = (struct FileLock *)BADDR(la);
    struct FileLock *fb = (struct FileLock *)BADDR(lb);
    same = SameLock(la, lb);
    direct = direct_same_lock(la, lb);
    printf("%s SameLock %s vs %s public=%ld direct=%ld IoErr=%ld\n", label, a,
           b, same, direct, IoErr());
    if (fa != NULL && fb != NULL) {
      printf("%s SameLock locks la=%lx akey=%ld atask=%lx avol=%lx lb=%lx "
             "bkey=%ld btask=%lx bvol=%lx\n",
             label, (ULONG)la, fa->fl_Key, (ULONG)fa->fl_Task,
             (ULONG)fa->fl_Volume, (ULONG)lb, fb->fl_Key, (ULONG)fb->fl_Task,
             (ULONG)fb->fl_Volume);
    }
  }
  if (la != 0) {
    UnLock(la);
  }
  if (lb != 0) {
    UnLock(lb);
  }
}

static void print_exall(const char *label, const char *path) {
  BPTR lock;
  struct ExAllControl *eac;
  APTR buf;
  LONG more;
  ULONG total = 0;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("%s ExAll lock failed path=%s IoErr=%ld\n", label, path, IoErr());
    return;
  }

  eac = (struct ExAllControl *)AllocDosObject(DOS_EXALLCONTROL, NULL);
  buf = AllocVec(EXALL_BUF_SIZE, MEMF_CLEAR);
  if (eac == NULL || buf == NULL) {
    printf("%s ExAll alloc failed\n", label);
    if (buf != NULL) {
      FreeVec(buf);
    }
    if (eac != NULL) {
      FreeDosObject(DOS_EXALLCONTROL, eac);
    }
    UnLock(lock);
    return;
  }

  eac->eac_LastKey = 0;
  do {
    struct ExAllData *ead;
    memset(buf, 0, EXALL_BUF_SIZE);
    more =
        ExAll(lock, (struct ExAllData *)buf, EXALL_BUF_SIZE, ED_COMMENT, eac);
    printf("%s ExAll more=%ld IoErr=%ld entries=%lu lastkey=%lu\n", label, more,
           IoErr(), eac->eac_Entries, eac->eac_LastKey);
    ead = (struct ExAllData *)buf;
    while (ead != NULL && total < 20 && eac->eac_Entries > 0) {
      printf(
          "%s ExAll entry name=%s type=%ld size=%lu prot=%lx days=%lu "
          "mins=%lu ticks=%lu comment=%s\n",
          label, ead->ed_Name != NULL ? (const char *)ead->ed_Name : "(null)",
          ead->ed_Type, ead->ed_Size, ead->ed_Prot, ead->ed_Days, ead->ed_Mins,
          ead->ed_Ticks,
          ead->ed_Comment != NULL ? (const char *)ead->ed_Comment : "(null)");
      total++;
      ead = ead->ed_Next;
    }
  } while (more);

  FreeVec(buf);
  FreeDosObject(DOS_EXALLCONTROL, eac);
  UnLock(lock);
}

static int write_small_file(const char *path) {
  BPTR fh;
  char data[64];
  LONG written;

  memset(data, 0x42, sizeof(data));
  fh = Open((STRPTR)path, MODE_NEWFILE);
  if (fh == 0) {
    printf("Open new file failed %s IoErr=%ld\n", path, IoErr());
    return 0;
  }
  written = Write(fh, data, sizeof(data));
  Close(fh);
  printf("Write file %s written=%ld IoErr=%ld\n", path, written, IoErr());
  return written == sizeof(data);
}

static void cleanup(const char *dir, const char *info) {
  DeleteFile((STRPTR)info);
  DeleteFile((STRPTR)dir);
}

static void run_trace(void) {
  char old_dir[BUF_SIZE];
  char old_info[BUF_SIZE];
  char new_dir[BUF_SIZE];
  char new_info[BUF_SIZE];
  BPTR lock;

  join_path(old_dir, base_path, "FATSO_WBTRACE");
  join_path(old_info, base_path, "FATSO_WBTRACE.info");
  join_path(new_dir, base_path, "FATSO_WBTRACE_RENAMED");
  join_path(new_info, base_path, "FATSO_WBTRACE_RENAMED.info");

  printf("fatso-probe wbtrace target=%s\n", base_path);
  printf("LOCK constants same=%ld same-volume=%ld different=%ld\n",
         (LONG)LOCK_SAME, (LONG)LOCK_SAME_VOLUME, (LONG)LOCK_DIFFERENT);
  printf("paths old_dir=%s old_info=%s new_dir=%s new_info=%s\n", old_dir,
         old_info, new_dir, new_info);

  cleanup(new_dir, new_info);
  cleanup(old_dir, old_info);

  print_info("initial", base_path);
  print_lock_and_fib("initial-parent", base_path);
  print_same_lock("initial root-vs-root", base_path, base_path);
  print_exall("initial-parent", base_path);

  lock = CreateDir((STRPTR)old_dir);
  printf("CreateDir %s lock=%lx IoErr=%ld\n", old_dir, (ULONG)lock, IoErr());
  if (lock != 0) {
    UnLock(lock);
  }
  print_lock_and_fib("after-create-parent", base_path);
  print_lock_and_fib("after-create-dir", old_dir);
  print_same_lock("after-create root-vs-dir", base_path, old_dir);
  print_exall("after-create-parent", base_path);

  write_small_file(old_info);
  print_lock_and_fib("after-info-parent", base_path);
  print_lock_and_fib("after-info-file", old_info);
  print_same_lock("after-info info-vs-info", old_info, old_info);
  print_exall("after-info-parent", base_path);

  {
    LONG result;
    LONG ioerr;

    result = Rename((STRPTR)old_dir, (STRPTR)new_dir);
    ioerr = IoErr();
    printf("Rename dir %s -> %s result=%ld IoErr=%ld\n", old_dir, new_dir,
           result, ioerr);

    result = Rename((STRPTR)old_info, (STRPTR)new_info);
    ioerr = IoErr();
    printf("Rename info %s -> %s result=%ld IoErr=%ld\n", old_info, new_info,
           result, ioerr);
  }
  print_lock_and_fib("after-rename-parent", base_path);
  print_lock_and_fib("after-rename-dir", new_dir);
  print_lock_and_fib("after-rename-info", new_info);
  print_same_lock("after-rename root-vs-root", base_path, base_path);
  print_same_lock("after-rename root-vs-dir", base_path, new_dir);
  print_exall("after-rename-parent", base_path);

  print_exall("before-delete-dir", new_dir);
  {
    LONG result;
    LONG ioerr;

    result = DeleteFile((STRPTR)new_dir);
    ioerr = IoErr();
    printf("Delete dir %s result=%ld IoErr=%ld\n", new_dir, result, ioerr);

    result = DeleteFile((STRPTR)new_info);
    ioerr = IoErr();
    printf("Delete info %s result=%ld IoErr=%ld\n", new_info, result, ioerr);
  }
  print_lock_and_fib("after-delete-parent", base_path);
  print_exall("after-delete-parent", base_path);
  print_info("final", base_path);
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "identity") == 0) {
    if (argc != 3) {
      identity_usage();
      return RETURN_ERROR;
    }
    return run_identity_trace(argv[2]);
  }
  if (argc > 2) {
    identity_usage();
    return RETURN_ERROR;
  }
  if (argc > 1) {
    base_path = argv[1];
  }
  run_trace();
  return RETURN_OK;
}
