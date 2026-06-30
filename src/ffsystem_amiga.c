/*
 * fatso - AmigaOS FAT/exFAT filehandler.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 *
 * Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.
 */

#include <proto/dos.h>
#include <proto/exec.h>

#include "fatso.h"

static ULONG is_leap_year(ULONG year) {
  return (year % 4) == 0 && ((year % 100) != 0 || (year % 400) == 0);
}

static ULONG days_in_year(ULONG year) { return is_leap_year(year) ? 366 : 365; }

static UBYTE days_in_month(ULONG year, ULONG month) {
  static const UBYTE days[12] = {31, 28, 31, 30, 31, 30,
                                 31, 31, 30, 31, 30, 31};

  if (month == 2 && is_leap_year(year)) {
    return 29;
  }

  return days[month - 1];
}

DWORD get_fattime(void) {
  struct DateStamp ds;
  LONG days;
  LONG minutes;
  LONG ticks;
  ULONG year = 1978;
  ULONG month = 1;
  ULONG day;
  ULONG hour;
  ULONG minute;
  ULONG second;
  ULONG dim;

  DateStamp(&ds);

  days = ds.ds_Days;
  while (year < 2107 && days >= (LONG)days_in_year(year)) {
    days -= days_in_year(year);
    year++;
  }

  if (year < 1980) {
    year = 1980;
    month = 1;
    day = 1;
  } else if (year >= 2107 && days >= (LONG)days_in_year(2107)) {
    year = 2107;
    month = 12;
    day = 31;
  } else {
    while (month < 12) {
      dim = days_in_month(year, month);
      if ((ULONG)days < dim) {
        break;
      }
      days -= dim;
      month++;
    }
    day = (ULONG)days + 1;
  }

  minutes = ds.ds_Minute;
  ticks = ds.ds_Tick;
  if (minutes < 0) {
    minutes = 0;
  } else if (minutes > 1439) {
    minutes = 1439;
  }
  if (ticks < 0) {
    ticks = 0;
  } else if (ticks >= 60 * TICKS_PER_SECOND) {
    ticks = 60 * TICKS_PER_SECOND - 1;
  }

  minute = (ULONG)(minutes % 60);
  hour = (ULONG)(minutes / 60);
  second = (ULONG)(ticks / TICKS_PER_SECOND);

  return ((DWORD)(year - 1980) << 25) | ((DWORD)month << 21) |
         ((DWORD)day << 16) | ((DWORD)hour << 11) | ((DWORD)minute << 5) |
         ((DWORD)(second / 2));
}

#if FF_USE_LFN == 3
void *ff_memalloc(UINT msize) { return AllocVec(msize, MEMF_PUBLIC); }

void ff_memfree(void *mblock) {
  if (mblock != NULL) {
    FreeVec(mblock);
  }
}
#endif
