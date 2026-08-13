/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <devices/trackdisk.h>
#include <exec/errors.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <exec/tasks.h>
#include <proto/exec.h>
#include <stddef.h>
#include <string.h>

#include "fatso.h"
#include "trace.h"

struct FatsoTaskBinding {
  struct FatsoTaskBinding *next;
  struct Task *task;
  struct FatsoVolume *volume;
};

static struct FatsoTaskBinding *fatso_task_bindings;

/* RDB partitions can have separate handler tasks while sharing the same
   physical device/unit. Serialize synchronous requests because not every
   device driver or hardfile backend safely queues requests from both tasks. */
static struct SignalSemaphore fatso_io_semaphore;
static BYTE fatso_io_semaphore_ready = FALSE;

static void fatso_do_io(struct IORequest *request) {
  Forbid();
  if (!fatso_io_semaphore_ready) {
    InitSemaphore(&fatso_io_semaphore);
    fatso_io_semaphore_ready = TRUE;
  }
  Permit();

  ObtainSemaphore(&fatso_io_semaphore);
  DoIO(request);
  ReleaseSemaphore(&fatso_io_semaphore);
}

static struct FatsoTaskBinding *find_task_binding(struct Task *task) {
  struct FatsoTaskBinding *binding;

  for (binding = fatso_task_bindings; binding != NULL;
       binding = binding->next) {
    if (binding->task == task) {
      return binding;
    }
  }
  return NULL;
}

static struct FatsoVolume *find_current_task_volume(void) {
  struct Task *task = FindTask(NULL);
  struct FatsoTaskBinding *binding;

  Forbid();
  binding = find_task_binding(task);
  Permit();
  return binding != NULL ? binding->volume : NULL;
}

struct FatsoFatFsState *fatso_current_fatfs_state(void) {
  struct FatsoVolume *vol = find_current_task_volume();

  return vol != NULL ? &vol->fatfs_state : NULL;
}

int fatso_bind_task_volume(struct FatsoVolume *vol) {
  struct Task *task = FindTask(NULL);
  struct FatsoTaskBinding *binding;

  if (task == NULL || vol == NULL) {
    return 0;
  }

  /* Always create a fresh head binding. If a task died before normal cleanup
     and Exec later reuses its Task address, an older leaked entry must never
     become the state of the new handler/tool instance. */
  binding = AllocMem(sizeof(*binding), MEMF_PUBLIC | MEMF_CLEAR);
  if (binding == NULL) {
    return 0;
  }

  binding->task = task;
  binding->volume = vol;
  Forbid();
  binding->next = fatso_task_bindings;
  fatso_task_bindings = binding;
  Permit();
  return 1;
}

void fatso_unbind_task_volume(void) {
  struct Task *task = FindTask(NULL);
  struct FatsoTaskBinding **link;
  struct FatsoTaskBinding *binding = NULL;

  if (task == NULL) {
    return;
  }

  Forbid();
  for (link = &fatso_task_bindings; *link != NULL; link = &(*link)->next) {
    if ((*link)->task == task) {
      binding = *link;
      *link = binding->next;
      break;
    }
  }
  Permit();

  if (binding != NULL) {
    FreeMem(binding, sizeof(*binding));
  }
}

static int same_device_name(const char *a, const char *b) {
  while (*a != '\0' && *b != '\0') {
    char ca = *a++;
    char cb = *b++;
    if (ca >= 'A' && ca <= 'Z')
      ca = ca - 'A' + 'a';
    if (cb >= 'A' && cb <= 'Z')
      cb = cb - 'A' + 'a';
    if (ca != cb)
      return 0;
  }

  return *a == '\0' && *b == '\0';
}

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;

  if (de == NULL || offset > table[DE_TABLESIZE]) {
    return fallback;
  }

  return table[offset];
}

static void probe_write_protect(struct FatsoVolume *vol) {
#ifdef TD_PROTSTATUS
  struct IOStdReq *io = vol->io;

  if (io == NULL) {
    return;
  }

  io->io_Command = TD_PROTSTATUS;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  if (io->io_Error == 0 && io->io_Actual != 0) {
    vol->read_only = TRUE;
  }
#endif
}

static int mul_overflows_ulong(ULONG a, ULONG b) {
  return b != 0 && a > 0xffffffffUL / b;
}

static int add_overflows_ulong(ULONG a, ULONG b) {
  return a > 0xffffffffUL - b;
}

static void init_geometry_from_envec(struct FatsoVolume *vol) {
  ULONG size_block_longs;
  ULONG surfaces;
  ULONG blocks_per_track;
  ULONG low_cyl;
  ULONG high_cyl;
  ULONG cylinders;

  size_block_longs = envec_value(vol->de, DE_SIZEBLOCK, 128);
  surfaces = envec_value(vol->de, DE_NUMHEADS, 1);
  blocks_per_track = envec_value(vol->de, DE_BLKSPERTRACK, 1);
  low_cyl = envec_value(vol->de, DE_LOWCYL, 0);
  high_cyl = envec_value(vol->de, DE_UPPERCYL, 0);

  if (mul_overflows_ulong(size_block_longs, sizeof(ULONG))) {
    vol->block_size = 0;
  } else {
    vol->block_size = size_block_longs * sizeof(ULONG);
  }
  if (vol->block_size == 0) {
    vol->block_size = 512;
  }

  vol->first_block = 0;
  vol->block_count = 0;
  if (low_cyl == 0 && high_cyl == 0) {
    vol->max_transfer = envec_value(vol->de, DE_MAXTRANSFER, 0x1fe00UL);
    vol->mask = envec_value(vol->de, DE_MASK, 0xffffffffUL);
    vol->buf_mem_type = envec_value(vol->de, DE_BUFMEMTYPE, MEMF_PUBLIC);
    return;
  }
  if (surfaces != 0 && blocks_per_track != 0 && high_cyl >= low_cyl) {
    cylinders = high_cyl - low_cyl + 1;
    if (mul_overflows_ulong(low_cyl, surfaces) ||
        mul_overflows_ulong(low_cyl * surfaces, blocks_per_track)) {
      vol->block_count = 0;
      return;
    }
    vol->first_block = low_cyl * surfaces * blocks_per_track;

    if (!mul_overflows_ulong(cylinders, surfaces) &&
        !mul_overflows_ulong(cylinders * surfaces, blocks_per_track)) {
      vol->block_count = cylinders * surfaces * blocks_per_track;
    }
  }
  vol->max_transfer = envec_value(vol->de, DE_MAXTRANSFER, 0x1fe00UL);
  vol->mask = envec_value(vol->de, DE_MASK, 0xffffffffUL);
  vol->buf_mem_type = envec_value(vol->de, DE_BUFMEMTYPE, MEMF_PUBLIC);
}

static LONG query_device_geometry(struct FatsoVolume *vol) {
#ifdef TD_GETGEOMETRY
  struct DriveGeometry dg;
  struct IOStdReq *io = vol->io;

  if (io == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  memset(&dg, 0, sizeof(dg));
  io->io_Command = TD_GETGEOMETRY;
  io->io_Data = &dg;
  io->io_Length = sizeof(dg);
  io->io_Offset = 0;
  io->io_Actual = 0;
  fatso_do_io((struct IORequest *)io);
  if (io->io_Error != 0 || dg.dg_TotalSectors == 0 || dg.dg_SectorSize == 0) {
    return ERROR_BAD_NUMBER;
  }

  vol->block_size = dg.dg_SectorSize;
  vol->first_block = 0;
  vol->block_count = dg.dg_TotalSectors;
  if (dg.dg_BufMemType != 0) {
    vol->buf_mem_type = dg.dg_BufMemType;
  }
  vol->de_copy.de_SizeBlock = dg.dg_SectorSize / sizeof(ULONG);
  vol->de_copy.de_Surfaces = dg.dg_Heads != 0 ? dg.dg_Heads : 1;
  vol->de_copy.de_BlocksPerTrack =
      dg.dg_TrackSectors != 0 ? dg.dg_TrackSectors : 1;
  vol->de_copy.de_SectorPerBlock = 1;
  vol->de_copy.de_LowCyl = 0;
  vol->de_copy.de_HighCyl = dg.dg_TotalSectors - 1;
  return 0;
#else
  return ERROR_BAD_NUMBER;
#endif
}

static LONG validate_geometry(struct FatsoVolume *vol) {
  if (vol->block_count == 0 || vol->block_size == 0) {
    return ERROR_BAD_NUMBER;
  }

  if (vol->block_count != 0) {
    ULONG last_sector = vol->block_count - 1;
    ULONG last_block;
    ULONG last_offset;

    if (add_overflows_ulong(vol->first_block, last_sector)) {
      return ERROR_OBJECT_TOO_LARGE;
    }
    last_block = vol->first_block + last_sector;
    if (mul_overflows_ulong(last_block, vol->block_size)) {
      return ERROR_OBJECT_TOO_LARGE;
    }
    last_offset = last_block * vol->block_size;
    if (add_overflows_ulong(last_offset, vol->block_size - 1)) {
      return ERROR_OBJECT_TOO_LARGE;
    }
  }
  return 0;
}

LONG fatso_disk_open(struct FatsoVolume *vol) {
  struct MsgPort *port;
  struct IOStdReq *io;
  LONG err;

  if (vol == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  TRACE2("disk_open device=%s unit=%ld", vol->device_name, vol->unit);

  vol->status = STA_NOINIT;

  if (vol->device_name[0] == '\0' || vol->de == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  init_geometry_from_envec(vol);
  vol->read_only = FALSE;

  port = CreateMsgPort();
  if (port == NULL) {
    return ERROR_NO_FREE_STORE;
  }

  io = (struct IOStdReq *)CreateIORequest(port, sizeof(struct IOStdReq));
  if (io == NULL) {
    DeleteMsgPort(port);
    return ERROR_NO_FREE_STORE;
  }

  err = OpenDevice((CONST_STRPTR)vol->device_name, vol->unit,
                   (struct IORequest *)io, vol->flags);
  TRACE1("OpenDevice err=%ld", err);
  if (err != 0) {
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  if (same_device_name(vol->device_name, "mfm.device")) {
    vol->mfm_de = *vol->de;
    vol->mfm_de.de_SectorPerBlock = 1;
    vol->mfm_de.de_SecOrg = 0;
    vol->mfm_de.de_Reserved = 1;
    vol->mfm_de.de_DosType = ID_MSDOS_DISK;

    io->io_Command = MD_SETPARMS;
    io->io_Data = &vol->mfm_de;
    io->io_Length = 0;
    io->io_Offset = 0;
    io->io_Actual = 0;
    fatso_do_io((struct IORequest *)io);
    if (io->io_Error != 0) {
      CloseDevice((struct IORequest *)io);
      DeleteIORequest((struct IORequest *)io);
      DeleteMsgPort(port);
      return ERROR_SEEK_ERROR;
    }
  }

  vol->io_port = port;
  vol->io = io;

  if (vol->block_count == 0 || vol->block_size == 0) {
    err = query_device_geometry(vol);
    if (err != 0) {
      fatso_disk_close(vol);
      return err;
    }
  }

  err = validate_geometry(vol);
  if (err != 0) {
    fatso_disk_close(vol);
    return err;
  }

  vol->status = 0;
  probe_write_protect(vol);
  return 0;
}

void fatso_disk_close(struct FatsoVolume *vol) {
  if (vol == NULL) {
    return;
  }
  if (vol->io != NULL) {
    CloseDevice((struct IORequest *)vol->io);
    DeleteIORequest((struct IORequest *)vol->io);
    vol->io = NULL;
  }

  if (vol->io_port != NULL) {
    DeleteMsgPort(vol->io_port);
    vol->io_port = NULL;
  }

  vol->status = STA_NOINIT;
}

LONG fatso_disk_sync(struct FatsoVolume *vol) {
  struct IOStdReq *io;

  if (vol == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }
  io = vol->io;

  if (io == NULL) {
    return ERROR_DEVICE_NOT_MOUNTED;
  }

  io->io_Command = CMD_UPDATE;
  io->io_Data = NULL;
  io->io_Length = 0;
  io->io_Offset = 0;
  io->io_Actual = 0;

  fatso_do_io((struct IORequest *)io);
  if (io->io_Error == 0) {
    vol->dirty = FALSE;
    vol->write_error = 0;
    return 0;
  }

#ifdef CMD_FLUSH
  if (io->io_Error == IOERR_NOCMD) {
    io->io_Command = CMD_FLUSH;
    io->io_Data = NULL;
    io->io_Length = 0;
    io->io_Offset = 0;
    io->io_Actual = 0;
    fatso_do_io((struct IORequest *)io);
    if (io->io_Error == 0) {
      vol->dirty = FALSE;
      vol->write_error = 0;
      return 0;
    }
  }
#endif

  vol->write_error = ERROR_SEEK_ERROR;
  return ERROR_SEEK_ERROR;
}

static DRESULT transfer(struct FatsoVolume *vol, ULONG command, FF_BYTE *buff,
                        LBA_t sector, UINT count) {
  struct IOStdReq *io = vol->io;
  ULONG sectors_left;
  ULONG current_sector;
  FF_BYTE *current_buffer;

  if (io == NULL || (vol->status & STA_NOINIT)) {
    return RES_NOTRDY;
  }

  if (buff == NULL || count == 0) {
    return RES_PARERR;
  }

  if (vol->block_size != 512) {
    return RES_PARERR;
  }

  if (sector > 0xffffffffUL || count > 0xffffU) {
    return RES_PARERR;
  }
  if ((ULONG)sector >= vol->block_count ||
      (ULONG)count > vol->block_count - (ULONG)sector) {
    return RES_PARERR;
  }

  sectors_left = count;
  current_sector = (ULONG)sector;
  current_buffer = buff;

  while (sectors_left > 0) {
    ULONG sectors_this_time;
    ULONG bytes_this_time;
    ULONG block;
    ULONG offset;

    sectors_this_time = sectors_left;
    bytes_this_time = sectors_this_time << 9;

    if (vol->max_transfer != 0 && bytes_this_time > vol->max_transfer) {
      sectors_this_time = vol->max_transfer >> 9;
      if (sectors_this_time == 0) {
        sectors_this_time = 1;
      }
      bytes_this_time = sectors_this_time << 9;
    }

    block = vol->first_block + current_sector;
    if (block < vol->first_block ||
        block > (FATSO_CLASSIC_IO_MAX_OFFSET >> 9) ||
        sectors_this_time - 1 > (FATSO_CLASSIC_IO_MAX_OFFSET >> 9) - block) {
      return RES_PARERR;
    }

    offset = block << 9;

    io->io_Command = command;
    io->io_Data = current_buffer;
    io->io_Length = bytes_this_time;
    io->io_Offset = offset;
    io->io_Actual = 0;

    TRACE3("io cmd=%ld off=%ld len=%ld", (LONG)command, offset,
           bytes_this_time);
    fatso_do_io((struct IORequest *)io);
    TRACE2("io done err=%ld actual=%ld", io->io_Error, io->io_Actual);
    if (io->io_Error != 0) {
      if (io->io_Error == TDERR_WriteProt) {
        vol->read_only = TRUE;
        vol->write_error = ERROR_DISK_WRITE_PROTECTED;
        return RES_WRPRT;
      }
      vol->write_error = ERROR_SEEK_ERROR;
      return RES_ERROR;
    }
    if (io->io_Actual != bytes_this_time) {
      if (command == CMD_WRITE)
        vol->write_error = ERROR_SEEK_ERROR;
      return RES_ERROR;
    }

    sectors_left -= sectors_this_time;
    current_sector += sectors_this_time;
    current_buffer += bytes_this_time;
  }

  return RES_OK;
}

static struct FatsoVolume *volume_from_fatfs(FATFS *fs) {
  if (fs == NULL) {
    return NULL;
  }
  return (struct FatsoVolume *)((UBYTE *)fs -
                                offsetof(struct FatsoVolume, fatfs));
}

DSTATUS fatso_ff_disk_initialize(FATFS *fs) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);

  return vol != NULL ? (DSTATUS)vol->status : STA_NOINIT;
}

DSTATUS fatso_ff_disk_status(FATFS *fs) { return fatso_ff_disk_initialize(fs); }

DRESULT fatso_ff_disk_read(FATFS *fs, FF_BYTE *buff, LBA_t sector, UINT count) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);

  return vol != NULL ? transfer(vol, CMD_READ, buff, sector, count)
                     : RES_NOTRDY;
}

#if FF_FS_READONLY == 0
DRESULT fatso_ff_disk_write(FATFS *fs, const FF_BYTE *buff, LBA_t sector,
                            UINT count) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);
  DRESULT res;

  if (vol == NULL) {
    return RES_NOTRDY;
  }
  if (vol->read_only) {
    return RES_WRPRT;
  }

  res = transfer(vol, CMD_WRITE, (FF_BYTE *)buff, sector, count);
  if (res == RES_OK) {
    vol->dirty = TRUE;
  }
  return res;
}
#endif

DRESULT fatso_ff_disk_ioctl(FATFS *fs, FF_BYTE cmd, void *buff) {
  struct FatsoVolume *vol = volume_from_fatfs(fs);

  if (vol == NULL || (vol->status & STA_NOINIT)) {
    return RES_NOTRDY;
  }

  switch (cmd) {
  case CTRL_SYNC:
    return fatso_disk_sync(vol) == 0 ? RES_OK : RES_ERROR;
  case GET_SECTOR_COUNT:
    if (buff == NULL)
      return RES_PARERR;
    *(LBA_t *)buff = (LBA_t)vol->block_count;
    return RES_OK;
  case GET_SECTOR_SIZE:
    if (buff == NULL)
      return RES_PARERR;
    *(WORD *)buff = (WORD)vol->block_size;
    return RES_OK;
  case GET_BLOCK_SIZE:
    if (buff == NULL)
      return RES_PARERR;
    *(DWORD *)buff = 1;
    return RES_OK;
  }
  return RES_PARERR;
}

DSTATUS disk_initialize(FF_BYTE pdrv) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0 || vol == NULL) {
    return STA_NOINIT;
  }
  return fatso_ff_disk_initialize(&vol->fatfs);
}

DSTATUS disk_status(FF_BYTE pdrv) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0 || vol == NULL) {
    return STA_NOINIT;
  }
  return fatso_ff_disk_status(&vol->fatfs);
}

DRESULT disk_read(FF_BYTE pdrv, FF_BYTE *buff, LBA_t sector, UINT count) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0) {
    return RES_PARERR;
  }
  return vol != NULL ? fatso_ff_disk_read(&vol->fatfs, buff, sector, count)
                     : RES_NOTRDY;
}

#if FF_FS_READONLY == 0
DRESULT disk_write(FF_BYTE pdrv, const FF_BYTE *buff, LBA_t sector,
                   UINT count) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0) {
    return RES_PARERR;
  }
  return vol != NULL ? fatso_ff_disk_write(&vol->fatfs, buff, sector, count)
                     : RES_NOTRDY;
}
#endif

DRESULT disk_ioctl(FF_BYTE pdrv, FF_BYTE cmd, void *buff) {
  struct FatsoVolume *vol = find_current_task_volume();

  if (pdrv != 0) {
    return RES_PARERR;
  }
  return vol != NULL ? fatso_ff_disk_ioctl(&vol->fatfs, cmd, buff) : RES_NOTRDY;
}
