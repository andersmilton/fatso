# fatso - AmigaOS FAT/exFAT filehandler.
# Copyright (c) 2026 Anders Milton/UHC.
# SPDX-License-Identifier: MIT
# Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.

CROSS_COMPILE ?= m68k-amigaos-
CC = $(CROSS_COMPILE)gcc
CPUFLAGS ?= -m68000
CRTFLAGS ?= -mcrt=nix20
LTOFLAGS ?= -flto=auto
LTO_LINKERFLAGS ?= -fuse-linker-plugin
CPPFLAGS ?= -Ibuild
CFLAGS ?= $(CPUFLAGS) $(CRTFLAGS) $(LTOFLAGS) -std=c99 -Os
ASFLAGS ?= $(CPUFLAGS)
LDFLAGS ?= $(CPUFLAGS) $(CRTFLAGS) $(LTOFLAGS) $(LTO_LINKERFLAGS) -s
HANDLER_LDFLAGS ?= $(CPUFLAGS) $(CRTFLAGS) $(LTOFLAGS) $(LTO_LINKERFLAGS) -nostartfiles -s \
	-Wl,-T,tools/fatso-gcc.ld
REQUIRE_LTO ?= 1
DEBUG_BREAKPOINT ?= 1
DEBUG_DOS_TYPE ?= 0x44424730

ifeq ($(REQUIRE_LTO),1)
ifeq ($(strip $(LTOFLAGS)),)
$(error LTO disabled via empty LTOFLAGS. Set REQUIRE_LTO=0 if you explicitly want non-LTO builds.)
endif
endif
NDK32_ROOT ?= /opt/vbcc/NDK/NDK3.2
LHA ?= /opt/homebrew/bin/lha
PYTHON ?= python3
VERSION := $(shell cat VERSION)
DIST_DIR := dist/fatso-$(VERSION)
DIST_LHA := dist/fatso-$(VERSION).lha

OBJS = \
	build/handler.o \
	build/amiga_diskio.o \
	build/objects.o \
	build/debuglog.o \
	build/charset.o \
	build/ffsystem_amiga.o \
	build/ff.o \
	build/ffunicode.o

HANDLER_STARTUP_OBJ = build/handler_startup.o

PROBE_OBJS = \
	build/probe_dispatch.o \
	build/probe_io.o \
	build/probe_fatfs.o \
	build/probe_partscan.o \
	build/probe_rdbscan.o \
	build/probe_dntrace.o \
	build/probe_fsrestrace.o \
	build/probe_voltrace.o \
	build/probe_dostest.o \
	build/probe_wbtrace.o

all: build/fatso build/fatso-probe build/fatso-format build/fatso-mount build/fatso-disco

build:
	mkdir -p build

build/version.h: VERSION | build
	@ver=`cat VERSION`; \
	{ \
	  echo '#ifndef FATSO_VERSION_H'; \
	  echo '#define FATSO_VERSION_H'; \
	  echo "#define FATSO_VERSION \"$$ver\""; \
	  echo '#define FATSO_AMIGA_VERSION "0.1"'; \
	  echo '#define FATSO_VERSION_DATE "12.08.2026"'; \
	  echo '#define FATSO_VER_STRING "$$VER: fatso 0.1 (12.08.2026) fatso '""$$ver""'"'; \
	  echo '#endif'; \
	} > $@

build/handler.o: src/handler.c src/fatso.h build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/handler.c -o $@

build/amiga_diskio.o: src/amiga_diskio.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/amiga_diskio.c -o $@

build/objects.o: src/objects.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/objects.c -o $@

build/debuglog.o: src/debuglog.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/debuglog.c -o $@

build/charset.o: src/charset.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/charset.c -o $@

build/ffsystem_amiga.o: src/ffsystem_amiga.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/ffsystem_amiga.c -o $@

build/ff.o: fatfs/ff.c fatfs/ff.h fatfs/fatso_ff_state.h fatfs/ffconf.h fatfs/exfat_upcase.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c fatfs/ff.c -o $@

build/ffunicode.o: fatfs/ffunicode.c fatfs/ff.h fatfs/ffconf.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c fatfs/ffunicode.c -o $@

$(HANDLER_STARTUP_OBJ): src/handler_startup.S | build
	$(CC) $(CPPFLAGS) $(ASFLAGS) -c $< -o $@

# Keep the distributed handler RDB-import friendly too: one stripped hunk with
# no optional HUNK_SYMBOL records.  Normal LoadSeg() accepts this shape, and the
# stricter expansion/RDB importer requires it for embedded LSEG payloads.
build/fatso: $(HANDLER_STARTUP_OBJ) $(OBJS) tools/fatso-gcc.ld
	$(CC) $(HANDLER_LDFLAGS) $(HANDLER_STARTUP_OBJ) $(OBJS) -o $@


build/probe_dispatch.o: src/probe_dispatch.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/probe_dispatch.c -o $@

build/probe_io.o: src/probe.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_io_main -c src/probe.c -o $@

build/probe_fatfs.o: src/fatfs_probe.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_fatfs_main -c src/fatfs_probe.c -o $@

build/probe_partscan.o: src/partscan.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_partscan_main -c src/partscan.c -o $@

build/probe_rdbscan.o: src/rdbscan.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_rdbscan_main -c src/rdbscan.c -o $@

build/probe_dntrace.o: src/dntrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_dntrace_main -c src/dntrace.c -o $@

build/probe_fsrestrace.o: src/fsrestrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_fsrestrace_main -c src/fsrestrace.c -o $@

build/probe_voltrace.o: src/voltrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_voltrace_main -c src/voltrace.c -o $@

build/probe_dostest.o: src/dostest.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_dostest_main -c src/dostest.c -o $@

build/probe_wbtrace.o: src/wbtrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_wbtrace_main -c src/wbtrace.c -o $@

build/fatso-probe: $(PROBE_OBJS) build/amiga_diskio.o build/debuglog.o build/charset.o build/ffsystem_amiga.o build/ff.o build/ffunicode.o | build
	$(CC) $(LDFLAGS) $(PROBE_OBJS) build/amiga_diskio.o build/debuglog.o build/charset.o build/ffsystem_amiga.o build/ff.o build/ffunicode.o -o $@

build/fatso-format: src/format.c src/fatso.h src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/format.c src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c -o $@

build/fatso-addfs: src/addfs.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/addfs.c -o $@

build/fatso-patchdn: src/patchdn.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/patchdn.c -o $@

build/fatso-mount: src/mount.c src/fatso.h src/amiga_diskio.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/mount.c src/amiga_diskio.c -o $@

build/fatso-disco: src/disco.c src/fatso.h src/amiga_diskio.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/disco.c src/amiga_diskio.c -o $@

release: clean all
	rm -rf $(DIST_DIR) $(DIST_DIR).info $(DIST_LHA)
	mkdir -p $(DIST_DIR)/C $(DIST_DIR)/L $(DIST_DIR)/DOSDrivers/MBR $(DIST_DIR)/DOSDrivers/Examples
	cp icons/fatso-drawer.info $(DIST_DIR).info
	cp build/fatso $(DIST_DIR)/L/fatso
	cp build/fatso-format build/fatso-probe build/fatso-mount build/fatso-disco $(DIST_DIR)/C/
	cp icons/fatso-mount.info $(DIST_DIR)/C/fatso-mount.info
	cp VERSION LICENSE THIRD_PARTY_NOTICES docs/fatso.guide docs/fatso.guide.info scripts/Install-fatso $(DIST_DIR)/
	cp misc/DOSDrivers/FAT12 misc/DOSDrivers/FAT16 misc/DOSDrivers/FAT32 misc/DOSDrivers/EXFAT $(DIST_DIR)/DOSDrivers/
	cp misc/DOSDrivers/MBR/MBR12 misc/DOSDrivers/MBR/MBR16 misc/DOSDrivers/MBR/MBR32 misc/DOSDrivers/MBR/MBREXF $(DIST_DIR)/DOSDrivers/MBR/
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBR12.info
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBR16.info
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBR32.info
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBREXF.info
	cp $(NDK32_ROOT)/mumanual/c_sources.info $(DIST_DIR)/C.info
	cp $(NDK32_ROOT)/mumanual/include.info $(DIST_DIR)/L.info
	cp $(NDK32_ROOT)/mumanual/manual.info $(DIST_DIR)/DOSDrivers.info
	cp $(NDK32_ROOT)/mumanual/autodocs.info $(DIST_DIR)/DOSDrivers/MBR.info
	cp $(NDK32_ROOT)/mumanual/shell_only.info $(DIST_DIR)/DOSDrivers/Examples.info
	cp misc/DOSDrivers/Examples/fatso.mount.example misc/DOSDrivers/Examples/fatso.mount.example.info $(DIST_DIR)/DOSDrivers/Examples/
	cp misc/DOSDrivers/Examples/fatso-hdf.mount.example misc/DOSDrivers/Examples/fatso-hdf.mount.example.info $(DIST_DIR)/DOSDrivers/Examples/
	$(PYTHON) tools/make_lha_lh0.py $(DIST_LHA) $(DIST_DIR)



diag: CFLAGS += -DFATSO_DIAG_NO_FATFS

diag: clean build/fatso build/fatso-probe

# Safe debug/tool rebuild.  Do not enable DOS-file logging in the handler here:
# logging to SYS:fatso.log from inside packet handling can reenter DOS and make
# Workbench rename/delete paths crash.
debug: clean build/fatso build/fatso-probe build/fatso-format build/fatso-mount build/fatso-disco

# Amiberry handler-startup diagnosis. The selected checkpoint compiles to one
# m68k ILLEGAL instruction; use `il 10` in Amiberry before resetting. This is
# intentionally separate from debug logging so it is safe inside DOS packet
# handling. Select a checkpoint with DEBUG_BREAKPOINT=0..11 (see handler.c).
debug-break: CPPFLAGS += -DFATSO_DEBUG_BREAKPOINT=$(DEBUG_BREAKPOINT)
debug-break: clean build/fatso

debug-break-image: debug-break
	$(PYTHON) tools/make_hybrid_mbr_rdb.py \
		--filesystem build/fatso \
		--dos-type $(DEBUG_DOS_TYPE) \
		--output misc/hybrid_mbr_rdb-break$(DEBUG_BREAKPOINT).hdf

# Explicitly unsafe diagnostic build.  Use only for narrow CLI/emulator tests,
# not for Workbench interaction.
unsafe-log: CFLAGS += -DFATSO_UNSAFE_DOS_LOG
unsafe-log: clean build/fatso build/fatso-probe build/fatso-format build/fatso-mount build/fatso-disco

clean:
	rm -rf build
