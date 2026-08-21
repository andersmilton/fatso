/*
 * fatso - read-only raw transfer benchmark.
 * Copyright (c) 2026 Anders Milton/UHC.
 * SPDX-License-Identifier: MIT
 */

#include <devices/timer.h>
#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <dos/filehandler.h>
#include <exec/devices.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <exec/tasks.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <stdio.h>
#include <string.h>

#include "fatso.h"

#define IOBENCH_BUFFER_LIMIT (256UL * 1024UL)
#define IOBENCH_UNSPECIFIED_LIMIT (64UL * 1024UL)
#define IOBENCH_RANGE_TARGET (256UL * 1024UL)
#define IOBENCH_SECONDS 2UL
#define IOBENCH_MAX_ENV_INDEX 1024UL
#define IOBENCH_FNV_OFFSET 2166136261UL
#define IOBENCH_FNV_PRIME 16777619UL

/* proto/timer.h expects the application to provide the timer.device base. */
struct Device *TimerBase;

struct IOBenchConfig {
  char mount_name[64];
  char device_name[256];
  ULONG unit;
  ULONG flags;
  ULONG block_size;
  ULONG first_block;
  ULONG block_count;
  ULONG max_transfer;
  ULONG mask;
  ULONG buf_mem_type;
  BYTE live_fatso_range;
  BYTE media_class_known;
  BYTE media_removable;
  BYTE legacy_removable_io;
};

struct IOBenchBuffer {
  UBYTE *allocation;
  ULONG allocation_size;
  UBYTE *data;
  ULONG data_size;
  ULONG mem_flags;
};

struct IOBenchTimer {
  struct MsgPort *port;
  struct TimeRequest *request;
  struct Device *saved_base;
  ULONG frequency;
};

static int add_u32(ULONG a, ULONG b, ULONG *result) {
  if (a > 0xffffffffUL - b)
    return 0;
  if (result != NULL)
    *result = a + b;
  return 1;
}

static int mul_u32(ULONG a, ULONG b, ULONG *result) {
  if (b != 0 && a > 0xffffffffUL / b)
    return 0;
  if (result != NULL)
    *result = a * b;
  return 1;
}

static ULONG mask_alignment(ULONG mask) {
  ULONG alignment = 1;

  while ((mask & alignment) == 0 && alignment <= 0x7fffffffUL)
    alignment <<= 1;
  return alignment;
}

/* Keep this in step with the production bounce-buffer mask check. */
static int mask_range_valid(ULONG address, ULONG length, ULONG mask) {
  ULONG alignment;
  ULONG last;
  ULONG address_mask;

  if (length == 0)
    return 0;
  alignment = mask_alignment(mask);
  if ((address & (alignment - 1)) != 0 || !add_u32(address, length - 1, &last))
    return 0;
  address_mask = mask | (alignment - 1);
  if ((address & ~address_mask) != 0 || (last & ~address_mask) != 0)
    return 0;
  while (address_mask != 0xffffffffUL) {
    ULONG forbidden = (~address_mask) & (address_mask + 1);

    if ((address & forbidden) == 0 && last - address >= forbidden)
      return 0;
    address_mask |= forbidden;
  }
  return 1;
}

static int readable_pointer(const void *pointer, ULONG alignment_mask) {
  ULONG address = (ULONG)pointer;

  return pointer != NULL && (address & alignment_mask) == 0 &&
         TypeOfMem((APTR)pointer) != 0;
}

static int copy_bstr(char *destination, ULONG destination_size, BSTR bstr) {
  const UBYTE *source;
  ULONG length;

  if (destination_size == 0 || bstr == 0)
    return 0;
  source = (const UBYTE *)BADDR(bstr);
  if (!readable_pointer(source, 0))
    return 0;
  length = source[0];
  if (length == 0 || length >= destination_size ||
      !readable_pointer(source + length, 0))
    return 0;
  memcpy(destination, source + 1, length);
  destination[length] = '\0';
  return 1;
}

static int read_envec_value(const ULONG *table, ULONG table_size, ULONG index,
                            ULONG fallback, ULONG *value) {
  if (index > table_size) {
    *value = fallback;
    return 1;
  }
  if (!readable_pointer(&table[index], sizeof(ULONG) - 1))
    return 0;
  *value = table[index];
  return 1;
}

static void prefer_live_fatso_status(struct MsgPort *task, LONG node_address,
                                     struct IOBenchConfig *config) {
  struct FatsoIOStatus status;
  LONG result;

  if (task == NULL)
    return;
  result = DoPkt(task, FATSO_ACTION_QUERY_HANDLER, node_address,
                 FATSO_QUERY_TOKEN, 0, 0, 0);
  if (result != FATSO_QUERY_RESULT)
    return;

  memset(&status, 0, sizeof(status));
  result = DoPkt(task, FATSO_ACTION_QUERY_IO_STATUS, node_address,
                 FATSO_IO_STATUS_TOKEN, (LONG)&status, sizeof(status), 0);
  if (result == DOSFALSE || status.magic != FATSO_IO_STATUS_MAGIC ||
      status.version < 2 || status.size < FATSO_IO_STATUS_V2_SIZE ||
      !status.mounted || status.block_count == 0)
    return;

  config->first_block = status.first_block;
  config->block_count = status.block_count;
  config->live_fatso_range = TRUE;
  config->media_class_known = TRUE;
  config->media_removable = status.media_removable;
  if (status.version >= 4 && status.size >= FATSO_IO_STATUS_V4_SIZE)
    config->legacy_removable_io = status.legacy_removable_io;
  if (status.version >= 3 && status.size >= FATSO_IO_STATUS_V3_SIZE) {
    if (status.block_size != 0)
      config->block_size = status.block_size;
    config->max_transfer = status.max_transfer;
    config->mask = status.mask;
    config->buf_mem_type = status.buf_mem_type;
    config->unit = status.device_unit;
    config->flags = status.device_flags;
  }
}

static int resolve_mount(const char *argument, struct IOBenchConfig *config) {
  struct DosList *list;
  struct DosList *entry;
  struct DeviceNode *node;
  struct FileSysStartupMsg *startup;
  const ULONG *table;
  ULONG table_size;
  ULONG size_block_longs;
  ULONG surfaces;
  ULONG blocks_per_track;
  ULONG low_cyl;
  ULONG high_cyl;
  ULONG cylinder_size;
  ULONG cylinders;
  ULONG last_block;
  ULONG length;
  struct MsgPort *task = NULL;
  LONG node_address = 0;
  int ok = 0;

  memset(config, 0, sizeof(*config));
  length = strlen(argument);
  if (length == 0 || length >= sizeof(config->mount_name)) {
    printf("Mount/device name is empty or too long.\n");
    return 0;
  }
  memcpy(config->mount_name, argument, length + 1);
  if (length != 0 && config->mount_name[length - 1] == ':')
    config->mount_name[length - 1] = '\0';
  if (config->mount_name[0] == '\0') {
    printf("Mount/device name is empty.\n");
    return 0;
  }

  list = LockDosList(LDF_DEVICES | LDF_READ);
  if (list == NULL) {
    printf("Could not lock the DOS device list.\n");
    return 0;
  }
  entry = FindDosEntry(list, (STRPTR)config->mount_name, LDF_DEVICES);
  if (entry == NULL) {
    printf("DOS device '%s:' was not found.\n", config->mount_name);
    goto done;
  }

  node = (struct DeviceNode *)entry;
  if (!readable_pointer(node, sizeof(UWORD) - 1) || node->dn_Startup == 0) {
    printf("DOS device '%s:' has no valid startup message.\n",
           config->mount_name);
    goto done;
  }
  task = node->dn_Task;
  node_address = (LONG)node;
  startup = (struct FileSysStartupMsg *)BADDR(node->dn_Startup);
  if (!readable_pointer(startup, sizeof(ULONG) - 1) ||
      startup->fssm_Environ == 0 || startup->fssm_Device == 0) {
    printf("DOS device '%s:' has a malformed startup message.\n",
           config->mount_name);
    goto done;
  }
  table = (const ULONG *)BADDR(startup->fssm_Environ);
  if (!readable_pointer(table, sizeof(ULONG) - 1)) {
    printf("DOS device '%s:' has an invalid DosEnvec.\n", config->mount_name);
    goto done;
  }
  table_size = table[DE_TABLESIZE];
  if (table_size < DE_UPPERCYL || table_size > IOBENCH_MAX_ENV_INDEX) {
    printf("DOS device '%s:' has an invalid DosEnvec TableSize=%lu.\n",
           config->mount_name, table_size);
    goto done;
  }

  if (!copy_bstr(config->device_name, sizeof(config->device_name),
                 startup->fssm_Device) ||
      !read_envec_value(table, table_size, DE_SIZEBLOCK, 128,
                        &size_block_longs) ||
      !read_envec_value(table, table_size, DE_NUMHEADS, 1, &surfaces) ||
      !read_envec_value(table, table_size, DE_BLKSPERTRACK, 1,
                        &blocks_per_track) ||
      !read_envec_value(table, table_size, DE_LOWCYL, 0, &low_cyl) ||
      !read_envec_value(table, table_size, DE_UPPERCYL, 0, &high_cyl) ||
      !read_envec_value(table, table_size, DE_MAXTRANSFER, 0x1fe00UL,
                        &config->max_transfer) ||
      !read_envec_value(table, table_size, DE_MASK, 0xffffffffUL,
                        &config->mask) ||
      !read_envec_value(table, table_size, DE_BUFMEMTYPE, MEMF_PUBLIC,
                        &config->buf_mem_type)) {
    printf("DOS device '%s:' contains an unreadable startup field.\n",
           config->mount_name);
    goto done;
  }

  config->unit = startup->fssm_Unit;
  config->flags = startup->fssm_Flags;
  if (size_block_longs == 0)
    config->block_size = 512;
  else if (!mul_u32(size_block_longs, sizeof(ULONG), &config->block_size)) {
    printf("DosEnvec SizeBlock overflows a 32-bit byte count.\n");
    goto done;
  }
  if (config->block_size == 0 || surfaces == 0 || blocks_per_track == 0 ||
      high_cyl < low_cyl ||
      !mul_u32(surfaces, blocks_per_track, &cylinder_size) ||
      !mul_u32(low_cyl, cylinder_size, &config->first_block) ||
      !add_u32(high_cyl - low_cyl, 1, &cylinders) ||
      !mul_u32(cylinders, cylinder_size, &config->block_count) ||
      config->block_count == 0 ||
      !add_u32(config->first_block, config->block_count - 1, &last_block)) {
    printf("DOS device '%s:' has invalid or overflowing geometry.\n",
           config->mount_name);
    goto done;
  }
  if (config->max_transfer != 0 && config->max_transfer < config->block_size) {
    printf("MaxTransfer=%lu is smaller than the %lu-byte sector size.\n",
           config->max_transfer, config->block_size);
    goto done;
  }
  ok = 1;

done:
  UnLockDosList(LDF_DEVICES | LDF_READ);
  if (ok)
    prefer_live_fatso_status(task, node_address, config);
  return ok;
}

static int try_allocate_buffer(struct IOBenchBuffer *buffer, ULONG size,
                               ULONG mask, ULONG mem_flags) {
  ULONG alignment = mask_alignment(mask);
  ULONG allocation_size;
  ULONG aligned_address;
  UBYTE *allocation;

  if (!add_u32(size, alignment - 1, &allocation_size))
    return 0;
  allocation = (UBYTE *)AllocMem(allocation_size, mem_flags);
  if (allocation == NULL)
    return 0;
  if (!add_u32((ULONG)allocation, alignment - 1, &aligned_address)) {
    FreeMem(allocation, allocation_size);
    return 0;
  }
  aligned_address &= ~(alignment - 1);
  if (!mask_range_valid(aligned_address, size, mask)) {
    FreeMem(allocation, allocation_size);
    return 0;
  }

  buffer->allocation = allocation;
  buffer->allocation_size = allocation_size;
  buffer->data = (UBYTE *)aligned_address;
  buffer->data_size = size;
  buffer->mem_flags = mem_flags;
  return 1;
}

static int allocate_buffer(struct IOBenchBuffer *buffer, ULONG size, ULONG mask,
                           ULONG buf_mem_type) {
  ULONG mem_flags = buf_mem_type;

  memset(buffer, 0, sizeof(*buffer));
#ifdef MEMF_24BITDMA
  if ((mask & 0xff000000UL) == 0)
    mem_flags |= MEMF_24BITDMA;
#endif
  if (try_allocate_buffer(buffer, size, mask, mem_flags))
    return 1;
#ifdef MEMF_24BITDMA
  if ((mem_flags & MEMF_24BITDMA) == 0 &&
      try_allocate_buffer(buffer, size, mask, mem_flags | MEMF_24BITDMA))
    return 1;
#endif
  return 0;
}

static void free_buffer(struct IOBenchBuffer *buffer) {
  if (buffer->allocation != NULL)
    FreeMem(buffer->allocation, buffer->allocation_size);
  memset(buffer, 0, sizeof(*buffer));
}

static int establish_fixed_media(struct IOStdReq *io,
                                 struct IOBenchConfig *config) {
#ifdef TD_GETGEOMETRY
  struct DriveGeometry geometry;

  if (!config->media_class_known) {
    memset(&geometry, 0, sizeof(geometry));
    io->io_Command = TD_GETGEOMETRY;
    io->io_Flags = 0;
    io->io_Data = &geometry;
    io->io_Length = sizeof(geometry);
    io->io_Actual = 0;
    DoIO((struct IORequest *)io);
    if (io->io_Error == 0) {
      config->media_class_known = TRUE;
      config->media_removable = (geometry.dg_Flags & DGF_REMOVABLE) != 0;
    }
  }
#endif

  if (!config->media_class_known) {
    printf("Could not establish that the device is fixed media. This benchmark "
           "uses plain CMD_READ and refuses unclassified devices.\n");
    return 0;
  }
  if (config->media_removable) {
    if (!config->legacy_removable_io) {
      printf("The device reports removable media. This benchmark uses plain "
             "CMD_READ and refuses unless live Fatso status permits "
             "legacy-removable classic I/O.\n");
      return 0;
    }
    printf("WARNING: honoring the live handler's legacy-removable mode. "
           "Do not remove or replace the medium during the benchmark.\n");
  }
  return 1;
}

static int open_timer(struct IOBenchTimer *timer) {
  struct EClockVal now;

  memset(timer, 0, sizeof(*timer));
  timer->port = CreateMsgPort();
  if (timer->port == NULL)
    return 0;
  timer->request = (struct TimeRequest *)CreateIORequest(
      timer->port, sizeof(struct TimeRequest));
  if (timer->request == NULL)
    return 0;
  if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_ECLOCK,
                 (struct IORequest *)timer->request, 0) != 0)
    return 0;
  timer->saved_base = TimerBase;
  TimerBase = timer->request->tr_node.io_Device;
  timer->frequency = ReadEClock(&now);
  return timer->frequency != 0;
}

static void close_timer(struct IOBenchTimer *timer) {
  if (timer->request != NULL && timer->request->tr_node.io_Device != NULL) {
    TimerBase = timer->saved_base;
    CloseDevice((struct IORequest *)timer->request);
  }
  if (timer->request != NULL)
    DeleteIORequest((struct IORequest *)timer->request);
  if (timer->port != NULL)
    DeleteMsgPort(timer->port);
  memset(timer, 0, sizeof(*timer));
}

static int elapsed_ticks(const struct EClockVal *start,
                         const struct EClockVal *end, ULONG *ticks) {
  ULONG high_delta = end->ev_hi - start->ev_hi;

  if (high_delta > 1 || (high_delta == 0 && end->ev_lo < start->ev_lo) ||
      (high_delta == 1 && end->ev_lo >= start->ev_lo))
    return 0;
  *ticks = end->ev_lo - start->ev_lo;
  return 1;
}

static ULONG checksum_bytes(ULONG checksum, const UBYTE *data, ULONG length) {
  ULONG index;

  for (index = 0; index < length; index++) {
    checksum ^= data[index];
    checksum *= IOBENCH_FNV_PRIME;
  }
  return checksum;
}

static int read_range(struct IOStdReq *io, UBYTE *buffer, ULONG start_offset,
                      ULONG range_bytes, ULONG request_bytes, ULONG *checksum,
                      ULONG *commands) {
  ULONG done = 0;

  while (done < range_bytes) {
    ULONG bytes_this_time = request_bytes;
    ULONG offset;

    if (bytes_this_time > range_bytes - done)
      bytes_this_time = range_bytes - done;
    if (!add_u32(start_offset, done, &offset)) {
      printf("Read offset overflow after %lu bytes.\n", done);
      return 0;
    }
    io->io_Command = CMD_READ;
    io->io_Flags = 0;
    io->io_Data = buffer;
    io->io_Length = bytes_this_time;
    io->io_Offset = offset;
    io->io_Actual = 0;
    (*commands)++;
    DoIO((struct IORequest *)io);
    if (io->io_Error != 0) {
      printf("CMD_READ failed at offset=%lu length=%lu: io_Error=%ld, "
             "io_Actual=%lu.\n",
             offset, bytes_this_time, (LONG)io->io_Error, io->io_Actual);
      return 0;
    }
    if (io->io_Actual != bytes_this_time) {
      printf("CMD_READ was short at offset=%lu: requested=%lu, "
             "io_Actual=%lu.\n",
             offset, bytes_this_time, io->io_Actual);
      return 0;
    }
    if (checksum != NULL)
      *checksum = checksum_bytes(*checksum, buffer, bytes_this_time);
    done += bytes_this_time;
  }
  return 1;
}

static ULONG add_request_size(ULONG *sizes, ULONG count, ULONG sectors,
                              ULONG block_size) {
  ULONG bytes;

  if (!mul_u32(sectors, block_size, &bytes))
    return count;
  if (count == 0 || sizes[count - 1] != bytes)
    sizes[count++] = bytes;
  return count;
}

static int benchmark_size(struct IOStdReq *io, struct IOBenchTimer *timer,
                          UBYTE *buffer, ULONG start_offset, ULONG range_bytes,
                          ULONG request_bytes, ULONG reference_checksum) {
  struct EClockVal start;
  struct EClockVal end;
  ULONG target_ticks;
  ULONG elapsed = 0;
  ULONG commands = 0;
  ULONG total_bytes = 0;
  ULONG repetitions = 0;
  ULONG verify_commands = 0;
  ULONG checksum = IOBENCH_FNV_OFFSET;
  unsigned long long rate10;
  unsigned long long hundredths;

  if (!mul_u32(timer->frequency, IOBENCH_SECONDS, &target_ticks)) {
    printf("EClock frequency is too large to form a benchmark interval.\n");
    return 0;
  }

  ReadEClock(&start);
  do {
    if (!read_range(io, buffer, start_offset, range_bytes, request_bytes, NULL,
                    &commands))
      return 0;
    repetitions++;
    if (!add_u32(total_bytes, range_bytes, &total_bytes)) {
      printf("Timed byte count overflowed before the interval completed.\n");
      return 0;
    }
    ReadEClock(&end);
    if (!elapsed_ticks(&start, &end, &elapsed)) {
      printf("EClock moved backwards or wrapped more than once.\n");
      return 0;
    }
    if ((SetSignal(0, 0) & SIGBREAKF_CTRL_C) != 0) {
      printf("Benchmark interrupted.\n");
      return 0;
    }
  } while (elapsed < target_ticks);

  if (!read_range(io, buffer, start_offset, range_bytes, request_bytes,
                  &checksum, &verify_commands))
    return 0;
  if (checksum != reference_checksum) {
    printf("Checksum mismatch for request size %lu: expected=0x%08lx, "
           "actual=0x%08lx.\n",
           request_bytes, reference_checksum, checksum);
    printf("The media or benchmarked range changed; results are invalid.\n");
    return 0;
  }

  rate10 = (unsigned long long)total_bytes * timer->frequency * 10ULL;
  rate10 /= (unsigned long long)elapsed * 1024ULL;
  hundredths = (unsigned long long)elapsed * 100ULL / timer->frequency;
  printf("%7lu bytes: %lu KiB in %lu.%02lu s, %lu commands, %lu passes, "
         "%lu.%lu KiB/s, checksum=0x%08lx\n",
         request_bytes, total_bytes / 1024, (ULONG)(hundredths / 100ULL),
         (ULONG)(hundredths % 100ULL), commands, repetitions,
         (ULONG)(rate10 / 10ULL), (ULONG)(rate10 % 10ULL), checksum);
  return 1;
}

static void usage(void) {
  printf("usage: fatso-devtest iobench <mountname:>\n");
  printf("example: fatso-devtest iobench FAT0:\n");
}

int main(int argc, char **argv) {
  struct IOBenchConfig config;
  struct IOBenchBuffer buffer;
  struct IOBenchTimer timer;
  struct MsgPort *io_port = NULL;
  struct IOStdReq *io = NULL;
  ULONG request_sizes[8];
  ULONG request_count = 0;
  ULONG configured_sectors;
  ULONG largest_sectors = 1;
  ULONG largest_request;
  ULONG range_sectors;
  ULONG range_bytes;
  ULONG start_offset;
  ULONG final_offset;
  ULONG checksum = IOBENCH_FNV_OFFSET;
  ULONG checksum_commands = 0;
  ULONG index;
  LONG open_error;
  int device_open = 0;
  int result = RETURN_FAIL;

  memset(&buffer, 0, sizeof(buffer));
  memset(&timer, 0, sizeof(timer));
  if (argc != 2) {
    usage();
    return RETURN_ERROR;
  }
  if (!resolve_mount(argv[1], &config))
    return RETURN_FAIL;

  if (config.media_class_known && config.media_removable &&
      !config.legacy_removable_io) {
    printf("The live Fatso mount reports removable media. This benchmark uses "
           "plain CMD_READ and refuses unless the handler permits "
           "legacy-removable classic I/O.\n");
    return RETURN_FAIL;
  }

  configured_sectors = config.max_transfer == 0
                           ? IOBENCH_UNSPECIFIED_LIMIT / config.block_size
                           : config.max_transfer / config.block_size;
  if (configured_sectors > IOBENCH_BUFFER_LIMIT / config.block_size)
    configured_sectors = IOBENCH_BUFFER_LIMIT / config.block_size;
  if (configured_sectors > config.block_count)
    configured_sectors = config.block_count;
  if (configured_sectors == 0) {
    printf("The sector size is too large for the benchmark buffer limit.\n");
    return RETURN_FAIL;
  }
  while (largest_sectors <= configured_sectors / 2)
    largest_sectors <<= 1;

  request_count =
      add_request_size(request_sizes, request_count, 1, config.block_size);
  if (configured_sectors >= 8)
    request_count =
        add_request_size(request_sizes, request_count, 8, config.block_size);
  if (configured_sectors >= 32)
    request_count =
        add_request_size(request_sizes, request_count, 32, config.block_size);
  if (configured_sectors >= 64)
    request_count =
        add_request_size(request_sizes, request_count, 64, config.block_size);
  if (configured_sectors >= 128)
    request_count =
        add_request_size(request_sizes, request_count, 128, config.block_size);
  if (configured_sectors >= 256)
    request_count =
        add_request_size(request_sizes, request_count, 256, config.block_size);
  if (configured_sectors >= 512)
    request_count =
        add_request_size(request_sizes, request_count, 512, config.block_size);
  request_count = add_request_size(request_sizes, request_count,
                                   configured_sectors, config.block_size);
  largest_sectors = configured_sectors;
  if (request_count < 2) {
    printf("MaxTransfer permits only one sector-aligned request size; "
           "nothing useful to compare.\n");
    return RETURN_FAIL;
  }
  largest_request = request_sizes[request_count - 1];

  range_sectors = IOBENCH_RANGE_TARGET / config.block_size;
  if (IOBENCH_RANGE_TARGET % config.block_size != 0)
    range_sectors++;
  if (range_sectors < largest_sectors)
    range_sectors = largest_sectors;
  if (range_sectors % largest_sectors != 0)
    range_sectors += largest_sectors - range_sectors % largest_sectors;
  if (range_sectors > config.block_count)
    range_sectors = (config.block_count / largest_sectors) * largest_sectors;
  if (range_sectors == 0 ||
      !mul_u32(range_sectors, config.block_size, &range_bytes) ||
      !mul_u32(config.first_block, config.block_size, &start_offset) ||
      !add_u32(start_offset, range_bytes - 1, &final_offset)) {
    printf("The partition has no benchmark range addressable by 32-bit "
           "CMD_READ.\n");
    return RETURN_FAIL;
  }

  printf("fatso-devtest iobench %s:\n", config.mount_name);
  printf("WARNING: this measures read performance; it does not determine the "
         "maximum safe transfer size.\n");
  printf("No write commands are issued. Keep the volume idle so checksum "
         "comparisons remain meaningful.\n\n");
  printf("Device:       %s unit=%lu flags=0x%08lx\n", config.device_name,
         config.unit, config.flags);
  printf("Partition:    first=%lu sectors=%lu sector-size=%lu bytes%s\n",
         config.first_block, config.block_count, config.block_size,
         config.live_fatso_range ? " (live Fatso range)" : " (DosEnvec range)");
  printf("I/O limits:   MaxTransfer=%lu (0x%08lx) Mask=0x%08lx "
         "BufMemType=0x%08lx\n",
         config.max_transfer, config.max_transfer, config.mask,
         config.buf_mem_type);
  if (config.max_transfer == 0)
    printf("               MaxTransfer is unspecified; benchmark ceiling=%lu "
           "bytes.\n",
           (ULONG)IOBENCH_UNSPECIFIED_LIMIT);
  else if (config.max_transfer > IOBENCH_BUFFER_LIMIT)
    printf("               Benchmark ceiling=%lu bytes; larger configured "
           "requests are not tested.\n",
           (ULONG)IOBENCH_BUFFER_LIMIT);
  printf("Benchmark:    offset=%lu..%lu range=%lu KiB, %lu seconds per "
         "request size\n",
         start_offset, final_offset, range_bytes / 1024, IOBENCH_SECONDS);
  printf("Max requests:");
  for (index = 0; index < request_count; index++)
    printf(" %lu", request_sizes[index]);
  printf(" bytes\n\n");

  if (!allocate_buffer(&buffer, largest_request, config.mask,
                       config.buf_mem_type)) {
    printf("Could not allocate a %lu-byte buffer satisfying Mask=0x%08lx "
           "and BufMemType=0x%08lx.\n",
           largest_request, config.mask, config.buf_mem_type);
    goto done;
  }
  printf("Buffer:       address=0x%08lx size=%lu allocation-flags=0x%08lx "
         "alignment=%lu\n\n",
         (ULONG)buffer.data, buffer.data_size, buffer.mem_flags,
         mask_alignment(config.mask));

  io_port = CreateMsgPort();
  if (io_port == NULL) {
    printf("CreateMsgPort failed for the device request.\n");
    goto done;
  }
  io = (struct IOStdReq *)CreateIORequest(io_port, sizeof(struct IOExtTD));
  if (io == NULL) {
    printf("CreateIORequest failed for the device request.\n");
    goto done;
  }
  open_error = OpenDevice((CONST_STRPTR)config.device_name, config.unit,
                          (struct IORequest *)io, config.flags);
  if (open_error != 0) {
    printf("OpenDevice('%s', unit %lu, flags=0x%08lx) failed: %ld.\n",
           config.device_name, config.unit, config.flags, open_error);
    goto done;
  }
  device_open = 1;

  if (!establish_fixed_media(io, &config))
    goto done;

  if (!open_timer(&timer)) {
    printf("Could not open timer.device UNIT_ECLOCK for timing.\n");
    goto done;
  }

  if (!read_range(io, buffer.data, start_offset, range_bytes, request_sizes[0],
                  &checksum, &checksum_commands)) {
    printf("Initial read-only checksum pass failed.\n");
    goto done;
  }
  printf("Reference:    checksum=0x%08lx (%lu read commands)\n\n", checksum,
         checksum_commands);

  for (index = 0; index < request_count; index++) {
    if (!benchmark_size(io, &timer, buffer.data, start_offset, range_bytes,
                        request_sizes[index], checksum))
      goto done;
  }

  printf("\nCompleted: all request sizes read the same range with matching "
         "checksums.\n");
  result = RETURN_OK;

done:
  close_timer(&timer);
  if (device_open)
    CloseDevice((struct IORequest *)io);
  if (io != NULL)
    DeleteIORequest((struct IORequest *)io);
  if (io_port != NULL)
    DeleteMsgPort(io_port);
  free_buffer(&buffer);
  return result;
}
