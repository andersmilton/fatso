/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <string.h>

#include "fatso.h"

/* FatFs is configured with FF_LFN_UNICODE=0 and FF_CODE_PAGE=850, so its
   public API strings are CP850 bytes. AmigaDOS/Workbench strings are treated
   as Latin-1-ish 8-bit strings. Keep all filename/label conversion at this
   boundary so handler code does not accidentally pass Amiga display bytes
   directly to FatFs. */
static const UBYTE cp850_to_latin1[128] = {
    0xc7, 0xfc, 0xe9, 0xe2, 0xe4, 0xe0, 0xe5, 0xe7, 0xea, 0xeb, 0xe8, 0xef,
    0xee, 0xec, 0xc4, 0xc5, 0xc9, 0xe6, 0xc6, 0xf4, 0xf6, 0xf2, 0xfb, 0xf9,
    0xff, 0xd6, 0xdc, 0xf8, 0xa3, 0xd8, 0xd7, 0x9f, 0xe1, 0xed, 0xf3, 0xfa,
    0xf1, 0xd1, 0xaa, 0xba, 0xbf, 0xae, 0xac, 0xbd, 0xbc, 0xa1, 0xab, 0xbb,
    0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xc1, 0xc2, 0xc0, 0xa9, 0xb9, 0xba, 0xbb,
    0xbc, 0xa2, 0xa5, 0xbf, 0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xe3, 0xc3,
    0xc8, 0xc9, 0xca, 0xcb, 0xcc, 0xcd, 0xce, 0xa4, 0xf0, 0xd0, 0xca, 0xcb,
    0xc8, 0xd5, 0xcd, 0xce, 0xcf, 0xd9, 0xda, 0xdb, 0xdc, 0xa6, 0xcc, 0xdf,
    0xd3, 0xdf, 0xd4, 0xd2, 0xf5, 0xd5, 0xb5, 0xfe, 0xde, 0xda, 0xdb, 0xd9,
    0xfd, 0xdd, 0xaf, 0xb4, 0xad, 0xb1, 0xf2, 0xbe, 0xb6, 0xa7, 0xf7, 0xb8,
    0xb0, 0xa8, 0xb7, 0xb9, 0xb3, 0xb2, 0xfe, 0xa0,
};

UBYTE fatso_cp850_to_latin1_byte(UBYTE c) {
  if (c < 0x80) {
    return c;
  }
  return cp850_to_latin1[c - 0x80];
}

UBYTE fatso_latin1_to_cp850_byte(UBYTE c) {
  UWORD i;

  if (c < 0x80) {
    return c;
  }

  for (i = 0; i < 128; i++) {
    if (cp850_to_latin1[i] == c) {
      return (UBYTE)(i + 0x80);
    }
  }

  /* Preserve otherwise-unmapped bytes so odd names remain addressable even if
     they cannot be displayed as proper Latin-1. */
  return c;
}

void fatso_fatfs_to_amiga(char *dst, ULONG dst_size, const char *src) {
  ULONG i;

  if (dst_size == 0) {
    if (dst_size != 0) {
      dst[0] = '\0';
    }
    return;
  }

  for (i = 0; i + 1 < dst_size && src != NULL && src[i] != '\0'; i++) {
    dst[i] = (char)fatso_cp850_to_latin1_byte((UBYTE)src[i]);
  }
  dst[i] = '\0';
}

int fatso_amiga_to_fatfs_n(char *dst, ULONG dst_size, const UBYTE *src,
                           ULONG src_len) {
  ULONG i;

  if (dst_size == 0) {
    return 0;
  }
  if (src_len + 1 > dst_size) {
    dst[0] = '\0';
    return 0;
  }

  for (i = 0; i < src_len; i++) {
    dst[i] = (char)fatso_latin1_to_cp850_byte(src[i]);
  }
  dst[src_len] = '\0';
  return 1;
}

int fatso_amiga_to_fatfs(char *dst, ULONG dst_size, const char *src) {
  ULONG len = 0;

  while (src != NULL && src[len] != '\0') {
    len++;
  }

  return fatso_amiga_to_fatfs_n(dst, dst_size, (const UBYTE *)src, len);
}

int fatso_validate_volume_label(char *converted, ULONG converted_size,
                                const char *label, BYTE exfat) {
  const char *bad = exfat ? "/*:<>|\\\"?\x7f" : "+.,;=[]/*:<>|\\\"?\x7f";
  const UBYTE *p;

  if (!fatso_amiga_to_fatfs(converted, converted_size, label) ||
      strlen(converted) > 11) {
    return 0;
  }
  for (p = (const UBYTE *)converted; *p != '\0'; p++) {
    if (*p < ' ' || strchr(bad, *p) != NULL) {
      return 0;
    }
  }

  /* FAT reserves a leading 0xE5 directory byte as the deleted-entry marker.
     FatFs uppercases CP850 0xE4 (õ) to 0xE5 as well. */
  if (!exfat && ((UBYTE)converted[0] == 0xe4 || (UBYTE)converted[0] == 0xe5)) {
    return 0;
  }
  return 1;
}
