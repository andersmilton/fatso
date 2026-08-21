/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#ifndef FATSO_H
#define FATSO_H

#include <stddef.h>

#include <exec/types.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <dos/notify.h>

/* FatFs defines BYTE as unsigned char and WORD as uint16_t, but AmigaOS
   exec/types.h already defines BYTE as signed and WORD as signed 16-bit.
   Keep both APIs available without typedef redeclaration warnings by importing
   FatFs' BYTE/WORD under private names. */
#define BYTE FF_BYTE
#define WORD FF_WORD
#include "ff.h"
#include "fatso_ff_state.h"
#include "diskio.h"
#include "fatso_ff_diskio.h"
#undef WORD
#undef BYTE

#define FATSO_DOSTYPE ID_MSDOS_DISK /* 'MSD\0' */
#define FATSO_RDB_DOSTYPE 0x4654534fUL /* 'FTSO' */
#define FATSO_FS_VERSION 0x00010000UL
#define FATSO_FS_PATCHFLAGS                                                    \
  0x000001b0UL /* StackSize + Priority + SegList + GlobalVec */
#define FATSO_INFO_DOSTYPE ID_INTER_FFS_DISK /* 'DOS\3' */
#define FATSO_FORMAT_DOSTYPE_FAT 0x46415420UL     /* 'FAT ' */
#define FATSO_FORMAT_DOSTYPE_FAT1216 0x46313236UL /* 'F126' */
#define FATSO_FORMAT_DOSTYPE_FAT32 0x46413332UL   /* 'FA32' */
#define FATSO_FORMAT_DOSTYPE_EXFAT 0x45584641UL   /* 'EXFA' */
#define FATSO_MAX_PATH 512

/* Private DOS actions exchanged by Fatso's mount and diagnostic tools with a
   FATSO handler. Queries are read-only, versioned, and size-negotiated. */
#ifndef ACTION_USER
#define ACTION_USER 2000
#endif
#define FATSO_ACTION_DETACH_RDB_NODE (ACTION_USER + 1)
#define FATSO_ACTION_SET_PRESENTATION_NAME (ACTION_USER + 2)
#define FATSO_ACTION_QUERY_HANDLER (ACTION_USER + 3)
#define FATSO_ACTION_QUERY_IO_STATUS (ACTION_USER + 4)
#define FATSO_DETACH_RDB_TOKEN 0x4654444eUL /* 'FTDN' */
#define FATSO_PRESENTATION_TOKEN 0x4654504eUL /* 'FTPN' */
#define FATSO_QUERY_TOKEN 0x46545159UL /* 'FTQY' */
#define FATSO_QUERY_RESULT 0x4654534fUL /* 'FTSO' */
#define FATSO_IO_STATUS_TOKEN 0x4654494fUL /* 'FTIO' */
#define FATSO_IO_STATUS_MAGIC 0x46545349UL /* 'FTSI' */
#define FATSO_IO_STATUS_VERSION 4
#define FATSO_IO_STATUS_V1_SIZE 36UL
#define FATSO_IO_STATUS_V2_SIZE 84UL
#define FATSO_IO_STATUS_V3_SIZE 120UL
#define FATSO_IO_STATUS_V4_SIZE 128UL

/* Optional DosEnvec Control policies for legacy removable drivers. */
#define FATSO_CONTROL_LEGACY_REMOVABLE 0x46544c52UL /* 'FTLR' */
#define FATSO_CONTROL_STRICT_REMOVABLE 0x46545354UL /* 'FTST' */
#define FATSO_CONTROL_ALLOW_HYBRID 0x46544859UL    /* 'FTHY' */

#define FATSO_LEGACY_REMOVABLE_NONE 0
#define FATSO_LEGACY_REMOVABLE_AUTOMATIC 1
#define FATSO_LEGACY_REMOVABLE_EXPLICIT 2

#define FATSO_CAP_UNKNOWN 0
#define FATSO_CAP_SUPPORTED 1
#define FATSO_CAP_UNSUPPORTED 2

#define FATSO_NSCMD_TD_READ64 0xc000
#define FATSO_NSCMD_TD_WRITE64 0xc001
#define FATSO_NSCMD_ETD_READ64 0xe000
#define FATSO_NSCMD_ETD_WRITE64 0xe001

struct FatsoIOStatus {
    ULONG magic;
    ULONG size;
    ULONG version;
    ULONG last_command;
    LONG last_error;
    ULONG last_offset_high;
    ULONG fallback_count;
    BYTE nsd_read64_support;
    BYTE nsd_write64_support;
    BYTE nsd_extended_read64_support;
    BYTE nsd_extended_write64_support;
    BYTE legacy_read64_support;
    BYTE legacy_write64_support;
    BYTE media_removable;
    BYTE last_was_64bit;
    ULONG first_block;
    ULONG block_count;
    LONG media_error;
    BYTE fs_type;
    BYTE mounted;
    BYTE read_only;
    BYTE inhibited;
    char release[32];
    ULONG max_transfer;
    ULONG mask;
    ULONG buf_mem_type;
    ULONG io_bounce_size;
    ULONG io_bounce_actual_mem_type;
    ULONG block_size;
    ULONG mask_alignment;
    ULONG device_unit;
    ULONG device_flags;
    ULONG mount_control;
    BYTE change_number_support;
    BYTE change_state_support;
    BYTE legacy_removable_io;
    BYTE reserved_v4;
};
typedef char FatsoIOStatusV1PrefixSizeCheck[
    offsetof(struct FatsoIOStatus, first_block) == FATSO_IO_STATUS_V1_SIZE ? 1
                                                                          : -1];
typedef char FatsoIOStatusV2PrefixSizeCheck[
    offsetof(struct FatsoIOStatus, max_transfer) == FATSO_IO_STATUS_V2_SIZE ? 1
                                                                           : -1];
typedef char FatsoIOStatusV3PrefixSizeCheck[
    offsetof(struct FatsoIOStatus, mount_control) == FATSO_IO_STATUS_V3_SIZE ? 1
                                                                            : -1];
typedef char FatsoIOStatusV4SizeCheck[
    sizeof(struct FatsoIOStatus) == FATSO_IO_STATUS_V4_SIZE ? 1 : -1];

/* AmigaOS 2.x DOS packets expose file sizes, positions, and many block counts
   as signed LONG values. Keep those public interfaces bounded even though the
   block backend supports MBR-limited 64-bit device offsets. */
#define FATSO_DOS_MAX_LONG 0x7fffffffUL

#ifndef MD_SETPARMS
#define MD_SETPARMS 29
#endif
#define FATSO_FATFS_DRIVE "0:"

struct FatsoFile;
struct FatsoLock;
struct FatsoNotify;
struct FatsoChangeMonitor;

struct FatsoRetiredVolume {
    struct FatsoRetiredVolume *next;
    struct DosList *volume_node;
    ULONG object_count;
    BYTE volume_in_list;
};

struct FatsoVolume {
    struct MsgPort *io_port;
    struct IOStdReq *io;
    struct FatsoChangeMonitor *change_monitor;
    struct DosEnvec *de;
    struct DosEnvec startup_de;
    struct DosEnvec de_copy;
    struct DosEnvec mfm_de;
    struct MsgPort *handler_port;
    struct DeviceNode *device_node;
    char device_name[256];
    struct DosList *volume_node;
    BPTR volume_root_lock;
    BYTE volume_in_list;
    BYTE volume_register_pending;
    BYTE root_date_valid;
    struct DateStamp root_date;

    FATFS fatfs;
    struct FatsoFatFsState fatfs_state;

    ULONG unit;
    ULONG flags;
    ULONG block_size;
    ULONG first_block;
    ULONG block_count;
    ULONG whole_disk_block_count;
    ULONG max_transfer;
    ULONG mask;
    ULONG buf_mem_type;
    ULONG mount_control;
    APTR io_bounce_allocation;
    ULONG io_bounce_allocation_size;
    UBYTE *io_bounce;
    ULONG io_bounce_size;
    ULONG io_bounce_mem_type;
    ULONG change_number;
    ULONG read_only;
    ULONG dirty;
    LONG write_error;
    LONG media_error;
    struct FatsoRetiredVolume *retired_volumes;
    struct FatsoFile *active_files;
    struct FatsoLock *active_locks;
    struct FatsoNotify *active_notifies;
    BYTE status;
    BYTE buf_mem_type_explicit;
    BYTE change_number_support;
    BYTE change_state_support;
    BYTE extended_read_support;
    BYTE extended_write_support;
    BYTE extended_update_support;
    BYTE nsd_read64_support;
    BYTE nsd_write64_support;
    BYTE nsd_extended_read64_support;
    BYTE nsd_extended_write64_support;
    BYTE legacy_read64_support;
    BYTE legacy_write64_support;
    BYTE media_removable;
    BYTE legacy_removable_mode;
    BYTE media_change_pending;
    BYTE mounted;
    BYTE inhibited;
    BYTE device_node_detached;
    BYTE mbr_auto_selected;
    BYTE allow_hybrid_mbr;
    BYTE geometry_provisional;
    BYTE last_io_was_64bit;
    ULONG last_io_command;
    LONG last_io_error;
    ULONG last_io_offset_high;
    ULONG io64_fallback_count;
};

int fatso_bind_task_volume(struct FatsoVolume *vol);
void fatso_unbind_task_volume(void);

/* amiga_diskio.c */
LONG fatso_disk_open(struct FatsoVolume *vol);
void fatso_disk_close(struct FatsoVolume *vol);
LONG fatso_disk_refresh_geometry(struct FatsoVolume *vol);
LONG fatso_disk_begin_partition_probe(struct FatsoVolume *vol);
LONG fatso_disk_finalize_removable_policy(struct FatsoVolume *vol);
LONG fatso_disk_sync(struct FatsoVolume *vol);
LONG fatso_disk_check_media(struct FatsoVolume *vol);
int fatso_disk_has_change_number(struct FatsoVolume *vol);
ULONG fatso_disk_change_signal_mask(struct FatsoVolume *vol);
int fatso_disk_take_change(struct FatsoVolume *vol);
void fatso_disk_note_reidentify(struct FatsoVolume *vol);
LONG fatso_disk_stop_change_monitor(struct FatsoVolume *vol);
LONG fatso_current_media_error(void);

/* handler.c */
LONG fatso_mount(struct FatsoVolume *vol,
                 struct FileSysStartupMsg *startup);
LONG fatso_ensure_mounted(struct FatsoVolume *vol);
LONG fatso_unmount(struct FatsoVolume *vol);
LONG fatso_map_fresult(FRESULT result);
LONG fatso_set_volume_name(struct FatsoVolume *vol, const char *name);
void fatso_notify_change(struct FatsoVolume *vol, const char *path);
void fatso_release_object_epoch(struct FatsoVolume *vol,
                                struct DosList *volume_node);
void fatso_try_retired_volume_cleanup(struct FatsoVolume *vol);
int fatso_lock_is_current(struct FatsoVolume *vol, BPTR lock);

#ifdef FATSO_UNSAFE_DOS_LOG
void fatso_log(const char *fmt, ...);
void fatso_log_close(void);
#else
#define fatso_log(...) do { } while (0)
#define fatso_log_close() do { } while (0)
#endif

/* charset.c */
UBYTE fatso_cp850_to_latin1_byte(UBYTE c);
UBYTE fatso_latin1_to_cp850_byte(UBYTE c);
void fatso_fatfs_to_amiga(char *dst, ULONG dst_size, const char *src);
int fatso_amiga_to_fatfs_n(char *dst, ULONG dst_size, const UBYTE *src,
                           ULONG src_len);
int fatso_amiga_to_fatfs(char *dst, ULONG dst_size, const char *src);
int fatso_validate_volume_label(char *converted, ULONG converted_size,
                                const char *label, BYTE exfat);

/* objects.c */
void fatso_handle_locate_object(struct FatsoVolume *vol,
                                struct DosPacket *pkt);
void fatso_handle_free_lock(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_copy_dir(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_parent(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_same_lock(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_copy_dir_fh(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_parent_fh(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_examine_object(struct FatsoVolume *vol,
                                 struct DosPacket *pkt);
void fatso_handle_examine_next(struct FatsoVolume *vol,
                               struct DosPacket *pkt);
void fatso_handle_examine_fh(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_examine_all(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_fh_from_lock(struct FatsoVolume *vol, struct DosPacket *pkt,
                               struct MsgPort *handler_port);
void fatso_handle_findinput(struct FatsoVolume *vol, struct DosPacket *pkt,
                            struct MsgPort *handler_port);
void fatso_handle_findoutput(struct FatsoVolume *vol, struct DosPacket *pkt,
                             struct MsgPort *handler_port);
void fatso_handle_findupdate(struct FatsoVolume *vol, struct DosPacket *pkt,
                             struct MsgPort *handler_port);
void fatso_handle_read(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_write(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_seek(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_set_file_size(struct FatsoVolume *vol,
                                struct DosPacket *pkt);
void fatso_handle_create_dir(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_delete_object(struct FatsoVolume *vol,
                                struct DosPacket *pkt);
void fatso_handle_rename_object(struct FatsoVolume *vol,
                                struct DosPacket *pkt);
void fatso_handle_set_date(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_set_protect(struct FatsoVolume *vol, struct DosPacket *pkt);
void fatso_handle_end(struct FatsoVolume *vol, struct DosPacket *pkt);
LONG fatso_sync_open_files(struct FatsoVolume *vol);
int fatso_has_user_objects(struct FatsoVolume *vol);
BPTR fatso_make_root_lock(struct FatsoVolume *vol);
void fatso_free_public_lock(struct FatsoVolume *vol, BPTR lock);
ULONG fatso_retire_current_epoch_objects(struct FatsoVolume *vol);

#endif /* FATSO_H */
