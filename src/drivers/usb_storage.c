#include "usb_storage.h"

#include "terminal.h"
#include "usb.h"
#include "../kernel/klib.h"
#include "../kernel/paging.h"
#include "../kernel/pmm.h"
#include "../kernel/types.h"

#define USB_BOT_CBW_SIGNATURE 0x43425355u
#define USB_BOT_CSW_SIGNATURE 0x53425355u
#define USB_BOT_CBW_LEN       31u
#define USB_BOT_CSW_LEN       13u

#define SCSI_TEST_UNIT_READY      0x00u
#define SCSI_REQUEST_SENSE        0x03u
#define SCSI_INQUIRY              0x12u
#define SCSI_MODE_SENSE_6         0x1Au
#define SCSI_READ_CAPACITY_10     0x25u
#define SCSI_READ_10              0x28u
#define SCSI_WRITE_10             0x2Au
#define SCSI_SYNCHRONIZE_CACHE_10 0x35u

#define SCSI_SENSE_ILLEGAL_REQUEST 0x05u
#define SCSI_SENSE_DATA_PROTECT    0x07u

/* One 4 KiB filesystem block per command keeps every transfer in one TD. */
#define USB_STORAGE_MAX_SECTORS 8u
#define USB_STORAGE_SECTOR_SIZE 512u
#define USB_STORAGE_ATTEMPTS    3u
/* Windows asks for 192 bytes here; some sticks hang on anything else. */
#define USB_STORAGE_MODE_LEN    192u

#define USB_STORAGE_PROBE_TIMEOUT_MS 2000u
/* Flash may hold off a write or cache flush for seconds while it erases. */
#define USB_STORAGE_IO_TIMEOUT_MS    10000u

typedef enum {
    BOT_FAILED = 0,  /* transport error, already recovered */
    BOT_GOOD,
    BOT_CHECK        /* the device rejected the command; read its sense data */
} bot_result_t;

static usb_mass_device_t s_mass_dev;
static int s_ready = 0;
static int s_flush_unsupported = 0;
static u32 s_sector_count = 0;
static u32 s_sector_size = USB_STORAGE_SECTOR_SIZE;
static u32 s_tag = 1u;
static u8 s_cbw[USB_BOT_CBW_LEN] __attribute__((aligned(16)));
static u8 s_csw[USB_BOT_CSW_LEN] __attribute__((aligned(16)));
static u8 s_sense[18] __attribute__((aligned(16)));
static u8 s_inquiry[36] __attribute__((aligned(16)));
static u8 s_capacity[8] __attribute__((aligned(16)));
static u8 s_mode[USB_STORAGE_MODE_LEN] __attribute__((aligned(256)));
/* Write data can come from a user mapping, which the controller cannot
 * address, so every write goes through this physically contiguous page. */
static u8 s_write_buf[USB_STORAGE_MAX_SECTORS * USB_STORAGE_SECTOR_SIZE]
    __attribute__((aligned(4096)));

/*
 * Recently used blocks. The filesystem rereads its inode and pointer blocks
 * for every small file access, which would cost several commands each time.
 * Writes always reach the device before the cache, so nothing is held back.
 */
#define USB_STORAGE_CACHE_BLOCKS 32u
#define USB_STORAGE_CACHE_EMPTY  0xFFFFFFFFu
#define USB_STORAGE_CACHE_BYTES  (USB_STORAGE_MAX_SECTORS * USB_STORAGE_SECTOR_SIZE)
static u8* s_cache_data = 0;
static u32 s_cache_lba[USB_STORAGE_CACHE_BLOCKS];
static u32 s_cache_used[USB_STORAGE_CACHE_BLOCKS];
static u32 s_cache_clock = 0;

static void cache_reset(void) {
    if (!s_cache_data) {
        u32 phys = pmm_alloc_contiguous_frames(USB_STORAGE_CACHE_BLOCKS);
        if (phys) s_cache_data = (u8*)paging_phys_to_kernel_virt(phys);
    }
    for (unsigned int i = 0; i < USB_STORAGE_CACHE_BLOCKS; i++) {
        s_cache_lba[i] = USB_STORAGE_CACHE_EMPTY;
        s_cache_used[i] = 0;
    }
}

static u8* cache_find(u32 lba) {
    if (!s_cache_data) return 0;
    for (unsigned int i = 0; i < USB_STORAGE_CACHE_BLOCKS; i++) {
        if (s_cache_lba[i] == lba) {
            s_cache_used[i] = ++s_cache_clock;
            return s_cache_data + i * USB_STORAGE_CACHE_BYTES;
        }
    }
    return 0;
}

/* Drop every cached block that shares a sector with this range. */
static void cache_drop(u32 lba, u32 count) {
    for (unsigned int i = 0; i < USB_STORAGE_CACHE_BLOCKS; i++) {
        if (s_cache_lba[i] != USB_STORAGE_CACHE_EMPTY &&
            s_cache_lba[i] < lba + count &&
            lba < s_cache_lba[i] + USB_STORAGE_MAX_SECTORS) {
            s_cache_lba[i] = USB_STORAGE_CACHE_EMPTY;
            s_cache_used[i] = 0;
        }
    }
}

static void cache_store(u32 lba, const u8* data) {
    unsigned int oldest = 0;

    if (!s_cache_data) return;
    for (unsigned int i = 1; i < USB_STORAGE_CACHE_BLOCKS; i++) {
        if (s_cache_used[i] < s_cache_used[oldest]) oldest = i;
    }
    s_cache_lba[oldest] = lba;
    s_cache_used[oldest] = ++s_cache_clock;
    k_memcpy(s_cache_data + oldest * USB_STORAGE_CACHE_BYTES, data, USB_STORAGE_CACHE_BYTES);
}

static void write_u32_le(u8* buf, unsigned int off, u32 value) {
    buf[off] = (u8)(value & 0xFFu);
    buf[off + 1u] = (u8)((value >> 8) & 0xFFu);
    buf[off + 2u] = (u8)((value >> 16) & 0xFFu);
    buf[off + 3u] = (u8)((value >> 24) & 0xFFu);
}

static u32 read_u32_le(const u8* buf, unsigned int off) {
    return (u32)buf[off] |
           ((u32)buf[off + 1u] << 8) |
           ((u32)buf[off + 2u] << 16) |
           ((u32)buf[off + 3u] << 24);
}

static u32 read_u32_be(const u8* buf, unsigned int off) {
    return ((u32)buf[off] << 24) |
           ((u32)buf[off + 1u] << 16) |
           ((u32)buf[off + 2u] << 8) |
           (u32)buf[off + 3u];
}

static void log_command_error(const char* what, u8 command) {
    terminal_puts("usbms: ");
    terminal_puts(what);
    terminal_puts(" cmd=");
    terminal_put_hex(command);
    terminal_putc('\n');
}

static int bot_read_csw(void) {
    unsigned int actual = 0;

    /* A stalled status read gets exactly one retry after clearing the halt. */
    for (unsigned int i = 0; i < 2u; i++) {
        k_memset(s_csw, 0, sizeof(s_csw));
        if (usb_bulk_in(&s_mass_dev, s_csw, sizeof(s_csw), &actual)) {
            return actual == USB_BOT_CSW_LEN;
        }
        if (!usb_bulk_stalled(&s_mass_dev) || !usb_bulk_clear_halt(&s_mass_dev, 1u)) {
            return 0;
        }
    }
    return 0;
}

/* Run one command. *out_done is the number of data bytes the device handled. */
static bot_result_t bot_command(const u8* cdb,
                                unsigned int cdb_len,
                                void* data,
                                unsigned int data_len,
                                int data_in,
                                unsigned int* out_done) {
    bot_result_t result = BOT_FAILED;
    u32 tag = s_tag++;
    u32 residue;
    unsigned int actual = 0;

    if (out_done) *out_done = 0;
    if (!cdb || cdb_len == 0u || cdb_len > 16u || (data_len != 0u && !data)) {
        return BOT_FAILED;
    }

    usb_bus_lock_hid_suspended();
    k_memset(s_cbw, 0, sizeof(s_cbw));
    write_u32_le(s_cbw, 0, USB_BOT_CBW_SIGNATURE);
    write_u32_le(s_cbw, 4, tag);
    write_u32_le(s_cbw, 8, data_len);
    s_cbw[12] = data_in ? 0x80u : 0x00u;
    s_cbw[14] = (u8)cdb_len;
    k_memcpy(s_cbw + 15, cdb, cdb_len);

    if (!usb_bulk_out(&s_mass_dev, s_cbw, sizeof(s_cbw))) {
        log_command_error("CBW failed", cdb[0]);
        goto recover;
    }

    if (data_len != 0u) {
        int ok = data_in ? usb_bulk_in(&s_mass_dev, data, data_len, &actual)
                         : usb_bulk_out(&s_mass_dev, data, data_len);
        if (!ok) {
            /* A stall ends the data stage early; the status is still coming. */
            if (!usb_bulk_stalled(&s_mass_dev) ||
                !usb_bulk_clear_halt(&s_mass_dev, data_in ? 1u : 0u)) {
                log_command_error(data_in ? "data IN failed" : "data OUT failed", cdb[0]);
                goto recover;
            }
            actual = 0;
        } else if (!data_in) {
            actual = data_len;
        }
    }

    if (!bot_read_csw()) {
        log_command_error("CSW read failed", cdb[0]);
        goto recover;
    }
    if (read_u32_le(s_csw, 0) != USB_BOT_CSW_SIGNATURE ||
        read_u32_le(s_csw, 4) != tag || s_csw[12] > 1u) {
        log_command_error("bad CSW", cdb[0]);
        goto recover;
    }

    residue = read_u32_le(s_csw, 8);
    if (residue > data_len) residue = data_len;
    if (actual > data_len - residue) actual = data_len - residue;
    if (out_done) *out_done = actual;
    result = s_csw[12] == 0u ? BOT_GOOD : BOT_CHECK;
    goto out;

recover:
    /* The next command must not see the remains of this one. */
    (void)usb_bulk_reset_recovery(&s_mass_dev);
out:
    usb_bus_unlock_hid_suspended();
    return result;
}

static u8 scsi_request_sense(void) {
    u8 cdb[16];
    unsigned int done = 0;

    k_memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_REQUEST_SENSE;
    cdb[4] = sizeof(s_sense);
    k_memset(s_sense, 0, sizeof(s_sense));
    if (bot_command(cdb, 6u, s_sense, sizeof(s_sense), 1, &done) != BOT_GOOD || done < 3u) {
        return 0xFFu;
    }
    return (u8)(s_sense[2] & 0x0Fu);
}

/*
 * Issue a command, retrying transport errors and transient device conditions.
 * need_all rejects a short data stage, which matters for sector I/O. Every
 * command here is safe to repeat. *out_sense holds the last sense key.
 */
static int scsi_command(const u8* cdb,
                        unsigned int cdb_len,
                        void* data,
                        unsigned int data_len,
                        int data_in,
                        int need_all,
                        u8* out_sense) {
    if (out_sense) *out_sense = 0;

    for (unsigned int i = 0; i < USB_STORAGE_ATTEMPTS; i++) {
        unsigned int done = 0;
        bot_result_t result = bot_command(cdb, cdb_len, data, data_len, data_in, &done);

        if (result == BOT_GOOD) {
            if (!need_all || done == data_len) return 1;
            log_command_error("short transfer", cdb[0]);
        } else if (result == BOT_CHECK) {
            u8 sense = scsi_request_sense();
            if (out_sense) *out_sense = sense;
            if (sense == SCSI_SENSE_ILLEGAL_REQUEST || sense == SCSI_SENSE_DATA_PROTECT) {
                return 0;
            }
        }
    }
    return 0;
}

static int scsi_test_unit_ready(void) {
    u8 cdb[16];
    k_memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_TEST_UNIT_READY;
    return scsi_command(cdb, 6u, 0, 0, 0, 0, 0);
}

static int scsi_inquiry(void) {
    u8 cdb[16];
    k_memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_INQUIRY;
    cdb[4] = sizeof(s_inquiry);
    k_memset(s_inquiry, 0, sizeof(s_inquiry));
    return scsi_command(cdb, 6u, s_inquiry, sizeof(s_inquiry), 1, 0, 0);
}

static int scsi_read_capacity(void) {
    u8 cdb[16];
    k_memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_READ_CAPACITY_10;
    k_memset(s_capacity, 0, sizeof(s_capacity));
    if (!scsi_command(cdb, 10u, s_capacity, sizeof(s_capacity), 1, 1, 0)) {
        return 0;
    }

    s_sector_count = read_u32_be(s_capacity, 0) + 1u;
    s_sector_size = read_u32_be(s_capacity, 4);
    return s_sector_count != 0u && s_sector_size != 0u;
}

/* Many sticks have no mode pages. Treat those as writable, as others do. */
static int scsi_write_protected(void) {
    u8 cdb[16];
    unsigned int done = 0;
    bot_result_t result;

    k_memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_MODE_SENSE_6;
    cdb[2] = 0x3Fu;
    cdb[4] = USB_STORAGE_MODE_LEN;
    k_memset(s_mode, 0, sizeof(s_mode));
    result = bot_command(cdb, 6u, s_mode, sizeof(s_mode), 1, &done);
    if (result == BOT_CHECK) (void)scsi_request_sense();
    return result == BOT_GOOD && done >= 4u && (s_mode[2] & 0x80u) != 0u;
}

static int scsi_transfer10(u8 command, u32 lba, unsigned short count, void* buf, int data_in) {
    u8 cdb[16];
    k_memset(cdb, 0, sizeof(cdb));
    cdb[0] = command;
    cdb[2] = (u8)((lba >> 24) & 0xFFu);
    cdb[3] = (u8)((lba >> 16) & 0xFFu);
    cdb[4] = (u8)((lba >> 8) & 0xFFu);
    cdb[5] = (u8)(lba & 0xFFu);
    cdb[7] = (u8)((count >> 8) & 0xFFu);
    cdb[8] = (u8)(count & 0xFFu);
    return scsi_command(cdb, 10u, buf, (u32)count * USB_STORAGE_SECTOR_SIZE, data_in, 1, 0);
}

static int usb_storage_range_ok(u32 lba, u32 count) {
    return s_ready && s_sector_size == USB_STORAGE_SECTOR_SIZE &&
           lba < s_sector_count && count <= s_sector_count - lba;
}

static int usb_storage_block_read(block_device_t* dev, u32 lba, u32 count, void* buf) {
    u8* out = (u8*)buf;
    int ok = 1;
    (void)dev;

    if (!buf || !usb_storage_range_ok(lba, count)) {
        return 0;
    }
    usb_bus_op_begin();
    while (count != 0u) {
        unsigned short chunk = count > USB_STORAGE_MAX_SECTORS
                             ? USB_STORAGE_MAX_SECTORS
                             : (unsigned short)count;
        const u8* cached = chunk == USB_STORAGE_MAX_SECTORS ? cache_find(lba) : 0;
        if (cached) {
            k_memcpy(out, cached, USB_STORAGE_CACHE_BYTES);
        } else if (!scsi_transfer10(SCSI_READ_10, lba, chunk, out, 1)) {
            log_command_error("read failed", SCSI_READ_10);
            ok = 0;
            break;
        } else if (chunk == USB_STORAGE_MAX_SECTORS) {
            cache_drop(lba, chunk);
            cache_store(lba, out);
        }
        lba += chunk;
        count -= chunk;
        out += (u32)chunk * USB_STORAGE_SECTOR_SIZE;
    }
    usb_bus_op_end();
    return ok;
}

static int usb_storage_block_write(block_device_t* dev,
                                   u32 lba,
                                   u32 count,
                                   const void* buf) {
    const u8* in = (const u8*)buf;
    int ok = 1;
    (void)dev;

    if (!buf || !usb_storage_range_ok(lba, count)) {
        return 0;
    }
    /* Hold the bus so no other writer can reuse the staging page. */
    usb_bus_op_begin();
    while (count != 0u) {
        unsigned short chunk = count > USB_STORAGE_MAX_SECTORS
                             ? USB_STORAGE_MAX_SECTORS
                             : (unsigned short)count;
        k_memcpy(s_write_buf, in, (u32)chunk * USB_STORAGE_SECTOR_SIZE);
        /* A failed write leaves the sectors unknown, so forget them first. */
        cache_drop(lba, chunk);
        if (!scsi_transfer10(SCSI_WRITE_10, lba, chunk, s_write_buf, 0)) {
            log_command_error("write failed", SCSI_WRITE_10);
            ok = 0;
            break;
        }
        if (chunk == USB_STORAGE_MAX_SECTORS) cache_store(lba, s_write_buf);
        lba += chunk;
        count -= chunk;
        in += (u32)chunk * USB_STORAGE_SECTOR_SIZE;
    }
    usb_bus_op_end();
    return ok;
}

static int usb_storage_block_flush(block_device_t* dev) {
    u8 cdb[16];
    u8 sense = 0;
    (void)dev;

    if (!s_ready) return 0;
    if (s_flush_unsupported) return 1;
    k_memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_SYNCHRONIZE_CACHE_10;
    if (scsi_command(cdb, 10u, 0, 0, 0, 0, &sense)) return 1;
    if (sense == SCSI_SENSE_ILLEGAL_REQUEST) {
        /* No cache to flush: the write itself was the commit. */
        s_flush_unsupported = 1;
        return 1;
    }
    log_command_error("flush failed", SCSI_SYNCHRONIZE_CACHE_10);
    return 0;
}

static void usb_storage_acquire(block_device_t* dev) {
    (void)dev;
    usb_bus_op_begin();
}

static void usb_storage_release(block_device_t* dev) {
    (void)dev;
    usb_bus_op_end();
}

static int usb_storage_busy(block_device_t* dev) {
    (void)dev;
    return usb_bus_busy();
}

static block_device_t s_usb_storage_block = {
    .name = "usb0",
    .sector_size = USB_STORAGE_SECTOR_SIZE,
    .read_only = 1,
    .boot_media = 1,
    .ctx = &s_mass_dev,
    .read = usb_storage_block_read,
    .write = usb_storage_block_write,
    .flush = usb_storage_block_flush,
    .acquire = usb_storage_acquire,
    .release = usb_storage_release,
    .busy = usb_storage_busy
};

static int storage_init(int exclusive) {
    s_ready = 0;
    s_flush_unsupported = 0;
    cache_reset();
    usb_bus_lock_hid_suspended();
    int found = exclusive ? usb_find_only_mass_storage(&s_mass_dev)
                          : usb_find_mass_storage(&s_mass_dev);
    usb_bus_unlock_hid_suspended();
    if (!found) {
        return 0;
    }
    s_mass_dev.timeout_ms = USB_STORAGE_PROBE_TIMEOUT_MS;
    if (!scsi_inquiry()) {
        terminal_puts("usbms: INQUIRY failed\n");
        return 0;
    }
    int unit_ready = 0;
    for (unsigned int i = 0; i < 5u; i++) {
        if (scsi_test_unit_ready()) {
            unit_ready = 1;
            break;
        }
    }
    if (!unit_ready) {
        terminal_puts("usbms: TEST UNIT READY failed\n");
        return 0;
    }
    if (!scsi_read_capacity()) {
        terminal_puts("usbms: READ CAPACITY failed\n");
        return 0;
    }
    if (s_sector_size != USB_STORAGE_SECTOR_SIZE) {
        terminal_puts("usbms: unsupported sector size=");
        terminal_put_uint(s_sector_size);
        terminal_putc('\n');
        return 0;
    }

    s_usb_storage_block.sector_size = s_sector_size;
    s_usb_storage_block.sector_count = s_sector_count;
    s_usb_storage_block.read_only = scsi_write_protected();
    s_mass_dev.timeout_ms = USB_STORAGE_IO_TIMEOUT_MS;
    s_ready = 1;
    terminal_puts("usbms: ready sectors=");
    terminal_put_uint(s_sector_count);
    terminal_puts(" size=");
    terminal_put_uint(s_sector_size);
    terminal_puts(s_usb_storage_block.read_only ? " write-protected\n" : " read/write\n");
    return 1;
}

int usb_storage_init(void) {
    return storage_init(0);
}

int usb_storage_init_exclusive(void) {
    return storage_init(1);
}

block_device_t* usb_storage_block_device(void) {
    return s_ready ? &s_usb_storage_block : 0;
}
