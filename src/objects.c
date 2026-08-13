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
  struct FatsoVolume *owner;
  struct DosList *volume_node;
  ULONG generation;
  LONG access;
  BYTE is_dir;
  DIR *dir;
  struct FatsoLock *next;
  char path[FATSO_MAX_PATH];
};

struct FatsoFile {
  ULONG magic;
  struct FatsoVolume *owner;
  struct DosList *volume_node;
  ULONG generation;
  FIL file;
  BYTE can_write;
  struct FatsoFile *next;
  char path[FATSO_MAX_PATH];
};

static int ensure_mounted_or_reply(struct FatsoVolume *vol,
                                   struct DosPacket *pkt) {
  LONG err = fatso_ensure_mounted(vol);

  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return 0;
  }

  return 1;
}

static int ensure_mounted_or_reply_io(struct FatsoVolume *vol,
                                      struct DosPacket *pkt) {
  LONG err = fatso_ensure_mounted(vol);

  if (err != 0) {
    ReplyPkt(pkt, -1, err);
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

static int object_epoch_is_current(struct FatsoVolume *vol,
                                   struct DosList *volume_node,
                                   ULONG generation) {
  return volume_node == vol->volume_node && generation == vol->media_generation;
}

static struct FatsoLock *lock_from_bptr_any(struct FatsoVolume *vol,
                                            BPTR lock) {
  struct FileLock *public_lock;
  struct FatsoLock *fl;

  if (lock == 0) {
    return NULL;
  }

  public_lock = (struct FileLock *)BADDR(lock);
  if (public_lock == NULL || public_lock->fl_Task != vol->handler_port) {
    return NULL;
  }

  fl = (struct FatsoLock *)public_lock;
  if (fl->magic != FATSO_LOCK_MAGIC || fl->owner != vol) {
    return NULL;
  }

  return fl;
}

static struct FatsoLock *lock_from_bptr(struct FatsoVolume *vol, BPTR lock) {
  struct FatsoLock *fl = lock_from_bptr_any(vol, lock);

  return fl != NULL &&
                 object_epoch_is_current(vol, fl->volume_node, fl->generation)
             ? fl
             : NULL;
}

static struct FatsoFile *file_from_bptr_any(struct FatsoVolume *vol,
                                            BPTR file) {
  struct FatsoFile *ff;

  if (file == 0) {
    return NULL;
  }

  ff = (struct FatsoFile *)BADDR(file);
  if (ff == NULL || ff->magic != FATSO_FILE_MAGIC || ff->owner != vol) {
    return NULL;
  }

  return ff;
}

static struct FatsoFile *file_from_bptr(struct FatsoVolume *vol, BPTR file) {
  struct FatsoFile *ff = file_from_bptr_any(vol, file);

  return ff != NULL &&
                 object_epoch_is_current(vol, ff->volume_node, ff->generation)
             ? ff
             : NULL;
}

static int bstr_text(BSTR bstr, const UBYTE **text, UBYTE *len) {
  const UBYTE *s;

  if (bstr == 0) {
    *text = (const UBYTE *)"";
    *len = 0;
    return 1;
  }

  s = (const UBYTE *)BADDR(bstr);
  if (s == NULL) {
    return 0;
  }

  *text = &s[1];
  *len = s[0];
  return 1;
}

static FRESULT stat_with_display_fallback(char *path, ULONG path_size,
                                          FILINFO *fi);
static LONG lock_key_for_path(const char *path);

static void rebuild_retired_lock_chain(struct FatsoVolume *vol,
                                       struct DosList *volume_node,
                                       ULONG generation) {
  struct FatsoLock *lock;
  BPTR head = 0;

  if (volume_node == NULL)
    return;
  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (lock->volume_node == volume_node && lock->generation == generation) {
      lock->fl.fl_Link = head;
      head = MKBADDR(lock);
    }
  }
  volume_node->dol_misc.dol_volume.dol_LockList = head;
}

static void link_volume_lock(struct FatsoVolume *vol, struct FatsoLock *fl) {
  if (fl != NULL) {
    fl->fl.fl_Link = 0;
  }
  if (vol->volume_node != NULL) {
    vol->volume_node->dol_misc.dol_volume.dol_LockList = 0;
  }
}

static void unlink_volume_lock(struct FatsoVolume *vol, struct FatsoLock *fl) {
  if (fl != NULL) {
    fl->fl.fl_Link = 0;
  }
  if (fl != NULL && fl->volume_node != vol->volume_node)
    rebuild_retired_lock_chain(vol, fl->volume_node, fl->generation);
  else if (vol->volume_node != NULL)
    vol->volume_node->dol_misc.dol_volume.dol_LockList = 0;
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

static int make_path(struct FatsoVolume *vol, char *out, ULONG out_size,
                     BPTR base_lock, BPTR name_bstr) {
  struct FatsoLock *base;
  const UBYTE *name;
  UBYTE name_len;

  base = lock_from_bptr(vol, base_lock);
  if (base_lock != 0 && base == NULL) {
    return 0;
  }
  if (base != NULL) {
    copy_string(out, base->path, out_size);
  } else {
    copy_string(out, FATSO_FATFS_DRIVE "/", out_size);
  }

  if (!bstr_text((BSTR)name_bstr, &name, &name_len)) {
    return 0;
  }
  return append_component(out, out_size, name, name_len);
}

static int make_existing_path(struct FatsoVolume *vol, char *out,
                              ULONG out_size, BPTR base_lock, BPTR name_bstr,
                              FILINFO *fi, FRESULT *res_out) {
  FRESULT res;

  if (!make_path(vol, out, out_size, base_lock, name_bstr)) {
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

static void touch_root_date(struct FatsoVolume *vol) {
  DateStamp(&vol->root_date);
  vol->root_date_valid = TRUE;
}

static void notify_path_and_parent(struct FatsoVolume *vol, const char *path) {
  char parent[FATSO_MAX_PATH];

  fatso_notify_change(vol, path);
  if (path != NULL && dirname_of(parent, sizeof(parent), path)) {
    fatso_notify_change(vol, parent);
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

static LONG clamp_block_count_to_dos_long(struct FatsoVolume *vol,
                                          FSIZE_t size) {
  FSIZE_t blocks;

  if (vol->block_size == 0) {
    return 0;
  }
  if (size > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    return (LONG)FATSO_DOS_MAX_LONG;
  }
  blocks = (size + (FSIZE_t)vol->block_size - 1) / (FSIZE_t)vol->block_size;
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
  return fat_name[0] != '\0' && local_stricmp(fat_name, amiga_name) == 0;
}

static int fi_name_matches_amiga(const FILINFO *fi, const char *amiga_name) {
  const char *display_name = fi_display_name(fi);

  if (names_match_amiga(display_name, amiga_name))
    return 1;
#if FF_USE_LFN
  if (names_match_amiga(fi->altname, amiga_name))
    return 1;
#endif

  /* Some AmigaDOS paths derived from FAT hidden/dot names may appear with
     the first character removed (e.g. .fseventsd/FSEVEN~1 shown as SEVEN~1).
     Permit one-character stripping only when the corresponding LFN/display
     name proves that this is a leading-dot compatibility case. */
  if (display_name[0] == '.') {
    if (local_stricmp(display_name + 1, amiga_name) == 0)
      return 1;
#if FF_USE_LFN
    if (fi->altname[0] != '\0' &&
        local_stricmp(fi->altname + 1, amiga_name) == 0)
      return 1;
#endif
  }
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

static int path_has_active_users(struct FatsoVolume *vol, const char *path) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (object_epoch_is_current(vol, file->volume_node, file->generation) &&
        path_is_same_or_child(path, file->path))
      return 1;
  }

  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (object_epoch_is_current(vol, lock->volume_node, lock->generation) &&
        path_is_same_or_child(path, lock->path))
      return 1;
  }

  return 0;
}

static int writable_path_has_conflict(struct FatsoVolume *vol,
                                      const char *path) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (object_epoch_is_current(vol, file->volume_node, file->generation) &&
        (path_is_same_or_child(path, file->path) ||
         path_is_same_or_child(file->path, path)))
      return 1;
  }

  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (!object_epoch_is_current(vol, lock->volume_node, lock->generation))
      continue;
    if (path_is_same_or_child(path, lock->path))
      return 1;
    if (lock->access == EXCLUSIVE_LOCK &&
        path_is_same_or_child(lock->path, path))
      return 1;
  }

  return 0;
}

static int path_has_active_writer(struct FatsoVolume *vol, const char *path,
                                  const struct FatsoLock *ignore_lock) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (object_epoch_is_current(vol, file->volume_node, file->generation) &&
        file->can_write && local_stricmp(file->path, path) == 0)
      return 1;
  }
  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (object_epoch_is_current(vol, lock->volume_node, lock->generation) &&
        lock != ignore_lock && lock->access == EXCLUSIVE_LOCK &&
        local_stricmp(lock->path, path) == 0)
      return 1;
  }

  return 0;
}

static int make_rebased_path(char *dst, ULONG dst_size, const char *path,
                             const char *old_path, const char *new_path) {
  ULONG old_len;
  ULONG new_len;
  const char *suffix;

  if (!path_is_same_or_child(old_path, path)) {
    copy_string(dst, path, dst_size);
    return 1;
  }

  old_len = strlen(old_path);
  new_len = strlen(new_path);
  suffix = path + old_len;
  if (new_len + strlen(suffix) >= dst_size)
    return 0;

  copy_string(dst, new_path, dst_size);
  strcat(dst, suffix);
  return 1;
}

static int active_paths_can_rebase(struct FatsoVolume *vol,
                                   const char *old_path, const char *new_path) {
  struct FatsoFile *file;
  struct FatsoLock *lock;
  char rebased[FATSO_MAX_PATH];

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (!object_epoch_is_current(vol, file->volume_node, file->generation))
      continue;
    if (!make_rebased_path(rebased, sizeof(rebased), file->path, old_path,
                           new_path))
      return 0;
  }
  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (!object_epoch_is_current(vol, lock->volume_node, lock->generation))
      continue;
    if (!make_rebased_path(rebased, sizeof(rebased), lock->path, old_path,
                           new_path))
      return 0;
  }

  return 1;
}

static LONG sync_files_for_rename(struct FatsoVolume *vol,
                                  const char *old_path) {
  struct FatsoFile *file;

  for (file = vol->active_files; file != NULL; file = file->next) {
    FRESULT res;

    if (!object_epoch_is_current(vol, file->volume_node, file->generation) ||
        !file->can_write || !path_is_same_or_child(old_path, file->path))
      continue;
    res = f_sync(&file->file);
    if (res != FR_OK)
      return fatso_map_fresult(res);
  }

  return 0;
}

static FRESULT rebind_file_after_rename(struct FatsoFile *file,
                                        const char *new_path) {
  FIL probe;
  FRESULT res;

  memset(&probe, 0, sizeof(probe));
  res = f_open(&probe, new_path, FA_READ | FA_OPEN_EXISTING);
  if (res != FR_OK)
    return res;

#if FF_FS_EXFAT
  file->file.obj.c_scl = probe.obj.c_scl;
  file->file.obj.c_size = probe.obj.c_size;
  file->file.obj.c_ofs = probe.obj.c_ofs;
#endif
#if !FF_FS_READONLY
  file->file.dir_sect = probe.dir_sect;
  file->file.dir_ptr = probe.dir_ptr;
#endif

  res = f_close(&probe);
  if (res == FR_OK)
    copy_string(file->path, new_path, sizeof(file->path));
  return res;
}

static FRESULT rebase_active_objects_after_rename(struct FatsoVolume *vol,
                                                  const char *old_path,
                                                  const char *new_path) {
  struct FatsoFile *file;
  struct FatsoLock *lock;
  char rebased[FATSO_MAX_PATH];

  for (file = vol->active_files; file != NULL; file = file->next) {
    FRESULT res;

    if (!object_epoch_is_current(vol, file->volume_node, file->generation) ||
        !path_is_same_or_child(old_path, file->path))
      continue;
    make_rebased_path(rebased, sizeof(rebased), file->path, old_path, new_path);
    res = rebind_file_after_rename(file, rebased);
    if (res != FR_OK)
      return res;
  }

  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (!object_epoch_is_current(vol, lock->volume_node, lock->generation) ||
        !path_is_same_or_child(old_path, lock->path))
      continue;
    make_rebased_path(rebased, sizeof(rebased), lock->path, old_path, new_path);
    copy_string(lock->path, rebased, sizeof(lock->path));
    lock->fl.fl_Key = lock_key_for_path(lock->path);
  }

  return FR_OK;
}

static int ensure_writable_or_reply(struct FatsoVolume *vol,
                                    struct DosPacket *pkt) {
  if (vol->read_only) {
    ReplyPkt(pkt, DOSFALSE, ERROR_DISK_WRITE_PROTECTED);
    return 0;
  }

  return 1;
}

static int ensure_writable_or_reply_io(struct FatsoVolume *vol,
                                       struct DosPacket *pkt) {
  if (vol->read_only) {
    ReplyPkt(pkt, -1, ERROR_DISK_WRITE_PROTECTED);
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

static LONG lock_key_for_path(const char *path) {
  ULONG key = 5381;
  const UBYTE *p = (const UBYTE *)path;

  if (path == NULL || strcmp(path, FATSO_FATFS_DRIVE "/") == 0) {
    return 1;
  }

  while (*p != '\0') {
    key = ((key << 5) + key) ^ *p++;
  }
  key &= 0x3fffffffUL;
  return (LONG)(key < 2 ? key + 2 : key);
}

#define remember_key_for_path(path)                                            \
  do {                                                                         \
  } while (0)
#define forget_key_for_path(path)                                              \
  do {                                                                         \
  } while (0)
#define rename_key_for_path(old_path, new_path)                                \
  do {                                                                         \
  } while (0)

static void close_lock_dir(struct FatsoLock *fl) {
  if (fl != NULL && fl->dir != NULL) {
    f_closedir(fl->dir);
    FreeVec(fl->dir);
    fl->dir = NULL;
  }
}

static struct FatsoLock *alloc_lock(struct FatsoVolume *vol, const char *path,
                                    LONG access, BYTE is_dir) {
  struct FatsoLock *fl;

  fl = (struct FatsoLock *)AllocVec(sizeof(*fl), MEMF_PUBLIC | MEMF_CLEAR);
  if (fl == NULL) {
    return NULL;
  }

  fl->fl.fl_Link = 0;
  fl->fl.fl_Key = lock_key_for_path(path);
  fl->fl.fl_Access = access;
  fl->fl.fl_Task = vol->handler_port;
  fl->fl.fl_Volume = vol->volume_node != NULL ? MKBADDR(vol->volume_node) : 0;

  link_volume_lock(vol, fl);

  fl->magic = FATSO_LOCK_MAGIC;
  fl->owner = vol;
  fl->volume_node = vol->volume_node;
  fl->generation = vol->media_generation;
  fl->access = access;
  fl->is_dir = is_dir;
  copy_string(fl->path, path, sizeof(fl->path));
  fl->next = vol->active_locks;
  vol->active_locks = fl;
  fatso_log("wb alloc_lock path=%s bptr=%lx key=%ld access=%ld dir=%ld", path,
            MKBADDR(fl), fl->fl.fl_Key, access, (LONG)is_dir);
  return fl;
}

static void close_active_dir_scans(struct FatsoVolume *vol) {
  struct FatsoLock *lock;

  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (lock->dir != NULL) {
      close_lock_dir(lock);
      fatso_log("wb close_dir_scan path=%s", lock->path);
    }
  }
}

static void free_lock(struct FatsoVolume *vol, struct FatsoLock *fl) {
  struct FatsoLock **link;

  if (fl == NULL)
    return;

  for (link = &vol->active_locks; *link != NULL; link = &(*link)->next) {
    if (*link == fl) {
      *link = fl->next;
      break;
    }
  }

  unlink_volume_lock(vol, fl);

  fatso_log("wb free_lock path=%s bptr=%lx key=%ld", fl->path, MKBADDR(fl),
            fl->fl.fl_Key);

  close_lock_dir(fl);

  fatso_release_object_epoch(vol, fl->volume_node, fl->generation);
  fl->magic = 0;
  fl->owner = NULL;
  FreeVec(fl);
}

BPTR fatso_make_root_lock(struct FatsoVolume *vol) {
  struct FatsoLock *fl;

  fl = alloc_lock(vol, FATSO_FATFS_DRIVE "/", SHARED_LOCK, TRUE);
  if (fl == NULL) {
    return 0;
  }

  return MKBADDR(fl);
}

void fatso_free_public_lock(struct FatsoVolume *vol, BPTR lock) {
  struct FatsoLock *fl = lock_from_bptr_any(vol, lock);

  if (fl != NULL) {
    free_lock(vol, fl);
  }
}

ULONG fatso_count_current_epoch_objects(struct FatsoVolume *vol) {
  struct FatsoFile *file;
  struct FatsoLock *lock;
  ULONG count = 0;

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (object_epoch_is_current(vol, file->volume_node, file->generation))
      count++;
  }
  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (object_epoch_is_current(vol, lock->volume_node, lock->generation) &&
        MKBADDR(lock) != vol->volume_root_lock)
      count++;
  }
  return count;
}

void fatso_abandon_current_epoch_objects(struct FatsoVolume *vol) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (object_epoch_is_current(vol, file->volume_node, file->generation))
      memset(&file->file, 0, sizeof(file->file));
  }
  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (object_epoch_is_current(vol, lock->volume_node, lock->generation) &&
        lock->dir != NULL) {
      FreeVec(lock->dir);
      lock->dir = NULL;
    }
  }
  rebuild_retired_lock_chain(vol, vol->volume_node, vol->media_generation);
}

void fatso_rebind_volume_locks(struct FatsoVolume *vol,
                               struct DosList *volume_node) {
  struct FatsoFile *file;
  struct FatsoLock *lock;
  BPTR volume_bptr = volume_node != NULL ? MKBADDR(volume_node) : 0;

  if (volume_node != NULL) {
    volume_node->dol_misc.dol_volume.dol_LockList = 0;
  }

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (file->generation == vol->media_generation)
      file->volume_node = volume_node;
  }
  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (lock->generation != vol->media_generation)
      continue;
    lock->fl.fl_Volume = volume_bptr;
    lock->volume_node = volume_node;
    lock->fl.fl_Link = 0;
    if (volume_node != NULL) {
      link_volume_lock(vol, lock);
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

static void current_volume_name(struct FatsoVolume *vol, char *name,
                                ULONG name_size) {
  UBYTE *bstr;
  UBYTE len;

  copy_string(name, "FAT0", name_size);
  if (vol->volume_node == NULL || vol->volume_node->dol_Name == 0) {
    return;
  }

  bstr = (UBYTE *)BADDR(vol->volume_node->dol_Name);
  if (bstr == NULL) {
    return;
  }

  len = bstr[0];
  if (len >= name_size) {
    len = name_size - 1;
  }

  memcpy(name, &bstr[1], len);
  name[len] = '\0';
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

static void fill_fib(struct FatsoVolume *vol, struct FileInfoBlock *fib,
                     const FILINFO *fi, BYTE root, const char *key_path) {
  ULONG size;
  char display_name[FF_MAX_LFN + 1];

  memset(fib, 0, sizeof(*fib));
  if (root) {
    char volume_name[64];
    current_volume_name(vol, volume_name, sizeof(volume_name));
    set_fib_name(fib, volume_name);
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
  fib->fib_NumBlocks = clamp_block_count_to_dos_long(vol, fi->fsize);
  if (root && vol->root_date_valid) {
    fib->fib_Date = vol->root_date;
  } else {
    fat_time_to_datestamp(fi->fdate, fi->ftime, &fib->fib_Date);
  }
}

void fatso_handle_locate_object(struct FatsoVolume *vol,
                                struct DosPacket *pkt) {
  TRACE0("locate_object");
  char path[FATSO_MAX_PATH];
  FILINFO fi;
  FRESULT res;
  struct FatsoLock *fl;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  if (!make_path(vol, path, sizeof(path), (BPTR)pkt->dp_Arg1,
                 (BPTR)pkt->dp_Arg2)) {
    fatso_log("wb locate failed line-too-long arg1=%ld arg2=%ld access=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3);
    ReplyPkt(pkt, DOSFALSE, ERROR_LINE_TOO_LONG);
    return;
  }

  fatso_log("wb locate path=%s access=%ld base=%ld name=%ld", path,
            pkt->dp_Arg3, pkt->dp_Arg1, pkt->dp_Arg2);

  if (strcmp(path, FATSO_FATFS_DRIVE "/") == 0) {
    fl = alloc_lock(vol, path, pkt->dp_Arg3, TRUE);
  } else {
    char original_path[FATSO_MAX_PATH];
    copy_string(original_path, path, sizeof(original_path));
    res = stat_with_display_fallback(path, sizeof(path), &fi);
    if (res != FR_OK) {
      fatso_log("wb locate failed path=%s fr=%ld err=%ld", path, (LONG)res,
                fatso_map_fresult(res));
      ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
    fl = alloc_lock(vol, path, pkt->dp_Arg3, (fi.fattrib & AM_DIR) != 0);
  }

  if (fl == NULL) {
    fatso_log("wb locate no-store path=%s", path);
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  ReplyPkt(pkt, MKBADDR(fl), 0);
}

void fatso_handle_free_lock(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoLock *fl = lock_from_bptr_any(vol, (BPTR)pkt->dp_Arg1);

  if (fl != NULL) {
    free_lock(vol, fl);
  }

  ReplyPkt(pkt, DOSTRUE, 0);
}

static struct FatsoLock *dup_lock_for_path(struct FatsoVolume *vol,
                                           const char *path, LONG access,
                                           BYTE is_dir) {
  return alloc_lock(vol, path, access, is_dir);
}

void fatso_handle_copy_dir(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoLock *src = lock_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  struct FatsoLock *dst;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }
  if (src == NULL) {
    fatso_log("wb copy_dir invalid src=%ld", pkt->dp_Arg1);
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  fatso_log("wb copy_dir src=%s srclock=%lx key=%ld", src->path, pkt->dp_Arg1,
            src->fl.fl_Key);
  dst = dup_lock_for_path(vol, src->path, src->access, src->is_dir);
  if (dst == NULL) {
    fatso_log("wb copy_dir no-store src=%s", src->path);
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_log("wb copy_dir ok src=%s dstlock=%lx key=%ld", src->path,
            MKBADDR(dst), dst->fl.fl_Key);
  ReplyPkt(pkt, MKBADDR(dst), 0);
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

void fatso_handle_parent(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoLock *src = lock_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  char path[FATSO_MAX_PATH];
  struct FatsoLock *parent;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }
  if (src == NULL) {
    fatso_log("wb parent invalid src=%ld", pkt->dp_Arg1);
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  if (!parent_path_for(src->path, path, sizeof(path))) {
    fatso_log("wb parent root src=%s -> 0", src->path);
    ReplyPkt(pkt, 0, 0);
    return;
  }

  fatso_log("wb parent src=%s parent=%s", src->path, path);
  parent = alloc_lock(vol, path, SHARED_LOCK, TRUE);
  if (parent == NULL) {
    fatso_log("wb parent no-store src=%s parent=%s", src->path, path);
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_log("wb parent ok src=%s parent=%s lock=%lx key=%ld", src->path, path,
            MKBADDR(parent), parent->fl.fl_Key);
  ReplyPkt(pkt, MKBADDR(parent), 0);
}

static int lock_is_active(struct FatsoVolume *vol, struct FatsoLock *want) {
  struct FatsoLock *lock;

  if (want == NULL) {
    return 0;
  }
  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (lock == want) {
      return 1;
    }
  }
  return 0;
}

void fatso_handle_same_lock(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoLock *a = lock_from_bptr_any(vol, (BPTR)pkt->dp_Arg1);
  struct FatsoLock *b = lock_from_bptr_any(vol, (BPTR)pkt->dp_Arg2);
  LONG result;

  if (!lock_is_active(vol, a) || !lock_is_active(vol, b)) {
    fatso_log("wb same_lock invalid aarg=%ld barg=%ld a=%lx b=%lx -> diff",
              pkt->dp_Arg1, pkt->dp_Arg2, (ULONG)a, (ULONG)b);
    ReplyPkt(pkt, LOCK_DIFFERENT, 0);
    return;
  }

  if (a->fl.fl_Task != b->fl.fl_Task || a->fl.fl_Volume != b->fl.fl_Volume) {
    result = LOCK_DIFFERENT;
  } else if (strcmp(a->path, b->path) == 0) {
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
  ReplyPkt(pkt, result, 0);
}

void fatso_handle_copy_dir_fh(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  struct FatsoLock *lock;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }
  if (file == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  lock = dup_lock_for_path(vol, file->path, SHARED_LOCK, FALSE);
  if (lock == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  ReplyPkt(pkt, MKBADDR(lock), 0);
}

void fatso_handle_parent_fh(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  char path[FATSO_MAX_PATH];
  struct FatsoLock *parent;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }
  if (file == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!parent_path_for(file->path, path, sizeof(path))) {
    ReplyPkt(pkt, 0, 0);
    return;
  }

  parent = alloc_lock(vol, path, SHARED_LOCK, TRUE);
  if (parent == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  ReplyPkt(pkt, MKBADDR(parent), 0);
}

void fatso_handle_examine_object(struct FatsoVolume *vol,
                                 struct DosPacket *pkt) {
  TRACE0("examine_object");
  struct FatsoLock *fl = lock_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  struct FileInfoBlock *fib =
      pkt->dp_Arg2 != 0 ? (struct FileInfoBlock *)BADDR((BPTR)pkt->dp_Arg2)
                        : NULL;
  FILINFO fi;
  FRESULT res;

  if (fl == NULL || fib == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  fatso_log("wb examine_object path=%s dir=%ld", fl->path, (LONG)fl->is_dir);

  if (strcmp(fl->path, FATSO_FATFS_DRIVE "/") == 0) {
    memset(&fi, 0, sizeof(fi));
    fill_fib(vol, fib, &fi, TRUE, fl->path);
  } else {
    res = f_stat(fl->path, &fi);
    if (res != FR_OK) {
      ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
    fill_fib(vol, fib, &fi, FALSE, fl->path);
  }

  close_lock_dir(fl);

  if (fl->is_dir) {
    fl->dir = (DIR *)AllocVec(sizeof(*fl->dir), MEMF_PUBLIC | MEMF_CLEAR);
    if (fl->dir == NULL) {
      fatso_log("wb examine_object opendir no-store path=%s", fl->path);
      ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
      return;
    }

    res = f_opendir(fl->dir, fl->path);
    if (res != FR_OK) {
      close_lock_dir(fl);
      fatso_log("wb examine_object opendir failed path=%s fr=%ld err=%ld",
                fl->path, (LONG)res, fatso_map_fresult(res));
      ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
    fatso_log("wb examine_object opendir path=%s fr=%ld", fl->path, (LONG)res);
  }

  ReplyPkt(pkt, DOSTRUE, 0);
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

void fatso_handle_examine_all(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoLock *fl = lock_from_bptr(vol, (BPTR)pkt->dp_Arg1);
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
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }
  if (!fl->is_dir) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_WRONG_TYPE);
    return;
  }
  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  field_size = exall_entry_field_size(type);
  if (field_size == 0) {
    control->eac_Entries = 0;
    fatso_log("wb exall unsupported type=%ld path=%s", type, fl->path);
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }
  if (control->eac_MatchString != NULL || control->eac_MatchFunc != NULL) {
    control->eac_Entries = 0;
    fatso_log("wb exall unsupported match path=%s type=%ld", fl->path, type);
    ReplyPkt(pkt, DOSFALSE, ERROR_NOT_IMPLEMENTED);
    return;
  }

  res = f_opendir(&dir, fl->path);
  if (res != FR_OK) {
    control->eac_Entries = 0;
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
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
      ReplyPkt(pkt, DOSFALSE, ERROR_NO_MORE_ENTRIES);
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
      ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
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
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
  } else if (more) {
    ReplyPkt(pkt, DOSTRUE, 0);
  } else {
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_MORE_ENTRIES);
  }
}

void fatso_handle_examine_next(struct FatsoVolume *vol, struct DosPacket *pkt) {
  TRACE0("examine_next");
  struct FatsoLock *fl = lock_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  struct FileInfoBlock *fib =
      pkt->dp_Arg2 != 0 ? (struct FileInfoBlock *)BADDR((BPTR)pkt->dp_Arg2)
                        : NULL;
  FILINFO fi;
  FRESULT res;
  char key_path[FATSO_MAX_PATH];

  if (fl == NULL || fib == NULL || fl->dir == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  res = f_readdir(fl->dir, &fi);
  if (res != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (fi.fname[0] == '\0') {
    fatso_log("wb examine_next end path=%s", fl->path);
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_MORE_ENTRIES);
    return;
  }

  make_child_key_path(key_path, sizeof(key_path), fl->path,
                      fi_display_name(&fi));
  fatso_log("wb examine_next parent=%s name=%s key=%ld", fl->path,
            fi_display_name(&fi), lock_key_for_path(key_path));
  fill_fib(vol, fib, &fi, FALSE, key_path);
  ReplyPkt(pkt, DOSTRUE, 0);
}

static void handle_find_file(struct FatsoVolume *vol, struct DosPacket *pkt,
                             struct MsgPort *handler_port, BYTE mode,
                             BYTE resolve_existing, BYTE can_write) {
  struct FileHandle *fh = (struct FileHandle *)BADDR(pkt->dp_Arg1);
  char path[FATSO_MAX_PATH];
  struct FatsoFile *file;
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  if (can_write && !ensure_writable_or_reply(vol, pkt)) {
    return;
  }

  if (fh == NULL || !make_path(vol, path, sizeof(path), (BPTR)pkt->dp_Arg2,
                               (BPTR)pkt->dp_Arg3)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (resolve_existing) {
    res = stat_with_display_fallback(path, sizeof(path), &fi);
    if (res != FR_OK && resolve_existing == 1) {
      ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
      return;
    }
  }

  if (can_write &&
      ((mode & FA_CREATE_ALWAYS) ? writable_path_has_conflict(vol, path)
                                 : path_has_active_writer(vol, path, NULL))) {
    fatso_log("wb open conflict path=%s mode=%ld", path, (LONG)mode);
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  fatso_log("wb open path=%s mode=%ld write=%ld", path, (LONG)mode,
            (LONG)can_write);
  file = (struct FatsoFile *)AllocVec(sizeof(*file), MEMF_PUBLIC | MEMF_CLEAR);
  if (file == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  file->magic = FATSO_FILE_MAGIC;
  file->owner = vol;
  file->volume_node = vol->volume_node;
  file->generation = vol->media_generation;
  file->can_write = can_write;
  copy_string(file->path, path, sizeof(file->path));

  res = f_open(&file->file, file->path, mode);
  if (res != FR_OK) {
    fatso_log("wb open failed path=%s fr=%ld err=%ld", file->path, (LONG)res,
              fatso_map_fresult(res));
    FreeVec(file);
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (can_write) {
    remember_key_for_path(file->path);
  }

  fatso_log("wb open ok path=%s fharg=%lx", file->path, MKBADDR(file));
  file->next = vol->active_files;
  vol->active_files = file;

  fh->fh_Type = handler_port;
  fh->fh_Arg1 = MKBADDR(file);
  fh->fh_Arg2 = 0;

  ReplyPkt(pkt, DOSTRUE, 0);
}

void fatso_handle_findinput(struct FatsoVolume *vol, struct DosPacket *pkt,
                            struct MsgPort *handler_port) {
  handle_find_file(vol, pkt, handler_port, FA_READ | FA_OPEN_EXISTING, 1,
                   FALSE);
}

void fatso_handle_findoutput(struct FatsoVolume *vol, struct DosPacket *pkt,
                             struct MsgPort *handler_port) {
  handle_find_file(vol, pkt, handler_port, FA_WRITE | FA_CREATE_ALWAYS, FALSE,
                   TRUE);
}

void fatso_handle_findupdate(struct FatsoVolume *vol, struct DosPacket *pkt,
                             struct MsgPort *handler_port) {
  handle_find_file(vol, pkt, handler_port, FA_READ | FA_WRITE | FA_OPEN_ALWAYS,
                   2, TRUE);
}

void fatso_handle_examine_fh(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  struct FileInfoBlock *fib =
      pkt->dp_Arg2 != 0 ? (struct FileInfoBlock *)BADDR((BPTR)pkt->dp_Arg2)
                        : NULL;
  FILINFO fi;
  FRESULT res;

  if (file == NULL || fib == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  res = f_stat(file->path, &fi);
  if (res != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  fill_fib(vol, fib, &fi, FALSE, file->path);
  ReplyPkt(pkt, DOSTRUE, 0);
}

void fatso_handle_fh_from_lock(struct FatsoVolume *vol, struct DosPacket *pkt,
                               struct MsgPort *handler_port) {
  struct FileHandle *fh = (struct FileHandle *)BADDR(pkt->dp_Arg1);
  struct FatsoLock *lock = lock_from_bptr(vol, (BPTR)pkt->dp_Arg2);
  struct FatsoFile *file;
  BYTE can_write;
  BYTE mode;
  FRESULT res;

  if (fh == NULL || lock == NULL || lock->is_dir) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_WRONG_TYPE);
    return;
  }

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  can_write = lock->access == EXCLUSIVE_LOCK;
  if (can_write && !ensure_writable_or_reply(vol, pkt)) {
    return;
  }

  if (can_write && path_has_active_writer(vol, lock->path, lock)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  file = (struct FatsoFile *)AllocVec(sizeof(*file), MEMF_PUBLIC | MEMF_CLEAR);
  if (file == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  mode = can_write ? (FA_READ | FA_WRITE | FA_OPEN_EXISTING)
                   : (FA_READ | FA_OPEN_EXISTING);
  copy_string(file->path, lock->path, sizeof(file->path));
  res = f_open(&file->file, file->path, mode);
  if (res != FR_OK) {
    FreeVec(file);
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  file->magic = FATSO_FILE_MAGIC;
  file->owner = vol;
  file->volume_node = vol->volume_node;
  file->generation = vol->media_generation;
  file->can_write = can_write;
  file->next = vol->active_files;
  vol->active_files = file;

  fh->fh_Type = handler_port;
  fh->fh_Arg1 = MKBADDR(file);
  fh->fh_Arg2 = 0;

  free_lock(vol, lock);
  ReplyPkt(pkt, DOSTRUE, 0);
}

void fatso_handle_read(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  void *buffer = (void *)pkt->dp_Arg2;
  UINT requested = (UINT)pkt->dp_Arg3;
  UINT actual = 0;
  FRESULT res;

  if (file == NULL || buffer == NULL) {
    ReplyPkt(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(vol, pkt)) {
    return;
  }

  if (!fsize_fits_dos_long(f_tell(&file->file)) ||
      (FSIZE_t)requested > (FSIZE_t)FATSO_DOS_MAX_LONG - f_tell(&file->file)) {
    ReplyPkt(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  res = f_read(&file->file, buffer, requested, &actual);
  if (res != FR_OK) {
    ReplyPkt(pkt, -1, fatso_map_fresult(res));
    return;
  }

  ReplyPkt(pkt, (LONG)actual, 0);
}

void fatso_handle_write(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  const void *buffer = (const void *)pkt->dp_Arg2;
  UINT requested = (UINT)pkt->dp_Arg3;
  UINT actual = 0;
  FRESULT res;

  if (file == NULL || buffer == NULL || !file->can_write) {
    ReplyPkt(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(vol, pkt)) {
    return;
  }

  if (!ensure_writable_or_reply_io(vol, pkt)) {
    return;
  }

  if (f_tell(&file->file) > (FSIZE_t)FATSO_DOS_MAX_LONG ||
      (FSIZE_t)requested > (FSIZE_t)FATSO_DOS_MAX_LONG - f_tell(&file->file)) {
    ReplyPkt(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  res = f_write(&file->file, buffer, requested, &actual);
  if (res != FR_OK) {
    fatso_log("wb write failed path=%s req=%ld fr=%ld err=%ld", file->path,
              (LONG)requested, (LONG)res, fatso_map_fresult(res));
    ReplyPkt(pkt, -1, fatso_map_fresult(res));
    return;
  }

  fatso_log("wb write path=%s req=%ld actual=%ld", file->path, (LONG)requested,
            (LONG)actual);
  if (actual > 0) {
    vol->dirty = TRUE;
    touch_root_date(vol);
    notify_path_and_parent(vol, file->path);
  }

  ReplyPkt(pkt, (LONG)actual, actual < requested ? ERROR_DISK_FULL : 0);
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

void fatso_handle_seek(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  LONG pos = pkt->dp_Arg2;
  LONG mode = pkt->dp_Arg3;
  FSIZE_t target;
  FSIZE_t old;
  FRESULT res;

  if (file == NULL) {
    ReplyPkt(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(vol, pkt)) {
    return;
  }

  old = f_tell(&file->file);
  if (old > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    ReplyPkt(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  if (!file_offset_from_mode(file, pos, mode, &target)) {
    ReplyPkt(pkt, -1, ERROR_SEEK_ERROR);
    return;
  }

  if (target > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    ReplyPkt(pkt, -1, ERROR_OBJECT_TOO_LARGE);
    return;
  }

  res = f_lseek(&file->file, target);
  if (res != FR_OK) {
    ReplyPkt(pkt, -1, fatso_map_fresult(res));
    return;
  }

  ReplyPkt(pkt, (LONG)old, 0);
}

void fatso_handle_set_file_size(struct FatsoVolume *vol,
                                struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr(vol, (BPTR)pkt->dp_Arg1);
  LONG pos = pkt->dp_Arg2;
  LONG mode = pkt->dp_Arg3;
  FSIZE_t target;
  FSIZE_t old_pos;
  FSIZE_t old_size;
  FRESULT res;

  if (file == NULL || !file->can_write) {
    ReplyPkt(pkt, -1, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (!ensure_mounted_or_reply_io(vol, pkt)) {
    return;
  }

  if (!file_offset_from_mode(file, pos, mode, &target)) {
    ReplyPkt(pkt, -1, ERROR_SEEK_ERROR);
    return;
  }

  if (target > (FSIZE_t)FATSO_DOS_MAX_LONG) {
    ReplyPkt(pkt, -1, ERROR_OBJECT_TOO_LARGE);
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
    ReplyPkt(pkt, -1, fatso_map_fresult(res));
    return;
  }

  if (old_pos < target) {
    res = f_lseek(&file->file, old_pos);
  }
  if (res != FR_OK) {
    ReplyPkt(pkt, -1, fatso_map_fresult(res));
    return;
  }

  vol->dirty = TRUE;
  touch_root_date(vol);
  notify_path_and_parent(vol, file->path);
  ReplyPkt(pkt, (LONG)target, 0);
}

int fatso_has_user_objects(struct FatsoVolume *vol) {
  struct FatsoFile *file;
  struct FatsoLock *lock;

  for (file = vol->active_files; file != NULL; file = file->next) {
    if (object_epoch_is_current(vol, file->volume_node, file->generation))
      return 1;
  }

  for (lock = vol->active_locks; lock != NULL; lock = lock->next) {
    if (object_epoch_is_current(vol, lock->volume_node, lock->generation) &&
        MKBADDR(lock) != vol->volume_root_lock) {
      return 1;
    }
  }

  return 0;
}

void fatso_handle_create_dir(struct FatsoVolume *vol, struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  struct FatsoLock *fl;
  FRESULT res;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(vol, pkt)) {
    return;
  }

  if (!make_path(vol, path, sizeof(path), (BPTR)pkt->dp_Arg1,
                 (BPTR)pkt->dp_Arg2)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_LINE_TOO_LONG);
    return;
  }

  if (writable_path_has_conflict(vol, path)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  fatso_log("wb create_dir path=%s", path);
  close_active_dir_scans(vol);
  res = f_mkdir(path);
  if (res != FR_OK) {
    fatso_log("wb create_dir failed path=%s fr=%ld err=%ld", path, (LONG)res,
              fatso_map_fresult(res));
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  vol->dirty = TRUE;
  remember_key_for_path(path);
  touch_root_date(vol);
  notify_path_and_parent(vol, path);

  fl = alloc_lock(vol, path, SHARED_LOCK, TRUE);
  if (fl == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }

  fatso_log("wb create_dir ok path=%s lock=%lx", path, MKBADDR(fl));
  ReplyPkt(pkt, MKBADDR(fl), 0);
}

void fatso_handle_delete_object(struct FatsoVolume *vol,
                                struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(vol, pkt)) {
    return;
  }

  if (!make_existing_path(vol, path, sizeof(path), (BPTR)pkt->dp_Arg1,
                          (BPTR)pkt->dp_Arg2, &fi, &res)) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (path_has_active_users(vol, path)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  fatso_log("wb delete path=%s", path);
  close_active_dir_scans(vol);
  res = f_unlink(path);
  if (res != FR_OK) {
    fatso_log("wb delete failed path=%s fr=%ld err=%ld", path, (LONG)res,
              fatso_map_fresult(res));
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  vol->dirty = TRUE;
  forget_key_for_path(path);
  touch_root_date(vol);
  notify_path_and_parent(vol, path);
  fatso_log("wb delete ok path=%s", path);
  ReplyPkt(pkt, DOSTRUE, 0);
}

void fatso_handle_set_date(struct FatsoVolume *vol, struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  struct DateStamp *ds;
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(vol, pkt)) {
    return;
  }

  ds = (struct DateStamp *)pkt->dp_Arg4;
  if (ds == NULL || !make_path(vol, path, sizeof(path), (BPTR)pkt->dp_Arg2,
                               (BSTR)pkt->dp_Arg3)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  memset(&fi, 0, sizeof(fi));
  datestamp_to_fat_time(ds, &fi.fdate, &fi.ftime);

  res = f_utime(path, &fi);
  if (res != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  vol->dirty = TRUE;
  touch_root_date(vol);
  notify_path_and_parent(vol, path);
  ReplyPkt(pkt, DOSTRUE, 0);
}

void fatso_handle_set_protect(struct FatsoVolume *vol, struct DosPacket *pkt) {
  char path[FATSO_MAX_PATH];
  LONG protection;
  BYTE attr = 0;
  FRESULT res;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(vol, pkt)) {
    return;
  }

  protection = pkt->dp_Arg4;
  if (!make_path(vol, path, sizeof(path), (BPTR)pkt->dp_Arg2,
                 (BSTR)pkt->dp_Arg3)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_STREAM_NAME);
    return;
  }

  if (protection & (FIBF_WRITE | FIBF_DELETE)) {
    attr |= AM_RDO;
  }

  res = f_chmod(path, attr, AM_RDO);
  if (res != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  vol->dirty = TRUE;
  touch_root_date(vol);
  notify_path_and_parent(vol, path);
  ReplyPkt(pkt, DOSTRUE, 0);
}

void fatso_handle_rename_object(struct FatsoVolume *vol,
                                struct DosPacket *pkt) {
  char old_path[FATSO_MAX_PATH];
  char new_path[FATSO_MAX_PATH];
  FILINFO fi;
  FRESULT res;

  if (!ensure_mounted_or_reply(vol, pkt)) {
    return;
  }

  if (!ensure_writable_or_reply(vol, pkt)) {
    return;
  }

  if (!make_existing_path(vol, old_path, sizeof(old_path), (BPTR)pkt->dp_Arg1,
                          (BPTR)pkt->dp_Arg2, &fi, &res)) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  if (pkt->dp_Arg3 != 0) {
    struct FileLock *destination = (struct FileLock *)BADDR((BPTR)pkt->dp_Arg3);

    if (destination == NULL) {
      ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_LOCK);
      return;
    }
    if (destination->fl_Task != vol->handler_port) {
      ReplyPkt(pkt, DOSFALSE, ERROR_RENAME_ACROSS_DEVICES);
      return;
    }
    if (lock_from_bptr(vol, (BPTR)pkt->dp_Arg3) == NULL) {
      ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_LOCK);
      return;
    }
  }

  if (!make_path(vol, new_path, sizeof(new_path), (BPTR)pkt->dp_Arg3,
                 (BPTR)pkt->dp_Arg4)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_LINE_TOO_LONG);
    return;
  }

  if (path_has_active_users(vol, new_path)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }
  if (!active_paths_can_rebase(vol, old_path, new_path)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_LINE_TOO_LONG);
    return;
  }
  {
    LONG sync_err = sync_files_for_rename(vol, old_path);

    if (sync_err != 0) {
      ReplyPkt(pkt, DOSFALSE, sync_err);
      return;
    }
  }

  fatso_log("wb rename old=%s new=%s", old_path, new_path);
  close_active_dir_scans(vol);
  res = f_rename(old_path, new_path);
  if (res != FR_OK) {
    fatso_log("wb rename failed old=%s new=%s fr=%ld err=%ld", old_path,
              new_path, (LONG)res, fatso_map_fresult(res));
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  res = rebase_active_objects_after_rename(vol, old_path, new_path);
  if (res != FR_OK) {
    fatso_log("wb rename rebind failed old=%s new=%s fr=%ld err=%ld", old_path,
              new_path, (LONG)res, fatso_map_fresult(res));
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(res));
    return;
  }

  {
    LONG sync_err;

    sync_err = fatso_disk_sync(vol);
    if (sync_err != 0) {
      fatso_log("wb rename sync failed old=%s new=%s err=%ld", old_path,
                new_path, sync_err);
      ReplyPkt(pkt, DOSFALSE, sync_err);
      return;
    }
  }

  vol->dirty = TRUE;
  rename_key_for_path(old_path, new_path);
  touch_root_date(vol);
  notify_path_and_parent(vol, old_path);
  notify_path_and_parent(vol, new_path);
  fatso_log("wb rename ok old=%s new=%s", old_path, new_path);
  ReplyPkt(pkt, DOSTRUE, 0);
}

LONG fatso_sync_open_files(struct FatsoVolume *vol) {
  struct FatsoFile *file;

  for (file = vol->active_files; file != NULL; file = file->next) {
    FRESULT res;

    if (!object_epoch_is_current(vol, file->volume_node, file->generation) ||
        !file->can_write)
      continue;
    res = f_sync(&file->file);
    if (res != FR_OK)
      return fatso_map_fresult(res);
  }
  return 0;
}

void fatso_close_all_objects(struct FatsoVolume *vol) {
  struct FatsoFile *file;
  struct FatsoFile *next_file;
  struct FatsoLock *lock;
  struct FatsoLock *next_lock;

  for (file = vol->active_files; file != NULL; file = next_file) {
    next_file = file->next;
    if (object_epoch_is_current(vol, file->volume_node, file->generation)) {
      if (file->can_write)
        f_sync(&file->file);
      f_close(&file->file);
    }
    fatso_release_object_epoch(vol, file->volume_node, file->generation);
    file->magic = 0;
    file->owner = NULL;
    FreeVec(file);
  }
  vol->active_files = NULL;

  lock = vol->active_locks;
  vol->active_locks = NULL;
  for (; lock != NULL; lock = next_lock) {
    next_lock = lock->next;
    unlink_volume_lock(vol, lock);
    if (object_epoch_is_current(vol, lock->volume_node, lock->generation))
      close_lock_dir(lock);
    else if (lock->dir != NULL) {
      FreeVec(lock->dir);
      lock->dir = NULL;
    }
    fatso_release_object_epoch(vol, lock->volume_node, lock->generation);
    lock->magic = 0;
    lock->owner = NULL;
    FreeVec(lock);
  }
}

void fatso_handle_end(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FatsoFile *file = file_from_bptr_any(vol, (BPTR)pkt->dp_Arg1);
  FRESULT sync_res = FR_OK;
  FRESULT close_res = FR_OK;
  struct FatsoFile **link;

  if (file != NULL) {
    for (link = &vol->active_files; *link != NULL; link = &(*link)->next) {
      if (*link == file) {
        *link = file->next;
        break;
      }
    }

    fatso_log("wb end path=%s write=%ld", file->path, (LONG)file->can_write);
    if (object_epoch_is_current(vol, file->volume_node, file->generation)) {
      if (file->can_write)
        sync_res = f_sync(&file->file);
      close_res = f_close(&file->file);
    }
    fatso_log("wb end result path=%s sync=%ld close=%ld", file->path,
              (LONG)sync_res, (LONG)close_res);
    fatso_release_object_epoch(vol, file->volume_node, file->generation);
    file->magic = 0;
    file->owner = NULL;
    FreeVec(file);
  }

  if (sync_res != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(sync_res));
  } else if (close_res != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(close_res));
  } else {
    ReplyPkt(pkt, DOSTRUE, 0);
  }
}
