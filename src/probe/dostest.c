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
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#define DEFAULT_TEST_DIR "FAT0:FS_TEST"
#define BUF_SIZE 768

static char test_dir[BUF_SIZE] = DEFAULT_TEST_DIR;
static char persist_dir[BUF_SIZE] = DEFAULT_TEST_DIR "/PERSIST";
#define TEST_DIR test_dir
#define PERSIST_DIR persist_dir

static int failures = 0;
static ULONG direct_packet_storage[64];
static ULONG direct_file_handle_storage[(sizeof(struct FileHandle) + 3) / 4];
#define DIRECT_PACKET_BSTR ((UBYTE *)direct_packet_storage)
#define DIRECT_FILE_HANDLE ((struct FileHandle *)direct_file_handle_storage)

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

static void report_failed_with_error(LONG result, LONG err, LONG expected,
                                     const char *what) {
  int ok = result == 0 && err == expected;

  if (!ok) {
    printf("  Expected failure IoErr=%ld, got result=%ld IoErr=%ld\n", expected,
           result, err);
  }
  report(ok, what);
}

static void observe_result(const char *what, LONG result, LONG err) {
  printf("OBSERVE %s result=%ld IoErr=%ld\n", what, result, err);
}

static BPTR direct_locate_component(BPTR base, const char *name, LONG access,
                                    LONG *err_out) {
  struct FileLock *fl = base != 0 ? (struct FileLock *)BADDR(base) : NULL;
  ULONG len = strlen(name);
  LONG result;

  if (fl == NULL || fl->fl_Task == NULL || len > 255) {
    if (err_out != NULL)
      *err_out = ERROR_INVALID_COMPONENT_NAME;
    return 0;
  }
  DIRECT_PACKET_BSTR[0] = (UBYTE)len;
  memcpy(&DIRECT_PACKET_BSTR[1], name, len);
  result = DoPkt(fl->fl_Task, ACTION_LOCATE_OBJECT, (LONG)base,
                 (LONG)MKBADDR(DIRECT_PACKET_BSTR), access, 0, 0);
  if (err_out != NULL)
    *err_out = result == 0 ? IoErr() : 0;
  return (BPTR)result;
}

static LONG direct_delete_component(BPTR base, const char *name,
                                    LONG *err_out) {
  struct FileLock *fl = base != 0 ? (struct FileLock *)BADDR(base) : NULL;
  ULONG len = strlen(name);
  LONG result;

  if (fl == NULL || fl->fl_Task == NULL || len > 255) {
    if (err_out != NULL)
      *err_out = ERROR_INVALID_COMPONENT_NAME;
    return 0;
  }
  DIRECT_PACKET_BSTR[0] = (UBYTE)len;
  memcpy(&DIRECT_PACKET_BSTR[1], name, len);
  result = DoPkt(fl->fl_Task, ACTION_DELETE_OBJECT, (LONG)base,
                 (LONG)MKBADDR(DIRECT_PACKET_BSTR), 0, 0, 0);
  if (err_out != NULL)
    *err_out = result == 0 ? IoErr() : 0;
  return result;
}

static LONG direct_format_volume(const char *path, const char *label,
                                 LONG *err_out) {
  struct FileLock *fl;
  struct MsgPort *task;
  BPTR lock;
  ULONG len = strlen(label);
  LONG result;

  if (len > 255) {
    if (err_out != NULL)
      *err_out = ERROR_INVALID_COMPONENT_NAME;
    return 0;
  }
  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    if (err_out != NULL)
      *err_out = IoErr();
    return 0;
  }
  fl = (struct FileLock *)BADDR(lock);
  task = fl != NULL ? fl->fl_Task : NULL;
  UnLock(lock);
  if (task == NULL) {
    if (err_out != NULL)
      *err_out = ERROR_INVALID_LOCK;
    return 0;
  }

  DIRECT_PACKET_BSTR[0] = (UBYTE)len;
  memcpy(&DIRECT_PACKET_BSTR[1], label, len);
  result =
      DoPkt(task, ACTION_FORMAT, (LONG)MKBADDR(DIRECT_PACKET_BSTR), 0, 0, 0, 0);
  if (err_out != NULL)
    *err_out = result == 0 ? IoErr() : 0;
  return result;
}

static LONG direct_open_component(BPTR base, const char *name, LONG action,
                                  struct FileHandle *fh, LONG *err_out) {
  struct FileLock *fl = base != 0 ? (struct FileLock *)BADDR(base) : NULL;
  ULONG len = strlen(name);
  LONG result;

  if (fl == NULL || fl->fl_Task == NULL || fh == NULL || len > 255) {
    if (err_out != NULL)
      *err_out = ERROR_INVALID_COMPONENT_NAME;
    return 0;
  }

  memset(fh, 0, sizeof(*fh));
  DIRECT_PACKET_BSTR[0] = (UBYTE)len;
  memcpy(&DIRECT_PACKET_BSTR[1], name, len);
  result = DoPkt(fl->fl_Task, action, (LONG)MKBADDR(fh), (LONG)base,
                 (LONG)MKBADDR(DIRECT_PACKET_BSTR), 0, 0);
  if (err_out != NULL)
    *err_out = result == 0 ? IoErr() : 0;
  return result;
}

static LONG direct_close_file(struct FileHandle *fh, LONG *err_out) {
  LONG result;

  if (fh == NULL || fh->fh_Type == NULL || fh->fh_Arg1 == 0) {
    if (err_out != NULL)
      *err_out = ERROR_BAD_STREAM_NAME;
    return 0;
  }

  result = DoPkt(fh->fh_Type, ACTION_END, fh->fh_Arg1, 0, 0, 0, 0);
  if (err_out != NULL)
    *err_out = result == 0 ? IoErr() : 0;
  fh->fh_Type = NULL;
  fh->fh_Arg1 = 0;
  return result;
}

static int direct_component_roundtrip(BPTR base, const char *name,
                                      const char *payload) {
  struct FileHandle *fh = DIRECT_FILE_HANDLE;
  char buf[16];
  LONG len = (LONG)strlen(payload);
  LONG result;
  LONG close_result;
  LONG err;
  int ok;

  if (len > (LONG)sizeof(buf))
    return 0;

  result = direct_open_component(base, name, ACTION_FINDOUTPUT, fh, &err);
  if (result == 0) {
    printf("  Direct FINDOUTPUT failed IoErr=%ld\n", err);
    return 0;
  }
  result =
      DoPkt(fh->fh_Type, ACTION_WRITE, fh->fh_Arg1, (LONG)payload, len, 0, 0);
  err = result != len ? IoErr() : 0;
  close_result = direct_close_file(fh, NULL);
  if (result != len || close_result == 0) {
    printf("  Direct WRITE/END failed wrote=%ld expected=%ld IoErr=%ld\n",
           result, len, err);
    return 0;
  }

  result = direct_open_component(base, name, ACTION_FINDINPUT, fh, &err);
  if (result == 0) {
    printf("  Direct FINDINPUT failed IoErr=%ld\n", err);
    return 0;
  }
  memset(buf, 0, sizeof(buf));
  result = DoPkt(fh->fh_Type, ACTION_READ, fh->fh_Arg1, (LONG)buf, len, 0, 0);
  ok = result == len && memcmp(buf, payload, len) == 0;
  if (ok)
    ok = DoPkt(fh->fh_Type, ACTION_READ, fh->fh_Arg1, (LONG)buf, 1, 0, 0) == 0;
  close_result = direct_close_file(fh, NULL);
  if (!ok || close_result == 0) {
    printf("  Direct READ/END mismatch got=%ld expected=%ld\n", result, len);
    return 0;
  }

  return 1;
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

static int get_info_data(const char *path, struct InfoData *info) {
  BPTR lock;
  int ok;

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    printf("  Lock for Info failed IoErr=%ld\n", IoErr());
    return 0;
  }
  memset(info, 0, sizeof(*info));
  ok = Info(lock, info) != 0;
  if (!ok)
    printf("  Info failed IoErr=%ld\n", IoErr());
  UnLock(lock);
  return ok;
}

static int get_space_info(const char *path, LONG *blocks_out, LONG *used_out,
                          LONG *block_size_out) {
  static struct InfoData info;

  if (!get_info_data(path, &info))
    return 0;
  *blocks_out = info.id_NumBlocks;
  *used_out = info.id_NumBlocksUsed;
  *block_size_out = info.id_BytesPerBlock;
  return 1;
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

static void test_disk_full_recovery(void) {
  enum { FILL_CHUNK = 32768, MAX_FREE_BYTES = 8 * 1024 * 1024 };
  static unsigned char fill[FILL_CHUNK];
  static char filler_path[BUF_SIZE];
  static char recovery_path[BUF_SIZE];
  LONG initial_blocks;
  LONG initial_used;
  LONG block_size;
  LONG final_blocks = -1;
  LONG final_used = -1;
  LONG final_block_size = -1;
  LONG free_blocks;
  LONG max_iterations;
  LONG iteration;
  LONG wrote = -1;
  LONG err = 0;
  LONG total = 0;
  LONG close_result;
  BPTR fh;
  int hit_full = 0;
  int prefix_ok = 0;

  printf("TEST disk-full short write and recovery (disposable small volume)\n");
  join_path(filler_path, TEST_DIR, "disk-full.bin");
  join_path(recovery_path, TEST_DIR, "disk-full-recovery.tmp");
  cleanup_path(filler_path);
  cleanup_path(recovery_path);

  if (!get_space_info(TEST_DIR, &initial_blocks, &initial_used, &block_size)) {
    report(0, "query initial free space");
    return;
  }
  free_blocks = initial_blocks - initial_used;
  printf("  Initial space blocks=%ld used=%ld free=%ld block-size=%ld\n",
         initial_blocks, initial_used, free_blocks, block_size);
  if (free_blocks <= 0 || block_size <= 0 ||
      free_blocks > MAX_FREE_BYTES / block_size) {
    printf("  Refusing disk-full test: target must have 1..%ld free bytes\n",
           (LONG)MAX_FREE_BYTES);
    report(0, "disk-full target passes small-volume safety guard");
    return;
  }
  report(1, "disk-full target passes small-volume safety guard");

  memset(fill, 0xa5, sizeof(fill));
  max_iterations = (free_blocks * block_size) / FILL_CHUNK + 3;
  fh = Open((STRPTR)filler_path, MODE_NEWFILE);
  if (fh == 0) {
    printf("  Open disk-full filler failed IoErr=%ld\n", IoErr());
    report(0, "open disk-full filler");
    return;
  }

  for (iteration = 0; iteration < max_iterations; iteration++) {
    wrote = Write(fh, fill, FILL_CHUNK);
    err = wrote < FILL_CHUNK ? IoErr() : 0;
    if (wrote > 0)
      total += wrote;
    if (wrote < FILL_CHUNK) {
      hit_full = 1;
      break;
    }
  }
  close_result = Close(fh);

  printf("  Fill result total=%ld final-write=%ld IoErr=%ld iterations=%ld\n",
         total, wrote, err, iteration + 1);
  report(hit_full, "disk-full fill terminates with a short write");
  report(wrote >= 0 && wrote < FILL_CHUNK && err == ERROR_DISK_FULL,
         "short write reports ERROR_DISK_FULL");
  report(close_result != 0, "close partially written full-disk file");
  report(examine_size_matches(filler_path, total),
         "full-disk file size matches committed byte count");

  fh = Open((STRPTR)filler_path, MODE_OLDFILE);
  if (fh != 0) {
    unsigned char prefix[16];
    LONG got = Read(fh, prefix, sizeof(prefix));

    prefix_ok = got == (LONG)sizeof(prefix) &&
                memcmp(prefix, fill, sizeof(prefix)) == 0;
    Close(fh);
  }
  report(prefix_ok, "partially written full-disk file remains readable");

  fh = Open((STRPTR)recovery_path, MODE_NEWFILE);
  if (fh != 0) {
    wrote = Write(fh, fill, 1);
    err = wrote < 1 ? IoErr() : 0;
    Close(fh);
  } else {
    wrote = -1;
    err = IoErr();
  }
  report(wrote < 1 && err == ERROR_DISK_FULL,
         "new allocation fails with ERROR_DISK_FULL while full");

  printf("  Cleanup: deleting filler to release allocated clusters\n");
  report(DeleteFile((STRPTR)filler_path) != 0,
         "delete filler and release full-disk allocation");
  printf("  Cleanup: deleting zero-length allocation probe\n");
  report(DeleteFile((STRPTR)recovery_path) != 0,
         "delete zero-length full-disk allocation probe");
  report(
      get_space_info(TEST_DIR, &final_blocks, &final_used, &final_block_size),
      "query free space after deleting filler");
  report(final_blocks == initial_blocks && final_block_size == block_size &&
             final_used <= initial_used,
         "free-space accounting recovers after deleting filler");

  report(write_file(recovery_path, "recovered\n"),
         "ordinary write succeeds after disk-full recovery");
  report(read_file_equals(recovery_path, "recovered\n"),
         "recovery file remains readable");
  report(DeleteFile((STRPTR)recovery_path) != 0, "delete recovery file");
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

static int create_writeprotect_set(void) {
  static char file_path[BUF_SIZE];
  static char dir_path[BUF_SIZE];
  static char child_path[BUF_SIZE];
  BPTR lock;

  if (!ensure_test_dir())
    return 0;

  join_path(file_path, TEST_DIR, "protected-source.tmp");
  join_path(dir_path, TEST_DIR, "protected-dir");
  join_path(child_path, dir_path, "child.tmp");
  cleanup_path(child_path);
  cleanup_path(dir_path);
  cleanup_path(file_path);

  report(write_file(file_path, "write-protect fixture\n"),
         "create write-protect file fixture");
  lock = CreateDir((STRPTR)dir_path);
  report(lock != 0, "create write-protect directory fixture");
  if (lock != 0)
    UnLock(lock);
  report(write_file(child_path, "write-protect child\n"),
         "create write-protect child fixture");
  return failures == 0;
}

static int check_writeprotected_set(void) {
  static struct InfoData info;
  struct Process *process = (struct Process *)FindTask(NULL);
  APTR old_window = process != NULL ? process->pr_WindowPtr : NULL;
  static char file_path[BUF_SIZE];
  static char renamed_path[BUF_SIZE];
  static char new_file_path[BUF_SIZE];
  static char new_dir_path[BUF_SIZE];
  static char child_path[BUF_SIZE];
  struct DateStamp date;
  BPTR lock;
  BPTR fh;
  LONG result;
  LONG err;

  join_path(file_path, TEST_DIR, "protected-source.tmp");
  join_path(renamed_path, TEST_DIR, "protected-renamed.tmp");
  join_path(new_file_path, TEST_DIR, "protected-new.tmp");
  join_path(new_dir_path, TEST_DIR, "protected-new-dir");
  join_path(child_path, TEST_DIR, "protected-dir/child.tmp");

  printf("TEST write-protected media behavior\n");
  if (process != NULL)
    process->pr_WindowPtr = (APTR)-1;
  report(get_info_data(TEST_DIR, &info), "query write-protected disk state");
  report(info.id_DiskState == ID_WRITE_PROTECTED,
         "Info reports ID_WRITE_PROTECTED");
  report(read_file_equals(file_path, "write-protect fixture\n"),
         "existing file remains readable");
  report(read_file_equals(child_path, "write-protect child\n"),
         "existing child remains readable");

  fh = Open((STRPTR)file_path, MODE_READWRITE);
  err = fh == 0 ? IoErr() : 0;
  if (fh != 0)
    Close(fh);
  report_failed_with_error(fh, err, ERROR_DISK_WRITE_PROTECTED,
                           "update open fails on write-protected media");

  fh = Open((STRPTR)new_file_path, MODE_NEWFILE);
  err = fh == 0 ? IoErr() : 0;
  if (fh != 0)
    Close(fh);
  report_failed_with_error(fh, err, ERROR_DISK_WRITE_PROTECTED,
                           "new file create fails on write-protected media");

  lock = CreateDir((STRPTR)new_dir_path);
  err = lock == 0 ? IoErr() : 0;
  if (lock != 0)
    UnLock(lock);
  report_failed_with_error(lock, err, ERROR_DISK_WRITE_PROTECTED,
                           "directory create fails on write-protected media");

  result = DeleteFile((STRPTR)file_path);
  err = result == 0 ? IoErr() : 0;
  report_failed_with_error(result, err, ERROR_DISK_WRITE_PROTECTED,
                           "delete fails on write-protected media");

  result = Rename((STRPTR)file_path, (STRPTR)renamed_path);
  err = result == 0 ? IoErr() : 0;
  report_failed_with_error(result, err, ERROR_DISK_WRITE_PROTECTED,
                           "rename fails on write-protected media");

  result = SetProtection((STRPTR)file_path, FIBF_WRITE);
  err = result == 0 ? IoErr() : 0;
  report_failed_with_error(result, err, ERROR_DISK_WRITE_PROTECTED,
                           "SetProtection fails on write-protected media");

  make_test_datestamp(&date, 2001, 2, 3, 4, 5, 6);
  result = SetFileDate((STRPTR)file_path, &date);
  err = result == 0 ? IoErr() : 0;
  report_failed_with_error(result, err, ERROR_DISK_WRITE_PROTECTED,
                           "SetFileDate fails on write-protected media");

  result = direct_format_volume(TEST_DIR, "WPFORMAT", &err);
  report_failed_with_error(result, err, ERROR_DISK_WRITE_PROTECTED,
                           "ACTION_FORMAT fails on write-protected media");

  report(read_file_equals(file_path, "write-protect fixture\n"),
         "failed mutations leave file intact");
  lock = Lock((STRPTR)new_file_path, ACCESS_READ);
  if (lock != 0)
    UnLock(lock);
  report(lock == 0, "failed create leaves no file");
  lock = Lock((STRPTR)new_dir_path, ACCESS_READ);
  if (lock != 0)
    UnLock(lock);
  report(lock == 0, "failed create leaves no directory");
  if (process != NULL)
    process->pr_WindowPtr = old_window;
  return failures == 0;
}

static int cleanup_writeprotect_set(void) {
  static char file_path[BUF_SIZE];
  static char renamed_path[BUF_SIZE];
  static char new_file_path[BUF_SIZE];
  static char dir_path[BUF_SIZE];
  static char new_dir_path[BUF_SIZE];
  static char child_path[BUF_SIZE];

  join_path(file_path, TEST_DIR, "protected-source.tmp");
  join_path(renamed_path, TEST_DIR, "protected-renamed.tmp");
  join_path(new_file_path, TEST_DIR, "protected-new.tmp");
  join_path(dir_path, TEST_DIR, "protected-dir");
  join_path(new_dir_path, TEST_DIR, "protected-new-dir");
  join_path(child_path, dir_path, "child.tmp");

  cleanup_path(child_path);
  cleanup_path(file_path);
  cleanup_path(renamed_path);
  cleanup_path(new_file_path);
  cleanup_path(dir_path);
  cleanup_path(new_dir_path);
  report(DeleteFile(TEST_DIR) != 0, "remove write-protect fixture directory");
  return failures == 0;
}

static void make_repeated_name(char *dst, ULONG len, char c) {
  ULONG i;

  for (i = 0; i < len; i++) {
    dst[i] = c;
  }
  dst[len] = '\0';
}

static void test_root_semantics(void) {
  static char root[BUF_SIZE];
  static char source[BUF_SIZE];
  struct DateStamp ds;
  BPTR lock;
  BPTR fh;
  LONG result;
  LONG err;
  char *colon;

  strncpy(root, TEST_DIR, sizeof(root) - 1);
  root[sizeof(root) - 1] = '\0';
  colon = strchr(root, ':');
  if (colon == NULL) {
    report(0, "derive volume root from test path");
    return;
  }
  colon[1] = '\0';

  printf("TEST root operation semantics root=%s\n", root);
  lock = Lock((STRPTR)root, ACCESS_READ);
  report(lock != 0, "lock volume root control");
  if (lock != 0)
    UnLock(lock);

  result = DeleteFile((STRPTR)root);
  err = IoErr();
  observe_result("delete volume root", result, err);
  report(result == 0, "delete volume root fails");

  join_path(source, TEST_DIR, "root-rename-source.tmp");
  cleanup_path(source);
  report(write_file(source, "root rename\n"), "write root rename source");
  result = Rename((STRPTR)root, (STRPTR)source);
  err = IoErr();
  observe_result("rename volume root as source", result, err);
  report(result == 0, "rename volume root as source fails");

  result = Rename((STRPTR)source, (STRPTR)root);
  err = IoErr();
  observe_result("rename ordinary file to volume root", result, err);
  report(result == 0, "rename ordinary file to volume root fails");
  report(read_file_equals(source, "root rename\n"),
         "failed root rename leaves source intact");

  result = SetProtection((STRPTR)root, FIBF_WRITE);
  err = IoErr();
  observe_result("set protection on volume root", result, err);
  report(result == 0, "set protection on volume root fails");

  make_test_datestamp(&ds, 2001, 2, 3, 4, 5, 6);
  result = SetFileDate((STRPTR)root, &ds);
  err = IoErr();
  observe_result("set date on volume root", result, err);
  report(result == 0, "set date on volume root fails");

  fh = Open((STRPTR)root, MODE_OLDFILE);
  err = IoErr();
  if (fh != 0)
    Close(fh);
  observe_result("open volume root as file", (LONG)fh, err);
  report(fh == 0, "open volume root as file fails");

  lock = CreateDir((STRPTR)root);
  err = IoErr();
  if (lock != 0)
    UnLock(lock);
  observe_result("create volume root directory", (LONG)lock, err);
  report(lock == 0, "create volume root directory fails");

  cleanup_path(source);
  lock = Lock((STRPTR)root, ACCESS_READ);
  report(lock != 0, "volume root survives failed operations");
  if (lock != 0)
    UnLock(lock);
}

static void test_metadata_edges(void) {
  static char path[BUF_SIZE];
  struct DateStamp input;
  struct DateStamp expected;
  LONG unsupported =
      FIBF_READ | FIBF_EXECUTE | FIBF_SCRIPT | FIBF_PURE | FIBF_ARCHIVE;
  LONG result;

  printf("TEST protection masks and date boundaries\n");
  join_path(path, TEST_DIR, "metadata-edge.tmp");
  cleanup_path(path);
  report(write_file(path, "metadata\n"), "write metadata edge source");

  result = SetProtection((STRPTR)path, FIBF_WRITE);
  report(result != 0, "set write-only protection request");
  if (result != 0)
    report(examine_protection_has(path, FIBF_WRITE | FIBF_DELETE, 0),
           "write-only request maps to FAT read-only pair");

  result = SetProtection((STRPTR)path, FIBF_DELETE);
  report(result != 0, "set delete-only protection request");
  if (result != 0)
    report(examine_protection_has(path, FIBF_WRITE | FIBF_DELETE, 0),
           "delete-only request maps to FAT read-only pair");

  result = SetProtection((STRPTR)path, unsupported);
  report(result != 0, "set unsupported-only protection mask");
  if (result != 0)
    report(
        examine_protection_has(path, 0, FIBF_WRITE | FIBF_DELETE | unsupported),
        "unsupported protection bits are not persisted");

  result = SetProtection((STRPTR)path, FIBF_WRITE | unsupported);
  report(result != 0, "set write plus unsupported protection mask");
  if (result != 0)
    report(examine_protection_has(path, FIBF_WRITE | FIBF_DELETE, unsupported),
           "mixed mask persists only FAT read-only pair");

  result = SetProtection((STRPTR)path, ~0L);
  report(result != 0, "set all protection bits");
  if (result != 0)
    report(examine_protection_has(path, FIBF_WRITE | FIBF_DELETE, unsupported),
           "all-bit mask reports only supported protection pair");

  report(SetProtection((STRPTR)path, 0) != 0, "clear metadata edge protection");

  make_test_datestamp(&input, 2000, 1, 2, 3, 4, 47);
  make_test_datestamp(&expected, 2000, 1, 2, 3, 4, 46);
  report(SetFileDate((STRPTR)path, &input) != 0,
         "set odd-second FAT timestamp");
  report(examine_date_matches(path, &expected),
         "odd second rounds down to even FAT second");

  make_test_datestamp(&input, 1978, 1, 1, 12, 34, 56);
  make_test_datestamp(&expected, 1980, 1, 1, 12, 34, 56);
  report(SetFileDate((STRPTR)path, &input) != 0, "set pre-FAT timestamp");
  report(examine_date_matches(path, &expected),
         "pre-FAT date clamps to 1980-01-01");

  make_test_datestamp(&input, 2107, 12, 31, 23, 59, 58);
  report(SetFileDate((STRPTR)path, &input) != 0, "set maximum FAT timestamp");
  report(examine_date_matches(path, &input),
         "maximum FAT timestamp roundtrips");

  make_test_datestamp(&input, 2108, 1, 1, 1, 2, 4);
  make_test_datestamp(&expected, 2107, 12, 31, 1, 2, 4);
  report(SetFileDate((STRPTR)path, &input) != 0, "set post-FAT timestamp");
  report(examine_date_matches(path, &expected),
         "post-FAT date clamps to 2107-12-31");

  input.ds_Days = -1;
  input.ds_Minute = -1;
  input.ds_Tick = -1;
  make_test_datestamp(&expected, 1980, 1, 1, 0, 0, 0);
  report(SetFileDate((STRPTR)path, &input) != 0,
         "set negative DateStamp fields");
  report(examine_date_matches(path, &expected),
         "negative DateStamp fields clamp to FAT minimum");

  make_test_datestamp(&input, 2002, 3, 4, 0, 0, 0);
  input.ds_Minute = 2000;
  input.ds_Tick = 100 * TICKS_PER_SECOND;
  make_test_datestamp(&expected, 2002, 3, 4, 23, 59, 58);
  report(SetFileDate((STRPTR)path, &input) != 0, "set oversized time fields");
  report(examine_date_matches(path, &expected),
         "oversized time fields clamp to 23:59:58");

  report(DeleteFile((STRPTR)path) != 0, "delete metadata edge source");
}

static void test_name_boundaries(void) {
  static const unsigned char invalid_chars[] = {'*', '?', '"', '<',
                                                '>', '|', 0x7f};
  static const char *legal_names[] = {"plus+comma,.tmp", "semi;equals=.tmp",
                                      "brackets[ok].tmp"};
  static char name[300];
  static char path[BUF_SIZE];
  static char source[BUF_SIZE];
  static char component254[255];
  static char component255[256];
  static char component256[257];
  static char dir1_name[201];
  static char dir2_name[201];
  static char leaf511[128];
  static char leaf512[128];
  static char dir1[BUF_SIZE];
  static char dir2[BUF_SIZE];
  static char success_path[BUF_SIZE];
  static char failure_path[BUF_SIZE];
  const char *tail;
  ULONG internal_base_len;
  ULONG leaf_len;
  ULONG i;
  BPTR lock;
  BPTR current_lock;
  BPTR nested_lock;
  BPTR old_dir;
  BPTR parent_dir;
  BPTR fh;
  LONG result;
  LONG err;

  printf("TEST invalid names and path boundaries\n");

  for (i = 0; i < sizeof(invalid_chars); i++) {
    strcpy(name, "bad-X-name.tmp");
    name[4] = (char)invalid_chars[i];
    join_path(path, TEST_DIR, name);
    cleanup_path(path);
    fh = Open((STRPTR)path, MODE_NEWFILE);
    err = IoErr();
    if (fh != 0) {
      Close(fh);
      cleanup_path(path);
    }
    report_failed_with_error((LONG)fh, err, ERROR_INVALID_COMPONENT_NAME,
                             "invalid character file create fails");

    lock = CreateDir((STRPTR)path);
    err = IoErr();
    if (lock != 0) {
      UnLock(lock);
      cleanup_path(path);
    }
    report_failed_with_error((LONG)lock, err, ERROR_INVALID_COMPONENT_NAME,
                             "invalid character directory create fails");

    join_path(source, TEST_DIR, "invalid-rename-source.tmp");
    cleanup_path(source);
    report(write_file(source, "source\n"),
           "write invalid-character rename source");
    result = Rename((STRPTR)source, (STRPTR)path);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_INVALID_COMPONENT_NAME,
                             "invalid character rename destination fails");
    report(read_file_equals(source, "source\n"),
           "invalid rename leaves source intact");
    cleanup_path(source);
  }

  for (i = 0; i < sizeof(legal_names) / sizeof(legal_names[0]); i++) {
    join_path(path, TEST_DIR, legal_names[i]);
    cleanup_path(path);
    report(write_file(path, "legal\n"), "legal LFN punctuation create");
    report(read_file_equals(path, "legal\n"), "legal LFN punctuation read");
    report(DeleteFile((STRPTR)path) != 0, "legal LFN punctuation delete");
  }

  current_lock = Lock(TEST_DIR, ACCESS_READ);
  report(current_lock != 0, "lock test directory for component boundaries");
  if (current_lock != 0) {
    old_dir = CurrentDir(current_lock);

    make_repeated_name(component254, 254, 'a');
    cleanup_path(component254);
    report(write_file(component254, "254\n"), "254-byte component create");
    report(read_file_equals(component254, "254\n"), "254-byte component read");
    report(DeleteFile((STRPTR)component254) != 0, "254-byte component delete");

    make_repeated_name(component255, 255, 'b');
    direct_delete_component(current_lock, component255, NULL);
    report(direct_component_roundtrip(current_lock, component255, "255\n"),
           "255-byte component create/read via handler boundary");
    result = DeleteFile((STRPTR)component255);
    err = IoErr();
    observe_result("DOS DeleteFile 255-byte component", result, err);
    if (result == 0)
      result = direct_delete_component(current_lock, component255, &err);
    report(result != 0, "255-byte component delete via handler boundary");

    make_repeated_name(component256, 256, 'c');
    fh = Open((STRPTR)component256, MODE_NEWFILE);
    err = IoErr();
    if (fh != 0) {
      Close(fh);
      cleanup_path(component256);
    }
    report(fh == 0, "256-byte component create fails at DOS/BSTR limit");
    if (fh != 0) {
      printf("  256-byte component unexpectedly created IoErr=%ld\n", err);
    }

    make_repeated_name(component255, 255, 'c');
    lock = Lock((STRPTR)component255, ACCESS_READ);
    if (lock != 0)
      UnLock(lock);
    report(lock == 0, "256-byte failure creates no 255-byte truncated alias");
    cleanup_path(component255);

    CurrentDir(old_dir);
    UnLock(current_lock);
  }

  tail = strchr(TEST_DIR, ':');
  tail = tail != NULL ? tail + 1 : TEST_DIR;
  while (*tail == '/')
    tail++;
  internal_base_len = 3 + strlen(tail);
  make_repeated_name(dir1_name, 200, 'd');
  make_repeated_name(dir2_name, 200, 'e');
  join_path(dir1, TEST_DIR, dir1_name);
  join_path(dir2, dir1, dir2_name);
  cleanup_path(dir2);
  cleanup_path(dir1);
  lock = CreateDir((STRPTR)dir1);
  if (lock != 0)
    UnLock(lock);
  report(lock != 0, "create first long-path directory");
  current_lock = Lock((STRPTR)dir1, ACCESS_READ);
  report(current_lock != 0, "lock first long-path directory");
  if (current_lock != 0) {
    old_dir = CurrentDir(current_lock);
    lock = CreateDir((STRPTR)dir2_name);
    if (lock != 0)
      UnLock(lock);
    report(lock != 0, "create second long-path directory relative to first");
    CurrentDir(old_dir);
    UnLock(current_lock);
  }

  leaf_len = 511 - (internal_base_len + 1 + 200 + 1 + 200 + 1);
  if (leaf_len == 0 || leaf_len >= sizeof(leaf511) - 1) {
    printf("  Unexpected long-path leaf length %lu\n", leaf_len);
    report(0, "calculate internal 511-character path");
  } else {
    make_repeated_name(leaf511, leaf_len, 'f');
    make_repeated_name(leaf512, leaf_len + 1, 'g');
    join_path(success_path, dir2, leaf511);
    join_path(failure_path, dir2, leaf512);
    cleanup_path(success_path);
    cleanup_path(failure_path);
    current_lock = Lock((STRPTR)dir1, ACCESS_READ);
    report(current_lock != 0, "relock first long-path directory");
    if (current_lock != 0) {
      old_dir = CurrentDir(current_lock);
      nested_lock = Lock((STRPTR)dir2_name, ACCESS_READ);
      err = IoErr();
      observe_result("DOS Lock long parent component", (LONG)nested_lock, err);
      if (nested_lock == 0)
        nested_lock =
            direct_locate_component(current_lock, dir2_name, ACCESS_READ, &err);
      report(nested_lock != 0, "lock long parent via handler boundary");
      if (nested_lock != 0) {
        parent_dir = CurrentDir(nested_lock);
        report(write_file(leaf511, "511\n"),
               "internal 511-character path create");
        report(read_file_equals(leaf511, "511\n"),
               "internal 511-character path read");
        fh = Open((STRPTR)leaf512, MODE_NEWFILE);
        err = IoErr();
        if (fh != 0) {
          Close(fh);
          cleanup_path(leaf512);
        }
        report_failed_with_error((LONG)fh, err, ERROR_BAD_STREAM_NAME,
                                 "internal 512-character path create fails");
        result = DeleteFile((STRPTR)leaf511);
        err = IoErr();
        if (result == 0)
          result = direct_delete_component(nested_lock, leaf511, &err);
        report(result != 0, "delete internal 511-character path");
        CurrentDir(parent_dir);
        UnLock(nested_lock);
      }
      CurrentDir(old_dir);
      result = direct_delete_component(current_lock, dir2_name, &err);
      report(result != 0, "delete second long-path directory");
      UnLock(current_lock);
    }
  }
  cleanup_path(dir2);
  cleanup_path(dir1);
}

static void test_sharing_semantics(void) {
  static char path[BUF_SIZE];
  static char renamed[BUF_SIZE];
  static char dir_path[BUF_SIZE];
  static char dir_renamed[BUF_SIZE];
  static char child_path[BUF_SIZE];
  static char prefix_path[BUF_SIZE];
  static char prefix_long_path[BUF_SIZE];
  BPTR lock1;
  BPTR lock2;
  BPTR child_lock;
  BPTR fh;
  BPTR second;
  char read_buf[16];
  LONG result;
  LONG err;

  printf("TEST sharing and active-object mutation semantics\n");

  join_path(path, TEST_DIR, "locked-file.tmp");
  join_path(renamed, TEST_DIR, "locked-file-renamed.tmp");
  cleanup_path(path);
  cleanup_path(renamed);
  report(write_file(path, "locked\n"), "write multiple-lock source");
  lock1 = Lock((STRPTR)path, ACCESS_READ);
  lock2 = Lock((STRPTR)path, ACCESS_READ);
  report(lock1 != 0 && lock2 != 0, "acquire two shared file locks");
  if (lock1 != 0 && lock2 != 0) {
    result = DeleteFile((STRPTR)path);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "delete fails with two file locks");
    report(Rename((STRPTR)path, (STRPTR)renamed) != 0,
           "rename succeeds with two file locks");
    result = DeleteFile((STRPTR)renamed);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "delete renamed file fails with two locks");
    UnLock(lock1);
    lock1 = 0;
    result = DeleteFile((STRPTR)renamed);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "delete renamed file still fails with one lock");
    UnLock(lock2);
    lock2 = 0;
    report(DeleteFile((STRPTR)renamed) != 0,
           "delete renamed file after releasing locks");
  } else {
    if (lock1 != 0)
      UnLock(lock1);
    if (lock2 != 0)
      UnLock(lock2);
    cleanup_path(path);
  }

  join_path(path, TEST_DIR, "open-read.tmp");
  join_path(renamed, TEST_DIR, "open-read-renamed.tmp");
  cleanup_path(path);
  cleanup_path(renamed);
  report(write_file(path, "read-open\n"), "write read-open source");
  fh = Open((STRPTR)path, MODE_OLDFILE);
  report(fh != 0, "open source for read");
  if (fh != 0) {
    result = DeleteFile((STRPTR)path);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "delete read-open file fails");
    report(Rename((STRPTR)path, (STRPTR)renamed) != 0,
           "rename read-open file succeeds");
    memset(read_buf, 0, sizeof(read_buf));
    report(Seek(fh, 0, OFFSET_BEGINNING) >= 0 && Read(fh, read_buf, 10) == 10 &&
               memcmp(read_buf, "read-open\n", 10) == 0,
           "read handle remains usable after rename");
    Close(fh);
    report(read_file_equals(renamed, "read-open\n"),
           "read-open content follows renamed path");
    report(DeleteFile((STRPTR)renamed) != 0, "delete renamed read-open source");
  }

  join_path(path, TEST_DIR, "open-update.tmp");
  join_path(renamed, TEST_DIR, "open-update-renamed.tmp");
  cleanup_path(path);
  cleanup_path(renamed);
  report(write_file(path, "update-open\n"), "write update-open source");
  fh = Open((STRPTR)path, MODE_READWRITE);
  report(fh != 0, "open source for update");
  if (fh != 0) {
    result = DeleteFile((STRPTR)path);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "delete update-open file fails");
    report(Rename((STRPTR)path, (STRPTR)renamed) != 0,
           "rename update-open file succeeds");
    report(Seek(fh, 0, OFFSET_END) >= 0 && Write(fh, "+", 1) == 1,
           "update handle remains writable after rename");
    Close(fh);
    report(read_file_equals(renamed, "update-open\n+"),
           "updated content follows renamed path");
    report(DeleteFile((STRPTR)renamed) != 0,
           "delete renamed update-open source");
  }

  join_path(dir_path, TEST_DIR, "locked-dir");
  join_path(dir_renamed, TEST_DIR, "locked-dir-renamed");
  cleanup_path(dir_path);
  cleanup_path(dir_renamed);
  lock1 = CreateDir((STRPTR)dir_path);
  if (lock1 != 0)
    UnLock(lock1);
  report(lock1 != 0, "create lock-mutation directory");
  lock1 = Lock((STRPTR)dir_path, ACCESS_READ);
  lock2 = Lock((STRPTR)dir_path, ACCESS_READ);
  report(lock1 != 0 && lock2 != 0, "acquire two shared directory locks");
  if (lock1 != 0 && lock2 != 0) {
    result = DeleteFile((STRPTR)dir_path);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "delete locked directory fails");
    report(Rename((STRPTR)dir_path, (STRPTR)dir_renamed) != 0,
           "rename locked directory succeeds");
    result = DeleteFile((STRPTR)dir_renamed);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "delete renamed directory fails while locked");
    UnLock(lock1);
    UnLock(lock2);
    report(DeleteFile((STRPTR)dir_renamed) != 0,
           "delete renamed directory after releasing locks");
  } else {
    if (lock1 != 0)
      UnLock(lock1);
    if (lock2 != 0)
      UnLock(lock2);
    cleanup_path(dir_path);
  }

  join_path(dir_path, TEST_DIR, "locked-child-dir");
  join_path(dir_renamed, TEST_DIR, "locked-child-dir-renamed");
  join_path(child_path, dir_path, "child.tmp");
  cleanup_path(child_path);
  cleanup_path(dir_path);
  cleanup_path(dir_renamed);
  lock1 = CreateDir((STRPTR)dir_path);
  if (lock1 != 0)
    UnLock(lock1);
  report(lock1 != 0 && write_file(child_path, "child\n"),
         "create directory with child for descendant-lock test");
  child_lock = Lock((STRPTR)child_path, ACCESS_READ);
  report(child_lock != 0, "lock directory child");
  if (child_lock != 0) {
    report(Rename((STRPTR)dir_path, (STRPTR)dir_renamed) != 0,
           "rename parent with locked child succeeds");
    join_path(child_path, dir_renamed, "child.tmp");
    result = DeleteFile((STRPTR)child_path);
    err = IoErr();
    report_failed_with_error(result, err, ERROR_OBJECT_IN_USE,
                             "renamed child remains protected by lock");
    UnLock(child_lock);
    report(DeleteFile((STRPTR)child_path) != 0,
           "delete renamed child after releasing lock");
    report(DeleteFile((STRPTR)dir_renamed) != 0,
           "delete renamed descendant-lock directory");
  }

  join_path(dir_path, TEST_DIR, "open-child-dir");
  join_path(dir_renamed, TEST_DIR, "open-child-dir-renamed");
  join_path(child_path, dir_path, "child.tmp");
  cleanup_path(child_path);
  cleanup_path(dir_path);
  join_path(child_path, dir_renamed, "child.tmp");
  cleanup_path(child_path);
  cleanup_path(dir_renamed);
  lock1 = CreateDir((STRPTR)dir_path);
  if (lock1 != 0)
    UnLock(lock1);
  join_path(child_path, dir_path, "child.tmp");
  report(lock1 != 0 && write_file(child_path, "open child\n"),
         "create directory with open child source");
  fh = Open((STRPTR)child_path, MODE_READWRITE);
  report(fh != 0, "open child for update before parent rename");
  if (fh != 0) {
    report(Rename((STRPTR)dir_path, (STRPTR)dir_renamed) != 0,
           "rename parent with update-open child succeeds");
    report(Seek(fh, 0, OFFSET_END) >= 0 && Write(fh, "+", 1) == 1,
           "descendant update handle remains writable after parent rename");
    Close(fh);
    join_path(child_path, dir_renamed, "child.tmp");
    report(read_file_equals(child_path, "open child\n+"),
           "descendant update follows renamed parent path");
    cleanup_path(child_path);
    report(DeleteFile((STRPTR)dir_renamed) != 0,
           "delete renamed parent after closing child");
  }

  join_path(prefix_path, TEST_DIR, "prefix");
  join_path(prefix_long_path, TEST_DIR, "prefix-long");
  cleanup_path(prefix_path);
  cleanup_path(prefix_long_path);
  report(write_file(prefix_path, "short\n") &&
             write_file(prefix_long_path, "long\n"),
         "create component-boundary conflict controls");
  fh = Open((STRPTR)prefix_long_path, MODE_OLDFILE);
  report(fh != 0, "open longer prefix control");
  if (fh != 0) {
    report(DeleteFile((STRPTR)prefix_path) != 0,
           "open textual prefix does not block separate component");
    Close(fh);
  }
  cleanup_path(prefix_path);
  cleanup_path(prefix_long_path);

  join_path(path, TEST_DIR, "observe-sharing.tmp");
  cleanup_path(path);
  if (write_file(path, "observe\n")) {
    fh = Open((STRPTR)path, MODE_OLDFILE);
    if (fh != 0) {
      second = Open((STRPTR)path, MODE_OLDFILE);
      err = IoErr();
      observe_result("read handle followed by read handle", second, err);
      report(second != 0, "read handle followed by read handle succeeds");
      if (second != 0)
        Close(second);
      second = Open((STRPTR)path, MODE_READWRITE);
      err = second == 0 ? IoErr() : 0;
      observe_result("read handle followed by update handle", second, err);
      report(second != 0, "read handle followed by update handle succeeds");
      if (second != 0)
        Close(second);
      Close(fh);
    }
    fh = Open((STRPTR)path, MODE_READWRITE);
    if (fh != 0) {
      second = Open((STRPTR)path, MODE_OLDFILE);
      err = IoErr();
      observe_result("update handle followed by read handle", second, err);
      report(second != 0, "update handle followed by read handle succeeds");
      if (second != 0)
        Close(second);
      second = Open((STRPTR)path, MODE_READWRITE);
      err = second == 0 ? IoErr() : 0;
      observe_result("update handle followed by update handle", second, err);
      report_failed_with_error(second, err, ERROR_OBJECT_IN_USE,
                               "update handle followed by update handle fails");
      if (second != 0)
        Close(second);
      Close(fh);
    }
  }
  cleanup_path(path);
}

static void observe_file_lock_mutation(const char *fixture, const char *what,
                                       int lock_count, int rename_object) {
  static char path[BUF_SIZE];
  static char renamed[BUF_SIZE];
  BPTR lock1 = 0;
  BPTR lock2 = 0;
  LONG result;
  LONG err;

  join_path(path, TEST_DIR, fixture);
  join_path(renamed, TEST_DIR, "observe-renamed.tmp");
  cleanup_path(path);
  cleanup_path(renamed);
  if (!write_file(path, "observe lock\n")) {
    report(0, "prepare locked-file observation");
    return;
  }

  lock1 = Lock((STRPTR)path, ACCESS_READ);
  if (lock_count == 2)
    lock2 = Lock((STRPTR)path, ACCESS_READ);
  if (lock1 == 0 || (lock_count == 2 && lock2 == 0)) {
    report(0, "acquire locked-file observation locks");
  } else {
    result = rename_object ? Rename((STRPTR)path, (STRPTR)renamed)
                           : DeleteFile((STRPTR)path);
    err = result == 0 ? IoErr() : 0;
    observe_result(what, result, err);
  }

  if (lock2 != 0)
    UnLock(lock2);
  if (lock1 != 0)
    UnLock(lock1);
  cleanup_path(path);
  cleanup_path(renamed);
}

static void observe_open_file_mutation(const char *fixture, const char *what,
                                       LONG mode, int rename_object) {
  static char path[BUF_SIZE];
  static char renamed[BUF_SIZE];
  BPTR fh;
  LONG result;
  LONG err;

  join_path(path, TEST_DIR, fixture);
  join_path(renamed, TEST_DIR, "observe-open-renamed.tmp");
  cleanup_path(path);
  cleanup_path(renamed);
  if (!write_file(path, "observe open\n")) {
    report(0, "prepare open-file observation");
    return;
  }

  fh = Open((STRPTR)path, mode);
  if (fh == 0) {
    report(0, "open file for mutation observation");
  } else {
    result = rename_object ? Rename((STRPTR)path, (STRPTR)renamed)
                           : DeleteFile((STRPTR)path);
    err = result == 0 ? IoErr() : 0;
    observe_result(what, result, err);
    Close(fh);
  }

  cleanup_path(path);
  cleanup_path(renamed);
}

static void observe_directory_lock_mutation(const char *fixture,
                                            const char *what,
                                            int rename_object) {
  static char path[BUF_SIZE];
  static char renamed[BUF_SIZE];
  BPTR created;
  BPTR lock;
  LONG result;
  LONG err;

  join_path(path, TEST_DIR, fixture);
  join_path(renamed, TEST_DIR, "observe-dir-renamed");
  cleanup_path(path);
  cleanup_path(renamed);
  created = CreateDir((STRPTR)path);
  if (created == 0) {
    report(0, "prepare locked-directory observation");
    return;
  }
  UnLock(created);

  lock = Lock((STRPTR)path, ACCESS_READ);
  if (lock == 0) {
    report(0, "lock directory for mutation observation");
  } else {
    result = rename_object ? Rename((STRPTR)path, (STRPTR)renamed)
                           : DeleteFile((STRPTR)path);
    err = result == 0 ? IoErr() : 0;
    observe_result(what, result, err);
    UnLock(lock);
  }

  cleanup_path(path);
  cleanup_path(renamed);
}

static void observe_descendant_lock_rename(void) {
  static char parent[BUF_SIZE];
  static char renamed[BUF_SIZE];
  static char child[BUF_SIZE];
  static char renamed_child[BUF_SIZE];
  BPTR created;
  BPTR child_lock;
  LONG result;
  LONG err;

  join_path(parent, TEST_DIR, "observe-descendant-parent");
  join_path(renamed, TEST_DIR, "observe-descendant-renamed");
  join_path(child, parent, "child.tmp");
  join_path(renamed_child, renamed, "child.tmp");
  cleanup_path(child);
  cleanup_path(parent);
  cleanup_path(renamed_child);
  cleanup_path(renamed);

  created = CreateDir((STRPTR)parent);
  if (created == 0) {
    report(0, "prepare descendant-lock observation directory");
    return;
  }
  UnLock(created);
  if (!write_file(child, "observe child\n")) {
    report(0, "prepare descendant-lock observation child");
    cleanup_path(parent);
    return;
  }

  child_lock = Lock((STRPTR)child, ACCESS_READ);
  if (child_lock == 0) {
    report(0, "lock descendant for parent-rename observation");
  } else {
    result = Rename((STRPTR)parent, (STRPTR)renamed);
    err = result == 0 ? IoErr() : 0;
    observe_result("rename parent with locked descendant", result, err);
    UnLock(child_lock);
  }

  cleanup_path(child);
  cleanup_path(renamed_child);
  cleanup_path(parent);
  cleanup_path(renamed);
}

static void observe_open_matrix(void) {
  static char path[BUF_SIZE];
  BPTR first;
  BPTR second;
  LONG err;

  join_path(path, TEST_DIR, "observe-open-matrix.tmp");
  cleanup_path(path);
  if (!write_file(path, "observe matrix\n")) {
    report(0, "prepare open-sharing matrix");
    return;
  }

  first = Open((STRPTR)path, MODE_OLDFILE);
  if (first == 0) {
    report(0, "open first read handle for matrix");
  } else {
    second = Open((STRPTR)path, MODE_OLDFILE);
    err = second == 0 ? IoErr() : 0;
    observe_result("read handle followed by read handle", second, err);
    if (second != 0)
      Close(second);
    second = Open((STRPTR)path, MODE_READWRITE);
    err = second == 0 ? IoErr() : 0;
    observe_result("read handle followed by update handle", second, err);
    if (second != 0)
      Close(second);
    Close(first);
  }

  first = Open((STRPTR)path, MODE_READWRITE);
  if (first == 0) {
    report(0, "open first update handle for matrix");
  } else {
    second = Open((STRPTR)path, MODE_OLDFILE);
    err = second == 0 ? IoErr() : 0;
    observe_result("update handle followed by read handle", second, err);
    if (second != 0)
      Close(second);
    second = Open((STRPTR)path, MODE_READWRITE);
    err = second == 0 ? IoErr() : 0;
    observe_result("update handle followed by update handle", second, err);
    if (second != 0)
      Close(second);
    Close(first);
  }

  cleanup_path(path);
}

static void observe_root_operations(void) {
  static char root[BUF_SIZE];
  static char source[BUF_SIZE];
  struct FileInfoBlock *fib = NULL;
  struct DateStamp original_date;
  struct DateStamp test_date;
  LONG original_protection = 0;
  BPTR lock;
  BPTR fh;
  LONG result;
  LONG err;
  char *colon;

  strncpy(root, TEST_DIR, sizeof(root) - 1);
  root[sizeof(root) - 1] = '\0';
  colon = strchr(root, ':');
  if (colon == NULL) {
    report(0, "derive root for observation");
    return;
  }
  colon[1] = '\0';

  lock = Lock((STRPTR)root, ACCESS_READ);
  if (lock == 0) {
    report(0, "lock root for observation snapshot");
    return;
  }
  fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
  if (fib == NULL || !Examine(lock, fib)) {
    report(0, "examine root for observation snapshot");
    if (fib != NULL)
      FreeDosObject(DOS_FIB, fib);
    UnLock(lock);
    return;
  }
  original_date = fib->fib_Date;
  original_protection = fib->fib_Protection;
  FreeDosObject(DOS_FIB, fib);
  UnLock(lock);

  result = DeleteFile((STRPTR)root);
  err = result == 0 ? IoErr() : 0;
  observe_result("delete volume root", result, err);

  join_path(source, TEST_DIR, "observe-root-source.tmp");
  cleanup_path(source);
  if (write_file(source, "observe root\n")) {
    result = Rename((STRPTR)root, (STRPTR)source);
    err = result == 0 ? IoErr() : 0;
    observe_result("rename volume root as source", result, err);

    result = Rename((STRPTR)source, (STRPTR)root);
    err = result == 0 ? IoErr() : 0;
    observe_result("rename ordinary file to volume root", result, err);
    cleanup_path(source);
  } else {
    report(0, "prepare root-rename observation source");
  }

  result = SetProtection((STRPTR)root, FIBF_WRITE);
  err = result == 0 ? IoErr() : 0;
  observe_result("set protection on volume root", result, err);
  if (result != 0)
    SetProtection((STRPTR)root, original_protection);

  make_test_datestamp(&test_date, 2001, 2, 3, 4, 5, 6);
  result = SetFileDate((STRPTR)root, &test_date);
  err = result == 0 ? IoErr() : 0;
  observe_result("set date on volume root", result, err);
  if (result != 0)
    SetFileDate((STRPTR)root, &original_date);

  fh = Open((STRPTR)root, MODE_OLDFILE);
  err = fh == 0 ? IoErr() : 0;
  observe_result("open volume root as file", fh, err);
  if (fh != 0)
    Close(fh);

  lock = CreateDir((STRPTR)root);
  err = lock == 0 ? IoErr() : 0;
  observe_result("create volume root directory", lock, err);
  if (lock != 0)
    UnLock(lock);
}

static void observe_reference_semantics(void) {
  printf("OBSERVATION SUITE: results describe filesystem policy only\n");

  observe_file_lock_mutation("observe-lock-delete-one.tmp",
                             "delete file with one shared lock", 1, 0);
  observe_file_lock_mutation("observe-lock-delete-two.tmp",
                             "delete file with two shared locks", 2, 0);
  observe_file_lock_mutation("observe-lock-rename-one.tmp",
                             "rename file with one shared lock", 1, 1);
  observe_file_lock_mutation("observe-lock-rename-two.tmp",
                             "rename file with two shared locks", 2, 1);

  observe_open_file_mutation("observe-read-delete.tmp",
                             "delete file open for read", MODE_OLDFILE, 0);
  observe_open_file_mutation("observe-read-rename.tmp",
                             "rename file open for read", MODE_OLDFILE, 1);
  observe_open_file_mutation("observe-update-delete.tmp",
                             "delete file open for update", MODE_READWRITE, 0);
  observe_open_file_mutation("observe-update-rename.tmp",
                             "rename file open for update", MODE_READWRITE, 1);

  observe_directory_lock_mutation("observe-dir-delete",
                                  "delete directory with shared lock", 0);
  observe_directory_lock_mutation("observe-dir-rename",
                                  "rename directory with shared lock", 1);
  observe_descendant_lock_rename();
  observe_open_matrix();
  observe_root_operations();
}

static int test_oversized_file_policy(const char *path) {
  static struct FileInfoBlock fib;
  char renamed[512];
  BPTR lock;
  BPTR fh;
  LONG err;

  if (path == NULL || path[0] == '\0' || strlen(path) + 9 >= sizeof(renamed)) {
    printf("oversized mode requires a prepared file path\n");
    return 0;
  }
  strcpy(renamed, path);
  strcat(renamed, ".renamed");

  lock = Lock((STRPTR)path, ACCESS_READ);
  report(lock != 0, "oversized file remains lockable");
  if (lock != 0) {
    report(Examine(lock, &fib) != 0 && fib.fib_Size == 0x7fffffffL,
           "oversized file reports saturated size");
    UnLock(lock);
  }

  fh = Open((STRPTR)path, MODE_OLDFILE);
  err = fh == 0 ? IoErr() : 0;
  if (fh != 0)
    Close(fh);
  report_failed_with_error((LONG)fh, err, ERROR_OBJECT_TOO_LARGE,
                           "oversized file input open is rejected");

  fh = Open((STRPTR)path, MODE_READWRITE);
  err = fh == 0 ? IoErr() : 0;
  if (fh != 0)
    Close(fh);
  report_failed_with_error((LONG)fh, err, ERROR_OBJECT_TOO_LARGE,
                           "oversized file update open is rejected");

  fh = Open((STRPTR)path, MODE_NEWFILE);
  err = fh == 0 ? IoErr() : 0;
  if (fh != 0)
    Close(fh);
  report_failed_with_error((LONG)fh, err, ERROR_OBJECT_TOO_LARGE,
                           "oversized file replacement open is rejected");

  lock = Lock((STRPTR)path, ACCESS_READ);
  report(lock != 0 && Examine(lock, &fib) != 0 && fib.fib_Size == 0x7fffffffL,
         "failed replacement does not truncate oversized file");
  if (lock != 0)
    UnLock(lock);

  report(Rename((STRPTR)path, (STRPTR)renamed) != 0,
         "oversized file can be renamed");
  report(DeleteFile((STRPTR)renamed) != 0, "oversized file can be deleted");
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

static int is_dostest_mode(const char *arg) {
  return strcmp(arg, "persist-create") == 0 ||
         strcmp(arg, "persist-check") == 0 ||
         strcmp(arg, "writeprotect-create") == 0 ||
         strcmp(arg, "writeprotect-check") == 0 ||
         strcmp(arg, "writeprotect-cleanup") == 0 ||
         strcmp(arg, "sharing") == 0 || strcmp(arg, "names") == 0 ||
         strcmp(arg, "root") == 0 || strcmp(arg, "metadata") == 0 ||
         strcmp(arg, "semantics") == 0 || strcmp(arg, "observe") == 0 ||
         strcmp(arg, "diskfull") == 0 || strcmp(arg, "oversized") == 0;
}

static void run_semantics_mode(const char *mode) {
  if (strcmp(mode, "sharing") == 0 || strcmp(mode, "semantics") == 0)
    test_sharing_semantics();
  if (strcmp(mode, "names") == 0 || strcmp(mode, "semantics") == 0)
    test_name_boundaries();
  if (strcmp(mode, "root") == 0 || strcmp(mode, "semantics") == 0)
    test_root_semantics();
  if (strcmp(mode, "metadata") == 0 || strcmp(mode, "semantics") == 0)
    test_metadata_edges();
}

int main(int argc, char **argv) {
  const char *mode = NULL;
  const char *target = NULL;
  int i;

  for (i = 1; i < argc; i++) {
    if (is_dostest_mode(argv[i])) {
      mode = argv[i];
    } else {
      target = argv[i];
    }
  }

  if (mode != NULL && strcmp(mode, "oversized") == 0) {
    printf("fatso-fstest oversized running against %s\n",
           target != NULL ? target : "(missing)");
    if (test_oversized_file_policy(target)) {
      printf("ALL OVERSIZED-FILE TESTS PASSED\n");
      return RETURN_OK;
    }
    printf("OVERSIZED-FILE TESTS FAILED failures=%d\n", failures);
    return RETURN_FAIL;
  }

  set_test_dir(target);
  printf("fatso-fstest running against %s\n", TEST_DIR);

  if (mode != NULL && strcmp(mode, "persist-create") == 0) {
    if (create_persistence_set()) {
      printf("PERSISTENCE MARKER CREATED; reboot/remount, then run: "
             "fatso-fstest persist-check %s\n",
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

  if (mode != NULL && strcmp(mode, "writeprotect-create") == 0) {
    if (create_writeprotect_set()) {
      printf("WRITE-PROTECT FIXTURES CREATED; remount read-only, then run: "
             "fatso-fstest writeprotect-check %s\n",
             TEST_DIR);
      return RETURN_OK;
    }
    printf("WRITE-PROTECT FIXTURE CREATE FAILED failures=%d\n", failures);
    return RETURN_FAIL;
  }

  if (mode != NULL && strcmp(mode, "writeprotect-check") == 0) {
    if (check_writeprotected_set()) {
      printf("ALL WRITE-PROTECTED MEDIA TESTS PASSED\n");
      return RETURN_OK;
    }
    printf("WRITE-PROTECTED MEDIA TESTS FAILED failures=%d\n", failures);
    return RETURN_FAIL;
  }

  if (mode != NULL && strcmp(mode, "writeprotect-cleanup") == 0) {
    if (cleanup_writeprotect_set()) {
      printf("WRITE-PROTECT FIXTURES REMOVED\n");
      return RETURN_OK;
    }
    printf("WRITE-PROTECT FIXTURE CLEANUP FAILED failures=%d\n", failures);
    return RETURN_FAIL;
  }

  if (!ensure_test_dir()) {
    return RETURN_FAIL;
  }

  if (mode == NULL) {
    run_default_tests();
  } else if (strcmp(mode, "observe") == 0) {
    observe_reference_semantics();
  } else if (strcmp(mode, "diskfull") == 0) {
    test_disk_full_recovery();
  } else {
    run_semantics_mode(mode);
  }

  if (failures == 0) {
    LONG cleanup_result = DeleteFile(TEST_DIR);

    if (mode != NULL && strcmp(mode, "observe") == 0 && cleanup_result == 0) {
      printf("FAIL remove observation fixture directory IoErr=%ld\n", IoErr());
      failures++;
    } else {
      printf("%s\n", mode != NULL && strcmp(mode, "observe") == 0
                         ? "OBSERVATION SUITE COMPLETED"
                         : "ALL TESTS PASSED");
      return RETURN_OK;
    }
  }

  printf("TESTS FAILED: %d\n", failures);
  return RETURN_FAIL;
}
