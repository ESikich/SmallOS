/*
 * Runs the kernel's ext2 driver on this computer against a disk image, with a
 * device that can lose power or fail at any write.
 *
 * Usage: ext2_journal image work-dir volume-MB seed changes [step [errors|saves]]
 *
 * With "errors", a write fails instead, once or from then on. With "saves",
 * every change replaces one small file the way a game save does, which fills
 * the journal without emptying it.
 *
 * A device may keep any of the writes since its last flush and lose the rest,
 * so each cut is tried with all of them, with none and with a random choice.
 * After every cut the volume must hold exactly what it held after some change,
 * no older than the last completed sync.
 */
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef GROW_ALWAYS
#define EXT2_GROW_BELOW 0x7FFFFFFFu
#endif
#include "../src/drivers/ext2.c"

/* ---- the kernel around the driver ---- */
static int s_verbose;
static unsigned int s_seconds = 1000;
void terminal_putc(char c) { if (s_verbose) putchar(c); }
void terminal_puts(const char* s) { if (s_verbose) fputs(s, stdout); }
void terminal_put_uint(unsigned int v) { if (s_verbose) printf("%u", v); }
void k_memcpy(void* d, const void* s, k_size_t n) { memmove(d, s, n); }
void k_memset(void* d, unsigned char v, k_size_t n) { memset(d, v, n); }
int k_strlen(const char* s) { return (int)strlen(s); }
int k_strcmp(const char* a, const char* b) { return strcmp(a, b) == 0; }
int k_starts_with(const char* s, const char* p) { return !strncmp(s, p, strlen(p)); }
void k_strncpy(char* d, const char* s, k_size_t n) { strncpy(d, s, n); }
u32 pmm_alloc_contiguous_frames(u32 n) { return (u32)aligned_alloc(4096, n * 4096u); }
u32 pmm_alloc_frame(void) { return pmm_alloc_contiguous_frames(1); }
void pmm_free_frame(u32 p) { free((void*)p); }
void pmm_free_contiguous_frames(u32 p, u32 n) { (void)n; free((void*)p); }
void* paging_phys_to_kernel_virt(u32 p) { return (void*)p; }
u32 paging_kernel_virt_to_phys(const void* p) { return (u32)p; }
unsigned int timer_get_seconds(void) { return s_seconds; }
unsigned int timer_get_realtime_seconds(void) { return 1700000000u + s_seconds; }
int boot_info_ramdisk_valid(void) { return 0; }
u32 boot_info_ramdisk_phys(void) { return 0; }
u32 boot_info_ramdisk_size(void) { return 0; }

/* ---- the device ---- */
#define FIRST_LBA 8u
#define UNIT 4096u
typedef struct { u32 block; int epoch; u8* data; } write_t;
static write_t* s_log;
static u32 s_log_count, s_log_room;
static int s_epoch;
static int s_fd, s_recording, s_undo;
static u32 s_blocks;
static long s_fail_at = -1, s_writes;
static int s_fail_forever;

static void fail(const char* what) {
    printf("FAIL: %s\n", what);
    exit(1);
}

static void store(u32 block, const void* data) {
    if (pwrite(s_fd, data, UNIT, (off_t)block * UNIT) != UNIT) fail("host write");
}

static void load(u32 block, void* data) {
    if (pread(s_fd, data, UNIT, (off_t)block * UNIT) != UNIT) fail("host read");
}

static void remember(u32 block, const void* data) {
    if (s_log_count == s_log_room) {
        s_log_room = s_log_room ? s_log_room * 2 : 1024;
        s_log = realloc(s_log, s_log_room * sizeof(*s_log));
    }
    s_log[s_log_count].block = block;
    s_log[s_log_count].epoch = s_epoch;
    s_log[s_log_count].data = malloc(UNIT);
    memcpy(s_log[s_log_count++].data, data, UNIT);
}

int block_read(block_device_t* dev, u32 lba, u32 count, void* out) {
    (void)dev;
    if (lba == 0 && count == 1) {
        u8* mbr = out;
        memset(mbr, 0, 512);
        mbr[466] = 0x83;
        write_u32_le(mbr, 470, FIRST_LBA);
        write_u32_le(mbr, 474, s_blocks * 8u);
        mbr[510] = 0x55; mbr[511] = 0xAA;
        return 1;
    }
    if (lba % 8 || count % 8 || lba / 8 - 1 + count / 8 > s_blocks) fail("read outside volume");
    for (u32 i = 0; i < count / 8; i++) load(lba / 8 - 1 + i, (u8*)out + i * UNIT);
    return 1;
}

int block_write(block_device_t* dev, u32 lba, u32 count, const void* data) {
    (void)dev;
    if (lba < FIRST_LBA || lba % 8 || count % 8 || lba / 8 - 1 + count / 8 > s_blocks) {
        fail("write outside volume");
    }
    for (u32 i = 0; i < count / 8; i++) {
        u32 block = lba / 8 - 1 + i;
        long n = s_writes++;
        if (s_fail_at >= 0 && (n == s_fail_at || (s_fail_forever && n > s_fail_at))) {
            /* Reported as failed, but every other one arrived all the same. */
            if (n % 2) store(block, (const u8*)data + i * UNIT);
            return 0;
        }
        if (s_recording) remember(block, (const u8*)data + i * UNIT);
        if (s_undo) {
            u8 old[UNIT];
            load(block, old);
            remember(block, old);
        }
        store(block, (const u8*)data + i * UNIT);
    }
    return 1;
}

int block_flush(block_device_t* dev) { (void)dev; s_epoch++; return 1; }
void block_acquire(block_device_t* dev) { (void)dev; }
void block_release(block_device_t* dev) { (void)dev; }
int block_busy(block_device_t* dev) { (void)dev; return 0; }

static int device_ok(block_device_t* d, u32 l, u32 c, void* b) { return block_read(d, l, c, b); }
static block_device_t s_dev = { .name = "test", .sector_size = 512, .read = device_ok };

static int mount(void) {
    ext2_use_block_device(&s_dev);
    return ext2_init();
}

/* ---- what the volume should hold ---- */
#define FILES 40
typedef struct { char path[64]; int used, dir; u32 size; u8* data; } entry_t;
static entry_t s_model[FILES];
static unsigned int s_seed;
static u32 rnd(u32 n) { return (u32)rand_r(&s_seed) % n; }

static unsigned long long hash(unsigned long long h, const void* data, u32 n) {
    const u8* p = data;
    for (; n >= 4; n -= 4, p += 4) h = (h ^ *(const u32*)p) * 0x100000001B3ull + (h >> 29);
    while (n--) h = (h ^ *p++) * 0x100000001B3ull;
    return h;
}

static unsigned long long entry_hash(const char* path, int dir, const u8* data, u32 size) {
    unsigned long long h = hash(0xCBF29CE484222325ull + (unsigned)dir, path, strlen(path));
    h = hash(h, &size, 4);
    return size ? hash(h, data, size) : h;
}

static unsigned long long model_digest(void) {
    unsigned long long sum = 0;
    for (int i = 0; i < FILES; i++) {
        entry_t* e = &s_model[i];
        if (e->used) sum += entry_hash(e->path, e->dir, e->data, e->dir ? 0 : e->size);
    }
    return sum;
}

static int volume_digest(const char* dir, unsigned long long* sum) {
    ext2_dirent_info_t list[64];
    u32 count = 0;
    static u8 data[16u << 20];

    if (!ext2_dirents_read(dir, 0, list, 64, &count)) return 0;
    for (u32 i = 0; i < count; i++) {
        char path[600];
        u32 got = 0;
        if (!strcmp(list[i].name, ".") || !strcmp(list[i].name, "..")) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, list[i].name);
        if (!list[i].is_dir &&
            (!ext2_read_at_path(path, 0, data, sizeof(data), &got) || got != list[i].size)) return 0;
        *sum += entry_hash(path, list[i].is_dir, data, got);
        if (list[i].is_dir && !volume_digest(path, sum)) return 0;
    }
    return 1;
}

static int exists(const char* path) {
    for (int i = 0; i < FILES; i++) if (s_model[i].used && !strcmp(s_model[i].path, path)) return i + 1;
    return 0;
}

static int has_children(const char* path) {
    size_t n = strlen(path);
    for (int i = 0; i < FILES; i++) {
        if (s_model[i].used && !strncmp(s_model[i].path, path, n) && s_model[i].path[n] == '/') return 1;
    }
    return 0;
}

static u32 new_size(void) {
    u32 kind = rnd(10);
    if (kind == 0) return 0;
    if (kind < 6) return rnd(9000);
    if (kind < 9) return rnd(120000);
    return rnd(4500000);
}

static unsigned long long s_between;
static int s_overwrote, s_overwrite, s_saves;

/* Make one random change. Returns 0 if the driver refused it, -1 if it was skipped. */
static int change(void) {
    char path[64];
    int kind = (int)rnd(100);
    int found, slot;
    u32 top = rnd(4);

    if (s_saves) {
        entry_t* e = &s_model[0];
        u8* data = malloc(8192);
        for (u32 i = 0; i < 8192; i++) data[i] = (u8)rnd(256);
        free(e->data);
        *e = (entry_t){ .path = "/save", .used = 1, .size = 8192, .data = data };
        return ext2_write_path("/save.tmp", data, 8192) && ext2_move("/save.tmp", "/save");
    }

    if (kind < 12) snprintf(path, sizeof(path), "/d%u", top);
    else if (rnd(3)) snprintf(path, sizeof(path), "/d%u/f%u", top, rnd(6));
    else snprintf(path, sizeof(path), "/r%u", rnd(5));
    found = exists(path);
    for (slot = 0; slot < FILES && s_model[slot].used; slot++) {}
    if (slot == FILES) return -1;
    if (path[1] == 'd' && kind >= 12) {
        char parent[4] = { '/', 'd', path[2], 0 };
        if (!exists(parent)) return -1;
    }
    if (kind < 12) {
        if (!found) {
            if (!ext2_mkdir(path)) return 0;
            s_model[slot].used = s_model[slot].dir = 1;
            strcpy(s_model[slot].path, path);
            return 1;
        }
        if (has_children(path)) return -1;
        if (!ext2_rmdir(path)) return 0;
        s_model[found - 1].used = 0;
        return 1;
    }
    if (kind < 55) {
        u32 size = new_size();
        u8* data = malloc(size + 1);
        for (u32 i = 0; i < size; i++) data[i] = (u8)rnd(256);
        /* Data that looks like the journal's own blocks. */
        if (size >= 4 && !rnd(4)) write_be32(data, 0, JOURNAL_MAGIC);
        if (found && s_free_blocks < size / UNIT + s_model[found - 1].size / UNIT + 1100u) {
            /* No room for both copies, so the file may be seen empty in between. */
            u32 old = s_model[found - 1].size;
            s_model[found - 1].size = 0;
            s_between = model_digest();
            s_model[found - 1].size = old;
        }
        if (!ext2_write_path(path, data, size)) { free(data); return 0; }
        if (found) { slot = found - 1; free(s_model[slot].data); }
        s_model[slot] = (entry_t){ .used = 1, .size = size, .data = data };
        strcpy(s_model[slot].path, path);
        return 1;
    }
    if (!found) return -1;
    entry_t* e = &s_model[found - 1];
    if (kind < 65) {
        u32 add = 1 + rnd(70000);
        u32 size = e->size;
        if (size + add > 6000000) return -1;
        e->data = realloc(e->data, size + add);
        for (u32 i = 0; i < add; i++) e->data[size + i] = (u8)rnd(256);
        if (!ext2_write_at_path(path, size, e->data + size, add, &size, 0)) return 0;
        e->size = size;
        return 1;
    }
    if (kind < 68 && s_overwrite && e->size) {
        /* In place, so a cut in the middle may leave a mixture. */
        u32 size = e->size;
        u32 len;
        if (rnd(2) && size > 1) {
            size = 1 + rnd(size < UNIT ? size : UNIT);
            if (!ext2_resize_path(path, size)) return 0;
            if (rnd(2) && !ext2_sync()) return 0;
        }
        len = size < 2 * UNIT ? 2 * UNIT : size;
        e->data = realloc(e->data, len);
        for (u32 i = 0; i < len; i++) e->data[i] = (u8)rnd(256);
        if (!ext2_write_at_path(path, 0, e->data, len, &size, 0)) return 0;
        e->size = len;
        s_overwrote = 1;
        return 1;
    }
    if (kind < 72) {
        u32 size = rnd(e->size > UNIT && rnd(2) ? UNIT : e->size + 1);
        if (!ext2_resize_path(path, size)) return 0;
        e->size = size;
        return 1;
    }
    if (kind < 84) {
        if (!ext2_rm(path)) return 0;
        e->used = 0;
        free(e->data);
        return 1;
    }
    char to[64];
    int target;
    snprintf(to, sizeof(to), "/r%u", rnd(5));
    target = exists(to);
    if (!strcmp(to, path)) return -1;
    if (!ext2_move(path, to)) return 0;
    if (target) { s_model[target - 1].used = 0; free(s_model[target - 1].data); }
    strcpy(e->path, to);
    return 1;
}

/* ---- the test ---- */
typedef struct { u32 log; int synced; unsigned long long digest; } point_t;

static void copy_image(const char* from, const char* to) {
    char cmd[1200];
    snprintf(cmd, sizeof(cmd), "cp --sparse=always '%s' '%s' && truncate -s %lluK '%s'",
             from, to, s_blocks * 4ull, to);
    if (system(cmd)) fail("copy");
}

static int linux_check(const char* image) {
    char cmd[1200];
    snprintf(cmd, sizeof(cmd), "e2fsck -fn '%s' >'%s.fsck' 2>&1", image, image);
    if (!system(cmd)) return 1;
    snprintf(cmd, sizeof(cmd), "cat '%s.fsck'", image);
    if (system(cmd)) fail("cat");
    return 0;
}

static void open_image(const char* path) {
    if (s_fd > 0) close(s_fd);
    s_fd = open(path, O_RDWR);
    if (s_fd < 0) fail("open image");
}

static void undo(u32 from) {
    while (s_log_count > from) {
        s_log_count--;
        store(s_log[s_log_count].block, s_log[s_log_count].data);
        free(s_log[s_log_count].data);
    }
}

/* Does the mounted volume match a point that is allowed after this cut? With
 * flushed unset, the cut came before the flush that follows the last write. */
static int allowed(const point_t* points, int count, u32 cut, int flushed, int* found) {
    unsigned long long sum = 0;
    int first = 0;
    if (!volume_digest("", &sum)) return 0;
    for (int i = 0; i < count && points[i].log <= cut; i++) {
        if (points[i].synced && (flushed || points[i].log < cut)) first = i;
    }
    for (int i = first; i < count; i++) {
        if (points[i].digest == sum) { *found = i; return 1; }
        if (points[i].log > cut) break;
    }
    return 0;
}

/* If adding the journal failed, the first change after a restart does it. */
static int settle(void) {
    if (s_journal.active) return ext2_close();
    s_fail_at = -1;
    return mount() && ext2_mkdir("/settle") && s_journal.active && ext2_close();
}

/* Fail one write in each run, restart, and look at what is left. */
static int test_errors(const char* image, const char* live, unsigned seed, int changes, int step) {
    int runs = 0, continued = 0;
    long total = 0;

    for (long at = 0; at <= total; at += step) {
        for (int forever = 0; forever < 2; forever++) {
            point_t points[2 * 64 + 2];
            int count = 0, found, failed = 0;
            memset(s_model, 0, sizeof(s_model));
            s_seed = seed;
            copy_image(image, live);
            open_image(live);
            s_fail_at = -1;
            if (!mount()) fail("mount");
            s_writes = 0;
            s_fail_at = total ? at : -1;
            s_fail_forever = forever;
            points[count++] = (point_t){ 0, 1, model_digest() };
            for (int i = 0; i < changes && !failed; i++) {
                int rc = change();
                if (!rc) failed = 1;
                if (rc <= 0) continue;
                points[count++] = (point_t){ 0, 0, model_digest() };
                if (rnd(4)) continue;
                if (!ext2_sync()) failed = 1;
                else points[count - 1].synced = 1;
            }
            if (!total) {
                total = s_writes;
                if (failed || total < 50) fail("run without errors");
                forever = 2;
                at = -step;
                break;
            }
            if (!forever && failed && !s_journal.failed) {
                /* One lost write must not damage what follows. */
                for (int i = 0; i < 10; i++) (void)change();
                if (!ext2_close() || !settle() || !linux_check(live)) { printf("write %ld\n", at); fail("after one error"); }
                continued++;
                continue;
            }
            s_fail_at = -1;
            if (!mount() || !allowed(points, count, 0, 1, &found) || !settle() || !linux_check(live)) {
                printf("write %ld of %ld, forever %d\n", at, total, forever);
                fail("volume after a write error");
            }
            runs++;
        }
    }
    printf("PASS: %d restarts and %d continued runs after write errors\n", runs, continued);
    return 0;
}

int main(int argc, char** argv) {
    static char live[600], crash[600];
    point_t* points;
    u32 (*mixed)[2];
    int mixtures = 0;
    int count = 0, changes, step, made = 0, checked = 0, linux_checked = 0;
    u32 total, applied = 0;

    if (argc < 6) return 2;
    setvbuf(stdout, 0, _IOLBF, 0);
    s_blocks = (u32)atoi(argv[3]) * 256u;
    s_seed = (unsigned)atoi(argv[4]);
    changes = atoi(argv[5]);
    step = argc > 6 ? atoi(argv[6]) : 1;
    s_verbose = getenv("VERBOSE") != 0;
    snprintf(live, sizeof(live), "%s/live.img", argv[2]);
    snprintf(crash, sizeof(crash), "%s/crash.img", argv[2]);
    s_saves = argc > 7 && !strcmp(argv[7], "saves");
    mixed = calloc((size_t)changes + 1, sizeof(*mixed));
    if (argc > 7 && !s_saves) return test_errors(argv[1], live, s_seed, changes < 64 ? changes : 64, step);
    copy_image(argv[1], live);
    copy_image(argv[1], crash);
    open_image(live);
    points = calloc((size_t)changes * 3 + 4, sizeof(*points));

    if (!mount()) fail("first mount");
    s_overwrite = 1;
    s_recording = 1;
    points[count++] = (point_t){ 0, 1, model_digest() };
    for (int i = 0; i < changes; i++) {
        u32 before = s_log_count;
        s_between = 0;
        s_overwrote = 0;
        int rc = change();
        if (!rc) fail("a change was refused");
        if (rc < 0) continue;
        made++;
        if (s_verbose) {
            printf("change %d, writes %u to %u, free %u, freed %u:", i, before, s_log_count, s_free_blocks, s_journal.freed);
            for (int j = 0; j < FILES; j++) if (s_model[j].used) printf(" %s=%u", s_model[j].path, s_model[j].size);
            printf("\n");
        }
        if (s_between) points[count++] = (point_t){ before, 0, s_between };
        points[count++] = (point_t){ s_log_count, 0, model_digest() };
        if (s_overwrote || s_saves || !rnd(4)) {
            if (!ext2_sync()) fail("sync");
            if (s_overwrote) {
                mixed[mixtures][0] = before;
                mixed[mixtures++][1] = s_log_count;
            }
            points[count] = points[count - 1];
            points[count].log = s_log_count;
            points[count++].synced = 1;
        }
    }
    if (!ext2_close()) fail("close");
    points[count] = points[count - 1];
    points[count].log = s_log_count;
    points[count++].synced = 1;
    s_recording = 0;
    {
        unsigned long long sum = 0;
        if (!volume_digest("", &sum) || sum != model_digest()) fail("live volume differs");
        if (!mount()) fail("mount after close");
        sum = 0;
        if (!volume_digest("", &sum) || sum != model_digest()) fail("reopened volume differs");
    }
    if (!s_journal.active) fail("no journal was added");
    if (!linux_check(live)) fail("e2fsck on the closed volume");
    printf("%d changes, %u writes, %d flushes, %u of %u MB in use\n", made, s_log_count,
           s_epoch, s_total_blocks / 256u, s_limit_blocks / 256u);

    /* Now cut the power after each write. */
    open_image(crash);
    total = s_log_count;
    for (u32 cut = 0; cut <= total; cut += (u32)step) {
        /* The flush after the last write has not happened. Those before it have. */
        u32 safe = cut;
        while (safe && s_log[safe - 1].epoch == s_log[cut - 1].epoch) safe--;
        for (; applied < safe; applied++) store(s_log[applied].block, s_log[applied].data);
        for (int mode = 0; mode < 3; mode++) {
            int at = -1, skip = 0;
            if (mode && safe == cut) break;
            for (int i = 0; i < mixtures; i++) {
                if (cut > mixed[i][0] && (cut < mixed[i][1] || (mode && cut == mixed[i][1]))) skip = 1;
            }
            if (skip) continue;
            s_undo = 1;
            for (u32 i = safe; i < cut; i++) {
                u8 old[UNIT];
                if (mode == 1 || (mode == 2 && rnd(2))) continue;
                load(s_log[i].block, old);
                remember(s_log[i].block, old);
                store(s_log[i].block, s_log[i].data);
            }
            if (checked % 97 == 96) {
                /* Linux must be able to replay the journal as well. */
                char cmd[1400], other[640];
                int before = s_fd;
                snprintf(other, sizeof(other), "%s.linux", crash);
                copy_image(crash, other);
                snprintf(cmd, sizeof(cmd), "e2fsck -y -E journal_only '%s' >'%s.fsck' 2>&1; test $? -le 1", other, other);
                if (system(cmd)) fail("e2fsck replaying the journal");
                s_undo = 0;
                s_fd = open(other, O_RDWR);
                if (!mount() || !allowed(points, count, cut, !mode, &at)) fail("volume after e2fsck replayed it");
                close(s_fd);
                unlink(other);
                s_fd = before;
                s_undo = 1;
            }
            if (checked % 7 == 0) {
                /* Behind a write-protect switch it is replayed in memory. */
                long writes = s_writes;
                s_dev.read_only = 1;
                if (!mount() || !allowed(points, count, cut, !mode, &at) || ext2_mkdir("/no") ||
                    s_writes != writes) fail("write-protected volume after a power cut");
                s_dev.read_only = 0;
            }
            if (!mount() || !allowed(points, count, cut, !mode, &at)) {
                printf("cut %u of %u, mode %d, state %d\n", cut, total, mode, at);
                if (s_verbose) { ext2_ls_path("/"); for (int d = 0; d < 4; d++) { char p[4] = { '/', 'd', (char)('0' + d), 0 }; ext2_ls_path(p); } }
                fail("volume after a power cut");
            }
            checked++;
            if (checked % 97 == 0) {
                unsigned long long sum = 0;
                /* The first change finishes a journal that was being added. */
                if (!s_want_journal && !linux_check(crash)) { printf("cut %u mode %d\n", cut, mode); fail("e2fsck after recovery"); }
                /* It must still take changes. */
                if (!ext2_write_path("/after", (const u8*)"more", 4) || !ext2_close() ||
                    !volume_digest("", &sum) || !linux_check(crash)) fail("writing after recovery");
                linux_checked++;
            }
            undo(total);
            s_undo = 0;
        }
    }
    printf("PASS: %d power cuts, %d also replayed and checked by e2fsck\n", checked, linux_checked);
    return 0;
}
