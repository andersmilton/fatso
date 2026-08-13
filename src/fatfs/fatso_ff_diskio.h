/*
 * Mounted-volume disk adapter for FATSO's generated FatFs core.
 *
 * Every FATFS object registered with FatFs is embedded in its owning
 * FatsoVolume. Passing that FATFS pointer to these callbacks avoids resolving
 * the current Exec task for each mounted-volume sector operation.
 */
#ifndef FATSO_FF_DISKIO_H
#define FATSO_FF_DISKIO_H

#include "ff.h"
#include "diskio.h"

DSTATUS fatso_ff_disk_initialize(FATFS *fs);
DSTATUS fatso_ff_disk_status(FATFS *fs);
DRESULT fatso_ff_disk_read(FATFS *fs, BYTE *buff, LBA_t sector, UINT count);
DRESULT fatso_ff_disk_write(FATFS *fs, const BYTE *buff, LBA_t sector,
                            UINT count);
DRESULT fatso_ff_disk_ioctl(FATFS *fs, BYTE cmd, void *buff);

#endif /* FATSO_FF_DISKIO_H */
