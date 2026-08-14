/*
 * fatso.device media-family classifier.
 * SPDX-License-Identifier: MIT
 */
#ifndef FATSO_MEDIA_CLASSIFY_H
#define FATSO_MEDIA_CLASSIFY_H

#include <stdint.h>

#define FATSO_CLASSIFY_SECTOR_SIZE 512

int fatso_sector_is_fat(const uint8_t *sector);

#endif
