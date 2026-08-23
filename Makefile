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
CPPFLAGS ?=
CFLAGS ?= $(CPUFLAGS) $(CRTFLAGS) $(LTOFLAGS) -std=c99 -Os
ASFLAGS ?= $(CPUFLAGS)
LDFLAGS ?= $(CPUFLAGS) $(CRTFLAGS) $(LTOFLAGS) $(LTO_LINKERFLAGS) -s
HANDLER_LDFLAGS ?= $(CPUFLAGS) $(CRTFLAGS) $(LTOFLAGS) $(LTO_LINKERFLAGS) -nostartfiles -s \
		-Wl,-T,tools/fatso-gcc.ld
DEVICE_LDFLAGS ?= $(CPUFLAGS) $(CRTFLAGS) $(LTOFLAGS) $(LTO_LINKERFLAGS) \
		-nostartfiles -s -Wl,-e,_start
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
HOSTCC ?= cc
HOSTCFLAGS ?= -std=c99 -O2 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64
VERSION := $(shell cat VERSION)
DIST_DIR := dist/fatso-$(VERSION)
DIST_LHA := dist/fatso-$(VERSION).lha
DIAG_DIST_DIR := dist/fatso-diag-$(VERSION)
DIAG_DIST_LHA := dist/fatso-diag-$(VERSION).lha
ADF_DIST_DIR := dist/fatso-complete-$(VERSION)
ADF_DIST_ADF := dist/fatso-complete-$(VERSION).adf
XDFTOOL ?= xdftool

CFD_DIR := third_party/cfd
CFD_SOURCE_SHA256 := ad61b5939d32d053e03ccfdcdcb6e690d91a28a22331f2a505369abd4fe5ecef
CFD_DEVICE_68000_SHA256 := 45e15b0a320af84b5fdc77e484bf9168f06068d098ff4995c23fcf14ba839d57
CFD_DEVICE_68020_SHA256 := 623e0707a17e943b2a047c670ba2e8416a4fdf82cdc7a85e79c29ed6f22c2c94
CFD_LICENSE_SHA256 := 20c17d8b8c48a600800dfd14f95d5cb9ff47066a9641ddeab48dc54aec96e331
CFD_README_SHA256 := 6230cffcdab199c613af4fda1f4336fe98e10a2faca5426e1e22acde0a547824

HASPCMCIA_DIR := third_party/haspcmcia
HASPCMCIA_SHA256 := 9dbfb18c4bcdbad05376a5e6c0be3df5556d5cacf5e6c629b9987c201bed21e8
HASPCMCIA_LICENSE_SHA256 := ccf5601f04bc5da616b903b65ee4bb5c5fad08820ab0f685b39f9505071c4472

INSTALLER_GENERATOR_SOURCES := tools/make_installers.py \
	$(wildcard installer/*.py installer/components/*.py)
INSTALLER_SCRIPTS := installer/generated/Install-fatso \
	installer/generated/Install-fatso-diag \
	installer/generated/Install-fatso-complete

GUIDE_GENERATOR_SOURCES := tools/make_guides.py \
	$(wildcard guide/src/*.in guide/src/shared/*.inc)
GUIDES := guide/generated/fatso.guide guide/generated/fatso-diag.guide

FATFS_DIR := third_party/fatfs
FATFS_SRC := $(FATFS_DIR)/source
FATFS_REV := c3362867806263a476c0719cc5b23cc75ae3981b
FATFS_GEN := build/generated/fatfs
FATFS_PATCH := patches/fatfs/ff.c.patch
FATFS_CONFIG := config/fatfs/fatso_ffconf.h
FATFS_STATE_H := src/fatfs/fatso_ff_state.h
FATFS_DISKIO_H := src/fatfs/fatso_ff_diskio.h
FATFS_UPCASE_H := src/fatfs/fatso_exfat_upcase.h
FATFS_CPPFLAGS := -I$(FATFS_SRC) -Isrc/fatfs -include $(FATFS_CONFIG)
FATFS_HEADERS := $(FATFS_SRC)/ff.h $(FATFS_SRC)/diskio.h \
	$(FATFS_SRC)/ffconf.h $(FATFS_CONFIG) $(FATFS_STATE_H) \
	$(FATFS_DISKIO_H)
FATSO_HEADER_DEPS := src/fatso.h $(FATFS_HEADERS)

override CPPFLAGS += -Ibuild -Isrc $(FATFS_CPPFLAGS)

FATFS_REQUIRED_GOALS := $(if $(MAKECMDGOALS),$(filter-out clean,$(MAKECMDGOALS)),all)
ifneq ($(strip $(FATFS_REQUIRED_GOALS)),)
ifeq ($(wildcard $(FATFS_SRC)/ff.c),)
$(error FatFs submodule is missing. Run: git submodule update --init --recursive third_party/fatfs)
endif
endif

.DELETE_ON_ERROR:

OBJS = \
	build/handler.o \
	build/amiga_diskio.o \
	build/io_limits.o \
	build/objects.o \
	build/debuglog.o \
	build/charset.o \
	build/ffsystem_amiga.o \
	build/ff.o \
	build/ffunicode.o

HANDLER_STARTUP_OBJ = build/handler_startup.o
DEVICE_STARTUP_OBJ = build/fatso_device_startup.o
DEVICE_OBJ = build/fatso_device.o
DEVICE_CLASSIFY_OBJ = build/fatso_media_classify.o
TEST_DEVICE_STARTUP_OBJ = build/fatso_test_device_startup.o
TEST_DEVICE_OBJ = build/fatso_test_device.o

DIAG_TOOLS = build/fatso-diag build/fatso-check build/fatso-fstest \
		build/fatso-devtest build/fatso-inspect build/fatso-wbtest
ICON_SOURCES := icons/Fatso.info icons/Fatso\ Diagnostics.info \
	icons/Fatso\ Installer.info icons/Fatso\ Diag.\ Installer.info \
	icons/FatsoToolBox.info icons/FatsoToolBox\ Installer.info \
	docs/fatso.guide.info docs/fatso-diag.guide.info
GENERATED_ICON_DIR := build/generated/icons
GENERATED_ICONS := $(addprefix $(GENERATED_ICON_DIR)/,fatso-drawer.info \
	fatso-diag-drawer.info fatso-mount.info fatso-diag.info \
	Install-fatso.info Install-fatso-diag.info Install-fatso-complete.info \
	fatso-manual.info fatso-diag-manual.info fatso-complete-manual.info \
	fatso-complete-diag-manual.info Disk.info)

.PHONY: all check-fatfs-submodule check-cfd check-guides check-haspcmcia \
	check-icons check-installers check-overflow clean release release-diag release-adf \
	release-all diag diag-tools debug debug-break debug-break-image device-proof \
	test-device test-images test-images-repro unsafe-log

all: check-fatfs-submodule build/fatso build/fatso-format build/fatso-mount build/fatso-monitor

diag-tools: $(DIAG_TOOLS)

check-fatfs-submodule:
	@test "`git -C $(FATFS_DIR) rev-parse HEAD 2>/dev/null`" = "$(FATFS_REV)" || { \
		echo "FatFs submodule is not at $(FATFS_REV)." >&2; \
		echo "Run: git submodule update --init --recursive third_party/fatfs" >&2; \
		exit 1; \
	}
	@test -z "`git -C $(FATFS_DIR) status --porcelain --untracked-files=all -- source`" || { \
		echo "FatFs submodule has local source modifications; refusing to build." >&2; \
		exit 1; \
	}

check-cfd:
	@$(PYTHON) -c 'from hashlib import sha256; from pathlib import Path; expected = {"cfd-v20260614-source.tar.gz": "$(CFD_SOURCE_SHA256)", "compactflash-68000.device": "$(CFD_DEVICE_68000_SHA256)", "compactflash-68020.device": "$(CFD_DEVICE_68020_SHA256)", "LICENSE": "$(CFD_LICENSE_SHA256)", "cfd.readme": "$(CFD_README_SHA256)"}; actual = {name: sha256((Path("$(CFD_DIR)") / name).read_bytes()).hexdigest() for name in expected}; assert actual == expected, actual'
	@strings $(CFD_DIR)/compactflash-68000.device | grep -Fq '$$VER: compactflash.device 1.44 (04.06.2026) [68000]'
	@strings $(CFD_DIR)/compactflash-68020.device | grep -Fq '$$VER: compactflash.device 1.44 (04.06.2026) [68020]'

check-haspcmcia:
	@$(PYTHON) -c 'from hashlib import sha256; from pathlib import Path; expected = {"HasPCMCIA": "$(HASPCMCIA_SHA256)", "LICENSE": "$(HASPCMCIA_LICENSE_SHA256)"}; actual = {name: sha256((Path("$(HASPCMCIA_DIR)") / name).read_bytes()).hexdigest() for name in expected}; assert actual == expected, actual'
	@strings $(HASPCMCIA_DIR)/HasPCMCIA | grep -Fq '$$VER: HasPCMCIA 1.0 (22.08.2026)'

build: | check-fatfs-submodule
	mkdir -p build

$(FATFS_GEN):
	mkdir -p $@

build/version.h: VERSION | build
	@ver=`cat VERSION`; \
	{ \
	  echo '#ifndef FATSO_VERSION_H'; \
	  echo '#define FATSO_VERSION_H'; \
	  echo "#define FATSO_VERSION \"$$ver\""; \
	  echo '#define FATSO_AMIGA_VERSION "0.1"'; \
	  echo '#define FATSO_VERSION_DATE "16.08.2026"'; \
	  echo '#define FATSO_VER_STRING "$$VER: fatso 0.1 (16.08.2026) fatso '""$$ver""'"'; \
	  echo '#endif'; \
	} > $@

build/handler.o: src/handler.c $(FATSO_HEADER_DEPS) src/io_limits.h src/trace.h build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/handler.c -o $@

build/amiga_diskio.o: src/amiga_diskio.c $(FATSO_HEADER_DEPS) src/io_limits.h src/trace.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/amiga_diskio.c -o $@

build/io_limits.o: src/io_limits.c src/io_limits.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/io_limits.c -o $@

build/objects.o: src/objects.c $(FATSO_HEADER_DEPS) src/trace.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/objects.c -o $@

build/debuglog.o: src/debuglog.c $(FATSO_HEADER_DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/debuglog.c -o $@

build/charset.o: src/charset.c $(FATSO_HEADER_DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/charset.c -o $@

build/ffsystem_amiga.o: src/ffsystem_amiga.c $(FATSO_HEADER_DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c src/ffsystem_amiga.c -o $@

$(FATFS_GEN)/ff.c: $(FATFS_SRC)/ff.c $(FATFS_PATCH) $(FATFS_CONFIG) \
		$(FATFS_STATE_H) $(FATFS_DISKIO_H) $(FATFS_UPCASE_H) | check-fatfs-submodule $(FATFS_GEN)
	cp $(FATFS_SRC)/ff.c $@
	$(PYTHON) -c 'from pathlib import Path; p = Path("$@"); p.write_bytes(p.read_bytes().replace(b"\r\n", b"\n"))'
	git apply --check --unidiff-zero --directory=$(FATFS_GEN) $(FATFS_PATCH)
	git apply --unidiff-zero --directory=$(FATFS_GEN) $(FATFS_PATCH)

build/ff.o: $(FATFS_GEN)/ff.c $(FATFS_HEADERS) $(FATFS_UPCASE_H) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $(FATFS_GEN)/ff.c -o $@

build/ffunicode.o: $(FATFS_SRC)/ffunicode.c $(FATFS_SRC)/ff.h \
		$(FATFS_SRC)/ffconf.h $(FATFS_CONFIG) | check-fatfs-submodule build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $(FATFS_SRC)/ffunicode.c -o $@

$(HANDLER_STARTUP_OBJ): src/handler_startup.S | build
	$(CC) $(CPPFLAGS) $(ASFLAGS) -c $< -o $@

# Keep the distributed handler RDB-import friendly too: one stripped hunk with
# no optional HUNK_SYMBOL records.  Normal LoadSeg() accepts this shape, and the
# stricter expansion/RDB importer requires it for embedded LSEG payloads.
build/fatso: $(HANDLER_STARTUP_OBJ) $(OBJS) tools/fatso-gcc.ld
	$(CC) $(HANDLER_LDFLAGS) $(HANDLER_STARTUP_OBJ) $(OBJS) -o $@

$(DEVICE_STARTUP_OBJ): src/device/fatso_device_startup.S | build
	$(CC) $(CPPFLAGS) $(ASFLAGS) -c $< -o $@

$(DEVICE_OBJ): src/device/fatso_device.c src/device/fatso_device.h src/device/fatso_media_classify.h build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(DEVICE_CLASSIFY_OBJ): src/device/fatso_media_classify.c src/device/fatso_media_classify.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/fatso.device: $(DEVICE_STARTUP_OBJ) $(DEVICE_OBJ) $(DEVICE_CLASSIFY_OBJ)
	$(CC) $(DEVICE_LDFLAGS) $(DEVICE_STARTUP_OBJ) $(DEVICE_OBJ) $(DEVICE_CLASSIFY_OBJ) -o $@

build/fatso_test_device_startup.o: src/test_device/fatso_test_device_startup.S | build
	$(CC) $(CPPFLAGS) $(ASFLAGS) -c $< -o $@

build/fatso_test_device.o: src/test_device/fatso_test_device.c src/test_device/fatso_test_device.h build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/fatso-test.device: $(TEST_DEVICE_STARTUP_OBJ) $(TEST_DEVICE_OBJ)
	$(CC) $(DEVICE_LDFLAGS) $(TEST_DEVICE_STARTUP_OBJ) $(TEST_DEVICE_OBJ) -o $@

build/fatso-devproxy: src/probe/device_proxy.c src/test_device/fatso_test_device.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@

build/fatso-iostatus: src/probe/iostatus.c src/fatso.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@

test-device: build/fatso-test.device build/fatso-devtest build/fatso-check build/fatso-devproxy build/fatso-iostatus

build/device-classify-test: src/host/device_classify_test.c src/device/fatso_media_classify.c src/device/fatso_media_classify.h | build
	$(HOSTCC) $(HOSTCFLAGS) -Isrc src/host/device_classify_test.c src/device/fatso_media_classify.c -o $@

device-proof: build/fatso.device build/device-classify-test
	build/device-classify-test


build/diag.o: src/probe/diag.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/check_dispatch.o: src/probe/check_dispatch.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/fstest_dispatch.o: src/probe/fstest_dispatch.c $(FATSO_HEADER_DEPS) build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/devtest_dispatch.o: src/probe/devtest_dispatch.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/inspect_dispatch.o: src/probe/inspect_dispatch.c $(FATSO_HEADER_DEPS) build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/wbtest_dispatch.o: src/probe/wbtest_dispatch.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/probe_io.o: src/probe/probe.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_io_main -c src/probe/probe.c -o $@

build/probe_iobench.o: src/probe/iobench.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_iobench_main -c $< -o $@

build/probe_device_queue.o: src/probe/device_queue.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_device_queue_main -c $< -o $@

build/probe_device_route.o: src/probe/device_route.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_device_route_main -c $< -o $@

build/probe_device_hook.o: src/probe/device_hook.c src/device/fatso_device.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_device_hook_main -c $< -o $@

build/probe_fatfs.o: src/probe/fatfs_probe.c $(FATSO_HEADER_DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_fatfs_main -c src/probe/fatfs_probe.c -o $@

build/probe_partscan.o: src/probe/partscan.c $(FATSO_HEADER_DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_partscan_main -c src/probe/partscan.c -o $@

build/probe_rdbscan.o: src/probe/rdbscan.c $(FATSO_HEADER_DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_rdbscan_main -c src/probe/rdbscan.c -o $@

build/probe_dntrace.o: src/probe/dntrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_dntrace_main -c src/probe/dntrace.c -o $@

build/probe_fsrestrace.o: src/probe/fsrestrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_fsrestrace_main -c src/probe/fsrestrace.c -o $@

build/probe_voltrace.o: src/probe/voltrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_voltrace_main -c src/probe/voltrace.c -o $@

build/probe_dostest.o: src/probe/dostest.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_dostest_main -c src/probe/dostest.c -o $@

build/probe_epoch.o: src/probe/epoch.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_epoch_main -c src/probe/epoch.c -o $@

build/probe_wbtrace.o: src/probe/wbtrace.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_wbtrace_main -c src/probe/wbtrace.c -o $@

build/probe_iostatus.o: src/probe/iostatus.c $(FATSO_HEADER_DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_iostatus_main -c src/probe/iostatus.c -o $@

build/probe_device_proxy.o: src/probe/device_proxy.c src/test_device/fatso_test_device.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_probe_device_proxy_main -c src/probe/device_proxy.c -o $@

build/fatso-diag: build/diag.o | build
	$(CC) $(LDFLAGS) $< -o $@

build/fatso-check: build/check_dispatch.o build/probe_iostatus.o | build
	$(CC) $(LDFLAGS) $^ -o $@

build/fatso-fstest: build/fstest_dispatch.o build/probe_fatfs.o build/probe_dostest.o \
		build/amiga_diskio.o build/io_limits.o build/debuglog.o build/charset.o \
		build/ffsystem_amiga.o build/ff.o build/ffunicode.o | build
	$(CC) $(LDFLAGS) $^ -o $@

build/fatso-devtest: build/devtest_dispatch.o build/probe_io.o \
		build/probe_iobench.o build/probe_device_queue.o build/probe_device_route.o \
		build/probe_device_hook.o build/probe_device_proxy.o | build
	$(CC) $(LDFLAGS) $^ -o $@

build/fatso-inspect: build/inspect_dispatch.o build/probe_partscan.o \
		build/probe_rdbscan.o build/probe_dntrace.o build/probe_fsrestrace.o \
		build/probe_voltrace.o build/amiga_diskio.o build/io_limits.o \
		build/debuglog.o | build
	$(CC) $(LDFLAGS) $^ -o $@

build/fatso-wbtest: build/wbtest_dispatch.o build/probe_epoch.o \
		build/probe_wbtrace.o | build
	$(CC) $(LDFLAGS) $^ -o $@

build/format_mirror_rdb.o: src/tool/mirror_rdb.c $(FATSO_HEADER_DEPS) \
		src/device/fatso_media_classify.h build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dmain=fatso_format_mirror_rdb_main -c $< -o $@

build/fatso-format: src/tool/format.c build/format_mirror_rdb.o $(FATSO_HEADER_DEPS) \
		src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c \
		$(DEVICE_CLASSIFY_OBJ) build/ff.o build/ffunicode.o build/io_limits.o \
		build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/tool/format.c \
		build/format_mirror_rdb.o src/amiga_diskio.c src/debuglog.c src/charset.c \
		src/ffsystem_amiga.c $(DEVICE_CLASSIFY_OBJ) build/io_limits.o build/ff.o \
		build/ffunicode.o -o $@

build/fatso-addfs: src/mount/addfs.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/mount/addfs.c -o $@

build/fatso-patchdn: src/mount/patchdn.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/mount/patchdn.c -o $@

build/fatso-mount: src/mount/mount.c src/mount/rdb_mount.c $(FATSO_HEADER_DEPS) src/amiga_diskio.c build/io_limits.o build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/mount/mount.c src/mount/rdb_mount.c src/amiga_diskio.c build/io_limits.o -o $@

build/fatso-monitor: src/mount/monitor.c build/version.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -o $@


build/io-limits-test: src/host/io_limits_test.c src/io_limits.c src/io_limits.h | build
	$(HOSTCC) $(HOSTCFLAGS) -Isrc src/host/io_limits_test.c src/io_limits.c -o $@

check-overflow: build/io-limits-test
	build/io-limits-test

build/fatso-host-format: src/host/fatfs_format.c $(FATFS_GEN)/ff.c \
		$(FATFS_HEADERS) $(FATFS_UPCASE_H) $(FATFS_SRC)/ffunicode.c | build
	$(HOSTCC) $(HOSTCFLAGS) -I$(FATFS_GEN) $(FATFS_CPPFLAGS) \
		src/host/fatfs_format.c $(FATFS_GEN)/ff.c $(FATFS_SRC)/ffunicode.c -o $@

test-images: build/fatso-host-format build/fatso
	$(PYTHON) tools/regenerate_test_images.py

test-images-repro: build/fatso-host-format build/fatso
	rm -rf build/test-images-a build/test-images-b
	$(PYTHON) tools/regenerate_test_images.py --output-dir build/test-images-a
	$(PYTHON) tools/regenerate_test_images.py --output-dir build/test-images-b
	cmp build/test-images-a/manifest.json build/test-images-b/manifest.json
	@for image in fat12_1440K.hdf fat16_16M.hdf fat32_64M.hdf exfat64M.hdf mbr_mixed.hdf hybrid_mbr_rdb.hdf; do \
		cmp build/test-images-a/$$image build/test-images-b/$$image || exit 1; \
	done
	@echo "test-image regeneration is byte-for-byte reproducible"

installer/generated/%: VERSION $(INSTALLER_GENERATOR_SOURCES)
	$(PYTHON) tools/make_installers.py installer/generated --target $(@F)

check-installers: $(INSTALLER_SCRIPTS)
	$(PYTHON) tools/make_installers.py --validate-only

guide/generated/%: $(GUIDE_GENERATOR_SOURCES)
	$(PYTHON) tools/make_guides.py guide/generated --target $(@F)

check-guides: $(GUIDES)
	$(PYTHON) tools/make_guides.py --validate-only

$(GENERATED_ICON_DIR)/%.info: VERSION $(ICON_SOURCES) tools/make_installer_icons.py
	$(PYTHON) tools/make_installer_icons.py $(GENERATED_ICON_DIR) --target $(@F)

check-icons: $(GENERATED_ICONS)
	$(PYTHON) tools/make_installer_icons.py --validate-only

release: all installer/generated/Install-fatso guide/generated/fatso.guide \
	$(GENERATED_ICON_DIR)/fatso-drawer.info \
	$(GENERATED_ICON_DIR)/fatso-mount.info \
	$(GENERATED_ICON_DIR)/Install-fatso.info \
	$(GENERATED_ICON_DIR)/fatso-manual.info
	rm -rf $(DIST_DIR) $(DIST_DIR).info $(DIST_LHA)
	mkdir -p $(DIST_DIR)/C $(DIST_DIR)/L $(DIST_DIR)/DOSDrivers/MBR \
		$(DIST_DIR)/DOSDrivers/Examples
	cp $(GENERATED_ICON_DIR)/fatso-drawer.info $(DIST_DIR).info
	cp build/fatso $(DIST_DIR)/L/fatso
	cp build/fatso-format build/fatso-mount build/fatso-monitor $(DIST_DIR)/C/
	cp $(GENERATED_ICON_DIR)/fatso-mount.info $(DIST_DIR)/C/fatso-mount.info
	cp VERSION LICENSE THIRD_PARTY_NOTICES $(DIST_DIR)/
	cp guide/generated/fatso.guide "$(DIST_DIR)/Fatso Manual"
	cp $(GENERATED_ICON_DIR)/fatso-manual.info "$(DIST_DIR)/Fatso Manual.info"
	cp installer/generated/Install-fatso "$(DIST_DIR)/Install Fatso"
	cp $(GENERATED_ICON_DIR)/Install-fatso.info "$(DIST_DIR)/Install Fatso.info"
	cp misc/DOSDrivers/FAT12 misc/DOSDrivers/FAT16 misc/DOSDrivers/FAT32 misc/DOSDrivers/EXFAT $(DIST_DIR)/DOSDrivers/
	cp misc/DOSDrivers/MBR/MBR12 misc/DOSDrivers/MBR/MBR16 misc/DOSDrivers/MBR/MBR32 misc/DOSDrivers/MBR/MBREXF $(DIST_DIR)/DOSDrivers/MBR/
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBR12.info
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBR16.info
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBR32.info
	cp $(NDK32_ROOT)/mutools/mulink.readme.info $(DIST_DIR)/DOSDrivers/MBR/MBREXF.info
	cp $(NDK32_ROOT)/mumanual/autodocs.info $(DIST_DIR)/DOSDrivers/MBR.info
	cp $(NDK32_ROOT)/mumanual/shell_only.info $(DIST_DIR)/DOSDrivers/Examples.info
	cp misc/DOSDrivers/Examples/fatso.mount.example misc/DOSDrivers/Examples/fatso.mount.example.info $(DIST_DIR)/DOSDrivers/Examples/
	cp misc/DOSDrivers/Examples/fatso-hdf.mount.example misc/DOSDrivers/Examples/fatso-hdf.mount.example.info $(DIST_DIR)/DOSDrivers/Examples/
	cp misc/DOSDrivers/Examples/CF0 misc/DOSDrivers/Examples/CF0.info $(DIST_DIR)/DOSDrivers/Examples/
	$(PYTHON) tools/make_lha_lh0.py $(DIST_LHA) $(DIST_DIR)

release-diag: diag-tools test-device installer/generated/Install-fatso-diag \
	guide/generated/fatso-diag.guide $(GENERATED_ICON_DIR)/fatso-diag-drawer.info \
	$(GENERATED_ICON_DIR)/fatso-diag.info \
	$(GENERATED_ICON_DIR)/Install-fatso-diag.info \
	$(GENERATED_ICON_DIR)/fatso-diag-manual.info
	rm -rf $(DIAG_DIST_DIR) $(DIAG_DIST_DIR).info $(DIAG_DIST_LHA)
	mkdir -p $(DIAG_DIST_DIR)/C $(DIAG_DIST_DIR)/DEVS \
		$(DIAG_DIST_DIR)/DOSDrivers/Experimental
	cp $(DIAG_TOOLS) $(DIAG_DIST_DIR)/C/
	cp $(GENERATED_ICON_DIR)/fatso-diag-drawer.info $(DIAG_DIST_DIR).info
	cp $(GENERATED_ICON_DIR)/fatso-diag.info $(DIAG_DIST_DIR)/C/fatso-diag.info
	cp build/fatso-test.device $(DIAG_DIST_DIR)/DEVS/
	cp misc/DOSDrivers/Experimental/NSDTEST \
		$(DIAG_DIST_DIR)/DOSDrivers/Experimental/
	cp VERSION LICENSE THIRD_PARTY_NOTICES $(DIAG_DIST_DIR)/
	cp guide/generated/fatso-diag.guide "$(DIAG_DIST_DIR)/Fatso Diag. Manual"
	cp $(GENERATED_ICON_DIR)/fatso-diag-manual.info \
		"$(DIAG_DIST_DIR)/Fatso Diag. Manual.info"
	cp installer/generated/Install-fatso-diag \
		"$(DIAG_DIST_DIR)/Install Fatso Diag."
	cp $(GENERATED_ICON_DIR)/Install-fatso-diag.info \
		"$(DIAG_DIST_DIR)/Install Fatso Diag..info"
	$(PYTHON) tools/make_lha_lh0.py $(DIAG_DIST_LHA) $(DIAG_DIST_DIR)

release-adf: all diag-tools test-device check-cfd check-haspcmcia \
	installer/generated/Install-fatso-complete $(GUIDES) \
	$(GENERATED_ICON_DIR)/fatso-mount.info $(GENERATED_ICON_DIR)/fatso-diag.info \
	$(GENERATED_ICON_DIR)/Install-fatso-complete.info \
	$(GENERATED_ICON_DIR)/fatso-complete-manual.info \
	$(GENERATED_ICON_DIR)/fatso-complete-diag-manual.info \
	$(GENERATED_ICON_DIR)/Disk.info
	rm -rf $(ADF_DIST_DIR) $(ADF_DIST_ADF)
	mkdir -p $(ADF_DIST_DIR)/C $(ADF_DIST_DIR)/L $(ADF_DIST_DIR)/DEVS \
		$(ADF_DIST_DIR)/DOSDrivers/MBR $(ADF_DIST_DIR)/DOSDrivers/Examples \
		$(ADF_DIST_DIR)/DOSDrivers/Experimental $(ADF_DIST_DIR)/Drivers/cfd/68000 \
		$(ADF_DIST_DIR)/Drivers/cfd/68020 $(ADF_DIST_DIR)/ThirdParty/cfd \
		$(ADF_DIST_DIR)/ThirdParty/haspcmcia $(ADF_DIST_DIR)/Tools
	cp build/fatso $(ADF_DIST_DIR)/L/fatso
	cp build/fatso-format build/fatso-mount build/fatso-monitor $(DIAG_TOOLS) \
		$(ADF_DIST_DIR)/C/
	cp $(HASPCMCIA_DIR)/HasPCMCIA $(ADF_DIST_DIR)/Tools/
	cp $(GENERATED_ICON_DIR)/fatso-mount.info $(ADF_DIST_DIR)/C/fatso-mount.info
	cp $(GENERATED_ICON_DIR)/fatso-diag.info $(ADF_DIST_DIR)/C/fatso-diag.info
	cp build/fatso-test.device $(ADF_DIST_DIR)/DEVS/
	cp $(CFD_DIR)/compactflash-68000.device \
		$(ADF_DIST_DIR)/Drivers/cfd/68000/compactflash.device
	cp $(CFD_DIR)/compactflash-68020.device \
		$(ADF_DIST_DIR)/Drivers/cfd/68020/compactflash.device
	cp misc/DOSDrivers/FAT12 misc/DOSDrivers/FAT16 misc/DOSDrivers/FAT32 \
		misc/DOSDrivers/EXFAT $(ADF_DIST_DIR)/DOSDrivers/
	cp misc/DOSDrivers/MBR/MBR12 misc/DOSDrivers/MBR/MBR16 \
		misc/DOSDrivers/MBR/MBR32 misc/DOSDrivers/MBR/MBREXF \
		$(ADF_DIST_DIR)/DOSDrivers/MBR/
	cp misc/DOSDrivers/Examples/fatso.mount.example \
		misc/DOSDrivers/Examples/fatso.mount.example.info \
		misc/DOSDrivers/Examples/fatso-hdf.mount.example \
		misc/DOSDrivers/Examples/fatso-hdf.mount.example.info \
		misc/DOSDrivers/Examples/CF0 misc/DOSDrivers/Examples/CF0.info \
		$(ADF_DIST_DIR)/DOSDrivers/Examples/
	cp misc/DOSDrivers/Experimental/NSDTEST \
		$(ADF_DIST_DIR)/DOSDrivers/Experimental/
	cp VERSION LICENSE THIRD_PARTY_NOTICES $(ADF_DIST_DIR)/
	cp guide/generated/fatso.guide "$(ADF_DIST_DIR)/Fatso Manual"
	cp $(GENERATED_ICON_DIR)/fatso-complete-manual.info \
		"$(ADF_DIST_DIR)/Fatso Manual.info"
	cp guide/generated/fatso-diag.guide "$(ADF_DIST_DIR)/Fatso Diag. Manual"
	cp $(GENERATED_ICON_DIR)/fatso-complete-diag-manual.info \
		"$(ADF_DIST_DIR)/Fatso Diag. Manual.info"
	cp installer/generated/Install-fatso-complete "$(ADF_DIST_DIR)/Install Fatso"
	cp $(GENERATED_ICON_DIR)/Install-fatso-complete.info \
		"$(ADF_DIST_DIR)/Install Fatso.info"
	cp $(GENERATED_ICON_DIR)/Disk.info $(ADF_DIST_DIR)/Disk.info
	cp $(CFD_DIR)/cfd-v20260614-source.tar.gz $(CFD_DIR)/LICENSE \
		$(CFD_DIR)/cfd.readme $(ADF_DIST_DIR)/ThirdParty/cfd/
	cp $(HASPCMCIA_DIR)/LICENSE $(HASPCMCIA_DIR)/README.md \
		$(ADF_DIST_DIR)/ThirdParty/haspcmcia/
	$(XDFTOOL) $(ADF_DIST_ADF) format FatsoComplete + write $(ADF_DIST_DIR) / add
	$(PYTHON) -c 'from pathlib import Path; p = Path("$(ADF_DIST_ADF)"); assert p.stat().st_size == 901120, p.stat().st_size'
	$(XDFTOOL) $(ADF_DIST_ADF) list

release-all:
	$(MAKE) release
	$(MAKE) release-diag
	$(MAKE) release-adf

diag: clean build/fatso diag-tools test-device

# Safe debug/tool rebuild.  Do not enable DOS-file logging in the handler here:
# logging to SYS:fatso.log from inside packet handling can reenter DOS and make
# Workbench rename/delete paths crash.
debug: clean build/fatso build/fatso-format build/fatso-mount diag-tools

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
unsafe-log: clean build/fatso build/fatso-format build/fatso-mount diag-tools

clean:
	rm -rf build
