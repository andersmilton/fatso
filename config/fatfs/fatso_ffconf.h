/*
 * fatso - FatFs configuration overrides.
 *
 * This header is force-included by the build before any FatFs header. It
 * imports the pristine submodule configuration and changes only the options
 * required by fatso.
 */
#ifndef FATSO_FFCONF_H
#define FATSO_FFCONF_H

#include "../../third_party/fatfs/source/ffconf.h"

#if FFCONF_DEF != 80386
#error Unsupported FatFs configuration revision
#endif

#undef FF_USE_MKFS
#define FF_USE_MKFS 1

#undef FF_USE_CHMOD
#define FF_USE_CHMOD 1

#undef FF_USE_LABEL
#define FF_USE_LABEL 1

#undef FF_CODE_PAGE
#define FF_CODE_PAGE 850

#undef FF_USE_LFN
#define FF_USE_LFN 2

#undef FF_FS_TINY
#define FF_FS_TINY 1

#undef FF_FS_EXFAT
#define FF_FS_EXFAT 1

/* FF_LBA64 deliberately remains disabled until fatso has a 64-bit Amiga block
   I/O and public DOS packet policy. */

#endif /* FATSO_FFCONF_H */
