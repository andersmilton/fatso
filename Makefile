VC ?= /opt/vbcc/bin/vc
VLINK ?= /opt/vbcc/bin/vlink
TARGET ?= +aos68k
CFLAGS ?= -c99 -warnings-as-errors -O1 -I/opt/vbcc/NDK/NDK3.2/include_h
VBCCLIB ?= /opt/vbcc/targets/m68k-amigaos/lib
NDKLIB ?= /opt/vbcc/NDK/NDK3.2/lib

OBJS = \
	build/handler.o \
	build/amiga_diskio.o \
	build/objects.o \
	build/debuglog.o \
	build/charset.o \
	build/ffsystem_amiga.o \
	build/ff.o \
	build/ffunicode.o

PROBE_OBJS = \
	build/probe_dispatch.o \
	build/probe_io.o \
	build/probe_fatfs.o \
	build/probe_partscan.o \
	build/probe_rdbscan.o \
	build/probe_dntrace.o \
	build/probe_fsrestrace.o \
	build/probe_dostest.o \
	build/probe_wbtrace.o

all: build/fatso build/fatso-probe build/fatso-format build/fatso-mount

build:
	mkdir -p build

build/handler.o: src/handler.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -c src/handler.c -o $@

build/amiga_diskio.o: src/amiga_diskio.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -c src/amiga_diskio.c -o $@

build/objects.o: src/objects.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -c src/objects.c -o $@

build/debuglog.o: src/debuglog.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -c src/debuglog.c -o $@

build/charset.o: src/charset.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -c src/charset.c -o $@

build/ffsystem_amiga.o: src/ffsystem_amiga.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -c src/ffsystem_amiga.c -o $@

build/ff.o: fatfs/ff.c fatfs/ff.h fatfs/ffconf.h | build
	$(VC) $(TARGET) $(CFLAGS) -c fatfs/ff.c -o $@

build/ffunicode.o: fatfs/ffunicode.c fatfs/ff.h fatfs/ffconf.h | build
	$(VC) $(TARGET) $(CFLAGS) -c fatfs/ffunicode.c -o $@

build/fatso: $(OBJS)
	$(VLINK) -bamigahunk -x -Bstatic -Cvbcc -nostdlib -mrel $(VBCCLIB)/minstart.o $(OBJS) -L$(VBCCLIB) -L$(NDKLIB) -lvc -o $@

build/probe_dispatch.o: src/probe_dispatch.c | build
	$(VC) $(TARGET) $(CFLAGS) -c src/probe_dispatch.c -o $@

build/probe_io.o: src/probe.c | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_io_main -c src/probe.c -o $@

build/probe_fatfs.o: src/fatfs_probe.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_fatfs_main -c src/fatfs_probe.c -o $@

build/probe_partscan.o: src/partscan.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_partscan_main -c src/partscan.c -o $@

build/probe_rdbscan.o: src/rdbscan.c src/fatso.h | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_rdbscan_main -c src/rdbscan.c -o $@

build/probe_dntrace.o: src/dntrace.c | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_dntrace_main -c src/dntrace.c -o $@

build/probe_fsrestrace.o: src/fsrestrace.c | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_fsrestrace_main -c src/fsrestrace.c -o $@

build/probe_dostest.o: src/dostest.c | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_dostest_main -c src/dostest.c -o $@

build/probe_wbtrace.o: src/wbtrace.c | build
	$(VC) $(TARGET) $(CFLAGS) -Dmain=fatso_probe_wbtrace_main -c src/wbtrace.c -o $@

build/fatso-probe: $(PROBE_OBJS) build/amiga_diskio.o build/debuglog.o build/charset.o build/ffsystem_amiga.o build/ff.o build/ffunicode.o | build
	$(VC) $(TARGET) $(CFLAGS) $(PROBE_OBJS) build/amiga_diskio.o build/debuglog.o build/charset.o build/ffsystem_amiga.o build/ff.o build/ffunicode.o -o $@

build/fatso-format: src/format.c src/fatso.h src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c | build
	$(VC) $(TARGET) $(CFLAGS) src/format.c src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c -o $@

build/fatso-addfs: src/addfs.c | build
	$(VC) $(TARGET) $(CFLAGS) src/addfs.c -o $@

build/fatso-patchdn: src/patchdn.c | build
	$(VC) $(TARGET) $(CFLAGS) src/patchdn.c -o $@

build/fatso-mount: src/mount.c src/fatso.h src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c | build
	$(VC) $(TARGET) $(CFLAGS) src/mount.c src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c -o $@




diag: CFLAGS += -DFATSO_DIAG_NO_FATFS

diag: clean build/fatso build/fatso-probe

# Safe debug/tool rebuild.  Do not enable DOS-file logging in the handler here:
# logging to SYS:fatso.log from inside packet handling can reenter DOS and make
# Workbench rename/delete paths crash.
debug: clean build/fatso build/fatso-probe build/fatso-format build/fatso-mount

# Explicitly unsafe diagnostic build.  Use only for narrow CLI/emulator tests,
# not for Workbench interaction.
unsafe-log: CFLAGS += -DFATSO_UNSAFE_DOS_LOG
unsafe-log: clean build/fatso build/fatso-probe build/fatso-format build/fatso-mount

clean:
	rm -rf build
