/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#ifdef FATSO_UNSAFE_DOS_LOG
/*
 * This logger performs DOS file I/O from inside the filehandler process.
 * That is unsafe for Workbench-sensitive packet paths because it can reenter
 * dos.library/handlers while Workbench is mid-refresh.  Keep it behind the
 * explicit FATSO_UNSAFE_DOS_LOG flag and do not enable it for normal debug
 * builds.
 */
#include <proto/dos.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "fatso.h"

static BPTR log_fh = 0;
static BYTE log_busy = FALSE;

void fatso_log(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  int len;

  if (log_busy) {
    return;
  }
  log_busy = TRUE;

  if (log_fh == 0) {
    log_fh = Open("SYS:fatso.log", MODE_NEWFILE);
    if (log_fh == 0) {
      log_busy = FALSE;
      return;
    }
  }

  va_start(ap, fmt);
  len = vsprintf(buf, fmt, ap);
  va_end(ap);

  if (len < 0) {
    log_busy = FALSE;
    return;
  }

  if (len > (int)sizeof(buf) - 2) {
    len = sizeof(buf) - 2;
  }

  buf[len++] = '\n';
  Write(log_fh, buf, len);
  log_busy = FALSE;
}

void fatso_log_close(void) {
  if (log_fh != 0) {
    Flush(log_fh);
    Close(log_fh);
    log_fh = 0;
  }
}
#endif
