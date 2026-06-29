#include <dos/dos.h>
#include <dos/filehandler.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fatso.h"

#define FORMAT_WORK_SIZE 8192

static BYTE format_work[FORMAT_WORK_SIZE];
static FATFS format_fs;

static void usage(void) {
  printf("usage:\n");
  printf("  fatso-format <mountname:> <fat|fat1216|fat32|exfat> <label> YES\n");
  printf("  fatso-format <device> <unit> <sectors> <fat|fat1216|fat32|exfat> "
         "<label> YES [flags]\n");
  printf("\n");
  printf("examples:\n");
  printf("  fatso-format FAT0: fat NEWLABEL YES\n");
  printf("  fatso-format uaehf.device 0 2880 fat FAT12TEST YES\n");
  printf("  fatso-format uaehf.device 1 32768 fat FAT16TEST YES\n");
  printf("  fatso-format uaehf.device 2 131072 fat32 FAT32TEST YES\n");
  printf("  fatso-format uaehf.device 3 131072 exfat EXFATTEST YES\n");
  printf("\n");
  printf("mode 'fat' lets FatFs choose FAT12/FAT16/FAT32 from volume "
         "geometry.\n");
  printf("This formats a raw/superfloppy volume and destroys existing "
         "data.\n");
}

static const char *fs_type_name(BYTE fs_type) {
  switch (fs_type) {
  case FS_FAT12:
    return "FAT12";
  case FS_FAT16:
    return "FAT16";
  case FS_FAT32:
    return "FAT32";
  case FS_EXFAT:
    return "exFAT";
  default:
    return "unknown";
  }
}

static void copy_bstr_to_c(char *dst, ULONG dst_size, BSTR bstr) {
  UBYTE *src;
  UBYTE len;

  if (dst_size == 0) {
    return;
  }
  dst[0] = '\0';
  if (bstr == 0) {
    return;
  }

  src = (UBYTE *)BADDR(bstr);
  if (src == NULL || TypeOfMem(src) == 0) {
    return;
  }

  len = src[0];
  if (len >= dst_size) {
    len = dst_size - 1;
  }
  memcpy(dst, &src[1], len);
  dst[len] = '\0';
}

static ULONG envec_value(struct DosEnvec *de, ULONG offset, ULONG fallback) {
  ULONG *table = (ULONG *)de;

  if (de == NULL || offset > table[DE_TABLESIZE]) {
    return fallback;
  }

  return table[offset];
}

static int resolve_mount_name(const char *mount_name, char *device,
                              ULONG device_size, ULONG *unit, ULONG *flags,
                              ULONG *sectors) {
  char name[64];
  struct DosList *dl;
  struct DeviceNode *dn;
  struct FileSysStartupMsg *startup;
  struct DosEnvec *de;
  ULONG surfaces;
  ULONG blocks_per_track;
  ULONG low_cyl;
  ULONG high_cyl;

  strncpy(name, mount_name, sizeof(name) - 1);
  name[sizeof(name) - 1] = '\0';
  if (strlen(name) > 0 && name[strlen(name) - 1] == ':') {
    name[strlen(name) - 1] = '\0';
  }

  dl = LockDosList(LDF_DEVICES | LDF_READ);
  if (dl == NULL) {
    return 0;
  }
  dl = FindDosEntry(dl, (STRPTR)name, LDF_DEVICES);
  if (dl == NULL) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  dn = (struct DeviceNode *)dl;
  if (dn->dn_Startup == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  startup = (struct FileSysStartupMsg *)BADDR(dn->dn_Startup);
  if (startup == NULL || TypeOfMem(startup) == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  de = (struct DosEnvec *)BADDR(startup->fssm_Environ);
  if (de == NULL || TypeOfMem(de) == 0) {
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return 0;
  }

  copy_bstr_to_c(device, device_size, startup->fssm_Device);
  *unit = startup->fssm_Unit;
  *flags = startup->fssm_Flags;
  surfaces = envec_value(de, DE_NUMHEADS, 1);
  blocks_per_track = envec_value(de, DE_BLKSPERTRACK, 1);
  low_cyl = envec_value(de, DE_LOWCYL, 0);
  high_cyl = envec_value(de, DE_UPPERCYL, 0);
  *sectors = high_cyl >= low_cyl
                 ? (high_cyl - low_cyl + 1) * surfaces * blocks_per_track
                 : 0;

  UnLockDosList(LDF_DEVICES | LDF_READ);
  return device[0] != '\0' && *sectors != 0;
}

static LONG setup_volume(const char *device, ULONG unit, ULONG flags,
                         ULONG sectors) {
  memset(&g_fatso_volume, 0, sizeof(g_fatso_volume));
  strncpy(g_fatso_volume.device_name, device,
          sizeof(g_fatso_volume.device_name) - 1);
  g_fatso_volume.unit = unit;
  g_fatso_volume.flags = flags;

  memset(&g_fatso_volume.de_copy, 0, sizeof(g_fatso_volume.de_copy));
  g_fatso_volume.de_copy.de_TableSize = DE_BOOTBLOCKS;
  g_fatso_volume.de_copy.de_SizeBlock = 128;
  g_fatso_volume.de_copy.de_SecOrg = 0;
  g_fatso_volume.de_copy.de_Surfaces = 1;
  g_fatso_volume.de_copy.de_SectorPerBlock = 1;
  g_fatso_volume.de_copy.de_BlocksPerTrack = 1;
  g_fatso_volume.de_copy.de_Reserved = 0;
  g_fatso_volume.de_copy.de_PreAlloc = 0;
  g_fatso_volume.de_copy.de_Interleave = 0;
  g_fatso_volume.de_copy.de_LowCyl = 0;
  g_fatso_volume.de_copy.de_HighCyl = sectors - 1;
  g_fatso_volume.de_copy.de_NumBuffers = 30;
  g_fatso_volume.de_copy.de_BufMemType = MEMF_PUBLIC;
  g_fatso_volume.de_copy.de_MaxTransfer = 0x1fe00;
  g_fatso_volume.de_copy.de_Mask = 0x7ffffffe;
  g_fatso_volume.de_copy.de_DosType = FATSO_DOSTYPE;
  g_fatso_volume.de = &g_fatso_volume.de_copy;

  return fatso_disk_open();
}

static int mode_to_fmt(const char *mode, BYTE *fmt_out, const char **want_out) {
  if (strcmp(mode, "fat") == 0 || strcmp(mode, "auto") == 0) {
    *fmt_out = FM_FAT | FM_FAT32 | FM_SFD;
    *want_out = "FAT12/FAT16/FAT32";
    return 1;
  }
  if (strcmp(mode, "fat1216") == 0 || strcmp(mode, "fat12") == 0 ||
      strcmp(mode, "fat16") == 0) {
    *fmt_out = FM_FAT | FM_SFD;
    *want_out = "FAT12/FAT16";
    return 1;
  }
  if (strcmp(mode, "fat32") == 0) {
    *fmt_out = FM_FAT32 | FM_SFD;
    *want_out = "FAT32";
    return 1;
  }
  if (strcmp(mode, "exfat") == 0) {
    *fmt_out = FM_EXFAT | FM_SFD;
    *want_out = "exFAT";
    return 1;
  }
  return 0;
}

int main(int argc, char **argv) {
  char resolved_device[256];
  const char *device;
  const char *mode;
  const char *label;
  const char *want;
  ULONG unit;
  ULONG sectors;
  ULONG flags = 0;
  LONG err;
  BYTE fmt;
  MKFS_PARM opt;
  FRESULT fr;
  BYTE detected_fs_type = 0;
  char fatfs_label[FF_MAX_LFN + 4];
  char converted_label[FF_MAX_LFN + 1];

  if (argc == 5) {
    if (strcmp(argv[4], "YES") != 0) {
      printf("Refusing to format without final YES argument.\n");
      usage();
      return RETURN_ERROR;
    }

    if (!resolve_mount_name(argv[1], resolved_device, sizeof(resolved_device),
                            &unit, &flags, &sectors)) {
      printf("Could not resolve mounted device '%s'.\n", argv[1]);
      return RETURN_FAIL;
    }
    device = resolved_device;
    mode = argv[2];
    label = argv[3];
  } else if (argc >= 7) {
    device = argv[1];
    unit = strtoul(argv[2], NULL, 0);
    sectors = strtoul(argv[3], NULL, 0);
    mode = argv[4];
    label = argv[5];
    if (argc > 7) {
      flags = strtoul(argv[7], NULL, 0);
    }

    if (strcmp(argv[6], "YES") != 0) {
      printf("Refusing to format without final YES argument.\n");
      usage();
      return RETURN_ERROR;
    }
  } else {
    usage();
    return RETURN_ERROR;
  }

  if (sectors == 0) {
    printf("Invalid sector count.\n");
    return RETURN_ERROR;
  }

  if (!mode_to_fmt(mode, &fmt, &want)) {
    printf("Unknown format mode '%s'.\n", mode);
    usage();
    return RETURN_ERROR;
  }

  printf("fatso-format device=%s unit=%lu sectors=%lu flags=%lu mode=%s "
         "label=%s\n",
         device, unit, sectors, flags, mode, label);
  printf("WARNING: formatting will destroy all existing data on this raw "
         "volume.\n");

  err = setup_volume(device, unit, flags, sectors);
  printf("fatso_disk_open err=%ld block_size=%lu block_count=%lu "
         "first_block=%lu\n",
         err, g_fatso_volume.block_size, g_fatso_volume.block_count,
         g_fatso_volume.first_block);
  if (err != 0) {
    return RETURN_FAIL;
  }

  memset(&opt, 0, sizeof(opt));
  opt.fmt = fmt;
  opt.n_fat = 2;
  opt.align = 1;
  opt.n_root = 512;
  opt.au_size = 0;

  printf("f_mkfs begin requested=%s fmt=0x%02lx...\n", want, (ULONG)opt.fmt);
  memset(format_work, 0, sizeof(format_work));
  fr = f_mkfs(FATSO_FATFS_DRIVE, &opt, format_work, sizeof(format_work));
  printf("f_mkfs result=%ld\n", (LONG)fr);
  if (fr != FR_OK) {
    fatso_disk_close();
    return RETURN_FAIL;
  }

  memset(&format_fs, 0, sizeof(format_fs));
  fr = f_mount(&format_fs, FATSO_FATFS_DRIVE, 1);
  printf("f_mount result=%ld\n", (LONG)fr);
  if (fr != FR_OK) {
    fatso_disk_close();
    return RETURN_FAIL;
  }

  if (!fatso_amiga_to_fatfs(converted_label, sizeof(converted_label), label) ||
      strlen(converted_label) + 3 >= sizeof(fatfs_label)) {
    printf("Invalid label '%s'.\n", label);
    f_unmount(FATSO_FATFS_DRIVE);
    fatso_disk_close();
    return RETURN_FAIL;
  }
  strcpy(fatfs_label, FATSO_FATFS_DRIVE);
  strcat(fatfs_label, converted_label);
  fr = f_setlabel(fatfs_label);
  printf("f_setlabel result=%ld\n", (LONG)fr);
  if (fr != FR_OK) {
    f_unmount(FATSO_FATFS_DRIVE);
    fatso_disk_close();
    return RETURN_FAIL;
  }

  err = fatso_disk_sync();
  printf("fatso_disk_sync err=%ld\n", err);

  f_unmount(FATSO_FATFS_DRIVE);
  fatso_disk_close();

  if (err != 0) {
    return RETURN_FAIL;
  }

  err = setup_volume(device, unit, flags, sectors);
  if (err != 0) {
    printf("verify open err=%ld\n", err);
    return RETURN_FAIL;
  }
  memset(&format_fs, 0, sizeof(format_fs));
  fr = f_mount(&format_fs, FATSO_FATFS_DRIVE, 1);
  if (fr == FR_OK) {
    detected_fs_type = format_fs.fs_type;
  }
  printf("verify f_mount result=%ld fs=%s csize=%lu n_fatent=%lu\n", (LONG)fr,
         fr == FR_OK ? fs_type_name(detected_fs_type) : "(none)",
         fr == FR_OK ? (ULONG)format_fs.csize : 0,
         fr == FR_OK ? (ULONG)format_fs.n_fatent : 0);
  f_unmount(FATSO_FATFS_DRIVE);
  fatso_disk_close();

  if (fr != FR_OK) {
    return RETURN_FAIL;
  }

  printf("FORMAT OK: %s\n", fs_type_name(detected_fs_type));
  return RETURN_OK;
}
