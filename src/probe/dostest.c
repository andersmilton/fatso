/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/types.h>
#include <proto/dos.h>
#include <stdio.h>
#include <string.h>

#define DEFAULT_TEST_DIR "FAT0:FS_TEST"
#define BUF_SIZE 256

static char test_dir[BUF_SIZE] = DEFAULT_TEST_DIR;
static char persist_dir[BUF_SIZE] = DEFAULT_TEST_DIR "/PERSIST";
#define TEST_DIR test_dir
#define PERSIST_DIR persist_dir

static int failures = 0;

static void print_bytes(const char *s) {
  const unsigned char *p = (const unsigned char *)s;

  while (*p != '\0') {
    printf(" %02lx", (ULONG)*p++);
  }
}

static void report(int ok, const char *what) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok) {
    failures++;
  }
}

static void join_path(char *dst, const char *dir, const char *name) {
  strcpy(dst, dir);
  AddPart((STRPTR)dst, (STRPTR)name, BUF_SIZE);
}

static void set_test_dir(const char *dir) {
  if (dir == NULL || dir[0] == '\0') {
    dir = DEFAULT_TEST_DIR;
  }

  strncpy(test_dir, dir, sizeof(test_dir) - 1);
  test_dir[sizeof(test_dir) - 1] = '\0';
  join_path(persist_dir, test_dir, "PERSIST");
}

static void cleanup_file(const char *name) {
  char path[BUF_SIZE];

  join_path(path, TEST_DIR, name);
  DeleteFile((STRPTR)path);
}

static void cleanup_path(const char *path) { DeleteFile((STRPTR)path); }

static int ensure_test_dir(void) {
  BPTR lock;

  lock = Lock(TEST_DIR, ACCESS_READ);
  if (lock != 0) {
    UnLock(lock);
    return 1;
  }

  lock = CreateDir(TEST_DIR);
  if (lock == 0) {
    printf("FAIL CreateDir %s IoErr=%ld\n", TEST_DIR, IoErr());
    failures++;
    return 0;
  }

  UnLock(lock);
  return 1;
}

static int write_file(const char *path, const char *payload) {
  BPTR fh;
  LONG len;
  LONG wrote;

  fh = Open((STRPTR)path, MODE_NEWFILE);
  if (fh == 0) {
    printf("  Open NEW failed IoErr=%ld\n", IoErr());
    return 0;
  }

  len = (LONG)strlen(payload);
  wrote = Write(fh, (APTR)payload, len);
  Close(fh);

  if (wrote != len) {
    printf("  Write failed wrote=%ld expected=%ld IoErr=%ld\n", wrote, len,
           IoErr());
    return 0;
  }

  return 1;
}

static int read_file_bytes_equals(const char *path, const void *payload,
                                  LONG len) {
  BPTR fh;
  unsigned char buf[513];
  const unsigned char *expected = (const unsigned char *)payload;
  LONG total = 0;

  fh = Open((STRPTR)path, MODE_OLDFILE);
  if (fh == 0) {
    printf("  Open OLD failed IoErr=%ld\n", IoErr());
    return 0;
  }

  while (total < len) {
    LONG want = len - total;
    LONG got;

    if (want > (LONG)sizeof(buf)) {
      want = (LONG)sizeof(buf);
    }

    got = Read(fh, buf, want);
    if (got != want || memcmp(buf, expected + total, want) != 0) {
      printf("  Read mismatch at offset=%ld got=%ld expected=%ld IoErr=%ld\n",
             total, got, want, IoErr());
      Close(fh);
      return 0;
    }

    total += got;
  }

  if (Read(fh, buf, 1) != 0) {
    printf("  Read found trailing bytes after expected length %ld\n", len);
    Close(fh);
    return 0;
  }

  Close(fh);
  return 1;
}

static int read_file_equals(const char *path, const char *payload) {
  return read_file_bytes_equals(path, payload, (LONG)strlen(payload));
}

static int read_file_prefix_equals(const char *path, const char *payload) {
  BPTR fh;
  char buf[128];
  LONG len = (LONG)strlen(payload);
  LONG got;

  fh = Open((STRPTR)path, MODE_OLDFILE);
  if (fh == 0) {
    printf("  Open OLD prefix failed IoErr=%ld\n", IoErr());
    return 0;
  }

  memset(buf, 0, sizeof(buf));
  got = Read(fh, buf, len);
  Close(fh);

  if (got != len || memcmp(buf, payload, len) != 0) {
    printf("  Prefix read mismatch got=%ld expected=%ld IoErr=%ld\n", got, len,
           IoErr());
    return 0;
  }

  return 1;
}

static int fib_name_is_length_prefixed(const unsigned char *raw) {
  ULONG len = raw[0];
  ULONG i;

  if (len == 0 || len > 106 || raw[len + 1] != '\0') {
    return 0;
  }

  for (i = 1; i <= len; i++) {
    if (raw[i] == '\0') {
      return 0;
    }
  }

  return 1;
}

static int examine_date_matches(const char *path,
                                const struct DateStamp *expected) {
  BPTR lock;
  struct FileInfoBlock *fib;
  int ok = 0;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("  Lock for date failed IoErr=%ld\n", IoErr());
    return 0;
  }

  fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
  if (fib == NULL) {
    UnLock(lock);
    printf("  AllocDosObject(DOS_FIB) for date failed\n");
    return 0;
  }

  if (Examine(lock, fib)) {
    ok = fib->fib_Date.ds_Days == expected->ds_Days &&
         fib->fib_Date.ds_Minute == expected->ds_Minute &&
         fib->fib_Date.ds_Tick == expected->ds_Tick;
    if (!ok) {
      printf("  Date mismatch got days=%ld minute=%ld tick=%ld expected "
             "days=%ld minute=%ld tick=%ld\n",
             fib->fib_Date.ds_Days, fib->fib_Date.ds_Minute,
             fib->fib_Date.ds_Tick, expected->ds_Days, expected->ds_Minute,
             expected->ds_Tick);
    }
  } else {
    printf("  Examine for date failed IoErr=%ld\n", IoErr());
  }

  FreeDosObject(DOS_FIB, fib);
  UnLock(lock);
  return ok;
}

static int examine_size_matches(const char *path, LONG expected_size) {
  BPTR lock;
  struct FileInfoBlock *fib;
  int ok = 0;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("  Lock for size failed IoErr=%ld\n", IoErr());
    return 0;
  }

  fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
  if (fib == NULL) {
    UnLock(lock);
    printf("  AllocDosObject(DOS_FIB) for size failed\n");
    return 0;
  }

  if (Examine(lock, fib)) {
    ok = fib->fib_Size == expected_size;
    if (!ok) {
      printf("  Size mismatch got=%ld expected=%ld\n", fib->fib_Size,
             expected_size);
    }
  } else {
    printf("  Examine for size failed IoErr=%ld\n", IoErr());
  }

  FreeDosObject(DOS_FIB, fib);
  UnLock(lock);
  return ok;
}

static int examine_protection_has(const char *path, LONG set_mask,
                                  LONG clear_mask) {
  BPTR lock;
  struct FileInfoBlock *fib;
  int ok = 0;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("  Lock for protection failed IoErr=%ld\n", IoErr());
    return 0;
  }

  fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
  if (fib == NULL) {
    UnLock(lock);
    printf("  AllocDosObject(DOS_FIB) for protection failed\n");
    return 0;
  }

  if (Examine(lock, fib)) {
    ok = (fib->fib_Protection & set_mask) == set_mask &&
         (fib->fib_Protection & clear_mask) == 0;
    if (!ok) {
      printf(
          "  Protection mismatch got=%lx required-set=%lx required-clear=%lx\n",
          fib->fib_Protection, set_mask, clear_mask);
    }
  } else {
    printf("  Examine for protection failed IoErr=%ld\n", IoErr());
  }

  FreeDosObject(DOS_FIB, fib);
  UnLock(lock);
  return ok;
}

static int examine_name_matches(const char *path, const char *expected) {
  BPTR lock;
  struct FileInfoBlock *fib;
  int ok = 0;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("  Lock failed IoErr=%ld\n", IoErr());
    return 0;
  }

  fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
  if (fib == NULL) {
    UnLock(lock);
    printf("  AllocDosObject(DOS_FIB) failed\n");
    return 0;
  }

  if (Examine(lock, fib)) {
    const unsigned char *raw = (const unsigned char *)fib->fib_FileName;
    char name[112];
    ULONG len;

    /* fatso currently fills classic packet FIB names as length byte + text.
       Tolerate normal C-string FIBs too so this test remains useful if that
       changes later. */
    if (fib_name_is_length_prefixed(raw)) {
      len = raw[0];
      memcpy(name, &raw[1], len);
      name[len] = '\0';
    } else {
      strncpy(name, fib->fib_FileName, sizeof(name) - 1);
      name[sizeof(name) - 1] = '\0';
    }

    ok = strcmp(name, expected) == 0;
    if (!ok) {
      printf("  Examine name mismatch got '%s' expected '%s'\n", name,
             expected);
      printf("  got bytes:");
      print_bytes(name);
      printf(" expected bytes:");
      print_bytes(expected);
      printf("\n");
    }
  } else {
    printf("  Examine failed IoErr=%ld\n", IoErr());
  }

  FreeDosObject(DOS_FIB, fib);
  UnLock(lock);
  return ok;
}

static void test_file_roundtrip(const char *name) {
  char path[BUF_SIZE];
  const char *payload = "fatso write/encoding test\n";
  int ok;

  cleanup_file(name);
  join_path(path, TEST_DIR, name);

  printf("TEST create/read/delete '%s' bytes:", name);
  print_bytes(name);
  printf("\n");

  ok = write_file(path, payload);
  report(ok, "write");

  if (ok) {
    report(read_file_equals(path, payload), "read content");
    report(examine_name_matches(path, name), "examine display name");
  }

  report(DeleteFile((STRPTR)path) != 0, "delete");
}

static void test_rename_roundtrip(const char *old_name, const char *new_name) {
  char old_path[BUF_SIZE];
  char new_path[BUF_SIZE];
  const char *payload = "fatso rename test\n";
  int ok;

  cleanup_file(old_name);
  cleanup_file(new_name);
  join_path(old_path, TEST_DIR, old_name);
  join_path(new_path, TEST_DIR, new_name);

  printf("TEST rename '%s' -> '%s'\n", old_name, new_name);

  ok = write_file(old_path, payload);
  report(ok, "write source");
  if (!ok) {
    return;
  }

  ok = Rename((STRPTR)old_path, (STRPTR)new_path) != 0;
  if (!ok) {
    printf("  Rename failed IoErr=%ld\n", IoErr());
  }
  report(ok, "rename");

  if (ok) {
    report(read_file_equals(new_path, payload), "read renamed content");
    report(examine_name_matches(new_path, new_name), "examine renamed name");
  }

  report(DeleteFile((STRPTR)new_path) != 0, "delete renamed");
}

static int same_path_after_colon(const char *got, const char *expected) {
  const char *got_tail = strchr(got, ':');
  const char *expected_tail = strchr(expected, ':');

  if (got_tail == NULL || expected_tail == NULL) {
    return strcmp(got, expected) == 0;
  }

  return strcmp(got_tail + 1, expected_tail + 1) == 0;
}

static void test_name_from_lock_fh(void) {
  char path[BUF_SIZE];
  char lock_name[BUF_SIZE];
  char fh_name[BUF_SIZE];
  BPTR lock;
  BPTR fh;
  int ok;

  cleanup_file("namefrom.txt");
  join_path(path, TEST_DIR, "namefrom.txt");

  printf("TEST NameFromLock/NameFromFH\n");
  report(write_file(path, "name from test\n"), "write namefrom file");

  lock = Lock((STRPTR)path, ACCESS_READ);
  report(lock != 0, "lock for NameFromLock");
  if (lock != 0) {
    memset(lock_name, 0, sizeof(lock_name));
    ok = NameFromLock(lock, (STRPTR)lock_name, sizeof(lock_name)) != 0;
    if (!ok) {
      printf("  NameFromLock failed IoErr=%ld\n", IoErr());
    }
    report(ok, "NameFromLock");
    if (ok) {
      ok = same_path_after_colon(lock_name, path);
      report(ok, "NameFromLock path matches");
      if (!ok) {
        printf("  NameFromLock got '%s' expected path under '%s'\n", lock_name,
               path);
      }
    }
    UnLock(lock);
  }

  fh = Open((STRPTR)path, MODE_OLDFILE);
  report(fh != 0, "open for NameFromFH");
  if (fh != 0) {
    memset(fh_name, 0, sizeof(fh_name));
    ok = NameFromFH(fh, (STRPTR)fh_name, sizeof(fh_name)) != 0;
    if (!ok) {
      printf("  NameFromFH failed IoErr=%ld\n", IoErr());
    }
    report(ok, "NameFromFH");
    if (ok) {
      ok = same_path_after_colon(fh_name, path);
      report(ok, "NameFromFH path matches");
      if (!ok) {
        printf("  NameFromFH got '%s' expected path under '%s'\n", fh_name,
               path);
      }
    }
    Close(fh);
  }

  report(DeleteFile((STRPTR)path) != 0, "delete namefrom file");
}

static void test_negative_semantics(void) {
  char path[BUF_SIZE];
  char dir_path[BUF_SIZE];
  char long_path[512];
  BPTR fh;
  BPTR lock;
  int ok;
  ULONG i;

  printf("TEST negative/error semantics\n");

  cleanup_file("missing.tmp");
  join_path(path, TEST_DIR, "missing.tmp");

  fh = Open((STRPTR)path, MODE_OLDFILE);
  ok = fh == 0;
  if (!ok) {
    Close(fh);
    printf("  Open MODE_OLDFILE missing file unexpectedly succeeded\n");
  }
  report(ok, "open missing oldfile fails");

  lock = Lock((STRPTR)path, ACCESS_READ);
  ok = lock == 0;
  if (!ok) {
    UnLock(lock);
    printf("  Lock missing file unexpectedly succeeded\n");
  }
  report(ok, "lock missing file fails");

  ok = DeleteFile((STRPTR)path) == 0;
  if (!ok) {
    printf("  DeleteFile missing file unexpectedly succeeded\n");
  }
  report(ok, "delete missing file fails");

  cleanup_file("readonly.tmp");
  join_path(path, TEST_DIR, "readonly.tmp");
  report(write_file(path, "readonly\n"), "write readonly source");
  report(SetProtection((STRPTR)path, FIBF_WRITE | FIBF_DELETE) != 0,
         "set readonly protection");

  fh = Open((STRPTR)path, MODE_READWRITE);
  ok = fh == 0;
  if (!ok) {
    Close(fh);
    printf("  Open MODE_READWRITE protected file unexpectedly succeeded\n");
  }
  report(ok, "open protected file for update fails");

  fh = Open((STRPTR)path, MODE_NEWFILE);
  ok = fh == 0;
  if (!ok) {
    Close(fh);
    printf("  Open MODE_NEWFILE protected file unexpectedly succeeded\n");
  }
  report(ok, "replace protected file fails");
  report(read_file_equals(path, "readonly\n"),
         "protected file content remains");
  report(SetProtection((STRPTR)path, 0) != 0, "clear readonly protection");
  report(DeleteFile((STRPTR)path) != 0, "delete formerly protected file");

  join_path(dir_path, TEST_DIR, "open-as-file-dir");
  cleanup_path(dir_path);
  lock = CreateDir((STRPTR)dir_path);
  ok = lock != 0;
  if (lock != 0) {
    UnLock(lock);
  }
  report(ok, "create directory for open-as-file test");
  if (ok) {
    fh = Open((STRPTR)dir_path, MODE_OLDFILE);
    ok = fh == 0;
    if (!ok) {
      Close(fh);
      printf("  Open directory as file unexpectedly succeeded\n");
    }
    report(ok, "open directory as file fails");
    report(DeleteFile((STRPTR)dir_path) != 0, "delete open-as-file directory");
  }

  strcpy(long_path, TEST_DIR);
  strcat(long_path, "/");
  for (i = strlen(long_path); i < sizeof(long_path) - 5; i++) {
    long_path[i] = 'x';
  }
  strcpy(&long_path[sizeof(long_path) - 5], ".txt");

  fh = Open((STRPTR)long_path, MODE_NEWFILE);
  ok = fh == 0;
  if (!ok) {
    Close(fh);
    DeleteFile((STRPTR)long_path);
    printf("  Open too-long path unexpectedly succeeded\n");
  }
  report(ok, "open too-long path fails");
}

static void test_directory_edge_cases(void) {
  char dir_path[BUF_SIZE];
  char file_path[BUF_SIZE];
  char src_path[BUF_SIZE];
  char dst_path[BUF_SIZE];
  BPTR lock;
  int ok;

  join_path(dir_path, TEST_DIR, "nonempty-dir");
  join_path(file_path, dir_path, "child.txt");
  join_path(src_path, TEST_DIR, "rename-src.tmp");
  join_path(dst_path, TEST_DIR, "rename-dst.tmp");

  cleanup_path(file_path);
  cleanup_path(dir_path);
  cleanup_path(src_path);
  cleanup_path(dst_path);

  printf("TEST directory/error edge cases\n");

  lock = CreateDir((STRPTR)dir_path);
  ok = lock != 0;
  if (lock != 0) {
    UnLock(lock);
  }
  report(ok, "create non-empty directory source");
  if (ok) {
    report(write_file(file_path, "child\n"), "write child in directory");
    ok = DeleteFile((STRPTR)dir_path) == 0;
    if (!ok) {
      printf("  DeleteFile non-empty dir unexpectedly succeeded\n");
    }
    report(ok, "delete non-empty directory fails");
    cleanup_path(file_path);
    report(DeleteFile((STRPTR)dir_path) != 0, "delete empty directory");
  }

  report(write_file(src_path, "source\n"), "write rename source");
  report(write_file(dst_path, "dest\n"), "write rename destination");
  ok = Rename((STRPTR)src_path, (STRPTR)dst_path) == 0;
  if (!ok) {
    printf("  Rename over existing unexpectedly succeeded\n");
  }
  report(ok, "rename over existing file fails");
  report(read_file_equals(src_path, "source\n"),
         "source remains after failed rename");
  report(read_file_equals(dst_path, "dest\n"),
         "destination remains after failed rename");
  cleanup_path(src_path);
  cleanup_path(dst_path);
}

static void test_directory_roundtrip(const char *dir_name,
                                     const char *file_name) {
  char dir_path[BUF_SIZE];
  char file_path[BUF_SIZE];
  char renamed_path[BUF_SIZE];
  char renamed_file_path[BUF_SIZE];
  const char *renamed_dir = "renamed-dir";
  const char *payload = "fatso directory encoding test\n";
  BPTR lock;
  int ok;

  join_path(dir_path, TEST_DIR, dir_name);
  join_path(file_path, dir_path, file_name);
  join_path(renamed_path, TEST_DIR, renamed_dir);
  join_path(renamed_file_path, renamed_path, file_name);

  cleanup_path(file_path);
  cleanup_path(dir_path);
  cleanup_path(renamed_file_path);
  cleanup_path(renamed_path);

  printf("TEST directory '%s' with file '%s'\n", dir_name, file_name);

  lock = CreateDir((STRPTR)dir_path);
  ok = lock != 0;
  if (!ok) {
    printf("  CreateDir failed IoErr=%ld\n", IoErr());
  } else {
    UnLock(lock);
  }
  report(ok, "create directory");

  if (ok) {
    report(examine_name_matches(dir_path, dir_name), "examine directory name");
    ok = write_file(file_path, payload);
    report(ok, "write file in directory");
    if (ok) {
      report(read_file_equals(file_path, payload), "read file in directory");
      report(examine_name_matches(file_path, file_name),
             "examine nested file name");
    }
  }

  ok = Rename((STRPTR)dir_path, (STRPTR)renamed_path) != 0;
  if (!ok) {
    printf("  Rename directory failed IoErr=%ld\n", IoErr());
  }
  report(ok, "rename directory");

  if (ok) {
    report(read_file_equals(renamed_file_path, payload),
           "read after directory rename");
    cleanup_path(renamed_file_path);
    report(DeleteFile((STRPTR)renamed_path) != 0, "delete renamed directory");
  } else {
    cleanup_path(file_path);
    cleanup_path(dir_path);
  }
}

static LONG days_before_year_for_test(ULONG year) {
  LONG days = 0;
  ULONG y;

  for (y = 1978; y < year; y++) {
    days += 365;
    if ((y % 4) == 0 && ((y % 100) != 0 || (y % 400) == 0)) {
      days++;
    }
  }

  return days;
}

static UBYTE days_in_month_for_test(ULONG year, ULONG month) {
  static const UBYTE days[12] = {31, 28, 31, 30, 31, 30,
                                 31, 31, 30, 31, 30, 31};

  if (month == 2 && (year % 4) == 0 &&
      ((year % 100) != 0 || (year % 400) == 0)) {
    return 29;
  }

  return days[month - 1];
}

static void make_test_datestamp(struct DateStamp *ds, ULONG year, ULONG month,
                                ULONG day, ULONG hour, ULONG minute,
                                ULONG second) {
  ULONG m;

  ds->ds_Days = days_before_year_for_test(year);
  for (m = 1; m < month; m++) {
    ds->ds_Days += days_in_month_for_test(year, m);
  }
  ds->ds_Days += day - 1;
  ds->ds_Minute = hour * 60 + minute;
  ds->ds_Tick = second * TICKS_PER_SECOND;
}

static struct FileLock *public_lock(BPTR lock) {
  if (lock == 0) {
    return NULL;
  }
  return (struct FileLock *)BADDR(lock);
}

static int public_locks_match(BPTR lock1, BPTR lock2) {
  struct FileLock *a = public_lock(lock1);
  struct FileLock *b = public_lock(lock2);

  return a != NULL && b != NULL && a->fl_Task == b->fl_Task &&
         a->fl_Volume == b->fl_Volume && a->fl_Key == b->fl_Key;
}

static LONG handler_same_lock(BPTR lock1, BPTR lock2) {
  struct FileLock *fl = public_lock(lock1);

  if (fl == NULL || fl->fl_Task == NULL) {
    return LOCK_DIFFERENT;
  }

  return DoPkt(fl->fl_Task, ACTION_SAME_LOCK, (LONG)lock1, (LONG)lock2, 0, 0,
               0);
}

static void check_same_lock(const char *what, BPTR lock1, BPTR lock2) {
  LONG same = SameLock(lock1, lock2);
  LONG direct = handler_same_lock(lock1, lock2);

  if (same == LOCK_SAME || direct == LOCK_SAME) {
    if (same != LOCK_SAME && public_locks_match(lock1, lock2)) {
      printf("  WARN SameLock() returned %ld, direct ACTION_SAME_LOCK returned "
             "%ld\n",
             same, direct);
    }
    report(1, what);
  } else {
    printf("  SameLock returned %ld, direct ACTION_SAME_LOCK returned %ld "
           "IoErr=%ld\n",
           same, direct, IoErr());
    report(0, what);
  }
}

static void test_compat_packets(void) {
  char path[BUF_SIZE];
  BPTR lock1;
  BPTR lock2;
  BPTR lock3;
  BPTR dup;
  BPTR parent1;
  BPTR parent2;
  BPTR fh;
  BPTR fh2;
  struct FileInfoBlock *fib;
  char buf[16];
  LONG got;

  cleanup_file("compat.tmp");
  join_path(path, TEST_DIR, "compat.tmp");

  printf("TEST compatibility packets\n");
  report(write_file(path, "compat\n"), "write compat test file");

  lock1 = Lock((STRPTR)path, ACCESS_READ);
  lock2 = Lock((STRPTR)path, ACCESS_READ);
  report(lock1 != 0 && lock2 != 0, "lock same file twice");
  if (lock1 != 0 && lock2 != 0) {
    check_same_lock("SameLock same file", lock1, lock2);
  }

  fh = Open((STRPTR)path, MODE_OLDFILE);
  report(fh != 0, "open compat file");

  if (fh != 0) {
    fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    if (fib == NULL) {
      report(0, "alloc FIB for ExamineFH");
    } else {
      report(ExamineFH(fh, fib) != 0 && fib->fib_Size == 7, "ExamineFH size");
      FreeDosObject(DOS_FIB, fib);
    }

    dup = DupLockFromFH(fh);
    report(dup != 0, "DupLockFromFH");
    if (dup != 0 && lock1 != 0) {
      check_same_lock("SameLock DupLockFromFH", lock1, dup);
      UnLock(dup);
    }

    parent1 = ParentOfFH(fh);
    parent2 = Lock(TEST_DIR, ACCESS_READ);
    report(parent1 != 0 && parent2 != 0, "ParentOfFH");
    if (parent1 != 0 && parent2 != 0) {
      check_same_lock("SameLock ParentOfFH", parent1, parent2);
    }
    if (parent1 != 0) {
      UnLock(parent1);
    }
    if (parent2 != 0) {
      UnLock(parent2);
    }

    Close(fh);
  }

  lock3 = Lock((STRPTR)path, ACCESS_READ);
  report(lock3 != 0, "lock for OpenFromLock");
  if (lock3 != 0) {
    fh2 = OpenFromLock(lock3);
    report(fh2 != 0, "OpenFromLock");
    if (fh2 != 0) {
      memset(buf, 0, sizeof(buf));
      got = Read(fh2, buf, sizeof(buf) - 1);
      report(got == 7 && memcmp(buf, "compat\n", 7) == 0,
             "read OpenFromLock file");
      Close(fh2);
    } else {
      UnLock(lock3);
    }
  }

  if (lock1 != 0) {
    UnLock(lock1);
  }
  if (lock2 != 0) {
    UnLock(lock2);
  }

  report(DeleteFile((STRPTR)path) != 0, "delete compat test file");
}

static void test_workbench_rename_stress(void) {
  char dir_a[BUF_SIZE];
  char dir_b[BUF_SIZE];
  char info_a[BUF_SIZE];
  char info_b[BUF_SIZE];
  const char *name_a = "wb-rename-a";
  const char *name_b = "wb-rename-b";
  const char *info_name_a = "wb-rename-a.info";
  const char *info_name_b = "wb-rename-b.info";
  BPTR lock;
  int ok = 1;
  int i;

  join_path(dir_a, TEST_DIR, name_a);
  join_path(dir_b, TEST_DIR, name_b);
  join_path(info_a, TEST_DIR, info_name_a);
  join_path(info_b, TEST_DIR, info_name_b);

  cleanup_path(info_a);
  cleanup_path(info_b);
  cleanup_path(dir_a);
  cleanup_path(dir_b);

  printf("TEST Workbench-style repeated drawer rename\n");

  lock = CreateDir((STRPTR)dir_a);
  if (lock != 0) {
    UnLock(lock);
  }
  report(lock != 0, "create rename-stress drawer");
  report(write_file(info_a, "fake workbench icon\n"),
         "write rename-stress .info");

  for (i = 0; i < 16 && ok; i++) {
    const char *from_dir = (i & 1) ? dir_b : dir_a;
    const char *to_dir = (i & 1) ? dir_a : dir_b;
    const char *from_info = (i & 1) ? info_b : info_a;
    const char *to_info = (i & 1) ? info_a : info_b;
    BPTR root1;
    BPTR root2;

    root1 = Lock(TEST_DIR, ACCESS_READ);
    root2 = Lock(TEST_DIR, ACCESS_READ);
    if (root1 != 0 && root2 != 0) {
      check_same_lock("SameLock rename-stress parent", root1, root2);
    } else {
      printf("  Lock parent failed root1=%lx root2=%lx IoErr=%ld\n",
             (ULONG)root1, (ULONG)root2, IoErr());
      report(0, "lock rename-stress parent twice");
      ok = 0;
    }
    if (root1 != 0) {
      UnLock(root1);
    }
    if (root2 != 0) {
      UnLock(root2);
    }

    if (!Rename((STRPTR)from_dir, (STRPTR)to_dir)) {
      printf("  Rename stress dir iteration=%d IoErr=%ld\n", i, IoErr());
      report(0, "rename-stress drawer rename");
      ok = 0;
      break;
    }
    if (!Rename((STRPTR)from_info, (STRPTR)to_info)) {
      printf("  Rename stress info iteration=%d IoErr=%ld\n", i, IoErr());
      report(0, "rename-stress .info rename");
      ok = 0;
      break;
    }
  }

  report(ok, "rename drawer and .info repeatedly");

  lock = Lock((STRPTR)dir_a, ACCESS_READ);
  if (lock != 0) {
    UnLock(lock);
    cleanup_path(info_a);
    cleanup_path(dir_a);
  } else {
    cleanup_path(info_b);
    cleanup_path(dir_b);
  }
}

static void test_set_file_size(void) {
  char path[BUF_SIZE];
  BPTR fh;
  LONG new_size;
  LONG pos;
  LONG wrote;

  cleanup_file("size.tmp");
  join_path(path, TEST_DIR, "size.tmp");

  printf("TEST SetFileSize\n");
  report(write_file(path, "abcdefghij"), "write size test file");

  fh = Open((STRPTR)path, MODE_READWRITE);
  if (fh == 0) {
    printf("  Open size.tmp failed IoErr=%ld\n", IoErr());
    report(0, "open for truncate");
    cleanup_path(path);
    return;
  }

  new_size = SetFileSize(fh, 4, OFFSET_BEGINNING);
  if (new_size != 4) {
    printf("  SetFileSize truncate returned %ld IoErr=%ld\n", new_size,
           IoErr());
  }
  Close(fh);

  report(new_size == 4, "truncate to absolute size");
  report(examine_size_matches(path, 4), "examine truncated size");
  report(read_file_equals(path, "abcd"), "read truncated content");

  fh = Open((STRPTR)path, MODE_READWRITE);
  if (fh == 0) {
    printf("  Open size.tmp extend failed IoErr=%ld\n", IoErr());
    report(0, "open for extend");
    cleanup_path(path);
    return;
  }

  new_size = SetFileSize(fh, 10, OFFSET_BEGINNING);
  if (new_size != 10) {
    printf("  SetFileSize extend returned %ld IoErr=%ld\n", new_size, IoErr());
  }
  pos = Seek(fh, 0, OFFSET_END);
  wrote = Write(fh, "Z", 1);
  Close(fh);

  report(new_size == 10, "extend to absolute size");
  report(examine_size_matches(path, 11), "examine extended plus write size");
  report(read_file_prefix_equals(path, "abcd"), "read extended prefix");
  report(pos >= 0 && wrote == 1, "write after extended EOF");

  report(write_file(path, "0123456789"), "replace size test file");
  fh = Open((STRPTR)path, MODE_READWRITE);
  if (fh == 0) {
    printf("  Open size.tmp relative failed IoErr=%ld\n", IoErr());
    report(0, "open for relative truncate");
    cleanup_path(path);
    return;
  }

  Seek(fh, 5, OFFSET_BEGINNING);
  new_size = SetFileSize(fh, -2, OFFSET_CURRENT);
  if (new_size != 3) {
    printf("  SetFileSize relative returned %ld IoErr=%ld\n", new_size,
           IoErr());
  }
  Close(fh);

  report(new_size == 3, "truncate relative to current position");
  report(examine_size_matches(path, 3), "examine relative truncated size");
  report(read_file_equals(path, "012"), "read relative truncated content");
  report(DeleteFile((STRPTR)path) != 0, "delete size test file");
}

static void test_set_protection(void) {
  char path[BUF_SIZE];
  int ok;

  cleanup_file("protect.tmp");
  join_path(path, TEST_DIR, "protect.tmp");

  printf("TEST SetProtection\n");
  report(write_file(path, "protected\n"), "write protect test file");

  ok = SetProtection((STRPTR)path, FIBF_WRITE | FIBF_DELETE) != 0;
  if (!ok) {
    printf("  SetProtection protect failed IoErr=%ld\n", IoErr());
  }
  report(ok, "set write/delete protection");

  if (ok) {
    report(examine_protection_has(path, FIBF_WRITE | FIBF_DELETE, 0),
           "examine protected bits");
    report(DeleteFile((STRPTR)path) == 0, "delete protected file fails");
  }

  ok = SetProtection((STRPTR)path, 0) != 0;
  if (!ok) {
    printf("  SetProtection clear failed IoErr=%ld\n", IoErr());
  }
  report(ok, "clear protection");

  if (ok) {
    report(examine_protection_has(path, 0, FIBF_WRITE | FIBF_DELETE),
           "examine cleared protection bits");
  }

  report(DeleteFile((STRPTR)path) != 0, "delete unprotected file");
}

static void test_set_file_date(void) {
  char path[BUF_SIZE];
  struct DateStamp ds;
  int ok;

  cleanup_file("date.tmp");
  join_path(path, TEST_DIR, "date.tmp");
  make_test_datestamp(&ds, 1999, 12, 31, 23, 58, 46);

  printf("TEST SetFileDate\n");
  report(write_file(path, "date\n"), "write dated file");

  ok = SetFileDate((STRPTR)path, &ds) != 0;
  if (!ok) {
    printf("  SetFileDate failed IoErr=%ld\n", IoErr());
  }
  report(ok, "set file date");

  if (ok) {
    report(examine_date_matches(path, &ds), "examine set file date");
  }

  report(DeleteFile((STRPTR)path) != 0, "delete dated file");
}

static void test_replace_existing(void) {
  char path[BUF_SIZE];

  cleanup_file("replace.tmp");
  join_path(path, TEST_DIR, "replace.tmp");

  printf("TEST replace existing file\n");
  report(write_file(path, "old content with a longer tail\n"),
         "write original");
  report(write_file(path, "new\n"), "replace with shorter file");
  report(read_file_equals(path, "new\n"), "read replaced shorter file");
  report(DeleteFile((STRPTR)path) != 0, "delete replaced file");
}

static void test_seek_overwrite(void) {
  char path[BUF_SIZE];
  BPTR fh;
  LONG pos;
  LONG wrote;

  cleanup_file("seek.tmp");
  join_path(path, TEST_DIR, "seek.tmp");

  printf("TEST seek overwrite and append\n");
  report(write_file(path, "abcdef"), "write seek source");

  fh = Open((STRPTR)path, MODE_READWRITE);
  if (fh == 0) {
    printf("  Open seek.tmp update failed IoErr=%ld\n", IoErr());
    report(0, "open for seek overwrite");
    return;
  }

  pos = Seek(fh, 2, OFFSET_BEGINNING);
  if (pos < 0) {
    printf("  Seek to offset 2 failed IoErr=%ld\n", IoErr());
  }
  wrote = Write(fh, "XY", 2);
  Close(fh);

  if (wrote != 2) {
    printf("  Write middle bytes failed wrote=%ld IoErr=%ld\n", wrote, IoErr());
  }
  report(pos >= 0 && wrote == 2, "overwrite middle bytes");
  report(read_file_equals(path, "abXYef"), "read after middle overwrite");

  fh = Open((STRPTR)path, MODE_READWRITE);
  if (fh == 0) {
    printf("  Open seek.tmp append failed IoErr=%ld\n", IoErr());
    report(0, "open for seek append");
    cleanup_path(path);
    return;
  }

  pos = Seek(fh, 0, OFFSET_END);
  if (pos < 0) {
    printf("  Seek to end failed IoErr=%ld\n", IoErr());
  }
  wrote = Write(fh, "++", 2);
  Close(fh);

  if (wrote != 2) {
    printf("  Write append bytes failed wrote=%ld IoErr=%ld\n", wrote, IoErr());
  }
  report(pos >= 0 && wrote == 2, "append via seek end");
  report(read_file_equals(path, "abXYef++"), "read after append");
  report(DeleteFile((STRPTR)path) != 0, "delete seek file");
}

static void fill_pattern(unsigned char *buf, LONG len) {
  LONG i;

  for (i = 0; i < len; i++) {
    buf[i] = (unsigned char)((i * 37 + i / 7) & 0xff);
  }
}

static int write_file_bytes_chunked(const char *path, const unsigned char *buf,
                                    LONG len) {
  BPTR fh;
  LONG total = 0;

  fh = Open((STRPTR)path, MODE_NEWFILE);
  if (fh == 0) {
    printf("  Open NEW binary failed IoErr=%ld\n", IoErr());
    return 0;
  }

  while (total < len) {
    LONG want = len - total;
    LONG wrote;

    if (want > 257) {
      want = 257;
    }

    wrote = Write(fh, (APTR)(buf + total), want);
    if (wrote != want) {
      printf(
          "  Chunk write failed offset=%ld wrote=%ld expected=%ld IoErr=%ld\n",
          total, wrote, want, IoErr());
      Close(fh);
      return 0;
    }

    total += wrote;
  }

  Close(fh);
  return 1;
}

static void test_large_file(void) {
  enum { LARGE_SIZE = 8192 };
  static unsigned char pattern[LARGE_SIZE];
  char path[BUF_SIZE];

  cleanup_file("large.bin");
  join_path(path, TEST_DIR, "large.bin");

  printf("TEST large chunked binary write/read\n");
  fill_pattern(pattern, LARGE_SIZE);
  report(write_file_bytes_chunked(path, pattern, LARGE_SIZE),
         "write large file in chunks");
  report(read_file_bytes_equals(path, pattern, LARGE_SIZE),
         "read large file in chunks");
  report(DeleteFile((STRPTR)path) != 0, "delete large file");
}

static void test_mode_readwrite_create(void) {
  char path[BUF_SIZE];
  BPTR fh;
  LONG wrote;

  cleanup_file("update-create.tmp");
  join_path(path, TEST_DIR, "update-create.tmp");

  printf("TEST MODE_READWRITE create/update\n");
  fh = Open((STRPTR)path, MODE_READWRITE);
  if (fh == 0) {
    printf("  Open MODE_READWRITE failed IoErr=%ld\n", IoErr());
    report(0, "open missing file with MODE_READWRITE");
    return;
  }

  wrote = Write(fh, "rw", 2);
  Close(fh);

  report(wrote == 2, "write MODE_READWRITE-created file");
  report(read_file_equals(path, "rw"), "read MODE_READWRITE-created file");
  report(DeleteFile((STRPTR)path) != 0, "delete MODE_READWRITE-created file");
}

static void test_flush(void) {
  char path[BUF_SIZE];
  BPTR fh;
  LONG ok;
  const char *payload = "fatso flush test\n";

  cleanup_file("flush.tmp");
  join_path(path, TEST_DIR, "flush.tmp");

  fh = Open((STRPTR)path, MODE_NEWFILE);
  if (fh == 0) {
    printf("  Open flush.tmp failed IoErr=%ld\n", IoErr());
    report(0, "flush file handle");
    return;
  }

  Write(fh, (APTR)payload, (LONG)strlen(payload));
  ok = Flush(fh);
  if (!ok) {
    printf("  Flush file handle IoErr=%ld\n", IoErr());
  }
  Close(fh);

  report(ok != 0, "flush file handle");
  DeleteFile((STRPTR)path);
}

static int create_persistence_set(void) {
  char path[BUF_SIZE];
  BPTR lock;
  static const char persist_name[] = "caf\xe9-persist.txt";
  const char *payload = "fatso persistence marker\n";
  int ok;

  if (!ensure_test_dir()) {
    return 0;
  }

  join_path(path, PERSIST_DIR, persist_name);
  cleanup_path(path);
  cleanup_path(PERSIST_DIR);

  lock = CreateDir((STRPTR)PERSIST_DIR);
  ok = lock != 0;
  if (!ok) {
    printf("FAIL CreateDir %s IoErr=%ld\n", PERSIST_DIR, IoErr());
    failures++;
    return 0;
  }
  UnLock(lock);

  join_path(path, PERSIST_DIR, persist_name);
  ok = write_file(path, payload);
  report(ok, "create persistence marker");

  if (ok) {
    report(examine_name_matches(path, persist_name),
           "examine persistence marker name");
  }

  test_flush();
  return failures == 0;
}

static int check_persistence_set(void) {
  char path[BUF_SIZE];
  static const char persist_name[] = "caf\xe9-persist.txt";
  const char *payload = "fatso persistence marker\n";

  join_path(path, PERSIST_DIR, persist_name);

  printf("TEST persistence marker after remount\n");
  report(read_file_equals(path, payload), "read persistence marker");
  report(examine_name_matches(path, persist_name),
         "examine persistence marker name");

  cleanup_path(path);
  report(DeleteFile((STRPTR)PERSIST_DIR) != 0, "delete persistence directory");
  DeleteFile(TEST_DIR);

  return failures == 0;
}

static void run_default_tests(void) {
  static const char cafe[] = "caf\xe9.txt";
  static const char aao[] = "\xe5\xe4\xf6.txt";
  static const char uber[] = "\xfc"
                             "ber.txt";
  static const char renamed[] = "r\xe9sum\xe9.txt";
  static const char dir_name[] = "dir-\xe5\xe4\xf6";
  static const char nested_name[] = "nested-\xfc.txt";

  test_file_roundtrip("plain.txt");
  test_file_roundtrip(cafe);
  test_file_roundtrip(aao);
  test_file_roundtrip(uber);
  test_rename_roundtrip(cafe, renamed);
  test_directory_roundtrip(dir_name, nested_name);
  test_name_from_lock_fh();
  test_directory_edge_cases();
  test_negative_semantics();
  test_replace_existing();
  test_seek_overwrite();
  test_large_file();
  test_mode_readwrite_create();
  test_compat_packets();
  test_workbench_rename_stress();
  test_set_file_size();
  test_set_file_date();
  test_set_protection();
  test_flush();
}

int main(int argc, char **argv) {
  const char *mode = NULL;
  const char *target = NULL;
  int i;

  for (i = 1; i < argc; i++) {
    if (strcmp(argv[i], "persist-create") == 0 ||
        strcmp(argv[i], "persist-check") == 0) {
      mode = argv[i];
    } else {
      target = argv[i];
    }
  }

  set_test_dir(target);
  printf("fatso-probe dostest running against %s\n", TEST_DIR);

  if (mode != NULL && strcmp(mode, "persist-create") == 0) {
    if (create_persistence_set()) {
      printf("PERSISTENCE MARKER CREATED; reboot/remount, then run: "
             "fatso-probe dostest persist-check %s\n",
             TEST_DIR);
      return RETURN_OK;
    }
    printf("PERSISTENCE MARKER CREATE FAILED failures=%d\n", failures);
    return RETURN_FAIL;
  }

  if (mode != NULL && strcmp(mode, "persist-check") == 0) {
    if (check_persistence_set()) {
      printf("ALL PERSISTENCE TESTS PASSED\n");
      return RETURN_OK;
    }
    printf("PERSISTENCE TESTS FAILED failures=%d\n", failures);
    return RETURN_FAIL;
  }

  if (!ensure_test_dir()) {
    return RETURN_FAIL;
  }

  run_default_tests();

  if (failures == 0) {
    DeleteFile(TEST_DIR);
    printf("ALL TESTS PASSED\n");
    return RETURN_OK;
  }

  printf("TESTS FAILED: %d\n", failures);
  return RETURN_FAIL;
}
