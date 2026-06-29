#include <proto/dos.h>
#include <proto/exec.h>
#include <string.h>

#include "fatso.h"
#include "trace.h"

struct DosLibrary *DOSBase;

#define FATSO_NOTIFY_MAGIC 0x4e4f5446UL /* NOTF */
#define FATSO_FORMAT_WORK_SIZE 8192

static BYTE format_work[FATSO_FORMAT_WORK_SIZE];

struct FatsoNotify {
  struct NotifyRequest *request;
  struct FatsoNotify *next;
};

static struct FatsoNotify *active_notifies = NULL;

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

void *fatso_packet_ptr(LONG arg) {
  APTR direct = (APTR)arg;

  if (arg == 0) {
    return NULL;
  }

  /* DOS packet structure arguments used by handlers are commonly BPTRs.
     Prefer BPTR decoding first: a BPTR value can also point to mapped memory
     by coincidence, and treating it as direct corrupts unrelated memory. */
  if (arg > 1024 && (((ULONG)arg & 0xc0000000UL) == 0)) {
    APTR baddr = BADDR(arg);
    if (TypeOfMem(baddr) != 0) {
      return baddr;
    }
  }

  if (TypeOfMem(direct) != 0) {
    return direct;
  }

  return NULL;
}

static struct DosPacket *message_to_packet(struct Message *msg) {
  if (msg == NULL) {
    return NULL;
  }

  return (struct DosPacket *)msg->mn_Node.ln_Name;
}

static BOOL notify_request_is_active(struct NotifyRequest *nr) {
  struct FatsoNotify *notify;

  for (notify = active_notifies; notify != NULL; notify = notify->next) {
    if (notify->request == nr) {
      return TRUE;
    }
  }
  return FALSE;
}

static BOOL handle_replied_notify_message(struct Message *msg) {
  struct NotifyMessage *nm;

  if (msg == NULL || msg->mn_Length != sizeof(struct NotifyMessage)) {
    return FALSE;
  }

  nm = (struct NotifyMessage *)msg;
  if (nm->nm_Class != NOTIFY_CLASS || nm->nm_Code != NOTIFY_CODE ||
      nm->nm_DoNotTouch != FATSO_NOTIFY_MAGIC) {
    return FALSE;
  }

  if (nm->nm_NReq != NULL && notify_request_is_active(nm->nm_NReq) &&
      nm->nm_NReq->nr_MsgCount > 0) {
    nm->nm_NReq->nr_MsgCount--;
  }
  FreeVec(nm);
  return TRUE;
}

static void send_notify(struct NotifyRequest *nr) {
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
    nm->nm_ExecMessage.mn_ReplyPort = g_fatso_volume.handler_port;
    nm->nm_Class = NOTIFY_CLASS;
    nm->nm_Code = NOTIFY_CODE;
    nm->nm_NReq = nr;
    nm->nm_DoNotTouch = FATSO_NOTIFY_MAGIC;
    nr->nr_MsgCount++;
    PutMsg(nr->nr_stuff.nr_Msg.nr_Port, &nm->nm_ExecMessage);
  }
}

void fatso_notify_change(const char *path) {
  struct FatsoNotify *notify;

  for (notify = active_notifies; notify != NULL; notify = notify->next) {
    fatso_log("wb notify change path=%s request=%s flags=%lx",
              path != NULL ? path : "(null)",
              notify->request != NULL && notify->request->nr_Name != NULL
                  ? notify->request->nr_Name
                  : "(null)",
              notify->request != NULL ? notify->request->nr_Flags : 0);
    send_notify(notify->request);
  }
}

static void remove_all_notifies(void) {
  struct FatsoNotify *notify;
  struct FatsoNotify *next;

  for (notify = active_notifies; notify != NULL; notify = next) {
    next = notify->next;
    if (notify->request != NULL) {
      notify->request->nr_Flags &= ~NRF_MAGIC;
      notify->request->nr_Handler = NULL;
    }
    FreeVec(notify);
  }
  active_notifies = NULL;
}

void fatso_reply_packet(struct DosPacket *pkt, LONG res1, LONG res2) {
  if (pkt == NULL) {
    return;
  }

  ReplyPkt(pkt, res1, res2);
}

LONG fatso_map_fresult(FRESULT result) {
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

static void unregister_volume_node(void) {
  BYTE removed = FALSE;
  BYTE busy = FALSE;

  if (!g_fatso_volume.volume_in_list || g_fatso_volume.volume_node == NULL) {
    g_fatso_volume.volume_in_list = FALSE;
    return;
  }

  if (AttemptLockDosList(LDF_VOLUMES | LDF_WRITE) != NULL) {
    if (RemDosEntry(g_fatso_volume.volume_node)) {
      g_fatso_volume.volume_in_list = FALSE;
      removed = TRUE;
    }
    UnLockDosList(LDF_VOLUMES | LDF_WRITE);
  } else {
    busy = TRUE;
  }

  if (!g_fatso_volume.volume_in_list && g_fatso_volume.volume_root_lock != 0) {
    fatso_free_public_lock(g_fatso_volume.volume_root_lock);
    g_fatso_volume.volume_root_lock = 0;
    if (g_fatso_volume.volume_node != NULL) {
      g_fatso_volume.volume_node->dol_Lock = 0;
    }
  }

  if (busy) {
    fatso_log("volume unregister skipped: dos list busy");
  }
}

static LONG register_volume_node(const char *name) {
  if (g_fatso_volume.volume_node == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  /* It is only safe to replace the volume node before it is public and while
     no locks point at it. This lets the helper test a non-conflicting volume
     name such as FATVOL without leaving stale fl_Volume pointers behind. */
  if (name != NULL && name[0] != '\0' && !g_fatso_volume.volume_in_list &&
      g_fatso_volume.volume_root_lock == 0 &&
      g_fatso_volume.volume_node->dol_misc.dol_volume.dol_LockList == 0) {
    LONG rename_err;
    rename_err = fatso_set_volume_name(name);
    if (rename_err != 0) {
      return rename_err;
    }
  }

  if (g_fatso_volume.volume_root_lock == 0) {
    g_fatso_volume.volume_root_lock = fatso_make_root_lock();
    if (g_fatso_volume.volume_root_lock == 0) {
      return ERROR_NO_FREE_STORE;
    }
  }

  g_fatso_volume.volume_node->dol_Task = g_fatso_volume.handler_port;
  /* Keep the internal root lock alive, but match FFS public volume nodes. */
  g_fatso_volume.volume_node->dol_Lock = 0;
  g_fatso_volume.volume_node->dol_misc.dol_volume.dol_LockList = 0;
  g_fatso_volume.volume_node->dol_misc.dol_volume.dol_DiskType = FATSO_DOSTYPE;
  DateStamp(&g_fatso_volume.volume_node->dol_misc.dol_volume.dol_VolumeDate);

  if (g_fatso_volume.volume_in_list) {
    g_fatso_volume.volume_register_pending = FALSE;
    return 0;
  }

  if (AttemptLockDosList(LDF_VOLUMES | LDF_WRITE) == NULL) {
    fatso_log("volume register failed: dos list busy");
    return ERROR_OBJECT_IN_USE;
  }

  if (!AddDosEntry(g_fatso_volume.volume_node)) {
    UnLockDosList(LDF_VOLUMES | LDF_WRITE);
    fatso_log("volume register AddDosEntry failed node=%ld",
              (LONG)g_fatso_volume.volume_node);
    return ERROR_OBJECT_EXISTS;
  }

  g_fatso_volume.volume_in_list = TRUE;
  g_fatso_volume.volume_register_pending = FALSE;
  UnLockDosList(LDF_VOLUMES | LDF_WRITE);
  return 0;
}

static void free_volume_node(void) {
  unregister_volume_node();

  if (g_fatso_volume.volume_node != NULL) {
    FreeDosEntry(g_fatso_volume.volume_node);
    g_fatso_volume.volume_node = NULL;
  }
  g_fatso_volume.volume_name = NULL;
  g_fatso_volume.volume_name_capacity = 0;
  g_fatso_volume.volume_root_lock = 0;
  g_fatso_volume.volume_in_list = FALSE;
  g_fatso_volume.volume_register_pending = FALSE;
}

static void set_volume_node_bstr_name(struct DosList *node, const char *name) {
  UBYTE *bstr;
  UBYTE len;

  if (node == NULL || node->dol_Name == 0) {
    return;
  }

  bstr = (UBYTE *)BADDR(node->dol_Name);
  if (bstr == NULL || TypeOfMem(bstr) == 0) {
    return;
  }

  len = (UBYTE)strlen(name);
  bstr[0] = len;
  memcpy(&bstr[1], name, len);
  bstr[len + 1] = '\0';
}

static const char *fallback_volume_name(void) {
  static char name[32];
  UBYTE *bstr;
  UBYTE len;

  if (g_fatso_volume.device_node != NULL &&
      g_fatso_volume.device_node->dn_Name != 0) {
    bstr = (UBYTE *)BADDR(g_fatso_volume.device_node->dn_Name);
    if (bstr != NULL && TypeOfMem(bstr) != 0) {
      len = bstr[0];
      if (len > 0) {
        if (len >= sizeof(name)) {
          len = sizeof(name) - 1;
        }
        memcpy(name, &bstr[1], len);
        name[len] = '\0';
        return name;
      }
    }
  }

  return "FAT0";
}

LONG fatso_set_volume_name(const char *name) {
  struct DosList *new_node;
  char allocation_name[32];
  ULONG len;
  ULONG capacity;

  if (name == NULL || name[0] == '\0') {
    name = fallback_volume_name();
  }

  len = strlen(name);
  if (len >= sizeof(allocation_name)) {
    return ERROR_INVALID_COMPONENT_NAME;
  }

  if (g_fatso_volume.volume_node != NULL &&
      len <= g_fatso_volume.volume_name_capacity) {
    /* Existing public volume: mutate only the BSTR name in place.  Keep the
       node pointer, volume date, lock fields, and lock bindings stable so an
       open Workbench window can continue to identify the same volume. */
    set_volume_node_bstr_name(g_fatso_volume.volume_node, name);
    g_fatso_volume.volume_name = NULL;
    return 0;
  }

  if (g_fatso_volume.volume_in_list) {
    unregister_volume_node();
    if (g_fatso_volume.volume_in_list) {
      return ERROR_OBJECT_IN_USE;
    }
  }

  capacity = len < 31 ? 31 : len;
  memset(allocation_name, 'X', capacity);
  allocation_name[capacity] = '\0';

  new_node = MakeDosEntry((STRPTR)allocation_name, DLT_VOLUME);
  if (new_node == NULL) {
    return ERROR_NO_FREE_STORE;
  }

  new_node->dol_Task = g_fatso_volume.handler_port;
  new_node->dol_misc.dol_volume.dol_DiskType = FATSO_DOSTYPE;
  DateStamp(&new_node->dol_misc.dol_volume.dol_VolumeDate);
  set_volume_node_bstr_name(new_node, name);

  if (g_fatso_volume.volume_node != NULL) {
    FreeDosEntry(g_fatso_volume.volume_node);
  }

  g_fatso_volume.volume_node = new_node;
  g_fatso_volume.volume_name_capacity = (UBYTE)capacity;
  g_fatso_volume.volume_name = NULL;
  fatso_rebind_volume_locks(g_fatso_volume.volume_node);
  return 0;
}

static LONG make_volume_node(void) { return fatso_set_volume_name(NULL); }

static void copy_bstr_to_c(char *dst, ULONG dst_size, BSTR bstr) {
  UBYTE *src;
  UBYTE len;

  if (dst_size == 0)
    return;
  dst[0] = '\0';
  if (bstr == 0)
    return;

  src = (UBYTE *)BADDR(bstr);
  if (src == NULL || TypeOfMem(src) == 0)
    return;

  len = src[0];
  if (len >= dst_size)
    len = dst_size - 1;
  memcpy(dst, &src[1], len);
  dst[len] = '\0';
}

LONG fatso_mount(struct FileSysStartupMsg *startup) {
  TRACE0("fatso_mount enter");
  struct MsgPort *handler_port = g_fatso_volume.handler_port;
  struct DeviceNode *device_node = g_fatso_volume.device_node;
  struct DosEnvec *de;

  free_volume_node();
  memset(&g_fatso_volume, 0, sizeof(g_fatso_volume));
  g_fatso_volume.handler_port = handler_port;
  g_fatso_volume.device_node = device_node;
  g_fatso_volume.status = STA_NOINIT;
  g_fatso_volume.mounted = FALSE;

  if (startup == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de == NULL || TypeOfMem(de) == 0) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  copy_bstr_to_c(g_fatso_volume.device_name, sizeof(g_fatso_volume.device_name),
                 startup->fssm_Device);
  if (g_fatso_volume.device_name[0] == '\0') {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  if (make_volume_node() != 0) {
    return ERROR_NO_FREE_STORE;
  }

  memcpy(&g_fatso_volume.de_copy, de, sizeof(g_fatso_volume.de_copy));
  g_fatso_volume.de = &g_fatso_volume.de_copy;
  g_fatso_volume.unit = startup->fssm_Unit;
  g_fatso_volume.flags = startup->fssm_Flags;
  TRACE3("startup copied device=%s unit=%ld flags=%ld",
         g_fatso_volume.device_name, g_fatso_volume.unit, g_fatso_volume.flags);

  return 0;
}

LONG fatso_ensure_mounted(void) {
  FRESULT fres;
  LONG err;

#ifdef FATSO_DIAG_NO_FATFS
  return ERROR_NOT_A_DOS_DISK;
#endif

  TRACE0("ensure_mounted enter");
  if (g_fatso_volume.io == NULL) {
    TRACE0("opening disk");
    err = fatso_disk_open();
    if (err != 0) {
      TRACE1("disk open failed err=%ld", err);

      return err;
    }
    TRACE0("disk opened");
  }

  if (g_fatso_volume.mounted) {
    return 0;
  }

  TRACE0("f_mount begin");
  fres = f_mount(&g_fatso_volume.fatfs, FATSO_FATFS_DRIVE, 1);
  TRACE1("f_mount result=%ld", fres);
  if (fres != FR_OK) {
    return fatso_map_fresult(fres);
  }

  g_fatso_volume.mounted = TRUE;
#if FF_USE_LABEL
  {
    char label[FF_MAX_LFN + 1];
    DWORD serial;
    label[0] = '\0';
    if (f_getlabel(FATSO_FATFS_DRIVE, label, &serial) == FR_OK &&
        label[0] != '\0') {
      char amiga_label[FF_MAX_LFN + 1];
      fatso_fatfs_to_amiga(amiga_label, sizeof(amiga_label), label);
      fatso_set_volume_name(amiga_label);
    }
  }
#endif
  g_fatso_volume.volume_register_pending = TRUE;
  return 0;
}

static void try_pending_volume_register(void) {
  LONG err;

  if (!g_fatso_volume.volume_register_pending ||
      g_fatso_volume.volume_in_list || !g_fatso_volume.mounted ||
      g_fatso_volume.volume_node == NULL) {
    return;
  }

  err = register_volume_node(NULL);
  if (err == ERROR_OBJECT_IN_USE) {
    return;
  }

  g_fatso_volume.volume_register_pending = FALSE;
}

void fatso_unmount(void) {
  fatso_close_all_objects();
  if (g_fatso_volume.mounted) {
    f_unmount(FATSO_FATFS_DRIVE);
    g_fatso_volume.mounted = FALSE;
  }
  fatso_disk_close();
  free_volume_node();
}

static void handle_inhibit(struct DosPacket *pkt) {
  BOOL inhibit = pkt->dp_Arg1 != 0;

  if (inhibit) {
    if (fatso_has_user_objects()) {
      fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
      return;
    }
    g_fatso_volume.inhibited = TRUE;
    fatso_reply_packet(pkt, DOSTRUE, 0);
    return;
  }

  g_fatso_volume.inhibited = FALSE;
  /* After an inhibit period, external code may have changed the media.  Drop
     FatFs' cached view so the next operation remounts cleanly. */
  if (g_fatso_volume.mounted) {
    f_unmount(FATSO_FATFS_DRIVE);
    g_fatso_volume.mounted = FALSE;
  }
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

static void handle_current_volume(struct DosPacket *pkt) {
  if (fatso_ensure_mounted() == 0) {
    try_pending_volume_register();
  }

  if (g_fatso_volume.volume_node != NULL) {
    fatso_reply_packet(pkt, MKBADDR(g_fatso_volume.volume_node), 0);
  } else {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_DEVICE_NOT_MOUNTED);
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

static void handle_info(struct DosPacket *pkt) {
  LONG info_arg = pkt->dp_Type == ACTION_INFO ? pkt->dp_Arg2 : pkt->dp_Arg1;
  struct InfoData *info = (struct InfoData *)fatso_packet_ptr(info_arg);
  DWORD free_clusters;
  FATFS *fs;

  if (info == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_NUMBER);
    return;
  }

  memset(info, 0, sizeof(*info));
  info->id_UnitNumber = g_fatso_volume.unit;
  info->id_DiskState =
      g_fatso_volume.read_only ? ID_WRITE_PROTECTED : ID_VALIDATED;
  info->id_NumBlocks = clamp_ulong_to_dos_long(g_fatso_volume.block_count);
  if (g_fatso_volume.mounted &&
      f_getfree(FATSO_FATFS_DRIVE, &free_clusters, &fs) == FR_OK &&
      fs != NULL) {
    ULONG free_blocks = saturated_mul_ulong(free_clusters, fs->csize);
    ULONG used_blocks = free_blocks < g_fatso_volume.block_count
                            ? g_fatso_volume.block_count - free_blocks
                            : 0;
    info->id_NumBlocksUsed = clamp_ulong_to_dos_long(used_blocks);
  }
  info->id_BytesPerBlock = (LONG)g_fatso_volume.block_size;
  info->id_DiskType = FATSO_DOSTYPE;
  info->id_InUse = DOSTRUE;
  if (g_fatso_volume.volume_in_list && g_fatso_volume.volume_node != NULL) {
    info->id_VolumeNode = MKBADDR(g_fatso_volume.volume_node);
  }

  fatso_log(
      "wb info type=%ld blocks=%ld used=%ld bsize=%ld vnode=%lx state=%ld",
      pkt->dp_Type, info->id_NumBlocks, info->id_NumBlocksUsed,
      info->id_BytesPerBlock, info->id_VolumeNode, info->id_DiskState);
  fatso_reply_packet(pkt, DOSTRUE, 0);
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

static BYTE mounted_fs_type(void) { return g_fatso_volume.fatfs.fs_type; }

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

static int copy_format_label(char *dst, ULONG dst_size, LONG arg) {
  UBYTE *bstr;
  UBYTE len;
  const char *direct;

  if (dst_size == 0) {
    return 0;
  }
  dst[0] = '\0';

  if (arg == 0) {
    copy_string(dst, "EMPTY", dst_size);
    return 1;
  }

  if (arg > 1024 && (((ULONG)arg & 0xc0000000UL) == 0)) {
    bstr = (UBYTE *)BADDR((BSTR)arg);
    if (bstr != NULL && TypeOfMem(bstr) != 0) {
      len = bstr[0];
      if (len >= dst_size) {
        len = dst_size - 1;
      }
      memcpy(dst, &bstr[1], len);
      dst[len] = '\0';
      return 1;
    }
  }

  direct = (const char *)arg;
  if (direct != NULL && TypeOfMem((APTR)direct) != 0) {
    copy_string(dst, direct, dst_size);
    return 1;
  }

  return 0;
}

static void handle_format(struct DosPacket *pkt) {
  char label[FF_MAX_LFN + 1];
  char fatfs_label[FF_MAX_LFN + 4];
  char converted_label[FF_MAX_LFN + 1];
  MKFS_PARM opt;
  FRESULT fres;
  LONG err;
  BYTE fmt;
  BYTE fs_type;

  if (fatso_has_user_objects()) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_OBJECT_IN_USE);
    return;
  }

  if (!copy_format_label(label, sizeof(label), pkt->dp_Arg1)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_INVALID_COMPONENT_NAME);
    return;
  }
  if (!fatso_amiga_to_fatfs(converted_label, sizeof(converted_label), label) ||
      strlen(converted_label) + 3 >= sizeof(fatfs_label)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_INVALID_COMPONENT_NAME);
    return;
  }

  err = fatso_ensure_mounted();
  if (err != 0 && err != ERROR_NOT_A_DOS_DISK) {
    fatso_reply_packet(pkt, DOSFALSE, err);
    return;
  }
  if (g_fatso_volume.read_only) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_DISK_WRITE_PROTECTED);
    return;
  }

  fmt = format_mode_from_dostype((ULONG)pkt->dp_Arg2, mounted_fs_type());
  fatso_log("format label=%s dostype=%lx existing=%s mode=%s", label,
            pkt->dp_Arg2, fs_type_name(mounted_fs_type()),
            format_mode_name(fmt));

  if (g_fatso_volume.mounted) {
    f_unmount(FATSO_FATFS_DRIVE);
    g_fatso_volume.mounted = FALSE;
  }

  memset(&opt, 0, sizeof(opt));
  opt.fmt = fmt;
  opt.n_fat = 2;
  opt.align = 1;
  opt.n_root = 512;
  opt.au_size = 0;
  memset(format_work, 0, sizeof(format_work));

  fres = f_mkfs(FATSO_FATFS_DRIVE, &opt, format_work, sizeof(format_work));
  if (fres != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }

  memset(&g_fatso_volume.fatfs, 0, sizeof(g_fatso_volume.fatfs));
  fres = f_mount(&g_fatso_volume.fatfs, FATSO_FATFS_DRIVE, 1);
  if (fres != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }
  g_fatso_volume.mounted = TRUE;
  fs_type = mounted_fs_type();

  strcpy(fatfs_label, FATSO_FATFS_DRIVE);
  strcat(fatfs_label, converted_label);
  fres = f_setlabel(fatfs_label);
  if (fres != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }

  err = fatso_disk_sync();
  if (err != 0) {
    fatso_reply_packet(pkt, DOSFALSE, err);
    return;
  }

  err = fatso_set_volume_name(label);
  if (err == 0) {
    err = register_volume_node(NULL);
  }
  if (err != 0) {
    fatso_reply_packet(pkt, DOSFALSE, err);
    return;
  }

  g_fatso_volume.dirty = FALSE;
  DateStamp(&g_fatso_volume.root_date);
  g_fatso_volume.root_date_valid = TRUE;
  fatso_log("format ok fs=%s", fs_type_name(fs_type));
  fatso_reply_packet(pkt, DOSTRUE, 0);
}

static void handle_rename_disk(struct DosPacket *pkt) {
#if FF_USE_LABEL
  char name[FF_MAX_LFN + 1];
  char label_path[FF_MAX_LFN + 4];
  char fatfs_name[FF_MAX_LFN + 1];
  FRESULT fres;
  LONG err;

  err = fatso_ensure_mounted();
  if (err != 0) {
    fatso_reply_packet(pkt, DOSFALSE, err);
    return;
  }

  if (g_fatso_volume.read_only) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_DISK_WRITE_PROTECTED);
    return;
  }

  copy_bstr_to_c(name, sizeof(name), (BSTR)pkt->dp_Arg1);
  if (!fatso_amiga_to_fatfs(fatfs_name, sizeof(fatfs_name), name) ||
      strlen(fatfs_name) + 3 >= sizeof(label_path)) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_INVALID_COMPONENT_NAME);
    return;
  }

  strcpy(label_path, FATSO_FATFS_DRIVE);
  strcat(label_path, fatfs_name);
  fres = f_setlabel(label_path);
  if (fres != FR_OK) {
    fatso_reply_packet(pkt, DOSFALSE, fatso_map_fresult(fres));
    return;
  }

  err = fatso_disk_sync();
  if (err != 0) {
    fatso_reply_packet(pkt, DOSFALSE, err);
    return;
  }

  err = fatso_set_volume_name(name);
  if (err == 0) {
    err = register_volume_node(NULL);
  }
  if (err != 0) {
    fatso_reply_packet(pkt, DOSFALSE, err);
    return;
  }

  g_fatso_volume.dirty = TRUE;
  fatso_reply_packet(pkt, DOSTRUE, 0);
#else
  fatso_reply_packet(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
#endif
}

static BOOL is_valid_bptr(LONG value) {
  if (value <= 1024) {
    return FALSE;
  }

  return ((ULONG)value & 0xc0000000UL) == 0;
}

static BOOL looks_like_startup(struct FileSysStartupMsg *startup) {
  struct DosEnvec *de;

  if (startup == NULL || TypeOfMem(startup) == 0) {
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

static struct DeviceNode *device_node_from_arg(LONG arg) {
  struct DeviceNode *dn;
  struct FileSysStartupMsg *startup;

  if (!is_valid_bptr(arg)) {
    return NULL;
  }

  dn = (struct DeviceNode *)BADDR(arg);
  if (dn == NULL || TypeOfMem(dn) == 0 || !is_valid_bptr(dn->dn_Startup)) {
    return NULL;
  }

  startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
  if (!looks_like_startup(startup)) {
    return NULL;
  }

  return dn;
}

static struct FileSysStartupMsg *startup_from_arg(LONG arg) {
  struct FileSysStartupMsg *startup;
  struct DeviceNode *dn;

  if (!is_valid_bptr(arg)) {
    return NULL;
  }

  startup = (struct FileSysStartupMsg *)BADDR(arg);
  if (looks_like_startup(startup)) {
    return startup;
  }

  dn = device_node_from_arg(arg);
  if (dn != NULL) {
    startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
    if (looks_like_startup(startup)) {
      return startup;
    }
  }

  return NULL;
}

static void handle_startup(struct DosPacket *pkt) {
  struct FileSysStartupMsg *startup;
  LONG err;

  g_fatso_volume.device_node = device_node_from_arg(pkt->dp_Arg1);
  if (g_fatso_volume.device_node == NULL) {
    g_fatso_volume.device_node = device_node_from_arg(pkt->dp_Arg2);
  }
  if (g_fatso_volume.device_node == NULL) {
    g_fatso_volume.device_node = device_node_from_arg(pkt->dp_Arg3);
  }

  startup = startup_from_arg(pkt->dp_Arg2);
  if (startup == NULL) {
    startup = startup_from_arg(pkt->dp_Arg1);
  }
  if (startup == NULL) {
    startup = startup_from_arg(pkt->dp_Arg3);
  }

  if (startup == NULL) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_DEVICE_NOT_MOUNTED);
    return;
  }

  err = fatso_mount(startup);
  if (err == 0 && g_fatso_volume.device_node != NULL) {
    g_fatso_volume.device_node->dn_Task = g_fatso_volume.handler_port;
  }

  if (err == 0) {
    LONG mount_err = fatso_ensure_mounted();
    if (mount_err == 0) {
      try_pending_volume_register();
    }
    fatso_reply_packet(pkt, DOSTRUE, 0);
  } else {
    fatso_reply_packet(pkt, DOSFALSE, err);
  }
}

static void handle_packet(struct DosPacket *pkt, BOOL *done,
                          struct MsgPort *handler_port) {
  TRACE1("packet type=%ld", pkt->dp_Type);

  if (g_fatso_volume.inhibited && pkt->dp_Type != ACTION_INHIBIT &&
      pkt->dp_Type != ACTION_FORMAT && pkt->dp_Type != ACTION_DIE &&
      pkt->dp_Type != ACTION_STARTUP) {
    fatso_reply_packet(pkt, DOSFALSE, ERROR_DEVICE_NOT_MOUNTED);
    return;
  }

  switch (pkt->dp_Type) {
  case ACTION_STARTUP:
    if (g_fatso_volume.device_name[0] == '\0') {
      handle_startup(pkt);
    } else {
      fatso_reply_packet(pkt, DOSTRUE, 0);
    }
    break;

  case ACTION_CURRENT_VOLUME:
    handle_current_volume(pkt);
    break;

  case ACTION_INHIBIT:
    handle_inhibit(pkt);
    break;

  case ACTION_LOCATE_OBJECT:
    fatso_handle_locate_object(pkt);
    break;

  case ACTION_FREE_LOCK:
    fatso_handle_free_lock(pkt);
    break;

  case ACTION_COPY_DIR:
    fatso_handle_copy_dir(pkt);
    break;

  case ACTION_PARENT:
    fatso_handle_parent(pkt);
    break;

  case ACTION_SAME_LOCK:
    fatso_handle_same_lock(pkt);
    break;

  case ACTION_EXAMINE_OBJECT:
    fatso_handle_examine_object(pkt);
    break;

  case ACTION_EXAMINE_NEXT:
    fatso_handle_examine_next(pkt);
    break;

  case ACTION_EXAMINE_ALL:
    fatso_handle_examine_all(pkt);
    break;

  case ACTION_EXAMINE_ALL_END:
    fatso_log("wb exall_end arg1=%ld arg2=%ld arg3=%ld arg4=%ld arg5=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4,
              pkt->dp_Arg5);
    fatso_reply_packet(pkt, DOSTRUE, 0);
    break;

  case ACTION_FINDINPUT:
    fatso_handle_findinput(pkt, handler_port);
    break;

  case ACTION_IS_FILESYSTEM:
    fatso_reply_packet(pkt, DOSTRUE, 0);
    break;

  case ACTION_READ:
    fatso_handle_read(pkt);
    break;

  case ACTION_SEEK:
    fatso_handle_seek(pkt);
    break;

  case ACTION_SET_FILE_SIZE:
    fatso_handle_set_file_size(pkt);
    break;

  case ACTION_COPY_DIR_FH:
    fatso_handle_copy_dir_fh(pkt);
    break;

  case ACTION_PARENT_FH:
    fatso_handle_parent_fh(pkt);
    break;

  case ACTION_EXAMINE_FH:
    fatso_handle_examine_fh(pkt);
    break;

  case ACTION_END:
    fatso_handle_end(pkt);
    break;

  case ACTION_FINDOUTPUT:
    fatso_handle_findoutput(pkt, handler_port);
    break;

  case ACTION_FH_FROM_LOCK:
    fatso_handle_fh_from_lock(pkt, handler_port);
    break;

  case ACTION_FINDUPDATE:
    fatso_handle_findupdate(pkt, handler_port);
    break;

  case ACTION_WRITE:
    fatso_handle_write(pkt);
    break;

  case ACTION_CREATE_DIR:
    fatso_handle_create_dir(pkt);
    break;

  case ACTION_DELETE_OBJECT:
    fatso_handle_delete_object(pkt);
    break;

  case ACTION_RENAME_OBJECT:
    fatso_handle_rename_object(pkt);
    break;

  case ACTION_RENAME_DISK:
    handle_rename_disk(pkt);
    break;

  case ACTION_FORMAT:
    handle_format(pkt);
    break;

  case ACTION_SET_DATE:
    fatso_handle_set_date(pkt);
    break;

  case ACTION_SET_PROTECT:
    fatso_handle_set_protect(pkt);
    break;

  case ACTION_MORE_CACHE:
    fatso_log("wb more_cache unsupported arg1=%ld arg2=%ld arg3=%ld arg4=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;

  case ACTION_SERIALIZE_DISK: {
    LONG err = fatso_disk_sync();
    if (err == 0 && g_fatso_volume.volume_node != NULL) {
      DateStamp(
          &g_fatso_volume.volume_node->dol_misc.dol_volume.dol_VolumeDate);
    }
    fatso_log("wb serialize_disk err=%ld", err);
    fatso_reply_packet(pkt, err == 0 ? DOSTRUE : DOSFALSE, err);
    break;
  }

  case ACTION_CHANGE_SIGNAL:
    fatso_log("wb change_signal arg1=%ld arg2=%ld arg3=%ld arg4=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;

  case ACTION_SCREEN_MODE:
    fatso_log("wb screen_mode arg1=%ld arg2=%ld arg3=%ld arg4=%ld",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;

  case ACTION_DISK_TYPE:
    fatso_reply_packet(pkt, FATSO_DOSTYPE, 0);
    break;

  case ACTION_DISK_CHANGE:
    /* This packet is used by DOS/Workbench disk-change handling.  Until we
       track removable-media change counters, report no change for the current
       mounted media; claiming a change here can make Workbench discard/close
       open volume windows after ordinary file operations. */
    fatso_log("wb disk_change arg1=%ld arg2=%ld arg3=%ld arg4=%ld -> nochange",
              pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3, pkt->dp_Arg4);
    fatso_reply_packet(pkt, DOSFALSE, 0);
    break;

  case ACTION_ADD_NOTIFY: {
    struct NotifyRequest *nr =
        (struct NotifyRequest *)fatso_packet_ptr(pkt->dp_Arg1);
    struct FatsoNotify *notify;

    if (nr == NULL) {
      fatso_log("wb add_notify null arg=%ld", pkt->dp_Arg1);
      fatso_reply_packet(pkt, DOSFALSE, ERROR_BAD_NUMBER);
      break;
    }

    fatso_log("wb add_notify name=%s flags=%lx port=%lx task=%lx sig=%ld",
              nr->nr_Name != NULL ? nr->nr_Name : "(null)", nr->nr_Flags,
              (ULONG)nr->nr_stuff.nr_Msg.nr_Port,
              (ULONG)nr->nr_stuff.nr_Signal.nr_Task,
              (LONG)nr->nr_stuff.nr_Signal.nr_SignalNum);

    for (notify = active_notifies; notify != NULL; notify = notify->next) {
      if (notify->request == nr) {
        fatso_reply_packet(pkt, DOSTRUE, 0);
        break;
      }
    }
    if (notify != NULL) {
      break;
    }

    notify = (struct FatsoNotify *)AllocVec(sizeof(*notify),
                                            MEMF_PUBLIC | MEMF_CLEAR);
    if (notify == NULL) {
      fatso_reply_packet(pkt, DOSFALSE, ERROR_NO_FREE_STORE);
      break;
    }
    notify->request = nr;
    notify->next = active_notifies;
    active_notifies = notify;
    nr->nr_Flags |= NRF_MAGIC;
    nr->nr_Handler = g_fatso_volume.handler_port;
    if (nr->nr_Flags & NRF_NOTIFY_INITIAL) {
      send_notify(nr);
    }
    fatso_reply_packet(pkt, DOSTRUE, 0);
    break;
  }

  case ACTION_REMOVE_NOTIFY: {
    struct NotifyRequest *nr =
        (struct NotifyRequest *)fatso_packet_ptr(pkt->dp_Arg1);
    struct FatsoNotify **link;

    if (nr != NULL) {
      fatso_log("wb remove_notify name=%s flags=%lx msgcount=%ld",
                nr->nr_Name != NULL ? nr->nr_Name : "(null)", nr->nr_Flags,
                nr->nr_MsgCount);
      for (link = &active_notifies; *link != NULL; link = &(*link)->next) {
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
    fatso_reply_packet(pkt, DOSTRUE, 0);
    break;
  }

  case ACTION_INFO:
  case ACTION_DISK_INFO:
    handle_info(pkt);
    break;

  case ACTION_FLUSH: {
    LONG err = fatso_disk_sync();
    fatso_log("wb flush err=%ld dirty=%ld write_error=%ld", err,
              g_fatso_volume.dirty, g_fatso_volume.write_error);
    fatso_reply_packet(pkt, err == 0 ? DOSTRUE : DOSFALSE, err);
    break;
  }

  case ACTION_DIE:
    remove_all_notifies();
    fatso_unmount();
    fatso_reply_packet(pkt, DOSTRUE, 0);
    fatso_log_close();
    *done = TRUE;
    break;

  default:
    fatso_log("wb unknown packet type=%ld arg1=%ld arg2=%ld arg3=%ld arg4=%ld "
              "arg5=%ld",
              pkt->dp_Type, pkt->dp_Arg1, pkt->dp_Arg2, pkt->dp_Arg3,
              pkt->dp_Arg4, pkt->dp_Arg5);
    fatso_reply_packet(pkt, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
    break;
  }
}

int main(void) {
  struct Process *proc;
  struct MsgPort *port;
  BOOL done = FALSE;

  DOSBase = (struct DosLibrary *)OpenLibrary(DOSNAME, 37);
  if (DOSBase == NULL) {
    return RETURN_FAIL;
  }

  proc = (struct Process *)FindTask(NULL);
  port = &proc->pr_MsgPort;
  g_fatso_volume.handler_port = port;

  while (!done) {
    struct Message *msg;

    WaitPort(port);
    while ((msg = GetMsg(port)) != NULL) {
      struct DosPacket *pkt = message_to_packet(msg);
      if (pkt != NULL) {
        handle_packet(pkt, &done, port);
        if (!done) {
          try_pending_volume_register();
        }
      } else {
        handle_replied_notify_message(msg);
      }
    }
  }

  CloseLibrary((struct Library *)DOSBase);
  return RETURN_OK;
}
