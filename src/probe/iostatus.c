/*
 * fatso - read-only first-line handler and volume health check.
 * SPDX-License-Identifier: MIT
 */
#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>

#include "fatso.h"

static const char *capability_name(BYTE capability) {
  switch (capability) {
  case FATSO_CAP_SUPPORTED:
    return "supported";
  case FATSO_CAP_UNSUPPORTED:
    return "unsupported";
  default:
    return "unknown";
  }
}

static const char *command_name(ULONG command) {
  switch (command) {
  case 0:
    return "none";
  case CMD_READ:
    return "CMD_READ";
  case CMD_WRITE:
    return "CMD_WRITE";
  case ETD_READ:
    return "ETD_READ";
  case ETD_WRITE:
    return "ETD_WRITE";
  case FATSO_NSCMD_TD_READ64:
    return "NSCMD_TD_READ64";
  case FATSO_NSCMD_TD_WRITE64:
    return "NSCMD_TD_WRITE64";
  case FATSO_NSCMD_ETD_READ64:
    return "NSCMD_ETD_READ64";
  case FATSO_NSCMD_ETD_WRITE64:
    return "NSCMD_ETD_WRITE64";
#ifdef TD_READ64
  case TD_READ64:
    return "TD_READ64";
#endif
#ifdef TD_WRITE64
  case TD_WRITE64:
    return "TD_WRITE64";
#endif
  default:
    return "unknown";
  }
}

static const char *filesystem_name(BYTE type) {
  switch (type) {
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

static const char *disk_state_name(LONG state) {
  switch (state) {
  case ID_VALIDATED:
    return "validated, writable";
  case ID_WRITE_PROTECTED:
    return "validated, write-protected";
  case ID_VALIDATING:
    return "validating";
  case ID_UNREADABLE_DISK:
    return "unreadable";
  default:
    return "unknown";
  }
}

static int range_requires_64(const struct FatsoIOStatus *status) {
  const ULONG last_classic_sector = 0x007fffffUL;
  if (status->block_count == 0)
    return FALSE;
  if (status->first_block > last_classic_sector)
    return TRUE;
  return status->block_count - 1 > last_classic_sector - status->first_block;
}

static int status_has_v4(const struct FatsoIOStatus *status) {
  return status->version >= 4 && status->size >= FATSO_IO_STATUS_V4_SIZE;
}

static int legacy_removable_enabled(const struct FatsoIOStatus *status) {
  return status_has_v4(status) &&
         status->legacy_removable_io != FATSO_LEGACY_REMOVABLE_NONE;
}

static const char *
legacy_removable_mode_name(const struct FatsoIOStatus *status) {
  if (!status_has_v4(status))
    return "unavailable";
  switch (status->legacy_removable_io) {
  case FATSO_LEGACY_REMOVABLE_AUTOMATIC:
    return "automatic";
  case FATSO_LEGACY_REMOVABLE_EXPLICIT:
    return "explicit FTLR";
  default:
    return status->mount_control == FATSO_CONTROL_STRICT_REMOVABLE
               ? "disabled by FTSTRICT"
               : "disabled";
  }
}

static const char *read_route(const struct FatsoIOStatus *status) {
  if (!range_requires_64(status)) {
    if (!status->media_removable)
      return "CMD_READ";
    if (status_has_v4(status)) {
      if (status->change_number_support == FATSO_CAP_SUPPORTED)
        return legacy_removable_enabled(status)
                   ? "ETD_READ (legacy CMD_READ fallback)"
                   : "ETD_READ";
      return legacy_removable_enabled(status)
                 ? "CMD_READ (legacy-removable mode)"
                 : "unavailable";
    }
    return "ETD_READ or CMD_READ";
  }
  if (status->media_removable) {
    if (status_has_v4(status) &&
        status->change_number_support != FATSO_CAP_SUPPORTED)
      return "unavailable";
    return status->nsd_extended_read64_support == FATSO_CAP_SUPPORTED
               ? "NSCMD_ETD_READ64"
               : "unavailable";
  }
  if (status->nsd_read64_support == FATSO_CAP_SUPPORTED)
    return "NSCMD_TD_READ64";
  if (status->legacy_read64_support == FATSO_CAP_SUPPORTED)
    return "TD_READ64";
  return "not yet proven";
}

static const char *write_route(const struct FatsoIOStatus *status) {
  if (!range_requires_64(status)) {
    if (!status->media_removable)
      return "CMD_WRITE";
    if (status_has_v4(status)) {
      if (status->change_number_support == FATSO_CAP_SUPPORTED)
        return legacy_removable_enabled(status)
                   ? "ETD_WRITE (legacy CMD_WRITE fallback)"
                   : "ETD_WRITE";
      return legacy_removable_enabled(status)
                 ? "CMD_WRITE (legacy-removable mode)"
                 : "unavailable";
    }
    return "ETD_WRITE or CMD_WRITE";
  }
  if (status->media_removable) {
    if (status_has_v4(status) &&
        status->change_number_support != FATSO_CAP_SUPPORTED)
      return "unavailable";
    return status->nsd_extended_write64_support == FATSO_CAP_SUPPORTED
               ? "NSCMD_ETD_WRITE64"
               : "unavailable";
  }
  if (status->nsd_write64_support == FATSO_CAP_SUPPORTED)
    return "NSCMD_TD_WRITE64";
  if (status->legacy_write64_support == FATSO_CAP_SUPPORTED)
    return "TD_WRITE64";
  return "not yet proven";
}

int main(int argc, char **argv) {
  char name[64];
  struct DosList *list;
  struct DosList *entry;
  struct DeviceNode *node;
  struct MsgPort *task;
  struct FatsoIOStatus *status;
  struct FileInfoBlock *fib;
  struct InfoData *info;
  BPTR root = 0;
  LONG result;
  LONG error;
  LONG root_error = 0;
  LONG node_address;
  int root_ok = FALSE;
  int examine_ok = FALSE;
  int info_ok = FALSE;
  int status_v2;
  int status_v3;
  int status_v4;
  int healthy = TRUE;

  if (argc != 2) {
    printf("usage: fatso-check <mountname:>\n");
    return RETURN_ERROR;
  }

  strncpy(name, argv[1], sizeof(name) - 1);
  name[sizeof(name) - 1] = '\0';
  if (name[0] != '\0' && name[strlen(name) - 1] == ':')
    name[strlen(name) - 1] = '\0';

  /* Classic MountList entries may leave dn_Task unset until first access. A
     read-only root lock starts that lazy handler and is itself our first check.
   */
  root = Lock((CONST_STRPTR)argv[1], ACCESS_READ);
  root_ok = root != 0;
  if (!root_ok)
    root_error = IoErr();

  list = LockDosList(LDF_DEVICES | LDF_READ);
  if (list == NULL) {
    printf("Could not lock DOS device list.\n");
    if (root != 0)
      UnLock(root);
    return RETURN_FAIL;
  }
  entry = FindDosEntry(list, (STRPTR)name, LDF_DEVICES);
  if (entry == NULL) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    printf("Device '%s:' not found.\n", name);
    if (root != 0)
      UnLock(root);
    return RETURN_FAIL;
  }
  node = (struct DeviceNode *)entry;
  task = node->dn_Task;
  node_address = (LONG)node;
  UnLockDosList(LDF_DEVICES | LDF_READ);
  if (task == NULL) {
    printf("Device '%s:' has no running handler (root Lock IoErr=%ld).\n", name,
           root_error);
    printf("On a low-memory lazy mount, access the volume once before running "
           "fatso-check.\n");
    if (root != 0)
      UnLock(root);
    return RETURN_FAIL;
  }

  result = DoPkt(task, FATSO_ACTION_QUERY_HANDLER, node_address,
                 FATSO_QUERY_TOKEN, 0, 0, 0);
  if (result != FATSO_QUERY_RESULT) {
    printf("Device '%s:' is not handled by fatso.\n", name);
    if (root != 0)
      UnLock(root);
    return RETURN_FAIL;
  }

  status = AllocMem(sizeof(*status), MEMF_PUBLIC | MEMF_CLEAR);
  fib = AllocMem(sizeof(*fib), MEMF_PUBLIC | MEMF_CLEAR);
  info = AllocMem(sizeof(*info), MEMF_PUBLIC | MEMF_CLEAR);
  if (status == NULL || fib == NULL || info == NULL) {
    printf("Not enough memory for read-only checks.\n");
    healthy = FALSE;
    goto done;
  }

  if (root != 0) {
    examine_ok = Examine(root, fib) != DOSFALSE;
    info_ok = Info(root, info) != DOSFALSE;
  }

  result = DoPkt(task, FATSO_ACTION_QUERY_IO_STATUS, node_address,
                 FATSO_IO_STATUS_TOKEN, (LONG)status, sizeof(*status), 0);
  error = IoErr();
  if (result == DOSFALSE || status->magic != FATSO_IO_STATUS_MAGIC ||
      status->version < 1 || status->size < FATSO_IO_STATUS_V1_SIZE) {
    printf("I/O status query failed result=%ld IoErr=%ld.\n", result, error);
    healthy = FALSE;
    goto done;
  }
  status_v2 = status->version >= 2 && status->size >= FATSO_IO_STATUS_V2_SIZE;
  status_v3 = status->version >= 3 && status->size >= FATSO_IO_STATUS_V3_SIZE;
  status_v4 = status_has_v4(status);

  printf("fatso-check %s\n\n", argv[1]);
  printf("Handler:     fatso%s%s\n",
         status_v2 && status->release[0] != '\0' ? " " : "",
         status_v2 && status->release[0] != '\0' ? status->release
                                                 : " (status ABI v1)");
  printf("Volume:      %s\n", examine_ok && fib->fib_FileName[0] != '\0'
                                  ? (char *)fib->fib_FileName
                                  : "unknown");
  printf("Filesystem:  %s\n",
         status_v2 ? filesystem_name(status->fs_type) : "unknown (ABI v1)");
  printf("State:       %s\n",
         info_ok ? disk_state_name(info->id_DiskState) : "unavailable");
  printf("Media:       %s\n", status->media_removable ? "removable" : "fixed");
  if (status_v2) {
    printf("Range:       first=%lu blocks=%lu%s\n", status->first_block,
           status->block_count,
           range_requires_64(status) ? " (64-bit I/O)" : "");
    printf("Read path:   %s\n", read_route(status));
    printf("Write path:  %s\n", write_route(status));
  }
  printf("Last I/O:    %s (0x%04lx), error=%ld, high=0x%08lx\n",
         command_name(status->last_command), status->last_command,
         status->last_error, status->last_offset_high);
  printf("Fallbacks:   %lu\n", status->fallback_count);

  if (status_v3) {
    printf("\nTransfer configuration:\n");
    printf("  MaxTransfer: %lu bytes (0x%08lx)", status->max_transfer,
           status->max_transfer);
    if (status->max_transfer != 0 && status->block_size != 0)
      printf(", %lu blocks", status->max_transfer / status->block_size);
    printf("\n");
    printf("  Buffer:      %lu bytes", status->io_bounce_size);
    if (status->block_size != 0)
      printf(", %lu blocks", status->io_bounce_size / status->block_size);
    printf("\n");
    printf("  Mask:        0x%08lx, alignment=%lu bytes\n", status->mask,
           status->mask_alignment);
    printf("  BufMemType:  configured=0x%08lx allocated=0x%08lx\n",
           status->buf_mem_type, status->io_bounce_actual_mem_type);
    printf("  Device:      unit=%lu flags=0x%08lx block-size=%lu bytes\n",
           status->device_unit, status->device_flags, status->block_size);
  }
  if (status_v4) {
    printf("  Control:     0x%08lx\n", status->mount_control);
    printf("  Legacy mode: %s\n", legacy_removable_mode_name(status));
    printf("  Media track: change-number=%s change-state=%s\n",
           capability_name(status->change_number_support),
           capability_name(status->change_state_support));
  }

  printf("\nBasic checks:\n");
  printf("  %s handler identity\n", "PASS");
  printf("  %s root lock\n", root_ok ? "PASS" : "FAIL");
  printf("  %s root examine\n", examine_ok ? "PASS" : "FAIL");
  printf("  %s volume info\n", info_ok ? "PASS" : "FAIL");
  if (!root_ok || !examine_ok || !info_ok)
    healthy = FALSE;
  if (status_v2) {
    printf("  %s handler mounted state\n", status->mounted ? "PASS" : "FAIL");
    printf("  %s media status\n", status->media_error == 0 ? "PASS" : "FAIL");
    if (!status->mounted || status->media_error != 0)
      healthy = FALSE;
  }
  if (info_ok && info->id_DiskState != ID_VALIDATED &&
      info->id_DiskState != ID_WRITE_PROTECTED)
    healthy = FALSE;

  printf("\nOverall: %s\n", healthy ? "OK" : "FAILED");
  if (status_v4 && legacy_removable_enabled(status)) {
    printf("\nWARNING: legacy-removable compatibility is %s. I/O is not "
           "atomically bound to a media generation.\n",
           status->legacy_removable_io == FATSO_LEGACY_REMOVABLE_AUTOMATIC
               ? "automatic"
               : "explicitly enabled");
    printf("Avoid removing or replacing the medium during I/O. Hot removal is "
           "best effort; high-offset I/O remains unavailable.\n");
  }
  if (status_v2 && status->media_removable && range_requires_64(status) &&
      ((status_v4 && status->change_number_support != FATSO_CAP_SUPPORTED) ||
       status->nsd_extended_read64_support != FATSO_CAP_SUPPORTED ||
       status->nsd_extended_write64_support != FATSO_CAP_SUPPORTED)) {
    printf("\nRemovable media above 4 GiB requires advertised ETD64 read and "
           "write.\n");
    printf(
        "Fatso will fail closed instead of using unprotected legacy TD64.\n");
  }
  if (!healthy)
    printf("\nFor low-level device diagnostics, run fatso-devtest.\n");

  printf("\nCapabilities:\n");
  printf("  NSD read64:       %s\n",
         capability_name(status->nsd_read64_support));
  printf("  NSD write64:      %s\n",
         capability_name(status->nsd_write64_support));
  printf("  NSD ETD read64:   %s\n",
         capability_name(status->nsd_extended_read64_support));
  printf("  NSD ETD write64:  %s\n",
         capability_name(status->nsd_extended_write64_support));
  printf("  legacy TD64 read: %s\n",
         capability_name(status->legacy_read64_support));
  printf("  legacy TD64 write: %s\n",
         capability_name(status->legacy_write64_support));
  if (status_v4) {
    printf("  TD_CHANGENUM:     %s\n",
           capability_name(status->change_number_support));
    printf("  TD_CHANGESTATE:   %s\n",
           capability_name(status->change_state_support));
  }

done:
  if (root != 0)
    UnLock(root);
  if (info != NULL)
    FreeMem(info, sizeof(*info));
  if (fib != NULL)
    FreeMem(fib, sizeof(*fib));
  if (status != NULL)
    FreeMem(status, sizeof(*status));
  return healthy ? RETURN_OK : RETURN_FAIL;
}
