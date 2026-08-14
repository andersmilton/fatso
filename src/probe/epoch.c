/*
 * fatso - removable-media epoch regression probe.
 * SPDX-License-Identifier: MIT
 */

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>

#include <string.h>

static struct FileLock *public_lock(BPTR lock) {
  return lock != 0 ? (struct FileLock *)BADDR(lock) : NULL;
}

static LONG force_reidentify(struct MsgPort *task) {
  LONG result;
  LONG error;

  result = DoPkt(task, ACTION_DISK_CHANGE, 0, 0, 0, 0, 0);
  error = IoErr();
  printf("ACTION_DISK_CHANGE result=%ld IoErr=%ld\n", result, error);
  return result != 0 ? 0 : error;
}

static int wait_for_signal(const char *path) {
  BPTR lock;
  ULONG ticks;

  for (ticks = 0; ticks < 6000; ticks++) {
    lock = Lock((STRPTR)path, ACCESS_READ);
    if (lock != 0) {
      UnLock(lock);
      return 1;
    }
    Delay(1);
  }
  printf("FAIL timed out waiting for %s\n", path);
  return 0;
}

static int volume_node_is_listed(struct DosList *wanted) {
  struct DosList *list;
  struct DosList *entry;
  int found = 0;

  list = LockDosList(LDF_VOLUMES | LDF_READ);
  if (list == NULL)
    return -1;
  for (entry = NextDosEntry(list, LDF_VOLUMES); entry != NULL;
       entry = NextDosEntry(entry, LDF_VOLUMES)) {
    if (entry == wanted) {
      found = 1;
      break;
    }
  }
  UnLockDosList(LDF_VOLUMES | LDF_READ);
  return found;
}

static struct DosList *current_volume_for_task(struct MsgPort *task,
                                               struct DosList *exclude) {
  struct DosList *list;
  struct DosList *entry;
  struct DosList *found = NULL;

  list = LockDosList(LDF_VOLUMES | LDF_READ);
  if (list == NULL)
    return NULL;
  for (entry = NextDosEntry(list, LDF_VOLUMES); entry != NULL;
       entry = NextDosEntry(entry, LDF_VOLUMES)) {
    if (entry != exclude && entry->dol_Task == task) {
      found = entry;
      break;
    }
  }
  UnLockDosList(LDF_VOLUMES | LDF_READ);
  return found;
}

int main(int argc, char **argv) {
  const char *volume;
  const char *eject_signal;
  const char *insert_signal;
  char path[256];
  char new_path[256];
  struct FileLock *public;
  struct DosList *async_node;
  struct MsgPort *task;
  struct FileHandle *fh;
  struct Process *process;
  APTR old_window;
  BPTR new_fh;
  BPTR old_lock;
  BPTR old_volume;
  BPTR new_lock;
  BPTR repeated_lock;
  BPTR new_volume;
  char byte;
  LONG result;
  LONG error;
  int automatic;
  int async_mode;
  int direct_swap;
  int failed = 0;

  process = (struct Process *)FindTask(NULL);
  old_window = process != NULL ? process->pr_WindowPtr : NULL;
  if (process != NULL)
    process->pr_WindowPtr = (APTR)-1;

  if (argc > 1 &&
      (strcmp(argv[1], "reidentify") == 0 || strcmp(argv[1], "inhibit") == 0 ||
       strcmp(argv[1], "die") == 0)) {
    const char *command = argv[1];

    volume = argc > 2 ? argv[2] : "FAT0:";
    task = DeviceProc((STRPTR)volume);
    if (task == NULL) {
      printf("DeviceProc(%s) failed IoErr=%ld\n", volume, IoErr());
      if (process != NULL)
        process->pr_WindowPtr = old_window;
      return RETURN_FAIL;
    }
    if (strcmp(command, "reidentify") == 0) {
      error = force_reidentify(task);
    } else {
      LONG argument = strcmp(command, "inhibit") == 0 &&
                              !(argc > 3 && strcmp(argv[3], "off") == 0)
                          ? DOSTRUE
                          : DOSFALSE;
      result =
          DoPkt(task, strcmp(command, "die") == 0 ? ACTION_DIE : ACTION_INHIBIT,
                argument, 0, 0, 0, 0);
      error = result != 0 ? 0 : IoErr();
      printf("ACTION_%s result=%ld IoErr=%ld\n",
             strcmp(command, "die") == 0 ? "DIE" : "INHIBIT", result, error);
    }
    if (process != NULL)
      process->pr_WindowPtr = old_window;
    return error == 0 ? RETURN_OK : RETURN_FAIL;
  }

  async_mode = argc > 1 && strcmp(argv[1], "async") == 0;
  direct_swap = argc > 1 && strcmp(argv[1], "auto-direct") == 0;
  automatic =
      async_mode || direct_swap || (argc > 1 && strcmp(argv[1], "auto") == 0);
  if (automatic) {
    volume = argc > 2 ? argv[2] : "FAT0:";
    eject_signal = argc > 3 ? argv[3] : "Share:fatso/build/epoch-eject.go";
    insert_signal = argc > 4 ? argv[4] : "Share:fatso/build/epoch-insert.go";
  } else {
    volume = argc > 1 ? argv[1] : "FAT0:";
    eject_signal = argc > 2 ? argv[2] : "Share:fatso/build/epoch-eject.go";
    insert_signal = argc > 3 ? argv[3] : "Share:fatso/build/epoch-insert.go";
  }
  snprintf(path, sizeof(path), "%sEPOCH-A.TXT", volume);
  fh = (struct FileHandle *)BADDR(Open((STRPTR)path, MODE_NEWFILE));
  if (fh == NULL) {
    printf("FAIL create %s IoErr=%ld\n", path, IoErr());
    if (process != NULL)
      process->pr_WindowPtr = old_window;
    return RETURN_FAIL;
  }
  Write(MKBADDR(fh), "A", 1);
  Close(MKBADDR(fh));

  old_lock = Lock((STRPTR)path, ACCESS_READ);
  fh = (struct FileHandle *)BADDR(Open((STRPTR)path, MODE_OLDFILE));
  public = public_lock(old_lock);
  if (old_lock == 0 || fh == NULL || public == NULL) {
    printf("FAIL open old objects lock=%lx fh=%lx IoErr=%ld\n", (ULONG)old_lock,
           (ULONG)fh, IoErr());
    if (old_lock != 0)
      UnLock(old_lock);
    if (fh != NULL)
      Close(MKBADDR(fh));
    if (process != NULL)
      process->pr_WindowPtr = old_window;
    return RETURN_FAIL;
  }
  task = public->fl_Task;
  old_volume = public->fl_Volume;
  printf("EPOCH READY old_lock=%lx old_file=%lx old_volume=%lx\n",
         (ULONG)old_lock, (ULONG)fh, (ULONG)old_volume);
  fflush(stdout);

  if (!wait_for_signal(eject_signal)) {
    Close(MKBADDR(fh));
    UnLock(old_lock);
    if (process != NULL)
      process->pr_WindowPtr = old_window;
    return RETURN_FAIL;
  }
  if (!automatic) {
    result = Read(MKBADDR(fh), &byte, 1);
    error = IoErr();
    printf("old read after eject result=%ld IoErr=%ld\n", result, error);
    if (result >= 0)
      failed++;
  }

  if (async_mode) {
    async_node = (struct DosList *)BADDR(old_volume);
    result = volume_node_is_listed(async_node);
    printf("async retired old listed=%ld task=%lx\n", result,
           (ULONG)async_node->dol_Task);
    if (result != 1 || async_node->dol_Task != NULL)
      failed++;
  } else if (automatic && !direct_swap) {
    new_lock = Lock((STRPTR)volume, ACCESS_READ);
    error = IoErr();
    printf("lazy empty lock=%lx IoErr=%ld\n", (ULONG)new_lock, error);
    if (new_lock != 0 ||
        (error != ERROR_NO_DISK && error != ERROR_DISK_NOT_VALIDATED))
      failed++;
    if (new_lock != 0)
      UnLock(new_lock);

    new_lock = Lock((STRPTR)volume, ACCESS_READ);
    error = IoErr();
    printf("repeated lazy empty lock=%lx IoErr=%ld\n", (ULONG)new_lock, error);
    if (new_lock != 0 ||
        (error != ERROR_NO_DISK && error != ERROR_DISK_NOT_VALIDATED))
      failed++;
    if (new_lock != 0)
      UnLock(new_lock);
  } else if (!automatic) {
    error = force_reidentify(task);
    if (error != ERROR_NO_DISK && error != ERROR_DISK_NOT_VALIDATED) {
      printf("FAIL removal reidentify error=%ld\n", error);
      failed++;
    }
    error = force_reidentify(task);
    if (error != ERROR_NO_DISK && error != ERROR_DISK_NOT_VALIDATED) {
      printf("FAIL repeated empty reidentify error=%ld\n", error);
      failed++;
    }
  }

  printf("EPOCH INSERT NEXT\n");
  fflush(stdout);
  if (!wait_for_signal(insert_signal)) {
    Close(MKBADDR(fh));
    UnLock(old_lock);
    if (process != NULL)
      process->pr_WindowPtr = old_window;
    return RETURN_FAIL;
  }

  if (!automatic) {
    error = force_reidentify(task);
    if (error != 0) {
      printf("FAIL insertion reidentify error=%ld\n", error);
      failed++;
    }
  } else if (async_mode) {
    async_node =
        current_volume_for_task(task, (struct DosList *)BADDR(old_volume));
    printf("async replacement node=%lx\n", (ULONG)async_node);
    if (async_node == NULL)
      failed++;
  }

  new_lock = Lock((STRPTR)volume, ACCESS_READ);
  public = public_lock(new_lock);
  new_volume = public != NULL ? public->fl_Volume : 0;
  printf("new root lock=%lx volume=%lx IoErr=%ld\n", (ULONG)new_lock,
         (ULONG)new_volume, IoErr());
  if (new_lock == 0 || new_volume == 0 || new_volume == old_volume)
    failed++;

  if (automatic) {
    result = Read(MKBADDR(fh), &byte, 1);
    error = IoErr();
    printf("old read after lazy replacement result=%ld IoErr=%ld\n", result,
           error);
    if (result >= 0)
      failed++;

    repeated_lock = Lock((STRPTR)volume, ACCESS_READ);
    public = public_lock(repeated_lock);
    if (public == NULL || public->fl_Volume != new_volume) {
      printf("FAIL repeated lazy access changed current epoch\n");
      failed++;
    }
    if (repeated_lock != 0)
      UnLock(repeated_lock);
  } else {
    error = force_reidentify(task);
    public = public_lock(new_lock);
    if (error != 0 || public == NULL || public->fl_Volume != new_volume) {
      printf("FAIL repeated inserted reidentify changed current epoch\n");
      failed++;
    }
  }

  result = DoPkt(task, ACTION_COPY_DIR, (LONG)old_lock, 0, 0, 0, 0);
  error = IoErr();
  printf("stale copy-dir result=%ld IoErr=%ld\n", result, error);
  if (result != 0 || error != ERROR_INVALID_LOCK)
    failed++;

  {
    static struct InfoData stale_info;
    result = DoPkt(task, ACTION_INFO, (LONG)old_lock,
                   (LONG)MKBADDR(&stale_info), 0, 0, 0);
    error = IoErr();
    printf("stale info result=%ld IoErr=%ld\n", result, error);
    if (result != 0 || error != ERROR_INVALID_LOCK)
      failed++;
  }

  snprintf(new_path, sizeof(new_path), "%sEPOCH-B.TXT", volume);
  new_fh = Open((STRPTR)new_path, MODE_NEWFILE);
  if (new_fh == 0 || Write(new_fh, "B", 1) != 1) {
    printf("FAIL create replacement file IoErr=%ld\n", IoErr());
    failed++;
  }

  if (volume_node_is_listed((struct DosList *)BADDR(old_volume)) != 1) {
    printf("FAIL retired volume missing before stale release\n");
    failed++;
  }
  if (!Close(MKBADDR(fh))) {
    printf("FAIL stale file close IoErr=%ld\n", IoErr());
    failed++;
  }
  if (new_fh != 0 && Write(new_fh, "C", 1) != 1) {
    printf("FAIL replacement write after stale close IoErr=%ld\n", IoErr());
    failed++;
  }
  if (volume_node_is_listed((struct DosList *)BADDR(old_volume)) != 1) {
    printf("FAIL retired volume removed while stale lock remains\n");
    failed++;
  }

  UnLock(old_lock);
  if (new_fh != 0 && Write(new_fh, "D", 1) != 1) {
    printf("FAIL replacement write after stale unlock IoErr=%ld\n", IoErr());
    failed++;
  }
  if (volume_node_is_listed((struct DosList *)BADDR(old_volume)) != 0) {
    printf("FAIL retired volume remains after final stale release\n");
    failed++;
  }

  if (new_fh != 0 && !Close(new_fh)) {
    printf("FAIL close replacement file IoErr=%ld\n", IoErr());
    failed++;
  }
  if (new_lock != 0)
    UnLock(new_lock);
  if (process != NULL)
    process->pr_WindowPtr = old_window;

  printf("EPOCH TEST %s failures=%d\n", failed == 0 ? "PASSED" : "FAILED",
         failed);
  return failed == 0 ? RETURN_OK : RETURN_FAIL;
}
