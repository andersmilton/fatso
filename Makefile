VC ?= /opt/vbcc/bin/vc
VLINK ?= /opt/vbcc/bin/vlink
TARGET ?= +aos68k
CFLAGS ?= -c99 -O2 -I/opt/vbcc/NDK/NDK3.2/include_h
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

all: build/fatso build/fatso-probe build/fatso-fatfs-probe build/fatso-format build/fatso-partscan build/fatso-dostest build/fatso-wbtrace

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

build/fatso-probe: src/probe.c | build
	$(VC) $(TARGET) $(CFLAGS) src/probe.c -o $@

build/fatso-fatfs-probe: src/fatfs_probe.c src/fatso.h src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c | build
	$(VC) $(TARGET) $(CFLAGS) src/fatfs_probe.c src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c -o $@

build/fatso-format: src/format.c src/fatso.h src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c | build
	$(VC) $(TARGET) $(CFLAGS) src/format.c src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c -o $@

build/fatso-partscan: src/partscan.c src/fatso.h src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c | build
	$(VC) $(TARGET) $(CFLAGS) src/partscan.c src/amiga_diskio.c src/debuglog.c src/charset.c src/ffsystem_amiga.c fatfs/ff.c fatfs/ffunicode.c -o $@

build/fatso-dostest: src/dostest.c | build
	$(VC) $(TARGET) $(CFLAGS) src/dostest.c -o $@

build/fatso-wbtrace: src/wbtrace.c | build
	$(VC) $(TARGET) $(CFLAGS) src/wbtrace.c -o $@



diag: CFLAGS += -DFATSO_DIAG_NO_FATFS

diag: clean build/fatso build/fatso-probe

# Safe debug/tool rebuild.  Do not enable DOS-file logging in the handler here:
# logging to SYS:fatso.log from inside packet handling can reenter DOS and make
# Workbench rename/delete paths crash.
debug: clean build/fatso build/fatso-probe build/fatso-fatfs-probe build/fatso-format build/fatso-partscan build/fatso-dostest build/fatso-wbtrace

# Explicitly unsafe diagnostic build.  Use only for narrow CLI/emulator tests,
# not for Workbench interaction.
unsafe-log: CFLAGS += -DFATSO_UNSAFE_DOS_LOG
unsafe-log: clean build/fatso build/fatso-probe build/fatso-fatfs-probe build/fatso-format build/fatso-partscan build/fatso-dostest build/fatso-wbtrace

clean:
	rm -rf build
