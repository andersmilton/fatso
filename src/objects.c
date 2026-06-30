/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <dos/exall.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stddef.h>
#include <string.h>

#include "fatso.h"
#include "trace.h"

#define FATSO_LOCK_MAGIC 0x4c4f434bUL /* LOCK */
#define FATSO_FILE_MAGIC 0x46494c45UL /* FILE */
#define FATSO_DIR_TYPE 2
#define FATSO_FILE_TYPE -3
#define FATSO_ROOT_TYPE 1

struct FatsoLock {
  struct FileLock fl;
  ULONG magic;
  LONG access;
  BYTE is_dir;
  BYTE dir_open;
  DIR dir;
  struct FatsoLock *next;
  char path[FATSO_MAX_PATH];
};

struct FatsoFile {
  ULONG magic;
  FIL file;
  BYTE can_write;
  struct FatsoFile *next;
  char path[FATSO_MAX_PATH];
};

struct FatsoKeyMap {
  LONG key;
  struct FatsoKeyMap *next;
  char path[FATSO_MAX_PATH];
};

static struct FatsoLock *active_locks = NULL;
static struct FatsoFile *active_files = NULL;
static struct FatsoKeyMap *key_maps = NULL;
static LONG next_key = 1000;

static int ensure_mounted_or_reply(struct DosPacket *pkt) {
  LONG err = fatso_ensure_mounted();

  if (err != 0) {
    fatso_reply_packet(pkt, DOSFALSE, err);
    return 0;
  }

  return 1;
}

static int ensure_mounted_or_reply_io(struct DosPacket *pkt) {
  LONG err = fatso_ensure_mounted();

  if (err != 0) {
    fatso_reply_packet(pkt, -1, err);
    return 0;
  }

  return 1;
}

static void copy_string(char *dst, const char *src, ULONG dst_size) {
  ULONG i;

  if (dst_size == 0) {
    return;
  }

  for (i = 0; i + 1 < dst_size && src != NULL && src[i] != '\0'; i++) {
    dst[i] = src[i];
  }
  dst[i] = '\0';
}

static struct FatsoLock *lock_from_bptr(BPTR lock) {
  struct FatsoLock *fl;

  if (lock == 0) {
    return NULL;
  }

  fl = (struct FatsoLock *)BADDR(lock);
  if (fl == NULL || fl->magic != FATSO_LOCK_MAGIC) {
    return NULL;
  }

  return fl;
}

static struct FatsoLock *lock_from_arg(LONG arg) {
  struct FatsoLock *fl;

  fl = lock_from_bptr((BPTR)arg);
  if (fl != NULL) {
    return fl;
  }

  fl = (struct FatsoLock *)arg;
  if (fl != NULL && TypeOfMem(fl) != 0 && fl->magic == FATSO_LOCK_MAGIC) {
    return fl;
  }

  return NULL;
}

static struct FatsoFile *file_from_bptr(BPTR file) {
  struct FatsoFile *ff;

  if (file == 0) {
    return NULL;
  }

  ff = (struct FatsoFile *)BADDR(file);
  if (ff == NULL || ff->magic != FATSO_FILE_MAGIC) {
    return NULL;
  }

  return ff;
}

static const UBYTE *bstr_text(BPTR bstr, UBYTE *len) {
  const UBYTE *s;
  const UBYTE *direct;

  if (bstr == 0) {
    *len = 0;
    return (const UBYTE *)"";
  }

  s = (const UBYTE *)BADDR(bstr);
  if (s != NULL && TypeOfMem((APTR)s) != 0) {
    *len = s[0];
    return &s[1];
  }

  direct = (const UBYTE *)bstr;
  if (direct != NULL && TypeOfMem((APTR)direct) != 0) {
    *len = direct[0];
    return &direct[1];
  }

  *len = 0;
  return (const UBYTE *)"";
}

static FRESULT stat_with_display_fallback(char *path, ULONG path_size,
                                          FILINFO *fi);

static void link_volume_lock(struct FatsoLock *fl) {
  if (fl != NULL) {
    fl->fl.fl_Link = 0;
  }
  if (g_fatso_volume.volume_node != NULL) {
    g_fatso_volume.volume_node->dol_misc.dol_volume.dol_LockList = 0;
  }
}

static void unlink_volume_lock(struct FatsoLock *fl) {
  if (fl != NULL) {
    fl->fl.fl_Link = 0;
  }
  if (g_fatso_volume.volume_node != NULL) {
    g_fatso_volume.volume_node->dol_misc.dol_volume.dol_LockList = 0;
  }
}

static int append_component(char *out, ULONG out_size, const UBYTE *name,
                            UBYTE name_len) {
  ULONG pos;
  UBYTE i;

  pos = strlen(out);

  if (name_len == 0) {
    return 1;
  }

  if (name_len == 1 && name[0] == ':') {
    copy_string(out, FATSO_FATFS_DRIVE "/", out_size);
    return 1;
  }

  if (pos == 0) {
    copy_string(out, FATSO_FATFS_DRIVE "/", out_size);
    pos = strlen(out);
  }

  if (out[pos - 1] != '/') {
    if (pos + 1 >= out_size)
      return 0;
    out[pos++] = '/';
    out[pos] = '\0';
  }

  for (i = 0; i < name_len; i++) {
    char c = (char)name[i];

    if (c == ':') {
      copy_string(out, FATSO_FATFS_DRIVE "/", out_size);
      pos = strlen(out);
      continue;
    }

    if (c == '/') {
      c = '/';
    }

    if (pos + 1 >= out_size) {
      return 0;
    }
    out[pos++] = (char)fatso_latin1_to_cp850_byte((UBYTE)c);
    out[pos] = '\0';
  }

  return 1;
}

static int make_path(char *out, ULONG out_size, BPTR base_lock,
                     BPTR name_bstr) {
  struct FatsoLock *base;
  const UBYTE *name;
  UBYTE name_len;

  base = lock_from_bptr(base_lock);
  if (base != NULL) {
    copy_string(out, base->path, out_size);
  } else {
    copy_string(out, FATSO_FATFS_DRIVE "/", out_size);
  }

  name = bstr_text(name_bstr, &name_len);
  return append_component(out, out_size, name, name_len);
}

static int make_path_from_cstr(char *out, ULONG out_size, const char *name) {
  ULONG pos;
  const UBYTE *p = (const UBYTE *)name;

  if (name == NULL || TypeOfMem((APTR)name) == 0) {
    return 0;
  }

  copy_string(out, FATSO_FATFS_DRIVE "/", out_size);
  pos = strlen(out);

  while (*p != '\0') {
    UBYTE c = *p++;

    if (c == ':') {
      copy_string(out, FATSO_FATFS_DRIVE "/", out_size);
      pos = strlen(out);
      continue;
    }

    if (c == '/') {
      c = '/';
    }

    if (pos + 1 >= out_size) {
      return 0;
    }

    out[pos++] = (char)fatso_latin1_to_cp850_byte(c);
    out[pos] = '\0';
  }

  return 1;
}

static const char *cstr_from_arg(LONG arg) {
  const char *s = (const char *)arg;
  ULONG i;

  if (arg == 0 || TypeOfMem((APTR)s) == 0) {
    return NULL;
  }

  for (i = 0; i < FATSO_MAX_PATH; i++) {
    char c = s[i];
    if (c == '\0') {
      return i == 0 ? NULL : s;
    }
    if ((UBYTE)c < 0x20) {
      return NULL;
    }
  }

  return NULL;
}

static int make_existing_path(char *out, ULONG out_size, BPTR base_lock,
                              BPTR name_bstr, FILINFO *fi, FRESULT *res_out) {
  FRESULT res;

  if (!make_path(out, out_size, base_lock, name_bstr)) {
    if (res_out != NULL)
      *res_out = FR_INVALID_NAME;
    return 0;
  }

  res = stat_with_display_fallback(out, out_size, fi);
  if (res_out != NULL)
    *res_out = res;
  return res == FR_OK;
}

static const char *basename_ptr(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash == NULL ? path : slash + 1;
}

static int dirname_of(char *dst, ULONG dst_size, const char *path) {
  char *slash;

  copy_string(dst, path, dst_size);
  slash = strrchr(dst, '/');
  if (slash == NULL)
    return 0;
  if (slash <= dst + 2) {
    slash[1] = '\0';
  } else {
    *slash = '\0';
  }
  return 1;
}

static void touch_root_date(void) {
  DateStamp(&g_fatso_volume.root_date);
  g_fatso_volume.root_date_valid = TRUE;
}

static void notify_path_and_parent(const char *path) {
  char parent[FATSO_MAX_PATH];

  fatso_notify_change(path);
  if (path != NULL && dirname_of(parent, sizeof(parent), path)) {
    fatso_notify_change(parent);
  }
}

static int local_stricmp(const char *a, const char *b) {
  while (*a != '\0' && *b != '\0') {
    char ca = *a++;
    char cb = *b++;
    if (ca >= 'A' && ca <= 'Z')
      ca = ca - 'A' + 'a';
    if (cb >= 'A' && cb <= 'Z')
      cb = cb - 'A' + 'a';
    if (ca != cb)
      return (int)(unsigned char)ca - (int)(unsigned char)cb;
  }
  return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static ULONG clamp_fsize_to_dos_long(FSIZE_t size) {
  return size > (FSIZE_t)FATSO_DOS_MAX_LONG ? FATSO_DOS_MAX_LONG : (ULONG)size;
}

static LONG clamp_block_count_to_dos_long(FSIZE_t size) {
  FSIZE_t blocks;

  if (g_fatso_volume.block_size == 0) {
    return 0;
  }
  if (size > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    return (LONG)FATSO_DOS_MAX_LONG;
  }
  blocks = (size + (FSIZE_t)g_fatso_volume.block_size - 1) /
           (FSIZE_t)g_fatso_volume.block_size;
  return blocks > (FSIZE_t)FATSO_DOS_MAX_LONG ? (LONG)FATSO_DOS_MAX_LONG
                                              : (LONG)blocks;
}

static int fsize_fits_dos_long(FSIZE_t size) {
  return size <= (FSIZE_t)FATSO_DOS_MAX_LONG;
}

static const char *fi_display_name(const FILINFO *fi) {
#if FF_USE_LFN
  if (fi->fname[0] != '\0')
    return fi->fname;
  return fi->altname;
#else
  return fi->fname;
#endif
}

static int names_match_amiga(const char *fat_name, const char *amiga_name) {
  if (fat_name[0] == '\0')
    return 0;

  if (local_stricmp(fat_name, amiga_name) == 0)
    return 1;

  /* Some AmigaDOS paths derived from FAT hidden/dot names may appear with
     the first character removed (e.g. .fseventsd/FSEVEN~1 shown as SEVEN~1).
     Accept this as a fallback only after direct f_stat() has failed. */
  if (local_stricmp(fat_name + 1, amiga_name) == 0)
    return 1;

  return 0;
}

static int fi_name_matches_amiga(const FILINFO *fi, const char *amiga_name) {
  if (names_match_amiga(fi_display_name(fi), amiga_name))
    return 1;
#if FF_USE_LFN
  if (names_match_amiga(fi->altname, amiga_name))
    return 1;
#endif
  return 0;
}

static int local_strnicmp(const char *a, const char *b, ULONG n) {
  ULONG i;

  for (i = 0; i < n; i++) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z')
      ca = ca - 'A' + 'a';
    if (cb >= 'A' && cb <= 'Z')
      cb = cb - 'A' + 'a';
    if (ca != cb)
      return (int)(unsigned char)ca - (int)(unsigned char)cb;
    if (ca == '\0')
      return 0;
  }

  return 0;
}

static int path_is_same_or_child(const char *parent, const char *path) {
  ULONG len = strlen(parent);

  if (local_stricmp(parent, path) == 0)
    return 1;

  if (len == 0 || parent[len - 1] == '/')
    return 0;

  if (strlen(path) <= len || path[len] != '/')
    return 0;

  return local_strnicmp(parent, path, len) == 0;
}

static int path_has_active_users(const char *path) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = active_files; file != NULL; file = file->next) {
    if (path_is_same_or_child(path, file->path))
      return 1;
  }

  for (lock = active_locks; lock != NULL; lock = lock->next) {
    if (path_is_same_or_child(path, lock->path))
      return 1;
  }

  return 0;
}

static int writable_path_has_conflict(const char *path) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = active_files; file != NULL; file = file->next) {
    if (path_is_same_or_child(path, file->path) ||
        path_is_same_or_child(file->path, path))
      return 1;
  }

  for (lock = active_locks; lock != NULL; lock = lock->next) {
    if (path_is_same_or_child(path, lock->path))
      return 1;
    if (lock->access == EXCLUSIVE_LOCK &&
        path_is_same_or_child(lock->path, path))
      return 1;
  }

  return 0;
}

static int ensure_writable_or_reply(struct DosPacket *pkt) {
  if (g_fatso_volume.read_only) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_DISK_WRITE_PROTECTED);
    return 0;
  }

  return 1;
}

static int ensure_writable_or_reply_io(struct DosPacket *pkt) {
  if (g_fatso_volume.read_only) {
    fatso_reply_packet(pkt, -1, ERROR_DISK_WRITE_PROTECTED);
    return 0;
  }

  return 1;
}

static FRESULT stat_with_display_fallback(char *path, ULONG path_size,
                                          FILINFO *fi) {
  FRESULT res;
  char parent[FATSO_MAX_PATH];
  const char *want;
  DIR dir;

  res = f_stat(path, fi);
  if (res == FR_OK)
    return res;

  want = basename_ptr(path);
  if (want[0] == '\0')
    return res;
  if (!dirname_of(parent, sizeof(parent), path))
    return res;

  if (f_opendir(&dir, parent) != FR_OK)
    return res;

  while (f_readdir(&dir, fi) == FR_OK && fi->fname[0] != '\0') {
    const char *match_name = fi_display_name(fi);
    if (fi_name_matches_amiga(fi, want)) {
      ULONG len = strlen(parent);
      if (len + 1 + strlen(match_name) < path_size) {
        if (parent[len - 1] != '/') {
          parent[len++] = '/';
          parent[len] = '\0';
        }
        strcat(parent, match_name);
        copy_string(path, parent, path_size);
      }
      f_closedir(&dir);
      return FR_OK;
    }
  }

  f_closedir(&dir);
  return res;
}

static LONG allocate_key(void) {
  LONG key = next_key++;

  if (next_key <= 0 || next_key > 0x3fffffffL) {
    next_key = 1000;
  }
  return key;
}

static struct FatsoKeyMap *find_key_map(const char *path) {
  struct FatsoKeyMap *map;

  for (map = key_maps; map != NULL; map = map->next) {
    if (strcmp(map->path, path) == 0) {
      return map;
    }
  }
  return NULL;
}

static LONG lock_key_for_path(const char *path) {
  struct FatsoKeyMap *map;

  if (path == NULL || strcmp(path, FATSO_FATFS_DRIVE "/") == 0) {
    return 1;
  }
  map = find_key_map(path);
  if (map != NULL) {
    return map->key;
  }

  map = (struct FatsoKeyMap *)AllocVec(sizeof(*map), MEMF_PUBLIC | MEMF_CLEAR);
  if (map == NULL) {
    return 2;
  }
  copy_string(map->path, path, sizeof(map->path));
  map->key = allocate_key();
  map->next = key_maps;
  key_maps = map;
  return map->key;
}

static void remember_key_for_path(const char *path) {
  (void)lock_key_for_path(path);
}

static void forget_key_for_path(const char *path) {
  struct FatsoKeyMap **link;

  if (path == NULL) {
    return;
  }
  for (link = &key_maps; *link != NULL; link = &(*link)->next) {
    if (strcmp((*link)->path, path) == 0) {
      struct FatsoKeyMap *dead = *link;
      *link = dead->next;
      FreeVec(dead);
      return;
    }
  }
}

static void rename_key_for_path(const char *old_path, const char *new_path) {
  if (old_path == NULL || new_path == NULL) {
    return;
  }

  /* Treat renamed objects as new public identities.  Workbench's rename
     refresh path can hold stale icon state for the old name, so avoid making
     the newly located object indistinguishable from the pre-rename one. */
  forget_key_for_path(old_path);
  forget_key_for_path(new_path);
  remember_key_for_path(new_path);
}

static struct FatsoLock *alloc_lock(const char *path, LONG access,
                                    BYTE is_dir) {
  struct FatsoLock *fl;

  fl = (struct FatsoLock *)AllocVec(sizeof(*fl), MEMF_PUBLIC | MEMF_CLEAR);
  if (fl == NULL) {
    return NULL;
  }

  fl->fl.fl_Link = 0;
  fl->fl.fl_Key = lock_key_for_path(path);
  fl->fl.fl_Access = access;
  fl->fl.fl_Task = g_fatso_volume.handler_port;
  fl->fl.fl_Volume = g_fatso_volume.volume_node != NULL
                         ? MKBADDR(g_fatso_volume.volume_node)
                         : 0;

  link_volume_lock(fl);

  fl->magic = FATSO_LOCK_MAGIC;
  fl->access = access;
  fl->is_dir = is_dir;
  copy_string(fl->path, path, sizeof(fl->path));
  fl->next = active_locks;
  active_locks = fl;
  fatso_log("wb alloc_lock path=%s bptr=%lx key=%ld access=%ld dir=%ld", path,
            MKBADDR(fl), fl->fl.fl_Key, access, (LONG)is_dir);
  return fl;
}

static void close_active_dir_scans(void) {
  struct FatsoLock *lock;

  for (lock = active_locks; lock != NULL; lock = lock->next) {
    if (lock->dir_open) {
      f_closedir(&lock->dir);
      lock->dir_open = FALSE;
      fatso_log("wb close_dir_scan path=%s", lock->path);
    }
  }
}

static void free_lock(struct FatsoLock *fl) {
  struct FatsoLock **link;

  if (fl == NULL)
    return;

  for (link = &active_locks; *link != NULL; link = &(*link)->next) {
    if (*link == fl) {
      *link = fl->next;
      break;
    }
  }

  unlink_volume_lock(fl);

  fatso_log("wb free_lock path=%s bptr=%lx key=%ld", fl->path, MKBADDR(fl),
            fl->fl.fl_Key);

  if (fl->dir_open) {
    f_closedir(&fl->dir);
  }

  fl->magic = 0;
  FreeVec(fl);
}

BPTR fatso_make_root_lock(void) {
  struct FatsoLock *fl;

  fl = alloc_lock(FATSO_FATFS_DRIVE "/", SHARED_LOCK, TRUE);
  if (fl == NULL) {
    return 0;
  }

  return MKBADDR(fl);
}

void fatso_free_public_lock(BPTR lock) {
  struct FatsoLock *fl = lock_from_bptr(lock);

  if (fl != NULL) {
    free_lock(fl);
  }
}

void fatso_rebind_volume_locks(struct DosList *volume_node) {
  struct FatsoLock *lock;
  BPTR volume_bptr = volume_node != NULL ? MKBADDR(volume_node) : 0;

  if (volume_node != NULL) {
    volume_node->dol_misc.dol_volume.dol_LockList = 0;
  }

  for (lock = active_locks; lock != NULL; lock = lock->next) {
    lock->fl.fl_Volume = volume_bptr;
    lock->fl.fl_Link = 0;
    if (volume_node != NULL) {
      link_volume_lock(lock);
    }
  }
}

static LONG days_before_year(ULONG year) {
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

static UBYTE days_in_month(ULONG year, ULONG month) {
  static const UBYTE days[12] = {31, 28, 31, 30, 31, 30,
                                 31, 31, 30, 31, 30, 31};

  if (month == 2 && (year % 4) == 0 &&
      ((year % 100) != 0 || (year % 400) == 0)) {
    return 29;
  }

  return days[month - 1];
}

static void fat_time_to_datestamp(WORD fdate, WORD ftime,
                                  struct DateStamp *ds) {
  ULONG year = 1980 + ((fdate >> 9) & 0x7f);
  ULONG month = (fdate >> 5) & 0x0f;
  ULONG day = fdate & 0x1f;
  ULONG hour = (ftime >> 11) & 0x1f;
  ULONG minute = (ftime >> 5) & 0x3f;
  ULONG second = (ftime & 0x1f) * 2;
  LONG days;
  ULONG m;

  if (month < 1 || month > 12)
    month = 1;
  if (day < 1 || day > days_in_month(year, month))
    day = 1;

  days = days_before_year(year);
  for (m = 1; m < month; m++) {
    days += days_in_month(year, m);
  }
  days += day - 1;

  ds->ds_Days = days;
  ds->ds_Minute = hour * 60 + minute;
  ds->ds_Tick = second * TICKS_PER_SECOND;
}

static void datestamp_to_fat_time(const struct DateStamp *ds, WORD *fdate,
                                  WORD *ftime) {
  LONG days = ds->ds_Days;
  LONG minutes = ds->ds_Minute;
  LONG ticks = ds->ds_Tick;
  ULONG year = 1978;
  ULONG month = 1;
  ULONG day;
  ULONG hour;
  ULONG minute;
  ULONG second;
  ULONG dim;

  if (days < days_before_year(1980)) {
    days = days_before_year(1980);
  }

  while (year < 2107) {
    LONG year_days = days_before_year(year + 1) - days_before_year(year);
    if (days < year_days) {
      break;
    }
    days -= year_days;
    year++;
  }

  if (year >= 2107 && days >= days_before_year(2108) - days_before_year(2107)) {
    year = 2107;
    month = 12;
    day = 31;
  } else {
    while (month < 12) {
      dim = days_in_month(year, month);
      if ((ULONG)days < dim) {
        break;
      }
      days -= dim;
      month++;
    }
    day = (ULONG)days + 1;
  }

  if (minutes < 0) {
    minutes = 0;
  } else if (minutes > 1439) {
    minutes = 1439;
  }

  if (ticks < 0) {
    ticks = 0;
  } else if (ticks >= 60 * TICKS_PER_SECOND) {
    ticks = 60 * TICKS_PER_SECOND - 1;
  }

  hour = (ULONG)(minutes / 60);
  minute = (ULONG)(minutes % 60);
  second = (ULONG)(ticks / TICKS_PER_SECOND);

  *fdate = (WORD)(((year - 1980) << 9) | (month << 5) | day);
  *ftime = (WORD)((hour << 11) | (minute << 5) | (second / 2));
}

static const char *current_volume_name(void) {
  static char name[64];
  UBYTE *bstr;
  UBYTE len;

  if (g_fatso_volume.volume_node == NULL ||
      g_fatso_volume.volume_node->dol_Name == 0) {
    return "FAT0";
  }

  bstr = (UBYTE *)BADDR(g_fatso_volume.volume_node->dol_Name);
  if (bstr == NULL || TypeOfMem(bstr) == 0) {
    return "FAT0";
  }

  len = bstr[0];
  if (len >= sizeof(name)) {
    len = sizeof(name) - 1;
  }

  memcpy(name, &bstr[1], len);
  name[len] = '\0';
  return name;
}

static void set_fib_name(struct FileInfoBlock *fib, const char *name) {
  ULONG len = strlen(name);
  ULONG max = sizeof(fib->fib_FileName) - 2;
  ULONG i;

  if (len > max)
    len = max;

  /* This packet path is consumed as length byte + text by the tested
     AmigaDOS/Workbench environment; using a plain C string drops byte 0. */
  fib->fib_FileName[0] = (TEXT)len;
  for (i = 0; i < len; i++)
    fib->fib_FileName[i + 1] = name[i];
  fib->fib_FileName[len + 1] = '\0';
}

static void make_child_key_path(char *dst, ULONG dst_size, const char *parent,
                                const char *child) {
  ULONG len;

  copy_string(dst, parent, dst_size);
  len = strlen(dst);
  if (len > 0 && dst[len - 1] != '/' && len + 1 < dst_size) {
    dst[len++] = '/';
    dst[len] = '\0';
  }
  if (len + strlen(child) < dst_size) {
    strcat(dst, child);
  }
}

static void fill_fib(struct FileInfoBlock *fib, const FILINFO *fi, BYTE root,
                     const char *key_path) {
  ULONG size;
  char display_name[FF_MAX_LFN + 1];

  memset(fib, 0, sizeof(*fib));
  if (root) {
    set_fib_name(fib, current_volume_name());
  } else {
    fatso_fatfs_to_amiga(display_name, sizeof(display_name),
                         fi_display_name(fi));
    set_fib_name(fib, display_name);
  }
  fib->fib_DiskKey = key_path != NULL ? lock_key_for_path(key_path) : 1;

  if (root) {
    fib->fib_DirEntryType = FATSO_DIR_TYPE;
    fib->fib_EntryType = FATSO_DIR_TYPE;
  } else if (fi->fattrib & AM_DIR) {
    fib->fib_DirEntryType = FATSO_DIR_TYPE;
    fib->fib_EntryType = FATSO_DIR_TYPE;
  } else {
    fib->fib_DirEntryType = FATSO_FILE_TYPE;
    fib->fib_EntryType = FATSO_FILE_TYPE;
  }

  if (!root && (fi->fattrib & AM_RDO)) {
    fib->fib_Protection |= FIBF_WRITE | FIBF_DELETE;
  }

  size = clamp_fsize_to_dos_long(fi->fsize);
  fib->fib_Size = (LONG)size;
  fib->fib_NumBlocks = clamp_block_count_to_dos_long(fi->fsize);
  if (root && g_fatso_volume.root_date_valid) {
    fib->fib_Date = g_fatso_volume.root_date;
  } else {
    fat_time_to_datestamp(fi->fdate, fi->ftime, &fib->fib_Date);
  }
}

void fatso_handle_locate_object(struct DosPacket *pkt) {
  TRACE0("locate_object");
  char path[FATSO_MAX_PATH];
  FILINFO fi;
  FRESULT res;
  struct FatsoLock *fl;

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  if (!make_path(path, sizeof(path), (BPTR)pkt->dp_Arg1, (BPTR)pkt->dp_Arg2)) {
    fatso_log("wb locate failed line-too-long arg1=%ld arg2=%ld access=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_LINE_TOO_LONG);
    return;
  }

  fatso_log("wb locate path=%s access=%ld base=%ld name=%ld", path,
            pkt->dp_Arg3, pkt->dp_Arg1, pkt->dp_Arg2);

  if (strcmp(path, FATSO_FATFS_DRIVE "/") == 0) {
    fl = alloc_lock(path, pkt->dp_Arg3, TRUE);
  } else {
    char original_path[FATSO_MAX_PATH];
    copy_string(original_path, path, sizeof(original_path));
    res = stat_with_display_fallback(path, sizeof(path), &fi);
    if (res != FR_OK) {
      fatso_log("wb locate failed path=%s fr=%ld err=%ld", path, (LONG)res,
                fatso_map_fresult(res));
      fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
    fl = alloc_lock(path, pkt->dp_Arg3, (fi.fattrib & AM_DIR) != 0);
  }

  if (fl == NULL) {
    fatso_log("wb locate no-store path=%s", path);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_reply_packet(pkt, MKBADDR(fl), 0);
}

void fatso_handle_free_lock(struct DosPacket *pkt) {
  struct FatsoLock *fl = lock_from_bptr((BPTR)pkt->dp_Arg1);

  if (fl != NULL) {
    free_lock(fl);
  }

  fatso_reply_packet(pkt, DOSTRUE, 0);
}

static struct FatsoLock *dup_lock_for_path(const char *path, LONG access,
                                           BYTE is_dir) {
  return alloc_lock(path, access, is_dir);
}

void fatso_handle_copy_dir(struct DosPacket *pkt) {
  struct FatsoLock *src = lock_from_bptr((BPTR)pkt->dp_Arg1);
  struct FatsoLock *dst;

  if (src == NULL) {
    fatso_log("wb copy_dir invalid src=%ld", pkt->dp_Arg1);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  fatso_log("wb copy_dir src=%s srclock=%lx key=%ld", src->path, pkt->dp_Arg1,
            src->fl.fl_Key);
  dst = dup_lock_for_path(src->path, src->access, src->is_dir);
  if (dst == NULL) {
    fatso_log("wb copy_dir no-store src=%s", src->path);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_log("wb copy_dir ok src=%s dstlock=%lx key=%ld", src->path,
            MKBADDR(dst), dst->fl.fl_Key);
  fatso_reply_packet(pkt, MKBADDR(dst), 0);
}

static int parent_path_for(const char *src, char *path, ULONG path_size) {
  char *slash;

  copy_string(path, src, path_size);
  if (strcmp(path, FATSO_FATFS_DRIVE "/") == 0) {
    return 0;
  }

  slash = strrchr(path, '/');
  if (slash == NULL || slash <= path + 2) {
    copy_string(path, FATSO_FATFS_DRIVE "/", path_size);
  } else {
    *slash = '\0';
  }

  return 1;
}

void fatso_handle_parent(struct DosPacket *pkt) {
  struct FatsoLock *src = lock_from_bptr((BPTR)pkt->dp_Arg1);
  char path[FATSO_MAX_PATH];
  struct FatsoLock *parent;

  if (src == NULL) {
    fatso_log("wb parent invalid src=%ld", pkt->dp_Arg1);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  if (!parent_path_for(src->path, path, sizeof(path))) {
    fatso_log("wb parent root src=%s -> 0", src->path);
    fatso_reply_packet(pkt, 0, 0);
    return;
  }

  fatso_log("wb parent src=%s parent=%s", src->path, path);
  parent = alloc_lock(path, SHARED_LOCK, TRUE);
  if (parent == NULL) {
    fatso_log("wb parent no-store src=%s parent=%s", src->path, path);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_log("wb parent ok src=%s parent=%s lock=%lx key=%ld", src->path, path,
            MKBADDR(parent), parent->fl.fl_Key);
  fatso_reply_packet(pkt, MKBADDR(parent), 0);
}

static int lock_is_active(struct FatsoLock *want) {
  struct FatsoLock *lock;

  if (want == NULL) {
    return 0;
  }
  for (lock = active_locks; lock != NULL; lock = lock->next) {
    if (lock == want) {
      return 1;
    }
  }
  return 0;
}

void fatso_handle_same_lock(struct DosPacket *pkt) {
  struct FatsoLock *a = lock_from_arg(pkt->dp_Arg1);
  struct FatsoLock *b = lock_from_arg(pkt->dp_Arg2);
  LONG result;

  if (!lock_is_active(a) || !lock_is_active(b)) {
    fatso_log("wb same_lock invalid aarg=%ld barg=%ld a=%lx b=%lx -> diff",
              pkt->dp_Arg1, pkt->dp_Arg2, (ULONG)a, (ULONG)b);
    fatso_reply_packet(pkt, LOCK_DIFFERENT, 0);
    return;
  }

  if (a->fl.fl_Task != b->fl.fl_Task || a->fl.fl_Volume != b->fl.fl_Volume) {
    result = LOCK_DIFFERENT;
  } else if (a->fl.fl_Key == b->fl.fl_Key) {
    result = LOCK_SAME;
  } else {
    result = LOCK_SAME_VOLUME;
  }

  /* On AmigaOS 2.x, dos.library's public SameLock() appears to translate
     ACTION_SAME_LOCK replies from custom handlers before returning them.  The
     documented public values are LOCK_SAME=0 and LOCK_SAME_VOLUME=1, but
     replying with those directly made SameLock() report them swapped for FAT0.
     Reply with the compatibility values so public SameLock() matches FFS and
     the documented API. */
  if (result == LOCK_SAME) {
    result = LOCK_SAME_VOLUME;
  } else if (result == LOCK_SAME_VOLUME) {
    result = LOCK_SAME;
  }

  fatso_log(
      "wb same_lock aarg=%ld a=%lx akey=%ld barg=%ld b=%lx bkey=%ld reply=%ld",
      pkt->dp_Arg1, (ULONG)a, a->fl.fl_Key, pkt->dp_Arg2, (ULONG)b,
      b->fl.fl_Key, result);
  fatso_reply_packet(pkt, result, 0);
}

void fatso_handle_copy_dir_fh(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  struct FatsoLock *lock;

  if (file == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  lock = dup_lock_for_path(file->path, SHARED_LOCK, FALSE);
  if (lock == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_reply_packet(pkt, MKBADDR(lock), 0);
}

void fatso_handle_parent_fh(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  char path[FATSO_MAX_PATH];
  struct FatsoLock *parent;

  if (file == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!parent_path_for(file->path, path, sizeof(path))) {
    fatso_reply_packet(pkt, 0, 0);
    return;
  }

  parent = alloc_lock(path, SHARED_LOCK, TRUE);
  if (parent == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_reply_packet(pkt, MKBADDR(parent), 0);
}

void fatso_handle_examine_object(struct DosPacket *pkt) {
  TRACE0("examine_object");
  struct FatsoLock *fl = lock_from_bptr((BPTR)pkt->dp_Arg1);
  struct FileInfoBlock *fib =
      (struct FileInfoBlock *)fatso_packet_ptr(pkt->dp_Arg2);
  FILINFO fi;
  FRESULT res;

  if (fl == NULL || fib == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  fatso_log("wb examine_object path=%s dir=%ld", fl->path, (LONG)fl->is_dir);

  if (strcmp(fl->path, FATSO_FATFS_DRIVE "/") == 0) {
    memset(&fi, 0, sizeof(fi));
    fill_fib(fib, &fi, TRUE, fl->path);
  } else {
    res = f_stat(fl->path, &fi);
    if (res != FR_OK) {
      fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
    fill_fib(fib, &fi, FALSE, fl->path);
  }

  if (fl->dir_open) {
    f_closedir(&fl->dir);
    fl->dir_open = FALSE;
  }

  if (fl->is_dir) {
    res = f_opendir(&fl->dir, fl->path);
    if (res == FR_OK) {
      fl->dir_open = TRUE;
    }
    fatso_log("wb examine_object opendir path=%s fr=%ld", fl->path, (LONG)res);
  }

  fatso_reply_packet(pkt, DOSTRUE, 0);
}

static ULONG exall_entry_field_size(LONG type) {
  switch (type) {
  case ED_NAME:
    return offsetof(struct ExAllData, ed_Type);
  case ED_TYPE:
    return offsetof(struct ExAllData, ed_Size);
  case ED_SIZE:
    return offsetof(struct ExAllData, ed_Prot);
  case ED_PROTECTION:
    return offsetof(struct ExAllData, ed_Days);
  case ED_DATE:
    return offsetof(struct ExAllData, ed_Comment);
  case ED_COMMENT:
    return offsetof(struct ExAllData, ed_OwnerUID);
  default:
    return 0;
  }
}

static UBYTE *align_long_ptr(UBYTE *ptr) {
  ULONG value = (ULONG)ptr;
  value = (value + 3UL) & ~3UL;
  return (UBYTE *)value;
}

static void fill_exall_entry(struct ExAllData *ead, ULONG field_size, LONG type,
                             const FILINFO *fi, char *name_storage) {
  char display_name[FF_MAX_LFN + 1];
  ULONG size;
  struct DateStamp ds;

  memset(ead, 0, field_size);
  fatso_fatfs_to_amiga(display_name, sizeof(display_name), fi_display_name(fi));
  strcpy(name_storage, display_name);
  ead->ed_Name = name_storage;

  if (type >= ED_TYPE) {
    ead->ed_Type = (fi->fattrib & AM_DIR) ? FATSO_DIR_TYPE : FATSO_FILE_TYPE;
  }
  if (type >= ED_SIZE) {
    size = clamp_fsize_to_dos_long(fi->fsize);
    ead->ed_Size = size;
  }
  if (type >= ED_PROTECTION && (fi->fattrib & AM_RDO)) {
    ead->ed_Prot = FIBF_WRITE | FIBF_DELETE;
  }
  if (type >= ED_DATE) {
    fat_time_to_datestamp(fi->fdate, fi->ftime, &ds);
    ead->ed_Days = ds.ds_Days;
    ead->ed_Mins = ds.ds_Minute;
    ead->ed_Ticks = ds.ds_Tick;
  }
  if (type >= ED_COMMENT) {
    ead->ed_Comment = NULL;
  }
}

void fatso_handle_examine_all(struct DosPacket *pkt) {
  struct FatsoLock *fl = lock_from_bptr((BPTR)pkt->dp_Arg1);
  UBYTE *buffer = (UBYTE *)pkt->dp_Arg2;
  LONG buffer_size = pkt->dp_Arg3;
  LONG type = pkt->dp_Arg4;
  struct ExAllControl *control = (struct ExAllControl *)pkt->dp_Arg5;
  ULONG field_size;
  ULONG consumed;
  ULONG returned;
  UBYTE *cursor;
  UBYTE *end;
  struct ExAllData *prev;
  DIR dir;
  FILINFO fi;
  FRESULT res;
  BOOL more;

  if (buffer != NULL && TypeOfMem(buffer) == 0) {
    buffer = NULL;
  }
  if (control != NULL && TypeOfMem(control) == 0) {
    control = NULL;
  }

  if (fl == NULL || buffer == NULL || control == NULL || buffer_size <= 0) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }
  if (!fl->is_dir) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_WRONG_TYPE);
    return;
  }
  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  field_size = exall_entry_field_size(type);
  if (field_size == 0) {
    control->eac_Entries = 0;
    fatso_log("wb exall unsupported type=%ld path=%s", type, fl->path);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }
  if (control->eac_MatchString != NULL || control->eac_MatchFunc != NULL) {
    control->eac_Entries = 0;
    fatso_log("wb exall unsupported match path=%s type=%ld", fl->path, type);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NOT_IMPLEMENTED);
    return;
  }

  res = f_opendir(&dir, fl->path);
  if (res != FR_OK) {
    control->eac_Entries = 0;
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  consumed = 0;
  while (consumed < control->eac_LastKey) {
    res = f_readdir(&dir, &fi);
    if (res != FR_OK || fi.fname[0] == '\0') {
      f_closedir(&dir);
      control->eac_Entries = 0;
      fatso_log("wb exall end while skipping path=%s lastkey=%ld", fl->path,
                control->eac_LastKey);
      fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_MORE_ENTRIES);
      return;
    }
    consumed++;
  }

  cursor = align_long_ptr(buffer);
  end = buffer + buffer_size;
  prev = NULL;
  returned = 0;
  more = FALSE;

  for (;;) {
    struct ExAllData *ead;
    char *name_storage;
    const char *fat_name;
    ULONG name_len;
    UBYTE *next_cursor;

    res = f_readdir(&dir, &fi);
    if (res != FR_OK) {
      f_closedir(&dir);
      control->eac_Entries = returned;
      fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
    if (fi.fname[0] == '\0') {
      break;
    }

    fat_name = fi_display_name(&fi);
    name_len = strlen(fat_name) + 1;
    if (cursor + field_size + name_len > end) {
      more = TRUE;
      break;
    }

    ead = (struct ExAllData *)cursor;
    name_storage = (char *)(cursor + field_size);
    fill_exall_entry(ead, field_size, type, &fi, name_storage);
    if (prev != NULL) {
      prev->ed_Next = ead;
    }
    prev = ead;
    returned++;
    consumed++;
    control->eac_LastKey = consumed;

    next_cursor =
        align_long_ptr((UBYTE *)name_storage + strlen(name_storage) + 1);
    if (next_cursor <= cursor) {
      more = TRUE;
      break;
    }
    cursor = next_cursor;
  }

  if (prev != NULL) {
    prev->ed_Next = NULL;
  }
  f_closedir(&dir);
  control->eac_Entries = returned;

  fatso_log("wb exall path=%s type=%ld entries=%ld lastkey=%ld more=%ld",
            fl->path, type, control->eac_Entries, control->eac_LastKey,
            (LONG)more);

  if (returned == 0 && more) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
  } else if (more) {
    fatso_reply_packet(pkt, DOSTRUE, 0);
  } else {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_MORE_ENTRIES);
  }
}

void fatso_handle_examine_next(struct DosPacket *pkt) {
  TRACE0("examine_next");
  struct FatsoLock *fl = lock_from_bptr((BPTR)pkt->dp_Arg1);
  struct FileInfoBlock *fib =
      (struct FileInfoBlock *)fatso_packet_ptr(pkt->dp_Arg2);
  FILINFO fi;
  FRESULT res;
  char key_path[FATSO_MAX_PATH];

  if (fl == NULL || fib == NULL || !fl->dir_open) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  res = f_readdir(&fl->dir, &fi);
  if (res != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (fi.fname[0] == '\0') {
    fatso_log("wb examine_next end path=%s", fl->path);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_MORE_ENTRIES);
    return;
  }

  make_child_key_path(key_path, sizeof(key_path), fl->path,
                      fi_display_name(&fi));
  fatso_log("wb examine_next parent=%s name=%s key=%ld", fl->path,
            fi_display_name(&fi), lock_key_for_path(key_path));
  fill_fib(fib, &fi, FALSE, key_path);
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

static void handle_find_file(struct DosPacket *pkt,
                             struct MsgPort *handler_port, BYTE mode,
                             BYTE resolve_existing, BYTE can_write) {
  struct FileHandle *fh = (struct FileHandle *)BADDR(pkt->dp_Arg1);
  char path[FATSO_MAX_PATH];
  struct FatsoFile *file;
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  if (can_write && !ensure_writable_or_reply(pkt)) {
    return;
  }

  if (fh == NULL ||
      !make_path(path, sizeof(path), (BPTR)pkt->dp_Arg2, (BPTR)pkt->dp_Arg3)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (resolve_existing) {
    res = stat_with_display_fallback(path, sizeof(path), &fi);
    if (res != FR_OK && resolve_existing == 1) {
      fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
  }

  if (can_write && writable_path_has_conflict(path)) {
    fatso_log("wb open conflict path=%s mode=%ld", path, (LONG)mode);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  fatso_log("wb open path=%s mode=%ld write=%ld", path, (LONG)mode,
            (LONG)can_write);
  file = (struct FatsoFile *)AllocVec(sizeof(*file), MEMF_PUBLIC | MEMF_CLEAR);
  if (file == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  file->magic = FATSO_FILE_MAGIC;
  file->can_write = can_write;
  copy_string(file->path, path, sizeof(file->path));

  res = f_open(&file->file, file->path, mode);
  if (res != FR_OK) {
    fatso_log("wb open failed path=%s fr=%ld err=%ld", file->path, (LONG)res,
              fatso_map_fresult(res));
    FreeVec(file);
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (can_write) {
    remember_key_for_path(file->path);
  }

  fatso_log("wb open ok path=%s fharg=%lx", file->path, MKBADDR(file));
  file->next = active_files;
  active_files = file;

  fh->fh_Type = handler_port;
  fh->fh_Arg1 = MKBADDR(file);
  fh->fh_Arg2 = 0;

  fatso_reply_packet(pkt, DOSTRUE, 0);
}

void fatso_handle_findinput(struct DosPacket *pkt,
                            struct MsgPort *handler_port) {
  handle_find_file(pkt, handler_port, FA_READ | FA_OPEN_EXISTING, 1, FALSE);
}

void fatso_handle_findoutput(struct DosPacket *pkt,
                             struct MsgPort *handler_port) {
  handle_find_file(pkt, handler_port, FA_WRITE | FA_CREATE_ALWAYS, FALSE, TRUE);
}

void fatso_handle_findupdate(struct DosPacket *pkt,
                             struct MsgPort *handler_port) {
  handle_find_file(pkt, handler_port, FA_READ | FA_WRITE | FA_OPEN_ALWAYS, 2,
                   TRUE);
}

void fatso_handle_examine_fh(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  struct FileInfoBlock *fib =
      (struct FileInfoBlock *)fatso_packet_ptr(pkt->dp_Arg2);
  FILINFO fi;
  FRESULT res;

  if (file == NULL || fib == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  res = f_stat(file->path, &fi);
  if (res != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  fill_fib(fib, &fi, FALSE, file->path);
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

void fatso_handle_fh_from_lock(struct DosPacket *pkt,
                               struct MsgPort *handler_port) {
  struct FileHandle *fh = (struct FileHandle *)BADDR(pkt->dp_Arg1);
  struct FatsoLock *lock = lock_from_bptr((BPTR)pkt->dp_Arg2);
  struct FatsoFile *file;
  BYTE can_write;
  BYTE mode;
  FRESULT res;

  if (fh == NULL || lock == NULL || lock->is_dir) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_WRONG_TYPE);
    return;
  }

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  can_write = lock->access == EXCLUSIVE_LOCK;
  if (can_write && !ensure_writable_or_reply(pkt)) {
    return;
  }

  if (can_write && writable_path_has_conflict(lock->path)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  file = (struct FatsoFile *)AllocVec(sizeof(*file), MEMF_PUBLIC | MEMF_CLEAR);
  if (file == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  mode = can_write ? (FA_READ | FA_WRITE | FA_OPEN_EXISTING)
                   : (FA_READ | FA_OPEN_EXISTING);
  copy_string(file->path, lock->path, sizeof(file->path));
  res = f_open(&file->file, file->path, mode);
  if (res != FR_OK) {
    FreeVec(file);
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  file->magic = FATSO_FILE_MAGIC;
  file->can_write = can_write;
  file->next = active_files;
  active_files = file;

  fh->fh_Type = handler_port;
  fh->fh_Arg1 = MKBADDR(file);
  fh->fh_Arg2 = 0;

  free_lock(lock);
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

void fatso_handle_read(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  void *buffer = (void *)pkt->dp_Arg2;
  UINT requested = (UINT)pkt->dp_Arg3;
  UINT actual = 0;
  FRESULT res;

  if (file == NULL || buffer == NULL) {
    fatso_reply_packet(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(pkt)) {
    return;
  }

  if (!fsize_fits_dos_long(f_tell(&file->file)) ||
      (FSIZE_t)requested > (FSIZE_t)FATSO_DOS_MAX_LONG - f_tell(&file->file)) {
    fatso_reply_packet(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  res = f_read(&file->file, buffer, requested, &actual);
  if (res != FR_OK) {
    fatso_reply_packet(pkt, -1, fatso_map_fresult(res));
    return;
  }

  fatso_reply_packet(pkt, (LONG)actual, 0);
}

void fatso_handle_write(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  const void *buffer = (const void *)pkt->dp_Arg2;
  UINT requested = (UINT)pkt->dp_Arg3;
  UINT actual = 0;
  FRESULT res;

  if (file == NULL || buffer == NULL || !file->can_write) {
    fatso_reply_packet(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(pkt)) {
    return;
  }

  if (!ensure_writable_or_reply_io(pkt)) {
    return;
  }

  if (f_tell(&file->file) > (FSIZE_t)FATSO_DOS_MAX_LONG ||
      (FSIZE_t)requested > (FSIZE_t)FATSO_DOS_MAX_LONG - f_tell(&file->file)) {
    fatso_reply_packet(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  res = f_write(&file->file, buffer, requested, &actual);
  if (res != FR_OK) {
    fatso_log("wb write failed path=%s req=%ld fr=%ld err=%ld", file->path,
              (LONG)requested, (LONG)res, fatso_map_fresult(res));
    fatso_reply_packet(pkt, -1, fatso_map_fresult(res));
    return;
  }

  fatso_log("wb write path=%s req=%ld actual=%ld", file->path, (LONG)requested,
            (LONG)actual);
  if (actual > 0) {
    g_fatso_volume.dirty = TRUE;
    touch_root_date();
    notify_path_and_parent(file->path);
  }

  fatso_reply_packet(pkt, (LONG)actual, 0);
}

static int file_offset_from_mode(struct FatsoFile *file, LONG pos, LONG mode,
                                 FSIZE_t *target_out) {
  FSIZE_t base;

  if (mode == OFFSET_BEGINNING) {
    base = 0;
  } else if (mode == OFFSET_CURRENT) {
    base = f_tell(&file->file);
  } else if (mode == OFFSET_END) {
    base = f_size(&file->file);
  } else {
    return 0;
  }

  if (pos < 0) {
    FSIZE_t delta = (FSIZE_t)(-(pos + 1)) + 1;
    *target_out = delta > base ? 0 : base - delta;
  } else {
    if (base > (FSIZE_t)FATSO_DOS_MAX_LONG ||
        (FSIZE_t)pos > (FSIZE_t)FATSO_DOS_MAX_LONG - base) {
      return 0;
    }
    *target_out = base + (FSIZE_t)pos;
  }

  return 1;
}

void fatso_handle_seek(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  LONG pos = pkt->dp_Arg2;
  LONG mode = pkt->dp_Arg3;
  FSIZE_t target;
  FSIZE_t old;
  FRESULT res;

  if (file == NULL) {
    fatso_reply_packet(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(pkt)) {
    return;
  }

  old = f_tell(&file->file);
  if (old > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    fatso_reply_packet(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  if (!file_offset_from_mode(file, pos, mode, &target)) {
    fatso_reply_packet(pkt, -1, ERROR_SEEK_ERROR);
    return;
  }

  if (target > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    fatso_reply_packet(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  res = f_lseek(&file->file, target);
  if (res != FR_OK) {
    fatso_reply_packet(pkt, -1, fatso_map_fresult(res));
    return;
  }

  fatso_reply_packet(pkt, (LONG)old, 0);
}

void fatso_handle_set_file_size(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  LONG pos = pkt->dp_Arg2;
  LONG mode = pkt->dp_Arg3;
  FSIZE_t target;
  FSIZE_t old_pos;
  FSIZE_t old_size;
  FRESULT res;

  if (file == NULL || !file->can_write) {
    fatso_reply_packet(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(pkt)) {
    return;
  }

  if (!file_offset_from_mode(file, pos, mode, &target)) {
    fatso_reply_packet(pkt, -1, ERROR_SEEK_ERROR);
    return;
  }

  if (target > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    fatso_reply_packet(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  old_pos = f_tell(&file->file);
  old_size = f_size(&file->file);

  res = f_lseek(&file->file, target);
  if (res == FR_OK && target < old_size) {
    res = f_truncate(&file->file);
  }
  if (res == FR_OK) {
    res = f_sync(&file->file);
  }
  if (res != FR_OK) {
    fatso_reply_packet(pkt, -1, fatso_map_fresult(res));
    return;
  }

  if (old_pos < target) {
    res = f_lseek(&file->file, old_pos);
  }
  if (res != FR_OK) {
    fatso_reply_packet(pkt, -1, fatso_map_fresult(res));
    return;
  }

  g_fatso_volume.dirty = TRUE;
  touch_root_date();
  notify_path_and_parent(file->path);
  fatso_reply_packet(pkt, (LONG)target, 0);
}

int fatso_has_user_objects(void) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = active_files; file != NULL; file = file->next) {
    return 1;
  }

  for (lock = active_locks; lock != NULL; lock = lock->next) {
    if (MKBADDR(lock) != g_fatso_volume.volume_root_lock) {
      return 1;
    }
  }

  return 0;
}

void fatso_handle_create_dir(struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  struct FatsoLock *fl;
  FRESULT res;

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(pkt)) {
    return;
  }

  if (!make_path(path, sizeof(path), (BPTR)pkt->dp_Arg1, (BPTR)pkt->dp_Arg2)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_LINE_TOO_LONG);
    return;
  }

  if (writable_path_has_conflict(path)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  fatso_log("wb create_dir path=%s", path);
  close_active_dir_scans();
  res = f_mkdir(path);
  if (res != FR_OK) {
    fatso_log("wb create_dir failed path=%s fr=%ld err=%ld", path, (LONG)res,
              fatso_map_fresult(res));
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  g_fatso_volume.dirty = TRUE;
  remember_key_for_path(path);
  touch_root_date();
  notify_path_and_parent(path);

  fl = alloc_lock(path, SHARED_LOCK, TRUE);
  if (fl == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_log("wb create_dir ok path=%s lock=%lx", path, MKBADDR(fl));
  fatso_reply_packet(pkt, MKBADDR(fl), 0);
}

void fatso_handle_delete_object(struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(pkt)) {
    return;
  }

  if (!make_existing_path(path, sizeof(path), (BPTR)pkt->dp_Arg1,
                          (BPTR)pkt->dp_Arg2, &fi, &res)) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (path_has_active_users(path)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  fatso_log("wb delete path=%s", path);
  close_active_dir_scans();
  res = f_unlink(path);
  if (res != FR_OK) {
    fatso_log("wb delete failed path=%s fr=%ld err=%ld", path, (LONG)res,
              fatso_map_fresult(res));
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  g_fatso_volume.dirty = TRUE;
  forget_key_for_path(path);
  touch_root_date();
  notify_path_and_parent(path);
  fatso_log("wb delete ok path=%s", path);
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

static struct DateStamp *date_ptr_from_arg(LONG arg) {
  APTR direct;

  if (arg == 0) {
    return NULL;
  }

  direct = (APTR)arg;
  if (TypeOfMem(direct) != 0) {
    return (struct DateStamp *)direct;
  }

  return (struct DateStamp *)fatso_packet_ptr(arg);
}

static int make_path_from_packet_name_args(char *path, ULONG path_size,
                                           LONG arg1, LONG arg2, LONG arg3,
                                           LONG arg4, LONG *value_out) {
  const char *direct_name;

  if (arg3 != 0 && ((arg1 == 0 && arg2 == 0) || arg4 != 0)) {
    direct_name = cstr_from_arg(arg3);
    *value_out = arg4;
    if (direct_name != NULL) {
      return make_path_from_cstr(path, path_size, direct_name);
    }
    if (make_path(path, path_size, 0, (BPTR)arg3)) {
      return 1;
    }
  }

  *value_out = arg2;
  direct_name = cstr_from_arg(arg1);
  if (direct_name != NULL) {
    return make_path_from_cstr(path, path_size, direct_name);
  }

  return make_path(path, path_size, 0, (BPTR)arg1);
}

void fatso_handle_set_date(struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  struct DateStamp *ds;
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(pkt)) {
    return;
  }

  ds = NULL;

  if (pkt->dp_Arg4 != 0) {
    const char *direct_name;

    ds = date_ptr_from_arg(pkt->dp_Arg4);
    direct_name = cstr_from_arg(pkt->dp_Arg3);
    if (ds != NULL && direct_name != NULL) {
      if (!make_path_from_cstr(path, sizeof(path), direct_name)) {
        fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
        return;
      }
    } else if (ds != NULL &&
               make_path(path, sizeof(path), 0, (BPTR)pkt->dp_Arg3)) {
    } else {
      ds = NULL;
    }
  }

  if (ds == NULL && pkt->dp_Arg3 != 0 &&
      (pkt->dp_Arg1 != 0 || pkt->dp_Arg2 != 0)) {
    ds = date_ptr_from_arg(pkt->dp_Arg3);
    if (ds != NULL) {
      if (!make_path(path, sizeof(path), (BPTR)pkt->dp_Arg1,
                     (BPTR)pkt->dp_Arg2)) {
        fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
        return;
      }
    }
  }

  if (ds == NULL) {
    const char *direct_name;

    ds = date_ptr_from_arg(pkt->dp_Arg2);
    direct_name = cstr_from_arg(pkt->dp_Arg1);
    if (ds == NULL) {
      fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
      return;
    }

    if (direct_name != NULL) {
      if (!make_path_from_cstr(path, sizeof(path), direct_name)) {
        fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
        return;
      }
    } else if (!make_path(path, sizeof(path), 0, (BPTR)pkt->dp_Arg1)) {
      fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
      return;
    }
  }

  memset(&fi, 0, sizeof(fi));
  datestamp_to_fat_time(ds, &fi.fdate, &fi.ftime);

  res = f_utime(path, &fi);
  if (res != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  g_fatso_volume.dirty = TRUE;
  touch_root_date();
  notify_path_and_parent(path);
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

void fatso_handle_set_protect(struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  LONG protection;
  BYTE attr = 0;
  FRESULT res;

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(pkt)) {
    return;
  }

  if (!make_path_from_packet_name_args(path, sizeof(path), pkt->dp_Arg1,
                                       pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4,
                                       &protection)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (protection & (FIBF_WRITE | FIBF_DELETE)) {
    attr |= AM_RDO;
  }

  res = f_chmod(path, attr, AM_RDO);
  if (res != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  g_fatso_volume.dirty = TRUE;
  touch_root_date();
  notify_path_and_parent(path);
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

void fatso_handle_rename_object(struct DosPacket *pkt) {
  char old_path[FATSO_MAX_PATH];
  char new_path[FATSO_MAX_PATH];
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(pkt)) {
    return;
  }

  if (!make_existing_path(old_path, sizeof(old_path), (BPTR)pkt->dp_Arg1,
                          (BPTR)pkt->dp_Arg2, &fi, &res)) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (!make_path(new_path, sizeof(new_path), (BPTR)pkt->dp_Arg3,
                 (BPTR)pkt->dp_Arg4)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_LINE_TOO_LONG);
    return;
  }

  if (path_has_active_users(old_path) || writable_path_has_conflict(new_path)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  fatso_log("wb rename old=%s new=%s", old_path, new_path);
  close_active_dir_scans();
  res = f_rename(old_path, new_path);
  if (res != FR_OK) {
    fatso_log("wb rename failed old=%s new=%s fr=%ld err=%ld", old_path,
              new_path, (LONG)res, fatso_map_fresult(res));
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  {
    LONG sync_err;

    sync_err = fatso_disk_sync();
    if (sync_err != 0) {
      fatso_log("wb rename sync failed old=%s new=%s err=%ld", old_path,
                new_path, sync_err);
      fatso_reply_packet(pkt, DOSFALSE, sync_err);
      return;
    }
  }

  g_fatso_volume.dirty = TRUE;
  rename_key_for_path(old_path, new_path);
  touch_root_date();
  notify_path_and_parent(old_path);
  notify_path_and_parent(new_path);
  fatso_log("wb rename ok old=%s new=%s", old_path, new_path);
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

void fatso_close_all_objects(void) {
  struct FatsoFile *file;
  struct FatsoFile *next_file;
  struct FatsoLock *lock;
  struct FatsoLock *next_lock;
  struct FatsoKeyMap *map;
  struct FatsoKeyMap *next_map;

  for (file = active_files; file != NULL; file = next_file) {
    next_file = file->next;
    if (file->can_write) {
      f_sync(&file->file);
    }
    f_close(&file->file);
    file->magic = 0;
    FreeVec(file);
  }
  active_files = NULL;

  for (lock = active_locks; lock != NULL; lock = next_lock) {
    next_lock = lock->next;
    unlink_volume_lock(lock);
    if (lock->dir_open) {
      f_closedir(&lock->dir);
    }
    lock->magic = 0;
    FreeVec(lock);
  }
  active_locks = NULL;

  for (map = key_maps; map != NULL; map = next_map) {
    next_map = map->next;
    FreeVec(map);
  }
  key_maps = NULL;
  next_key = 1000;
}

void fatso_handle_end(struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr((BPTR)pkt->dp_Arg1);
  FRESULT sync_res = FR_OK;
  FRESULT close_res = FR_OK;
  struct FatsoFile **link;

  if (file != NULL) {
    for (link = &active_files; *link != NULL; link = &(*link)->next) {
      if (*link == file) {
        *link = file->next;
        break;
      }
    }

    fatso_log("wb end path=%s write=%ld", file->path, (LONG)file->can_write);
    if (file->can_write) {
      sync_res = f_sync(&file->file);
    }
    close_res = f_close(&file->file);
    fatso_log("wb end result path=%s sync=%ld close=%ld", file->path,
              (LONG)sync_res, (LONG)close_res);
    file->magic = 0;
    FreeVec(file);
  }

  if (sync_res != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(sync_res));
  } else if (close_res != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(close_res));
  } else {
    fatso_reply_packet(pkt, DOSTRUE, 0);
  }
}
