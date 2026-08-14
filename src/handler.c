/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <resources/filesysres.h>
#include <string.h>

#include "fatso.h"
#include "trace.h"
#include "version.h"

const char fatso_version_string[] __attribute__((used, section(".fatso_ver"))) =
    FATSO_VER_STRING;

struct DosLibrary *DOSBase;

#define FATSO_NOTIFY_MAGIC 0x4e4f5446UL /* NOTF */
#define FATSO_FORMAT_WORK_SIZE 8192
#define FATSO_HYBRID_PART_START 2048UL
#define FATSO_RDB_NULL_BLOCK 0xffffffffUL
#define FATSO_RDB_ID_RDSK 0x5244534bUL
#define FATSO_RDB_ID_PART 0x50415254UL
#define FATSO_RDB_ID_FSHD 0x46534844UL
#define FATSO_RDB_ID_LSEG 0x4c534547UL
#define FATSO_RDB_FSHD_BLOCK 2UL
#define FATSO_RDB_LSEG_START 3UL
#define FATSO_RDB_LSEG_PAYLOAD (123UL * 4UL)
#define FATSO_HANDLER_PATH "L:fatso"
#define FATSO_MBR_TYPE_FAT32_LBA 0x0c
#define FATSO_MBR_TYPE_EXFAT_NTFS 0x07

/*
 * Compile-time Amiberry breakpoint for handler-startup diagnosis.  The
 * instruction is deliberately an m68k ILLEGAL opcode rather than a library
 * logging call, so it has no runtime-library dependency.  Build with
 * `make DEBUG_BREAKPOINT=<n> debug-break-image`, arm Amiberry with `il 10`,
 * and reset.  Only the selected checkpoint emits an opcode.
 *
 * 0 assembly entry             5 ACTION_STARTUP dispatch
 * 1 main entry                 6 handle_startup entry
 * 2 DOS library opened         7 before first filesystem mount
 * 3 task volume installed      8 after first filesystem mount
 * 4 first DOS packet received  9 saved initial stack pointer
 *                               10 loaded ExecBase from address 4
 *                               11 stored ExecBase in SysBase
 */
#ifdef FATSO_DEBUG_BREAKPOINT
#define FATSO_DEBUG_BREAK(n)                                                   \
  do {                                                                         \
    if (FATSO_DEBUG_BREAKPOINT == (n)) {                                       \
      __asm__ volatile(".word 0x4afc");                                        \
    }                                                                          \
  } while (0)
#else
#define FATSO_DEBUG_BREAK(n) ((void)0)
#endif

struct FatsoNotify {
  struct NotifyRequest *request;
  struct FatsoNotify *next;
};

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

static struct DosPacket *message_to_packet(struct Message *msg) {
  if (msg == NULL) {
    return NULL;
  }

  return (struct DosPacket *)msg->mn_Node.ln_Name;
}

static BOOL notify_request_is_active(struct FatsoVolume *vol,
                                     struct NotifyRequest *nr) {
  struct FatsoNotify *notify;

  for (notify = vol->active_notifies; notify != NULL; notify = notify->next) {
    if (notify->request == nr) {
      return TRUE;
    }
  }
  return FALSE;
}

static BOOL handle_replied_notify_message(struct FatsoVolume *vol,
                                          struct Message *msg) {
  struct NotifyMessage *nm;

  if (msg == NULL || msg->mn_Length != sizeof(struct NotifyMessage)) {
    return FALSE;
  }

  nm = (struct NotifyMessage *)msg;
  if (nm->nm_Class != NOTIFY_CLASS || nm->nm_Code != NOTIFY_CODE ||
      nm->nm_DoNotTouch != FATSO_NOTIFY_MAGIC) {
    return FALSE;
  }

  if (nm->nm_NReq != NULL && notify_request_is_active(vol, nm->nm_NReq) &&
      nm->nm_NReq->nr_MsgCount > 0) {
    nm->nm_NReq->nr_MsgCount--;
  }
  FreeVec(nm);
  return TRUE;
}

static void send_notify(struct FatsoVolume *vol, struct NotifyRequest *nr) {
  if (nr == NULL) {
    return;
  }

  if ((nr->nr_Flags & NRF_SEND_SIGNAL) &&
      nr->nr_stuff.nr_Signal.nr_Task != NULL &&
      nr->nr_stuff.nr_Signal.nr_SignalNum < 32) {
    Signal(nr->nr_stuff.nr_Signal.nr_Task,
           1UL << nr->nr_stuff.nr_Signal.nr_SignalNum);
  }

  if ((nr->nr_Flags & NRF_SEND_MESSAGE) &&
      nr->nr_stuff.nr_Msg.nr_Port != NULL) {
    struct NotifyMessage *nm =
        (struct NotifyMessage *)AllocVec(sizeof(*nm), MEMF_PUBLIC | MEMF_CLEAR);
    if (nm == NULL) {
      return;
    }
    nm->nm_ExecMessage.mn_Length = sizeof(*nm);
    nm->nm_ExecMessage.mn_ReplyPort = vol->handler_port;
    nm->nm_Class = NOTIFY_CLASS;
    nm->nm_Code = NOTIFY_CODE;
    nm->nm_NReq = nr;
    nm->nm_DoNotTouch = FATSO_NOTIFY_MAGIC;
    nr->nr_MsgCount++;
    PutMsg(nr->nr_stuff.nr_Msg.nr_Port, &nm->nm_ExecMessage);
  }
}

void fatso_notify_change(struct FatsoVolume *vol, const char *path) {
  struct FatsoNotify *notify;

  for (notify = vol->active_notifies; notify != NULL; notify = notify->next) {
    fatso_log("wb notify change path=%s request=%s flags=%lx",
              path != NULL ? path : "(null)",
              notify->request != NULL && notify->request->nr_Name != NULL
                  ? (const char *)notify->request->nr_Name
                  : "(null)",
              notify->request != NULL ? notify->request->nr_Flags : 0);
    send_notify(vol, notify->request);
  }
}

static void remove_all_notifies(struct FatsoVolume *vol) {
  struct FatsoNotify *notify;
  struct FatsoNotify *next;

  for (notify = vol->active_notifies; notify != NULL; notify = next) {
    next = notify->next;
    if (notify->request != NULL) {
      notify->request->nr_Flags &= ~NRF_MAGIC;
      notify->request->nr_Handler = NULL;
    }
    FreeVec(notify);
  }
  vol->active_notifies = NULL;
}

LONG fatso_map_fresult(FRESULT result) {
  LONG media_error = fatso_current_media_error();

  if (media_error != 0 && (result == FR_DISK_ERR || result == FR_NOT_READY ||
                           result == FR_INVALID_OBJECT))
    return media_error;

  switch (result) {
  case FR_OK:
    return 0;
  case FR_DISK_ERR:
    return ERROR_SEEK_ERROR;
  case FR_INT_ERR:
    return ERROR_NOT_IMPLEMENTED;
  case FR_NOT_READY:
    return ERROR_DEVICE_NOT_MOUNTED;
  case FR_NO_FILE:
    return ERROR_OBJECT_NOT_FOUND;
  case FR_NO_PATH:
    return ERROR_DIR_NOT_FOUND;
  case FR_INVALID_NAME:
    return ERROR_INVALID_COMPONENT_NAME;
  case FR_DENIED:
    return ERROR_OBJECT_IN_USE;
  case FR_EXIST:
    return ERROR_OBJECT_EXISTS;
  case FR_WRITE_PROTECTED:
    return ERROR_DISK_WRITE_PROTECTED;
  case FR_INVALID_DRIVE:
    return ERROR_DEVICE_NOT_MOUNTED;
  case FR_NOT_ENABLED:
    return ERROR_DEVICE_NOT_MOUNTED;
  case FR_NO_FILESYSTEM:
    return ERROR_NOT_A_DOS_DISK;
  case FR_NOT_ENOUGH_CORE:
    return ERROR_NO_FREE_STORE;
  case FR_TOO_MANY_OPEN_FILES:
    return ERROR_NO_FREE_STORE;
  case FR_INVALID_PARAMETER:
    return ERROR_BAD_NUMBER;
  default:
    return ERROR_NOT_IMPLEMENTED;
  }
}

static int unregister_volume_node(struct FatsoVolume *vol) {
  BYTE busy = FALSE;

  if (!vol->volume_in_list || vol->volume_node == NULL) {
    vol->volume_in_list = FALSE;
    if (vol->volume_root_lock != 0) {
      fatso_free_public_lock(vol, vol->volume_root_lock);
      vol->volume_root_lock = 0;
      if (vol->volume_node != NULL)
        vol->volume_node->dol_Lock = 0;
    }
    return TRUE;
  }

  if (AttemptLockDosList(LDF_VOLUMES | LDF_WRITE) != NULL) {
    if (RemDosEntry(vol->volume_node)) {
      vol->volume_in_list = FALSE;
    }
    UnLockDosList(LDF_VOLUMES | LDF_WRITE);
  } else {
    busy = TRUE;
  }

  if (!vol->volume_in_list && vol->volume_root_lock != 0) {
    fatso_free_public_lock(vol, vol->volume_root_lock);
    vol->volume_root_lock = 0;
    if (vol->volume_node != NULL) {
      vol->volume_node->dol_Lock = 0;
    }
  }

  if (busy) {
    fatso_log("volume unregister skipped: dos list busy");
  }
  return !vol->volume_in_list;
}

static LONG register_volume_node(struct FatsoVolume *vol) {
  if (vol->volume_node == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  if (vol->volume_root_lock == 0) {
    vol->volume_root_lock = fatso_make_root_lock(vol);
    if (vol->volume_root_lock == 0) {
      return ERROR_NO_FREE_STORE;
    }
  }

  vol->volume_node->dol_Task = vol->handler_port;
  /* Keep the internal root lock alive, but match FFS public volume nodes. */
  vol->volume_node->dol_Lock = 0;
  vol->volume_node->dol_misc.dol_volume.dol_LockList = 0;
  vol->volume_node->dol_misc.dol_volume.dol_DiskType = FATSO_DOSTYPE;

  if (vol->volume_in_list) {
    /* Keep the identity of an already-public volume stable across a lazy
       remount. Workbench 3.1 can probe ACTION_DISK_INFO and
       ACTION_CURRENT_VOLUME separately and treats a changed date/name as a
       different presentation. */
    vol->volume_register_pending = FALSE;
    return 0;
  }

  DateStamp(&vol->volume_node->dol_misc.dol_volume.dol_VolumeDate);

  if (AttemptLockDosList(LDF_VOLUMES | LDF_WRITE) == NULL) {
    fatso_log("volume register failed: dos list busy");
    return ERROR_OBJECT_IN_USE;
  }

  if (!AddDosEntry(vol->volume_node)) {
    UnLockDosList(LDF_VOLUMES | LDF_WRITE);
    fatso_log("volume register AddDosEntry failed node=%ld",
              (LONG)vol->volume_node);
    return ERROR_OBJECT_EXISTS;
  }

  vol->volume_in_list = TRUE;
  vol->volume_register_pending = FALSE;
  UnLockDosList(LDF_VOLUMES | LDF_WRITE);
  return 0;
}

static int remove_volume_entry(struct DosList *node) {
  int removed = 0;

  if (node == NULL)
    return 1;
  if (AttemptLockDosList(LDF_VOLUMES | LDF_WRITE) == NULL)
    return 0;
  removed = RemDosEntry(node) != 0;
  UnLockDosList(LDF_VOLUMES | LDF_WRITE);
  return removed;
}

static void cleanup_retired_volumes(struct FatsoVolume *vol,
                                    int require_replacement) {
  struct FatsoRetiredVolume **link = &vol->retired_volumes;

  /* Keep the immediately preceding node allocated until its replacement exists,
     making the DOS volume-node pointer itself a collision-free epoch token. */
  if (require_replacement && vol->volume_node == NULL)
    return;

  while (*link != NULL) {
    struct FatsoRetiredVolume *retired = *link;

    if (retired->object_count != 0) {
      link = &retired->next;
      continue;
    }
    if (retired->volume_in_list && !remove_volume_entry(retired->volume_node)) {
      link = &retired->next;
      continue;
    }
    *link = retired->next;
    if (retired->volume_node != NULL)
      FreeDosEntry(retired->volume_node);
    FreeMem(retired, sizeof(*retired));
  }
}

void fatso_try_retired_volume_cleanup(struct FatsoVolume *vol) {
  cleanup_retired_volumes(vol, TRUE);
}

void fatso_release_object_epoch(struct FatsoVolume *vol,
                                struct DosList *volume_node) {
  struct FatsoRetiredVolume *retired;

  if (volume_node == vol->volume_node)
    return;
  for (retired = vol->retired_volumes; retired != NULL;
       retired = retired->next) {
    if (retired->volume_node == volume_node) {
      if (retired->object_count != 0)
        retired->object_count--;
      break;
    }
  }
  fatso_try_retired_volume_cleanup(vol);
}

static LONG retire_current_volume(struct FatsoVolume *vol) {
  struct FatsoRetiredVolume *retired;
  if (vol->volume_node == NULL)
    return 0;
  retired = AllocMem(sizeof(*retired), MEMF_PUBLIC | MEMF_CLEAR);
  if (retired == NULL)
    return ERROR_NO_FREE_STORE;
  if (vol->mounted) {
    f_unmount(FATSO_FATFS_DRIVE);
    vol->mounted = FALSE;
  }
  if (vol->volume_root_lock != 0) {
    fatso_free_public_lock(vol, vol->volume_root_lock);
    vol->volume_root_lock = 0;
  }

  retired->object_count = fatso_retire_current_epoch_objects(vol);
  retired->volume_node = vol->volume_node;
  retired->volume_in_list = vol->volume_in_list;
  retired->volume_node->dol_Task = NULL;
  retired->next = vol->retired_volumes;
  vol->retired_volumes = retired;

  vol->volume_node = NULL;
  vol->volume_in_list = FALSE;
  vol->volume_register_pending = FALSE;
  return 0;
}

static int free_volume_node(struct FatsoVolume *vol) {
  if (!unregister_volume_node(vol))
    return FALSE;

  if (vol->volume_node != NULL) {
    FreeDosEntry(vol->volume_node);
    vol->volume_node = NULL;
  }
  vol->volume_root_lock = 0;
  vol->volume_in_list = FALSE;
  vol->volume_register_pending = FALSE;
  fatso_try_retired_volume_cleanup(vol);
  return TRUE;
}

static LONG set_volume_node_bstr_name(struct DosList *node, const char *name,
                                      ULONG capacity) {
  UBYTE *bstr;
  ULONG len;

  if (node == NULL || node->dol_Name == 0 || name == NULL) {
    return ERROR_BAD_NUMBER;
  }

  len = strlen(name);
  if (len > capacity || len > 255) {
    return ERROR_INVALID_COMPONENT_NAME;
  }

  /* dol_Name belongs to the DosList returned by MakeDosEntry() below.  The
     caller passes the original placeholder length as capacity, so in-place
     renames never write beyond DOS' allocated BCPL string. */
  bstr = (UBYTE *)BADDR(node->dol_Name);
  bstr[0] = (UBYTE)len;
  memcpy(&bstr[1], name, len);
  bstr[len + 1] = '\0';
  return 0;
}

static void fallback_volume_name(struct FatsoVolume *vol, char *name,
                                 ULONG name_size) {
  UBYTE *bstr;
  UBYTE len;

  copy_string(name, "FAT0", name_size);
  if (vol->device_node == NULL || vol->device_node->dn_Name == 0) {
    return;
  }

  bstr = (UBYTE *)BADDR(vol->device_node->dn_Name);
  if (bstr == NULL) {
    return;
  }

  len = bstr[0];
  if (len == 0) {
    return;
  }
  if (len >= name_size) {
    len = name_size - 1;
  }
  memcpy(name, &bstr[1], len);
  name[len] = '\0';
}

LONG fatso_set_volume_name(struct FatsoVolume *vol, const char *name) {
  struct DosList *new_node;
  char allocation_name[32];
  char fallback_name[32];
  ULONG len;
  ULONG capacity;

  if (name == NULL || name[0] == '\0') {
    fallback_volume_name(vol, fallback_name, sizeof(fallback_name));
    name = fallback_name;
  }

  len = strlen(name);
  if (len >= sizeof(allocation_name)) {
    return ERROR_INVALID_COMPONENT_NAME;
  }

  if (vol->volume_node != NULL) {
    /* Every accepted label fits the node's fixed 31-byte allocation. Keep the
       node pointer and lock bindings stable throughout the media epoch. */
    return set_volume_node_bstr_name(vol->volume_node, name, 31);
  }

  capacity = len < 31 ? 31 : len;
  memset(allocation_name, 'X', capacity);
  allocation_name[capacity] = '\0';

  new_node = MakeDosEntry((STRPTR)allocation_name, DLT_VOLUME);
  if (new_node == NULL) {
    return ERROR_NO_FREE_STORE;
  }

  new_node->dol_Task = vol->handler_port;
  new_node->dol_misc.dol_volume.dol_DiskType = FATSO_DOSTYPE;
  DateStamp(&new_node->dol_misc.dol_volume.dol_VolumeDate);
  if (set_volume_node_bstr_name(new_node, name, capacity) != 0) {
    FreeDosEntry(new_node);
    return ERROR_INVALID_COMPONENT_NAME;
  }

  if (vol->volume_node != NULL) {
    FreeDosEntry(vol->volume_node);
  }

  vol->volume_node = new_node;
  return 0;
}

static LONG make_volume_node(struct FatsoVolume *vol) {
  return fatso_set_volume_name(vol, NULL);
}

static void copy_bstr_to_c(char *dst, ULONG dst_size, BSTR bstr) {
  UBYTE *src;
  UBYTE len;

  if (dst_size == 0)
    return;
  dst[0] = '\0';
  if (bstr == 0)
    return;

  src = (UBYTE *)BADDR(bstr);
  if (src == NULL)
    return;

  len = src[0];
  if (len >= dst_size)
    len = dst_size - 1;
  memcpy(dst, &src[1], len);
  dst[len] = '\0';
}

LONG fatso_mount(struct FatsoVolume *vol, struct FileSysStartupMsg *startup) {
  TRACE0("fatso_mount enter");
  struct MsgPort *handler_port = vol->handler_port;
  struct DeviceNode *device_node = vol->device_node;
  struct DosEnvec *de;
  ULONG table_size;
  ULONG copy_longs;

  if (!free_volume_node(vol))
    return ERROR_OBJECT_IN_USE;
  memset(vol, 0, sizeof(*vol));
  vol->handler_port = handler_port;
  vol->device_node = device_node;
  vol->status = STA_NOINIT;
  vol->mounted = FALSE;

  if (startup == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de == NULL || TypeOfMem(de) == 0) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  copy_bstr_to_c(vol->device_name, sizeof(vol->device_name),
                 startup->fssm_Device);
  if (vol->device_name[0] == '\0') {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  if (make_volume_node(vol) != 0) {
    return ERROR_NO_FREE_STORE;
  }

  table_size = ((ULONG *)de)[DE_TABLESIZE];
  if (table_size >= sizeof(vol->startup_de) / sizeof(ULONG))
    copy_longs = sizeof(vol->startup_de) / sizeof(ULONG);
  else
    copy_longs = table_size + 1;
  memset(&vol->startup_de, 0, sizeof(vol->startup_de));
  memcpy(&vol->startup_de, de, copy_longs * sizeof(ULONG));
  vol->startup_de.de_TableSize = copy_longs - 1;
  vol->de_copy = vol->startup_de;
  vol->de = &vol->de_copy;
  vol->unit = startup->fssm_Unit;
  vol->flags = startup->fssm_Flags;
  TRACE3("startup copied device=%s unit=%ld flags=%ld", vol->device_name,
         vol->unit, vol->flags);

  return 0;
}

static ULONG ld_le32(const UBYTE *p) {
  return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) |
         ((ULONG)p[3] << 24);
}

static int mbr_type_is_fat(UBYTE type) {
  switch (type) {
  case 0x01: /* FAT12 */
  case 0x04: /* FAT16 <32M */
  case 0x06: /* FAT16 */
  case 0x0b: /* FAT32 CHS */
  case 0x0c: /* FAT32 LBA */
  case 0x0e: /* FAT16 LBA */
  case 0x07: /* exFAT, also NTFS; verify VBR before accepting */
    return TRUE;
  default:
    return FALSE;
  }
}

static int sector_looks_like_fat_vbr(const UBYTE *sector) {
  if (sector[510] != 0x55 || sector[511] != 0xaa) {
    return FALSE;
  }

  if (!((sector[0] == 0xeb && sector[2] == 0x90) || sector[0] == 0xe9)) {
    return FALSE;
  }

  if (memcmp(sector + 3, "EXFAT   ", 8) == 0) {
    return TRUE;
  }

  if (sector[11] == 0x00 || sector[12] == 0x00) {
    return FALSE;
  }

  if (memcmp(sector + 54, "FAT", 3) == 0 ||
      memcmp(sector + 82, "FAT", 3) == 0) {
    return TRUE;
  }

  return FALSE;
}

static LONG auto_select_single_mbr_partition(struct FatsoVolume *vol) {
  UBYTE mbr[512];
  UBYTE vbr[512];
  ULONG selected_start = 0;
  ULONG selected_count = 0;
  int selected = 0;
  int i;

  if (vol->first_block != 0 || vol->block_count < 2) {
    return 0;
  }

  if (disk_read(0, mbr, 0, 1) != RES_OK) {
    return ERROR_SEEK_ERROR;
  }

  if (mbr[510] != 0x55 || mbr[511] != 0xaa) {
    return 0;
  }

  for (i = 0; i < 4; i++) {
    const UBYTE *entry = mbr + 446 + i * 16;
    UBYTE type = entry[4];
    ULONG start = ld_le32(entry + 8);
    ULONG count = ld_le32(entry + 12);

    if (type == 0 || count == 0) {
      continue;
    }

    if (!mbr_type_is_fat(type) || start == 0 || start >= vol->block_count ||
        count > vol->block_count - start) {
      return 0;
    }

    selected++;
    selected_start = start;
    selected_count = count;
  }

  if (selected != 1) {
    return 0;
  }

  if (disk_read(0, vbr, selected_start, 1) != RES_OK) {
    return ERROR_SEEK_ERROR;
  }
  if (!sector_looks_like_fat_vbr(vbr)) {
    return 0;
  }

  vol->de_copy.de_LowCyl = selected_start;
  vol->de_copy.de_HighCyl = selected_start + selected_count - 1;
  vol->first_block = selected_start;
  vol->block_count = selected_count;
  fatso_log("mbr auto-select start=%lu count=%lu", selected_start,
            selected_count);
  return 0;
}

static int volume_name_in_use(struct FatsoVolume *vol, const char *name) {
  struct DosList *list;
  struct DosList *found;

  list = LockDosList(LDF_VOLUMES | LDF_READ);
  if (list == NULL)
    return 0;
  found = FindDosEntry(list, (STRPTR)name, LDF_VOLUMES);
  UnLockDosList(LDF_VOLUMES | LDF_READ);
  /* A lazy remount reads the same label again while our existing DLT_VOLUME
     is still public. Do not turn that into NAME-2 by treating ourselves as a
     collision. */
  return found != NULL && found != vol->volume_node;
}

static void decimal_suffix(char *suffix, ULONG value) {
  char digits[10];
  ULONG count = 0;
  ULONG i;

  suffix[0] = '-';
  do {
    digits[count++] = (char)('0' + value % 10);
    value /= 10;
  } while (value != 0);
  for (i = 0; i < count; i++)
    suffix[i + 1] = digits[count - i - 1];
  suffix[count + 1] = '\0';
}

static void unique_initial_volume_name(struct FatsoVolume *vol, char *name,
                                       ULONG name_size) {
  char base[32];
  char suffix[16];
  ULONG index = 2;
  ULONG length;

  if (name_size == 0)
    return;
  strncpy(base, name, sizeof(base) - 1);
  base[sizeof(base) - 1] = '\0';
  while (volume_name_in_use(vol, name)) {
    decimal_suffix(suffix, index++);
    length = strlen(base);
    if (length + strlen(suffix) >= name_size)
      length = name_size - 1 - strlen(suffix);
    memcpy(name, base, length);
    strcpy(name + length, suffix);
  }
}

LONG fatso_ensure_mounted(struct FatsoVolume *vol) {
  FRESULT fres;
  LONG err;

#ifdef FATSO_DIAG_NO_FATFS
  return ERROR_NOT_A_DOS_DISK;
#endif

  TRACE0("ensure_mounted enter");
  if (vol->io != NULL) {
    err = fatso_disk_check_media(vol);
    if (err != 0)
      return err;
  }
  if (vol->io == NULL) {
    TRACE0("opening disk");
    err = fatso_disk_open(vol);
    if (err != 0) {
      TRACE1("disk open failed err=%ld", err);

      return err;
    }
    TRACE0("disk opened");
  }

  if (vol->volume_node == NULL) {
    err = make_volume_node(vol);
    if (err != 0)
      return err;
  }

  if (vol->mounted) {
    err = register_volume_node(vol);
    if (err == ERROR_OBJECT_IN_USE) {
      vol->volume_register_pending = TRUE;
      return 0;
    }
    return err;
  }

  err = auto_select_single_mbr_partition(vol);
  if (err != 0) {
    return err;
  }

  TRACE0("f_mount begin");
  fres = f_mount(&vol->fatfs, FATSO_FATFS_DRIVE, 1);
  TRACE1("f_mount result=%ld", fres);
  if (fres != FR_OK) {
    return fatso_map_fresult(fres);
  }

  vol->mounted = TRUE;
  fatso_disk_note_reidentify(vol);
#if FF_USE_LABEL
  {
    char label[FF_MAX_LFN + 1];
    DWORD serial;
    label[0] = '\0';
    if (f_getlabel(FATSO_FATFS_DRIVE, label, &serial) == FR_OK &&
        label[0] != '\0') {
      char amiga_label[FF_MAX_LFN + 1];
      fatso_fatfs_to_amiga(amiga_label, sizeof(amiga_label), label);
      unique_initial_volume_name(vol, amiga_label, sizeof(amiga_label));
      fatso_set_volume_name(vol, amiga_label);
    }
  }
#endif
  err = register_volume_node(vol);
  if (err == ERROR_OBJECT_IN_USE) {
    vol->volume_register_pending = TRUE;
    return 0;
  }
  if (err != 0) {
    f_unmount(FATSO_FATFS_DRIVE);
    vol->mounted = FALSE;
    return err;
  }
  return 0;
}

static void try_pending_volume_register(struct FatsoVolume *vol) {
  LONG err;

  if (!vol->volume_register_pending || vol->volume_in_list || !vol->mounted ||
      vol->volume_node == NULL) {
    return;
  }

  err = register_volume_node(vol);
  if (err == ERROR_OBJECT_IN_USE) {
    return;
  }

  vol->volume_register_pending = FALSE;
}

LONG fatso_unmount(struct FatsoVolume *vol) {
  cleanup_retired_volumes(vol, FALSE);
  if (fatso_has_user_objects(vol) || vol->retired_volumes != NULL)
    return ERROR_OBJECT_IN_USE;
  if (!free_volume_node(vol))
    return ERROR_OBJECT_IN_USE;
  if (vol->mounted) {
    f_unmount(FATSO_FATFS_DRIVE);
    vol->mounted = FALSE;
  }
  fatso_disk_close(vol);
  return fatso_disk_stop_change_monitor(vol);
}

static void handle_inhibit(struct FatsoVolume *vol, struct DosPacket *pkt) {
  BOOL inhibit = pkt->dp_Arg1 != 0;

  if (inhibit) {
    LONG err;

    if (fatso_has_user_objects(vol)) {
      ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
      return;
    }
    err = 0;
    if (vol->mounted) {
      if (vol->media_error == 0) {
        err = fatso_sync_open_files(vol);
        if (err == 0)
          err = fatso_disk_sync(vol);
      }
      if (err == 0) {
        FRESULT fres = f_unmount(FATSO_FATFS_DRIVE);
        if (fres != FR_OK && vol->media_error == 0)
          err = fatso_map_fresult(fres);
        else
          vol->mounted = FALSE;
      }
    }
    if (err != 0) {
      ReplyPkt(pkt, DOSFALSE, err);
      return;
    }
    fatso_disk_close(vol);
    vol->inhibited = TRUE;
    ReplyPkt(pkt, DOSTRUE, 0);
    return;
  }

  if (vol->inhibited) {
    /* External raw access may have replaced the partition table. Restore the
       immutable startup geometry so disk_open() recomputes the full device
       range and any MBR auto-selection from the media as it exists now. */
    vol->de_copy = vol->startup_de;
    vol->de = &vol->de_copy;
  }
  vol->inhibited = FALSE;
  /* After an inhibit period, external code may have changed the media. Drop
     FatFs' cached view so the next operation remounts cleanly. */
  if (vol->mounted) {
    f_unmount(FATSO_FATFS_DRIVE);
    vol->mounted = FALSE;
  }
  ReplyPkt(pkt, DOSTRUE, 0);
}

static void reset_media_mount(struct FatsoVolume *vol) {
  fatso_disk_close(vol);
  vol->de_copy = vol->startup_de;
  vol->de = &vol->de_copy;
  memset(&vol->fatfs, 0, sizeof(vol->fatfs));
  memset(&vol->fatfs_state, 0, sizeof(vol->fatfs_state));
}

static LONG reidentify_media(struct FatsoVolume *vol, int change_notified) {
  LONG err;

  if (vol->io != NULL)
    fatso_disk_check_media(vol);
  if (change_notified && vol->media_error == 0 &&
      (vol->io == NULL || !fatso_disk_has_change_number(vol)) &&
      (vol->mounted || vol->volume_in_list) && vol->volume_node != NULL) {
    vol->media_error = ERROR_DISK_NOT_VALIDATED;
    vol->media_change_pending = TRUE;
    vol->status |= STA_NOINIT;
  }
  if (vol->media_error == 0)
    return fatso_ensure_mounted(vol);

  /* Once the old epoch is retired, an unpublished placeholder node may remain
     while the drive is empty. Retry mounting it rather than retiring another
     generation for every explicit re-identification request. */
  if (vol->volume_node == NULL ||
      (!vol->mounted && !vol->volume_in_list && vol->volume_root_lock == 0)) {
    if (vol->io != NULL && vol->media_change_pending) {
      reset_media_mount(vol);
      fatso_disk_note_reidentify(vol);
    }
    if (vol->volume_node == NULL) {
      err = make_volume_node(vol);
      if (err != 0)
        return err;
    }
    return fatso_ensure_mounted(vol);
  }

  err = retire_current_volume(vol);
  if (err != 0)
    return err;
  fatso_disk_note_reidentify(vol);

  reset_media_mount(vol);

  err = make_volume_node(vol);
  if (err != 0)
    return err;
  return fatso_ensure_mounted(vol);
}

static int packet_starts_fresh_access(const struct DosPacket *pkt) {
  switch (pkt->dp_Type) {
  case ACTION_CURRENT_VOLUME:
  case ACTION_DISK_INFO:
  case ACTION_RENAME_DISK:
    return TRUE;
  case ACTION_LOCATE_OBJECT:
  case ACTION_CREATE_DIR:
  case ACTION_DELETE_OBJECT:
    return pkt->dp_Arg1 == 0;
  case ACTION_FINDINPUT:
  case ACTION_FINDOUTPUT:
  case ACTION_FINDUPDATE:
  case ACTION_SET_DATE:
  case ACTION_SET_PROTECT:
    return pkt->dp_Arg2 == 0;
  case ACTION_RENAME_OBJECT:
    return pkt->dp_Arg1 == 0 && pkt->dp_Arg3 == 0;
  default:
    return FALSE;
  }
}

static int prepare_fresh_media_access(struct FatsoVolume *vol,
                                      struct DosPacket *pkt) {
  LONG err;

  if (vol->io == NULL || !packet_starts_fresh_access(pkt))
    return TRUE;

  err = fatso_disk_check_media(vol);
  if (err == 0 || !vol->media_change_pending)
    return TRUE;

  err = reidentify_media(vol, FALSE);
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return FALSE;
  }
  return TRUE;
}

static void process_async_media_change(struct FatsoVolume *vol) {
  LONG err;

  if (!fatso_disk_take_change(vol))
    return;

  err = reidentify_media(vol, TRUE);
  fatso_log("async disk change err=%ld", err);
  try_pending_volume_register(vol);
  fatso_try_retired_volume_cleanup(vol);
}

static void handle_current_volume(struct FatsoVolume *vol,
                                  struct DosPacket *pkt) {
  LONG err = fatso_ensure_mounted(vol);

  if (err == 0)
    try_pending_volume_register(vol);

  /* Retain an old public volume identity while DOS still owns locks referring
     to it. Media-backed operations require the current volume-node epoch. */
  if (vol->volume_in_list && vol->volume_node != NULL) {
    ReplyPkt(pkt, MKBADDR(vol->volume_node), 0);
  } else {
    ReplyPkt(pkt, DOSFALSE, err != 0 ? err : ERROR_DEVICE_NOT_MOUNTED);
  }
}

static LONG clamp_ulong_to_dos_long(ULONG value) {
  return value > FATSO_DOS_MAX_LONG ? (LONG)FATSO_DOS_MAX_LONG : (LONG)value;
}

static ULONG saturated_mul_ulong(ULONG a, ULONG b) {
  if (b != 0 && a > 0xffffffffUL / b) {
    return 0xffffffffUL;
  }
  return a * b;
}

static void handle_info(struct FatsoVolume *vol, struct DosPacket *pkt) {
  LONG info_arg = pkt->dp_Type == ACTION_INFO ? pkt->dp_Arg2 : pkt->dp_Arg1;
  struct InfoData *info =
      info_arg != 0 ? (struct InfoData *)BADDR((BPTR)info_arg) : NULL;
  DWORD free_clusters;
  FATFS *fs;
  LONG err;

  if (info == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }
  if (pkt->dp_Type == ACTION_INFO &&
      !fatso_lock_is_current(vol, (BPTR)pkt->dp_Arg1)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_LOCK);
    return;
  }

  err = fatso_ensure_mounted(vol);
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }
  try_pending_volume_register(vol);

  memset(info, 0, sizeof(*info));
  info->id_UnitNumber = vol->unit;
  info->id_DiskState = vol->read_only ? ID_WRITE_PROTECTED : ID_VALIDATED;
  info->id_NumBlocks = clamp_ulong_to_dos_long(vol->block_count);
  if (vol->mounted &&
      f_getfree(FATSO_FATFS_DRIVE, &free_clusters, &fs) == FR_OK &&
      fs != NULL) {
    ULONG free_blocks = saturated_mul_ulong(free_clusters, fs->csize);
    ULONG used_blocks =
        free_blocks < vol->block_count ? vol->block_count - free_blocks : 0;
    info->id_NumBlocksUsed = clamp_ulong_to_dos_long(used_blocks);
  }
  info->id_BytesPerBlock = (LONG)vol->block_size;
  /* Workbench 3.1 creates redundant DEVICE:MSD icons when a mounted RDB
     handler reports MSD\0 here, and does the same for unknown private types.
     DOS\3 is the established third-party compatibility response used by PFS3:
     the actual public volume identity remains MSD\0. */
  info->id_DiskType = FATSO_INFO_DOSTYPE;
  /* Match established handlers such as PFS3: device-level DISK_INFO is a
     drive/media query, while lock-based INFO reports the volume as in use. */
  info->id_InUse = pkt->dp_Type == ACTION_INFO ? DOSTRUE : DOSFALSE;
  if (vol->volume_in_list && vol->volume_node != NULL) {
    info->id_VolumeNode = MKBADDR(vol->volume_node);
  }

  fatso_log(
      "wb info type=%ld blocks=%ld used=%ld bsize=%ld vnode=%lx state=%ld",
      pkt->dp_Type, info->id_NumBlocks, info->id_NumBlocksUsed,
      info->id_BytesPerBlock, info->id_VolumeNode, info->id_DiskState);
  ReplyPkt(pkt, DOSTRUE, 0);
}

static void put_be32(UBYTE *buf, ULONG offset, ULONG value) {
  buf[offset + 0] = (UBYTE)(value >> 24);
  buf[offset + 1] = (UBYTE)(value >> 16);
  buf[offset + 2] = (UBYTE)(value >> 8);
  buf[offset + 3] = (UBYTE)value;
}

static void put_le32(UBYTE *buf, ULONG offset, ULONG value) {
  buf[offset + 0] = (UBYTE)value;
  buf[offset + 1] = (UBYTE)(value >> 8);
  buf[offset + 2] = (UBYTE)(value >> 16);
  buf[offset + 3] = (UBYTE)(value >> 24);
}

static ULONG get_be32(const UBYTE *buf, ULONG offset) {
  return ((ULONG)buf[offset + 0] << 24) | ((ULONG)buf[offset + 1] << 16) |
         ((ULONG)buf[offset + 2] << 8) | (ULONG)buf[offset + 3];
}

static void set_rdb_checksum(UBYTE *buf, ULONG summed_longs) {
  ULONG i;
  ULONG sum = 0;

  put_be32(buf, 8, 0);
  for (i = 0; i < summed_longs; i++) {
    sum += get_be32(buf, i * 4);
  }
  put_be32(buf, 8, 0UL - sum);
}

static void put_bstr(UBYTE *dst, ULONG size, const char *name) {
  ULONG len = strlen(name);
  if (len >= size) {
    len = size - 1;
  }
  memset(dst, 0, size);
  dst[0] = (UBYTE)len;
  memcpy(&dst[1], name, len);
}

static LONG read_file_to_mem(const char *path, UBYTE **out_data,
                             ULONG *out_size) {
  BPTR fh;
  UBYTE *data;
  LONG size;
  LONG got;

  *out_data = NULL;
  *out_size = 0;

  fh = Open((STRPTR)path, MODE_OLDFILE);
  if (fh == 0) {
    return IoErr() != 0 ? IoErr() : ERROR_OBJECT_NOT_FOUND;
  }

  if (Seek(fh, 0, OFFSET_END) < 0) {
    LONG err = IoErr() != 0 ? IoErr() : ERROR_OBJECT_WRONG_TYPE;
    Close(fh);
    return err;
  }
  size = Seek(fh, 0, OFFSET_CURRENT);
  if (size <= 0 || Seek(fh, 0, OFFSET_BEGINNING) < 0) {
    LONG err = IoErr() != 0 ? IoErr() : ERROR_OBJECT_WRONG_TYPE;
    Close(fh);
    return err;
  }

  data = AllocMem((ULONG)size, MEMF_PUBLIC);
  if (data == NULL) {
    Close(fh);
    return ERROR_NO_FREE_STORE;
  }

  got = Read(fh, data, size);
  Close(fh);
  if (got != size) {
    LONG err = got < 0 && IoErr() != 0 ? IoErr() : ERROR_READ_PROTECTED;
    FreeMem(data, (ULONG)size);
    return err;
  }

  *out_data = data;
  *out_size = (ULONG)size;
  return 0;
}

static void build_format_rdb_block(UBYTE *buf, ULONG total_sectors,
                                   ULONG high_rdsk_block) {
  memset(buf, 0, 512);
  put_be32(buf, 0, FATSO_RDB_ID_RDSK);
  put_be32(buf, 4, 64);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, 512);
  put_be32(buf, 20,
           0x00000007); /* RDBFF_LAST | RDBFF_LASTLUN | RDBFF_LASTTID */
  put_be32(buf, 24, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 28, 1);
  put_be32(buf, 32, FATSO_RDB_FSHD_BLOCK);
  put_be32(buf, 36, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 40, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 44, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 48, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 52, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 56, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 60, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 64, total_sectors);
  put_be32(buf, 68, 1);
  put_be32(buf, 72, 1);
  put_be32(buf, 76, 0);
  put_be32(buf, 80, total_sectors - 1);
  put_be32(buf, 128, 0);
  put_be32(buf, 132, FATSO_HYBRID_PART_START - 1);
  put_be32(buf, 136, FATSO_HYBRID_PART_START);
  put_be32(buf, 140, total_sectors - 1);
  put_be32(buf, 144, 1);
  put_be32(buf, 148, 0);
  put_be32(buf, 152, high_rdsk_block);
  memcpy(buf + 160, "FATSO   ", 8);
  memcpy(buf + 168, "HYBRID-FORMAT   ", 16);
  memcpy(buf + 184, "0001", 4);
  memcpy(buf + 188, "FATSO   ", 8);
  memcpy(buf + 196, "FORMAT          ", 16);
  memcpy(buf + 212, "0001", 4);
  set_rdb_checksum(buf, 64);
}

static void build_format_part_block(UBYTE *buf, ULONG part_start,
                                    ULONG part_sectors, const char *name) {
  UBYTE *env;

  memset(buf, 0, 512);
  put_be32(buf, 0, FATSO_RDB_ID_PART);
  put_be32(buf, 4, 128);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 20, 0); /* Data partition: automount, but not bootable. */
  put_be32(buf, 32, 0);
  put_bstr(buf + 36, 32, name);

  env = buf + 128;
  put_be32(env, DE_TABLESIZE * 4, 16);
  put_be32(env, DE_SIZEBLOCK * 4, 128);
  put_be32(env, DE_SECORG * 4, 0);
  put_be32(env, DE_NUMHEADS * 4, 1);
  put_be32(env, DE_SECSPERBLK * 4, 1);
  put_be32(env, DE_BLKSPERTRACK * 4, 1);
  put_be32(env, DE_RESERVEDBLKS * 4, 2);
  put_be32(env, DE_PREFAC * 4, 0);
  put_be32(env, DE_INTERLEAVE * 4, 0);
  put_be32(env, DE_LOWCYL * 4, part_start);
  put_be32(env, DE_UPPERCYL * 4, part_start + part_sectors - 1);
  put_be32(env, DE_NUMBUFFERS * 4, 30);
  put_be32(env, DE_BUFMEMTYPE * 4, MEMF_PUBLIC);
  put_be32(env, DE_MAXTRANSFER * 4, 0x1fe00);
  put_be32(env, DE_MASK * 4, 0x7ffffffe);
  put_be32(env, DE_BOOTPRI * 4, 0xfffffff6UL);
  put_be32(env, DE_DOSTYPE * 4, FATSO_RDB_DOSTYPE);
  set_rdb_checksum(buf, 128);
}

static void build_format_fshd_block(UBYTE *buf) {
  memset(buf, 0, 512);
  put_be32(buf, 0, FATSO_RDB_ID_FSHD);
  put_be32(buf, 4, 128);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, FATSO_RDB_NULL_BLOCK);
  put_be32(buf, 20, 0);
  put_be32(buf, 32, FATSO_RDB_DOSTYPE);
  put_be32(buf, 36, FATSO_FS_VERSION);
  put_be32(buf, 40, FATSO_FS_PATCHFLAGS);
  put_be32(buf, 44, 0);
  put_be32(buf, 48, 0);
  put_be32(buf, 52, 0);
  put_be32(buf, 56, 0);
  put_be32(buf, 60, 16384);
  put_be32(buf, 64, 10);
  put_be32(buf, 68, 0);
  put_be32(buf, 72, FATSO_RDB_LSEG_START);
  put_be32(buf, 76, 0xffffffffUL);
  set_rdb_checksum(buf, 128);
}

static void build_format_lseg_block(UBYTE *buf, ULONG next_block,
                                    const UBYTE *payload, ULONG payload_size) {
  memset(buf, 0, 512);
  put_be32(buf, 0, FATSO_RDB_ID_LSEG);
  put_be32(buf, 4, 128);
  put_be32(buf, 12, 7);
  put_be32(buf, 16, next_block);
  if (payload_size != 0) {
    memcpy(buf + 20, payload, payload_size);
  }
  set_rdb_checksum(buf, 128);
}

static void build_format_mbr_entry(UBYTE *entry, UBYTE type, ULONG start,
                                   ULONG count) {
  memset(entry, 0, 16);
  entry[1] = 0xfe;
  entry[2] = 0xff;
  entry[3] = 0xff;
  entry[4] = type;
  entry[5] = 0xfe;
  entry[6] = 0xff;
  entry[7] = 0xff;
  put_le32(entry, 8, start);
  put_le32(entry, 12, count);
}

static LONG promote_whole_disk_to_hybrid(struct FatsoVolume *vol, BYTE fmt) {
  UBYTE block[512];
  UBYTE mbr_type;
  const char *rdb_name;
  ULONG total_sectors;
  ULONG part_sectors;
  UBYTE *handler_data;
  ULONG handler_size;
  ULONG lseg_count;
  ULONG lseg_index;
  ULONG lseg_end;
  DRESULT dr;
  LONG err;

  if (vol->first_block != 0 ||
      vol->block_count <= FATSO_HYBRID_PART_START + 1024) {
    return 0;
  }

  if (fmt & FM_EXFAT) {
    mbr_type = FATSO_MBR_TYPE_EXFAT_NTFS;
    rdb_name = "EXFAT";
  } else if (fmt & FM_FAT32) {
    mbr_type = FATSO_MBR_TYPE_FAT32_LBA;
    rdb_name = "FAT32";
  } else {
    return 0;
  }

  total_sectors = vol->block_count;
  part_sectors = total_sectors - FATSO_HYBRID_PART_START;

  err = read_file_to_mem(FATSO_HANDLER_PATH, &handler_data, &handler_size);
  if (err != 0) {
    fatso_log("format hybrid: could not read %s err=%ld", FATSO_HANDLER_PATH,
              err);
    return err;
  }

  lseg_count =
      (handler_size + FATSO_RDB_LSEG_PAYLOAD - 1) / FATSO_RDB_LSEG_PAYLOAD;
  if (lseg_count == 0) {
    FreeMem(handler_data, handler_size);
    return ERROR_OBJECT_WRONG_TYPE;
  }
  lseg_end = FATSO_RDB_LSEG_START + lseg_count - 1;
  if (lseg_end >= FATSO_HYBRID_PART_START) {
    FreeMem(handler_data, handler_size);
    return ERROR_NO_FREE_STORE;
  }

  build_format_part_block(block, FATSO_HYBRID_PART_START, part_sectors,
                          rdb_name);
  dr = disk_write(0, block, 1, 1);
  if (dr != RES_OK) {
    FreeMem(handler_data, handler_size);
    return ERROR_SEEK_ERROR;
  }

  build_format_fshd_block(block);
  dr = disk_write(0, block, FATSO_RDB_FSHD_BLOCK, 1);
  if (dr != RES_OK) {
    FreeMem(handler_data, handler_size);
    return ERROR_SEEK_ERROR;
  }

  for (lseg_index = 0; lseg_index < lseg_count; lseg_index++) {
    ULONG block_no = FATSO_RDB_LSEG_START + lseg_index;
    ULONG offset = lseg_index * FATSO_RDB_LSEG_PAYLOAD;
    ULONG remain = handler_size - offset;
    ULONG chunk =
        remain > FATSO_RDB_LSEG_PAYLOAD ? FATSO_RDB_LSEG_PAYLOAD : remain;
    ULONG next =
        lseg_index + 1 < lseg_count ? block_no + 1 : FATSO_RDB_NULL_BLOCK;

    build_format_lseg_block(block, next, handler_data + offset, chunk);
    dr = disk_write(0, block, block_no, 1);
    if (dr != RES_OK) {
      FreeMem(handler_data, handler_size);
      return ERROR_SEEK_ERROR;
    }
  }
  FreeMem(handler_data, handler_size);

  build_format_rdb_block(block, total_sectors, lseg_end);
  build_format_mbr_entry(block + 446, mbr_type, FATSO_HYBRID_PART_START,
                         part_sectors);
  block[510] = 0x55;
  block[511] = 0xaa;
  dr = disk_write(0, block, 0, 1);
  if (dr != RES_OK) {
    return ERROR_SEEK_ERROR;
  }

  err = fatso_disk_sync(vol);
  if (err != 0) {
    return err;
  }

  vol->de_copy.de_LowCyl = FATSO_HYBRID_PART_START;
  vol->de_copy.de_HighCyl = total_sectors - 1;
  vol->first_block = FATSO_HYBRID_PART_START;
  vol->block_count = part_sectors;
  return 0;
}

static BYTE format_mode_from_dostype(ULONG dostype, BYTE existing_fs_type) {
  switch (dostype) {
  case FATSO_FORMAT_DOSTYPE_FAT:
    return FM_FAT | FM_FAT32 | FM_SFD;
  case FATSO_FORMAT_DOSTYPE_FAT32:
    return FM_FAT32 | FM_SFD;
  case FATSO_FORMAT_DOSTYPE_EXFAT:
    return FM_EXFAT | FM_SFD;
  default:
    break;
  }

  /* Normal AmigaDOS Format tools may pass only the mounted filesystem's usual
     DosType, or callers may pass zero.  In that case, preserve the currently
     mounted FAT family if the volume is readable, otherwise fall back to FatFs'
     FAT12/FAT16/FAT32 auto-selection. */
  switch (existing_fs_type) {
  case FS_FAT32:
    return FM_FAT32 | FM_SFD;
  case FS_EXFAT:
    return FM_EXFAT | FM_SFD;
  default:
    return FM_FAT | FM_FAT32 | FM_SFD;
  }
}

static const char *format_mode_name(BYTE fmt) {
  if (fmt & FM_EXFAT) {
    return "exFAT";
  }
  if (fmt & FM_FAT32) {
    return "FAT32";
  }
  if ((fmt & (FM_FAT | FM_FAT32)) == (FM_FAT | FM_FAT32)) {
    return "FAT12/FAT16/FAT32";
  }
  return "FAT12/FAT16";
}

static BYTE mounted_fs_type(struct FatsoVolume *vol) {
  return vol->fatfs.fs_type;
}

static const char *fs_type_name(BYTE fs_type) {
  switch (fs_type) {
  case FS_FAT12:
    return "FAT12";
  case FS_FAT16:
    return "FAT16";
  case FS_FAT32:
    return "FAT32";
  case FS_EXFAT:
    return "exFAT";
  default:
    return "unknown";
  }
}

static int copy_format_label(char *dst, ULONG dst_size, BSTR label) {
  const UBYTE *bstr;
  UBYTE len;

  if (dst_size == 0) {
    return 0;
  }
  dst[0] = '\0';

  if (label == 0) {
    copy_string(dst, "EMPTY", dst_size);
    return 1;
  }

  bstr = (const UBYTE *)BADDR(label);
  if (bstr == NULL) {
    return 0;
  }
  len = bstr[0];
  if (len >= dst_size) {
    return 0;
  }
  memcpy(dst, &bstr[1], len);
  dst[len] = '\0';
  return 1;
}

static void handle_format(struct FatsoVolume *vol, struct DosPacket *pkt) {
  char label[FF_MAX_LFN + 1];
  char fatfs_label[FF_MAX_LFN + 4];
  char converted_label[FF_MAX_LFN + 1];
  MKFS_PARM opt;
  FRESULT fres;
  LONG err;
  BYTE fmt;
  BYTE fs_type;
  BYTE *format_work;

  if (fatso_has_user_objects(vol)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  if (!copy_format_label(label, sizeof(label), (BSTR)pkt->dp_Arg1)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_COMPONENT_NAME);
    return;
  }
  err = fatso_ensure_mounted(vol);
  if (err != 0 && err != ERROR_NOT_A_DOS_DISK) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }
  if (vol->read_only) {
    ReplyPkt(pkt, DOSFALSE, ERROR_DISK_WRITE_PROTECTED);
    return;
  }

  fmt = format_mode_from_dostype((ULONG)pkt->dp_Arg2, mounted_fs_type(vol));
  if (!fatso_validate_volume_label(converted_label, sizeof(converted_label),
                                   label, (fmt & FM_EXFAT) != 0) ||
      strlen(converted_label) + 3 >= sizeof(fatfs_label)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_COMPONENT_NAME);
    return;
  }
  fatso_log("format label=%s dostype=%lx existing=%s mode=%s", label,
            pkt->dp_Arg2, fs_type_name(mounted_fs_type(vol)),
            format_mode_name(fmt));

  if (vol->mounted) {
    f_unmount(FATSO_FATFS_DRIVE);
    vol->mounted = FALSE;
  }

  err = promote_whole_disk_to_hybrid(vol, fmt);
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }

  memset(&opt, 0, sizeof(opt));
  opt.fmt = fmt;
  opt.n_fat = 2;
  opt.align = 1;
  opt.n_root = 512;
  opt.au_size = 0;
  format_work = AllocMem(FATSO_FORMAT_WORK_SIZE, MEMF_PUBLIC | MEMF_CLEAR);
  if (format_work == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
    return;
  }
  fres = f_mkfs(FATSO_FATFS_DRIVE, &opt, format_work, FATSO_FORMAT_WORK_SIZE);
  FreeMem(format_work, FATSO_FORMAT_WORK_SIZE);

  if (fres != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }

  memset(&vol->fatfs, 0, sizeof(vol->fatfs));
  fres = f_mount(&vol->fatfs, FATSO_FATFS_DRIVE, 1);
  if (fres != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }
  vol->mounted = TRUE;
  fs_type = mounted_fs_type(vol);

  strcpy(fatfs_label, FATSO_FATFS_DRIVE);
  strcat(fatfs_label, converted_label);
  fres = f_setlabel(fatfs_label);
  if (fres != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }

  err = fatso_disk_sync(vol);
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }

  err = fatso_set_volume_name(vol, label);
  if (err == 0) {
    err = register_volume_node(vol);
  }
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }

  vol->dirty = FALSE;
  DateStamp(&vol->root_date);
  vol->root_date_valid = TRUE;
  fatso_log("format ok fs=%s", fs_type_name(fs_type));
  ReplyPkt(pkt, DOSTRUE, 0);
}

static void handle_rename_disk(struct FatsoVolume *vol, struct DosPacket *pkt) {
#if FF_USE_LABEL
  char name[FF_MAX_LFN + 1];
  char label_path[FF_MAX_LFN + 4];
  char fatfs_name[FF_MAX_LFN + 1];
  FRESULT fres;
  LONG err;

  err = fatso_ensure_mounted(vol);
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }

  if (vol->read_only) {
    ReplyPkt(pkt, DOSFALSE, ERROR_DISK_WRITE_PROTECTED);
    return;
  }

  copy_bstr_to_c(name, sizeof(name), (BSTR)pkt->dp_Arg1);
  if (!fatso_amiga_to_fatfs(fatfs_name, sizeof(fatfs_name), name) ||
      strlen(fatfs_name) + 3 >= sizeof(label_path)) {
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_COMPONENT_NAME);
    return;
  }

  strcpy(label_path, FATSO_FATFS_DRIVE);
  strcat(label_path, fatfs_name);
  fres = f_setlabel(label_path);
  if (fres != FR_OK) {
    ReplyPkt(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }

  err = fatso_disk_sync(vol);
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }

  err = fatso_set_volume_name(vol, name);
  if (err == 0) {
    err = register_volume_node(vol);
  }
  if (err != 0) {
    ReplyPkt(pkt, DOSFALSE, err);
    return;
  }

  vol->dirty = TRUE;
  ReplyPkt(pkt, DOSTRUE, 0);
#else
  ReplyPkt(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
#endif
}

static BOOL is_valid_bptr(LONG value) {
  if (value <= 1024) {
    return FALSE;
  }

  return ((ULONG)value & 0xc0000000UL) == 0;
}

static struct FileSysEntry *find_filesys_entry(struct FileSysResource *fsr,
                                               ULONG dostype) {
  struct FileSysEntry *fse;

  if (fsr == NULL) {
    return NULL;
  }

  for (fse = (struct FileSysEntry *)fsr->fsr_FileSysEntries.lh_Head;
       fse != NULL && fse->fse_Node.ln_Succ != NULL;
       fse = (struct FileSysEntry *)fse->fse_Node.ln_Succ) {
    if (fse->fse_DosType == dostype) {
      return fse;
    }
  }
  return NULL;
}

static struct FileSysResource *ensure_filesys_resource(void) {
  struct FileSysResource *fsr;

  fsr = (struct FileSysResource *)OpenResource("FileSystem.resource");
  if (fsr != NULL) {
    return fsr;
  }

  fsr = AllocMem(sizeof(*fsr), MEMF_PUBLIC | MEMF_CLEAR);
  if (fsr == NULL) {
    return NULL;
  }

  fsr->fsr_Node.ln_Name = "FileSystem.resource";
  fsr->fsr_Creator = "fatso";
  fsr->fsr_FileSysEntries.lh_Head =
      (struct Node *)&fsr->fsr_FileSysEntries.lh_Tail;
  fsr->fsr_FileSysEntries.lh_Tail = NULL;
  fsr->fsr_FileSysEntries.lh_TailPred =
      (struct Node *)&fsr->fsr_FileSysEntries.lh_Head;
  AddResource((struct Node *)fsr);
  return fsr;
}

static void register_running_filesystem(struct DeviceNode *dn,
                                        struct FileSysStartupMsg *startup) {
  struct DosEnvec *de;
  struct FileSysResource *fsr;
  struct FileSysEntry *fse;
  char *name;
  ULONG dostype;

  if (dn == NULL || startup == NULL || dn->dn_SegList == 0 ||
      startup->fssm_Environ == 0) {
    return;
  }

  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de == NULL || TypeOfMem(de) == 0) {
    return;
  }
  dostype = de->de_DosType;

  Forbid();
  fsr = ensure_filesys_resource();
  if (fsr == NULL || find_filesys_entry(fsr, dostype) != NULL) {
    Permit();
    return;
  }

  fse = AllocMem(sizeof(*fse), MEMF_PUBLIC | MEMF_CLEAR);
  name = AllocMem(16, MEMF_PUBLIC | MEMF_CLEAR);
  if (fse == NULL || name == NULL) {
    if (fse != NULL) {
      FreeMem(fse, sizeof(*fse));
    }
    if (name != NULL) {
      FreeMem(name, 16);
    }
    Permit();
    return;
  }

  strcpy(name, "fatso");
  fse->fse_Node.ln_Name = name;
  fse->fse_DosType = dostype;
  fse->fse_Version = FATSO_FS_VERSION;
  fse->fse_PatchFlags = FATSO_FS_PATCHFLAGS;
  fse->fse_Type = dn->dn_Type;
  fse->fse_Task = 0;
  fse->fse_Lock = 0;
  fse->fse_Handler = dn->dn_Handler;
  fse->fse_StackSize = dn->dn_StackSize;
  fse->fse_Priority = dn->dn_Priority;
  fse->fse_Startup = 0;
  fse->fse_SegList = dn->dn_SegList;
  fse->fse_GlobalVec = (BPTR)-1;
  AddTail(&fsr->fsr_FileSysEntries, (struct Node *)fse);
  Permit();
}

static BOOL looks_like_startup(struct FileSysStartupMsg *startup) {
  struct DosEnvec *de;

  /* TypeOfMem() identifies the containing allocation, even for an odd
     address.  FileSysStartupMsg has longword fields, so reject such values
     before dereferencing them on a 68000. */
  if (startup == NULL || ((ULONG)startup & 1UL) != 0 ||
      TypeOfMem(startup) == 0) {
    return FALSE;
  }

  if (!is_valid_bptr(startup->fssm_Device) ||
      TypeOfMem(BADDR(startup->fssm_Device)) == 0) {
    return FALSE;
  }

  if (!is_valid_bptr(startup->fssm_Environ) ||
      TypeOfMem(BADDR(startup->fssm_Environ)) == 0) {
    return FALSE;
  }

  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de->de_TableSize < DE_NUMBUFFERS) {
    return FALSE;
  }

  return TRUE;
}

static struct DeviceNode *device_node_from_ptr(struct DeviceNode *dn) {
  struct FileSysStartupMsg *startup;

  /* A valid direct DeviceNode pointer must be word-aligned.  In particular,
     TypeOfMem() alone accepts odd BPTR-like packet values on Kickstart 2.0. */
  if (dn == NULL || ((ULONG)dn & 1UL) != 0 || TypeOfMem(dn) == 0 ||
      !is_valid_bptr(dn->dn_Startup)) {
    return NULL;
  }

  startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
  if (!looks_like_startup(startup)) {
    return NULL;
  }

  return dn;
}

static struct DeviceNode *device_node_from_arg(LONG arg) {
  struct DeviceNode *dn;

  if (is_valid_bptr(arg)) {
    dn = device_node_from_ptr((struct DeviceNode *)BADDR(arg));
    if (dn != NULL) {
      return dn;
    }
  }

  dn = device_node_from_ptr((struct DeviceNode *)arg);
  if (dn != NULL) {
    return dn;
  }

  return NULL;
}

static struct FileSysStartupMsg *startup_from_arg(LONG arg) {
  struct FileSysStartupMsg *startup;

  if (is_valid_bptr(arg)) {
    startup = (struct FileSysStartupMsg *)BADDR(arg);
    if (looks_like_startup(startup)) {
      return startup;
    }
  }

  startup = (struct FileSysStartupMsg *)arg;
  return looks_like_startup(startup) ? startup : NULL;
}

static BOOL same_bstr_text(BSTR a, BSTR b) {
  UBYTE *ap;
  UBYTE *bp;
  UBYTE alen;
  UBYTE blen;

  if (!is_valid_bptr(a) || !is_valid_bptr(b)) {
    return FALSE;
  }

  ap = (UBYTE *)BADDR(a);
  bp = (UBYTE *)BADDR(b);
  if (ap == NULL || bp == NULL || TypeOfMem(ap) == 0 || TypeOfMem(bp) == 0) {
    return FALSE;
  }

  alen = ap[0];
  blen = bp[0];
  return alen == blen && memcmp(ap + 1, bp + 1, alen) == 0;
}

static BOOL same_startup_envec(BPTR a, BPTR b) {
  struct DosEnvec *ade;
  struct DosEnvec *bde;

  if (!is_valid_bptr(a) || !is_valid_bptr(b)) {
    return FALSE;
  }

  ade = (struct DosEnvec *)BADDR(a);
  bde = (struct DosEnvec *)BADDR(b);
  if (ade == NULL || bde == NULL || TypeOfMem(ade) == 0 ||
      TypeOfMem(bde) == 0) {
    return FALSE;
  }

  return ade->de_TableSize == bde->de_TableSize &&
         ade->de_SizeBlock == bde->de_SizeBlock &&
         ade->de_SectorPerBlock == bde->de_SectorPerBlock &&
         ade->de_Surfaces == bde->de_Surfaces &&
         ade->de_BlocksPerTrack == bde->de_BlocksPerTrack &&
         ade->de_LowCyl == bde->de_LowCyl &&
         ade->de_HighCyl == bde->de_HighCyl &&
         ade->de_DosType == bde->de_DosType;
}

static BOOL same_startup_message(struct FileSysStartupMsg *a,
                                 struct FileSysStartupMsg *b) {
  if (!looks_like_startup(a) || !looks_like_startup(b)) {
    return FALSE;
  }

  return a == b ||
         (a->fssm_Unit == b->fssm_Unit && a->fssm_Flags == b->fssm_Flags &&
          same_bstr_text(a->fssm_Device, b->fssm_Device) &&
          same_startup_envec(a->fssm_Environ, b->fssm_Environ));
}

static struct DeviceNode *
device_node_from_startup(struct FileSysStartupMsg *startup) {
  struct DosList *dl;
  struct DeviceNode *found = NULL;

  if (!looks_like_startup(startup)) {
    return NULL;
  }

  dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (dl == NULL) {
    return NULL;
  }

  for (dl = NextDosEntry(dl, LDF_DEVICES); dl != NULL;
       dl = NextDosEntry(dl, LDF_DEVICES)) {
    struct DeviceNode *dn = (struct DeviceNode *)dl;
    if (dn->dn_Startup != 0) {
      struct FileSysStartupMsg *dn_startup =
          (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
      if (same_startup_message(dn_startup, startup)) {
        found = dn;
        break;
      }
    }
  }

  UnLockDosList(LDF_DEVICES | LDF_READ);
  return found;
}

static void handle_startup(struct FatsoVolume *vol, struct DosPacket *pkt) {
  struct FileSysStartupMsg *startup;
  LONG err;

  FATSO_DEBUG_BREAK(6);

  /* ACTION_STARTUP has fixed roles: Arg2 is the startup message and Arg3 is
     the DeviceNode. Classic systems have supplied those pointer values in
     both BPTR and direct forms, so tolerate representation differences only
     within their canonical slots. */
  startup = startup_from_arg(pkt->dp_Arg2);
  vol->device_node = device_node_from_arg(pkt->dp_Arg3);

  if (startup == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_DEVICE_NOT_MOUNTED);
    return;
  }

  {
    struct DeviceNode *real_device_node = device_node_from_startup(startup);
    if (real_device_node != NULL) {
      vol->device_node = real_device_node;
    }
  }

  err = fatso_mount(vol, startup);
  if (err == 0 && vol->device_node != NULL) {
    vol->device_node->dn_Task = vol->handler_port;
    register_running_filesystem(vol->device_node, startup);
  }

  if (err == 0) {
    LONG mount_err;

    FATSO_DEBUG_BREAK(7);
    mount_err = fatso_ensure_mounted(vol);
    FATSO_DEBUG_BREAK(8);
    if (mount_err == 0) {
      try_pending_volume_register(vol);
      ReplyPkt(pkt, DOSTRUE, 0);
    } else if (mount_err == ERROR_NO_DISK) {
      /* An empty removable drive is a valid startup state. Keep the handler
         attached so a later access can mount and publish inserted media. */
      ReplyPkt(pkt, DOSTRUE, 0);
    } else {
      ReplyPkt(pkt, DOSFALSE, mount_err);
    }
  } else {
    ReplyPkt(pkt, DOSFALSE, err);
  }
}

static void handle_set_presentation_name(struct FatsoVolume *vol,
                                         struct DosPacket *pkt) {
  const char *name = (const char *)pkt->dp_Arg3;
  ULONG length;
  LONG err;

  if (pkt->dp_Arg2 != FATSO_PRESENTATION_TOKEN ||
      pkt->dp_Arg1 != (LONG)vol->device_node || name == NULL ||
      ((ULONG)name & 1UL) != 0 || !vol->mounted || vol->volume_node == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }
  length = strlen(name);
  if (length == 0 || length >= 32) {
    ReplyPkt(pkt, DOSFALSE, ERROR_INVALID_COMPONENT_NAME);
    return;
  }

  /* This changes only the published Volume node. ACTION_RENAME_DISK remains
     the path that persists a user-requested FAT/exFAT label. */
  err = fatso_set_volume_name(vol, name);
  ReplyPkt(pkt, err == 0 ? DOSTRUE : DOSFALSE, err);
}

static void handle_detach_rdb_node(struct FatsoVolume *vol,
                                   struct DosPacket *pkt) {
  struct DeviceNode *dn = vol->device_node;
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;
  BOOL removed = FALSE;

  /* The token avoids interpreting an unrelated ACTION_USER packet as this
     private protocol. The expected node is compared as a value only. */
  if (pkt->dp_Arg2 != FATSO_DETACH_RDB_TOKEN || dn == NULL ||
      pkt->dp_Arg1 != (LONG)dn) {
    ReplyPkt(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }
  if (vol->device_node_detached) {
    ReplyPkt(pkt, DOSTRUE, 0);
    return;
  }
  if (!vol->mounted || vol->volume_node == NULL ||
      vol->device_name[0] == '\0') {
    ReplyPkt(pkt, DOSFALSE, ERROR_DEVICE_NOT_MOUNTED);
    return;
  }

  if (AttemptLockDosList(LDF_DEVICES | LDF_WRITE) == NULL) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  /* The node is retained by the RDB/Expansion owner even after removal; do
     not free or alter it. Verify it is still our live, RDB-imported node
     while the device list is write-locked before requesting its removal. */
  if (dn->dn_Task == vol->handler_port && dn->dn_SegList != 0 &&
      is_valid_bptr(dn->dn_Startup) &&
      looks_like_startup((struct FileSysStartupMsg *)BADDR(dn->dn_Startup))) {
    startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
    de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
    if (de->de_DosType == FATSO_RDB_DOSTYPE &&
        startup->fssm_Unit == vol->unit && startup->fssm_Flags == vol->flags) {
      removed = RemDosEntry((struct DosList *)dn);
    }
  }
  UnLockDosList(LDF_DEVICES | LDF_WRITE);

  if (!removed) {
    ReplyPkt(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }
  vol->device_node_detached = TRUE;
  ReplyPkt(pkt, DOSTRUE, 0);
}

static void handle_packet(struct FatsoVolume *vol, struct DosPacket *pkt,
                          BOOL *done, struct MsgPort *handler_port) {
  TRACE1("packet type=%ld", pkt->dp_Type);

  if (vol->inhibited && pkt->dp_Type != ACTION_INHIBIT &&
      pkt->dp_Type != ACTION_FORMAT && pkt->dp_Type != ACTION_DIE &&
      pkt->dp_Type != ACTION_STARTUP &&
      pkt->dp_Type != FATSO_ACTION_DETACH_RDB_NODE &&
      pkt->dp_Type != FATSO_ACTION_SET_PRESENTATION_NAME) {
    ReplyPkt(pkt, DOSFALSE, ERROR_DEVICE_NOT_MOUNTED);
    return;
  }
  if (!prepare_fresh_media_access(vol, pkt))
    return;

  switch (pkt->dp_Type) {
  case ACTION_STARTUP:
    FATSO_DEBUG_BREAK(5);
    if (vol->device_name[0] == '\0') {
      handle_startup(vol, pkt);
    } else {
      ReplyPkt(pkt, DOSTRUE, 0);
    }
    break;

  case ACTION_CURRENT_VOLUME:
    handle_current_volume(vol, pkt);
    break;

  case FATSO_ACTION_DETACH_RDB_NODE:
    handle_detach_rdb_node(vol, pkt);
    break;

  case FATSO_ACTION_SET_PRESENTATION_NAME:
    handle_set_presentation_name(vol, pkt);
    break;

  case ACTION_INHIBIT:
    handle_inhibit(vol, pkt);
    break;

  case ACTION_LOCATE_OBJECT:
    fatso_handle_locate_object(vol, pkt);
    break;

  case ACTION_FREE_LOCK:
    fatso_handle_free_lock(vol, pkt);
    break;

  case ACTION_COPY_DIR:
    fatso_handle_copy_dir(vol, pkt);
    break;

  case ACTION_PARENT:
    fatso_handle_parent(vol, pkt);
    break;

  case ACTION_SAME_LOCK:
    fatso_handle_same_lock(vol, pkt);
    break;

  case ACTION_EXAMINE_OBJECT:
    fatso_handle_examine_object(vol, pkt);
    break;

  case ACTION_EXAMINE_NEXT:
    fatso_handle_examine_next(vol, pkt);
    break;

  case ACTION_EXAMINE_ALL:
    fatso_handle_examine_all(vol, pkt);
    break;

  case ACTION_EXAMINE_ALL_END:
    fatso_log("wb exall_end arg1=%ld arg2=%ld arg3=%ld arg4=%ld arg5=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4,
              pkt->dp_Arg5);
    ReplyPkt(pkt, DOSTRUE, 0);
    break;

  case ACTION_FINDINPUT:
    fatso_handle_findinput(vol, pkt, handler_port);
    break;

  case ACTION_IS_FILESYSTEM:
    ReplyPkt(pkt, DOSTRUE, 0);
    break;

  case ACTION_READ:
    fatso_handle_read(vol, pkt);
    break;

  case ACTION_SEEK:
    fatso_handle_seek(vol, pkt);
    break;

  case ACTION_SET_FILE_SIZE:
    fatso_handle_set_file_size(vol, pkt);
    break;

  case ACTION_COPY_DIR_FH:
    fatso_handle_copy_dir_fh(vol, pkt);
    break;

  case ACTION_PARENT_FH:
    fatso_handle_parent_fh(vol, pkt);
    break;

  case ACTION_EXAMINE_FH:
    fatso_handle_examine_fh(vol, pkt);
    break;

  case ACTION_END:
    fatso_handle_end(vol, pkt);
    break;

  case ACTION_FINDOUTPUT:
    fatso_handle_findoutput(vol, pkt, handler_port);
    break;

  case ACTION_FH_FROM_LOCK:
    fatso_handle_fh_from_lock(vol, pkt, handler_port);
    break;

  case ACTION_FINDUPDATE:
    fatso_handle_findupdate(vol, pkt, handler_port);
    break;

  case ACTION_WRITE:
    fatso_handle_write(vol, pkt);
    break;

  case ACTION_CREATE_DIR:
    fatso_handle_create_dir(vol, pkt);
    break;

  case ACTION_DELETE_OBJECT:
    fatso_handle_delete_object(vol, pkt);
    break;

  case ACTION_RENAME_OBJECT:
    fatso_handle_rename_object(vol, pkt);
    break;

  case ACTION_RENAME_DISK:
    handle_rename_disk(vol, pkt);
    break;

  case ACTION_FORMAT:
    handle_format(vol, pkt);
    break;

  case ACTION_SET_DATE:
    fatso_handle_set_date(vol, pkt);
    break;

  case ACTION_SET_PROTECT:
    fatso_handle_set_protect(vol, pkt);
    break;

  case ACTION_MORE_CACHE:
    fatso_log("wb more_cache unsupported arg1=%ld arg2=%ld arg3=%ld arg4=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4);
    ReplyPkt(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;

  case ACTION_SERIALIZE_DISK: {
    LONG err = fatso_disk_sync(vol);
    if (err == 0 && vol->volume_node != NULL) {
      DateStamp(&vol->volume_node->dol_misc.dol_volume.dol_VolumeDate);
    }
    fatso_log("wb serialize_disk err=%ld", err);
    ReplyPkt(pkt, err == 0 ? DOSTRUE : DOSFALSE, err);
    break;
  }

  case ACTION_CHANGE_SIGNAL:
    fatso_log("wb change_signal arg1=%ld arg2=%ld arg3=%ld arg4=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4);
    ReplyPkt(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;

  case ACTION_SCREEN_MODE:
    fatso_log("wb screen_mode arg1=%ld arg2=%ld arg3=%ld arg4=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4);
    ReplyPkt(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;

  case ACTION_DISK_TYPE:
    /* Optional legacy packet. PFS3 and other established handlers leave it
       unsupported; Workbench 3.1 otherwise creates a redundant DEVICE:MSD
       presentation even when id_VolumeNode is correct. */
    ReplyPkt(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;

  case ACTION_DISK_CHANGE: {
    LONG err = reidentify_media(vol, FALSE);

    fatso_log("wb disk_change arg1=%ld arg2=%ld arg3=%ld arg4=%ld err=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4, err);
    ReplyPkt(pkt, err == 0 ? DOSTRUE : DOSFALSE, err);
    break;
  }

  case ACTION_ADD_NOTIFY: {
    struct NotifyRequest *nr = (struct NotifyRequest *)pkt->dp_Arg1;
    struct FatsoNotify *notify;

    if (nr == NULL) {
      fatso_log("wb add_notify null arg=%ld", pkt->dp_Arg1);
      ReplyPkt(pkt, DOSFALSE, ERROR_BAD_NUMBER);
      break;
    }

    fatso_log("wb add_notify name=%s flags=%lx port=%lx task=%lx sig=%ld",
              nr->nr_Name != NULL ? (const char *)nr->nr_Name : "(null)",
              nr->nr_Flags, (ULONG)nr->nr_stuff.nr_Msg.nr_Port,
              (ULONG)nr->nr_stuff.nr_Signal.nr_Task,
              (LONG)nr->nr_stuff.nr_Signal.nr_SignalNum);

    for (notify = vol->active_notifies; notify != NULL; notify = notify->next) {
      if (notify->request == nr) {
        ReplyPkt(pkt, DOSTRUE, 0);
        break;
      }
    }
    if (notify != NULL) {
      break;
    }

    notify = (struct FatsoNotify *)AllocVec(sizeof(*notify),
                                            MEMF_PUBLIC | MEMF_CLEAR);
    if (notify == NULL) {
      ReplyPkt(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
      break;
    }
    notify->request = nr;
    notify->next = vol->active_notifies;
    vol->active_notifies = notify;
    nr->nr_Flags |= NRF_MAGIC;
    nr->nr_Handler = vol->handler_port;
    if (nr->nr_Flags & NRF_NOTIFY_INITIAL) {
      send_notify(vol, nr);
    }
    ReplyPkt(pkt, DOSTRUE, 0);
    break;
  }

  case ACTION_REMOVE_NOTIFY: {
    struct NotifyRequest *nr = (struct NotifyRequest *)pkt->dp_Arg1;
    struct FatsoNotify **link;

    if (nr != NULL) {
      fatso_log("wb remove_notify name=%s flags=%lx msgcount=%ld",
                nr->nr_Name != NULL ? (const char *)nr->nr_Name : "(null)",
                nr->nr_Flags, nr->nr_MsgCount);
      for (link = &vol->active_notifies; *link != NULL; link = &(*link)->next) {
        if ((*link)->request == nr) {
          struct FatsoNotify *dead = *link;
          *link = dead->next;
          nr->nr_Flags &= ~NRF_MAGIC;
          nr->nr_Handler = NULL;
          FreeVec(dead);
          break;
        }
      }
    } else {
      fatso_log("wb remove_notify null arg=%ld", pkt->dp_Arg1);
    }
    ReplyPkt(pkt, DOSTRUE, 0);
    break;
  }

  case ACTION_INFO:
  case ACTION_DISK_INFO:
    handle_info(vol, pkt);
    break;

  case ACTION_FLUSH: {
    LONG err = fatso_sync_open_files(vol);
    if (err == 0)
      err = fatso_disk_sync(vol);
    fatso_log("wb flush err=%ld dirty=%ld write_error=%ld", err, vol->dirty,
              vol->write_error);
    ReplyPkt(pkt, err == 0 ? DOSTRUE : DOSFALSE, err);
    break;
  }

  case ACTION_DIE: {
    LONG err = fatso_unmount(vol);

    if (err != 0) {
      ReplyPkt(pkt, DOSFALSE, err);
      break;
    }
    remove_all_notifies(vol);
    ReplyPkt(pkt, DOSTRUE, 0);
    fatso_log_close();
    *done = TRUE;
    break;
  }

  default:
    fatso_log("wb unknown packet type=%ld arg1=%ld arg2=%ld arg3=%ld arg4=%ld "
              "arg5=%ld",
              pkt->dp_Type, pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3,
              pkt->dp_Arg4, pkt->dp_Arg5);
    ReplyPkt(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;
  }
}

/* Keep the context-taking handler loop as a separate LTO unit. Inlining it into
   main() specializes most packet handling around the stack object's address and
   grows the 68000 handler by roughly the full size of FatsoVolume. */
static int __attribute__((noinline)) run_handler(struct FatsoVolume *vol) {
  struct Process *proc;
  struct MsgPort *port;
  BOOL done = FALSE;

  FATSO_DEBUG_BREAK(1);
  DOSBase = (struct DosLibrary *)OpenLibrary(DOSNAME, 37);
  if (DOSBase == NULL) {
    return RETURN_FAIL;
  }

  FATSO_DEBUG_BREAK(2);
  if (!fatso_bind_task_volume(vol)) {
    CloseLibrary((struct Library *)DOSBase);
    return RETURN_FAIL;
  }

  FATSO_DEBUG_BREAK(3);
  proc = (struct Process *)FindTask(NULL);
  port = &proc->pr_MsgPort;
  vol->handler_port = port;

  while (!done) {
    struct Message *msg;
    ULONG signal_mask = 1UL << port->mp_SigBit;

    process_async_media_change(vol);
    signal_mask |= fatso_disk_change_signal_mask(vol);
    Wait(signal_mask);
    process_async_media_change(vol);
    while ((msg = GetMsg(port)) != NULL) {
      struct DosPacket *pkt = message_to_packet(msg);
      if (pkt != NULL) {
        FATSO_DEBUG_BREAK(4);
        handle_packet(vol, pkt, &done, port);
        if (!done) {
          try_pending_volume_register(vol);
          fatso_try_retired_volume_cleanup(vol);
          process_async_media_change(vol);
        }
      } else {
        handle_replied_notify_message(vol, msg);
      }
    }
  }

  fatso_unbind_task_volume();
  CloseLibrary((struct Library *)DOSBase);
  return RETURN_OK;
}

int main(void) {
  struct FatsoVolume volume;

  memset(&volume, 0, sizeof(volume));
  return run_handler(&volume);
}
