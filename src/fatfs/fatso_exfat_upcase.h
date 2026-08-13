/* Standard exFAT upcase mapping used by fatso/FatFs f_mkfs().
 *
 * The generated compressed upcase table has size 5836 and checksum
 * 0xe619d30d, matching Windows/macOS formatters. It is used only
 * when creating a new exFAT volume; runtime name conversion still
 * uses FatFs' normal Unicode helpers.
 */
#ifndef FATSO_EXFAT_UPCASE_H
#define FATSO_EXFAT_UPCASE_H

#define FATSO_EXFAT_UPCASE_SIZE 5836U
#define FATSO_EXFAT_UPCASE_SUM 0xe619d30dUL

static WCHAR fatso_exfat_upcase(WCHAR ch) {
  if (ch == 0x1ff3) {
    return ch;
  }
  if (ch == 0x1ffc) {
    return 0x1ff3;
  }
  return (WCHAR)ff_wtoupper(ch);
}

static int fatso_exfat_upcase_compress_identity(WCHAR ch) {
  return ch == 0x0587 || ch == 0x2185 || ch == 0x24ea || ch == 0x2d26;
}

#endif /* FATSO_EXFAT_UPCASE_H */
