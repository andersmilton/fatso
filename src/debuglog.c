#ifdef FATSO_RAM_LOG
#include <proto/dos.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "fatso.h"

static BPTR log_fh = 0;

void fatso_log(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  int len;

  if (log_fh == 0) {
    log_fh = Open("SYS:fatso.log", MODE_NEWFILE);
    if (log_fh == 0) {
      return;
    }
  }

  va_start(ap, fmt);
  len = vsprintf(buf, fmt, ap);
  va_end(ap);

  if (len < 0) {
    return;
  }

  if (len > (int)sizeof(buf) - 2) {
    len = sizeof(buf) - 2;
  }

  buf[len++] = '\n';
  Write(log_fh, buf, len);
  Flush(log_fh);
}

void fatso_log_close(void) {
  if (log_fh != 0) {
    Close(log_fh);
    log_fh = 0;
  }
}
#endif
