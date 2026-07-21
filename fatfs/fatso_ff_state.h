/*
 * Per-handler FatFs control state for FATSO.
 *
 * FatFs normally stores these values as file-static globals. FATSO can load
 * one handler task per RDB partition from a shared code segment, so that
 * state must instead follow the current handler task.
 */
#ifndef FATSO_FF_STATE_H
#define FATSO_FF_STATE_H

#include "ff.h"

struct FatsoFatFsState {
  FATFS *volumes[FF_VOLUMES];
  WORD fsid;
};

struct FatsoFatFsState *fatso_current_fatfs_state(void);

#endif
