#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  u8;
typedef uint32_t u32;

enum {
    LOADER2_PATCH_KERNEL_LBA = 0x4B4C324C, /* "L2LK" */
    LOADER2_PATCH_KERNEL_SECTORS = 0x4B53324C, /* "L2SK" */
    LOADER2_PATCH_FS_LBA = 0x464C324C, /* "L2LF" */
    LOADER2_PATCH_FS_SECTORS = 0x4653324C, /* "L2SF" */
};

/*
 * Final disk image assembly inputs and layout parameters.
 *
 * The Makefile discovers layout constants from the source files that own
 * them (boot.asm, loader2.asm, mkext2.c) and passes them in here.
 *
 * mkimage itself does not "own" those constants. It just applies them.
 */
typedef struct {
    const char* boot_path;
    const char* loader_path;
    const char* kernel_path;
    const char* fs_path;
    const char* out_path;
    u32 sector_size;
    u32 loader_size;
    u32 fs_room_mb;
    u32 boot_partition_table_offset;
    u32 boot_partition_entry_size;
} Options;

/* Fatal error with a simple fixed message. */
static void die(const char* msg) {
    fprintf(stderr, "mkimage: %s\n", msg);
    exit(1);
}

/* Fatal error that includes errno context for file operations. */
static void die_errno(const char* what, const char* path) {
    fprintf(stderr, "mkimage: %s '%s': %s\n", what, path, strerror(errno));
    exit(1);
}

/*
 * Parse a u32 command-line value.
 *
 * Accepts decimal or 0x-prefixed values. Rejects empty, partial, or
 * out-of-range input so image layout math stays explicit and predictable.
 */
static u32 parse_u32(const char* s, const char* name) {
    char* end = NULL;
    unsigned long v = strtoul(s, &end, 0);
    if (s[0] == '\0' || end == s || *end != '\0') {
        fprintf(stderr, "mkimage: invalid %s: '%s'\n", name, s);
        exit(1);
    }
    if (v > 0xFFFFFFFFul) {
        fprintf(stderr, "mkimage: %s out of range: '%s'\n", name, s);
        exit(1);
    }
    return (u32)v;
}

/*
 * Parse command-line arguments into an Options struct.
 *
 * Required inputs are the already-built component binaries:
 *   - boot.bin
 *   - loader2.bin
 *   - kernel.bin
 *   - filesystem image
 *
 * Required numeric parameters define how those binaries are assembled into
 * the final bootable disk image.
 */
static void parse_args(int argc, char** argv, Options* opt) {
    memset(opt, 0, sizeof(*opt));

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--boot") == 0 && i + 1 < argc) {
            opt->boot_path = argv[++i];
        } else if (strcmp(argv[i], "--loader") == 0 && i + 1 < argc) {
            opt->loader_path = argv[++i];
        } else if (strcmp(argv[i], "--kernel") == 0 && i + 1 < argc) {
            opt->kernel_path = argv[++i];
        } else if (strcmp(argv[i], "--fs") == 0 && i + 1 < argc) {
            opt->fs_path = argv[++i];
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            opt->out_path = argv[++i];
        } else if (strcmp(argv[i], "--sector-size") == 0 && i + 1 < argc) {
            opt->sector_size = parse_u32(argv[++i], "sector size");
        } else if (strcmp(argv[i], "--loader-size") == 0 && i + 1 < argc) {
            opt->loader_size = parse_u32(argv[++i], "loader size");
        } else if (strcmp(argv[i], "--fs-room-mb") == 0 && i + 1 < argc) {
            opt->fs_room_mb = parse_u32(argv[++i], "filesystem room");
        } else if (strcmp(argv[i], "--boot-partition-table-offset") == 0 && i + 1 < argc) {
            opt->boot_partition_table_offset = parse_u32(argv[++i], "boot partition table offset");
        } else if (strcmp(argv[i], "--boot-partition-entry-size") == 0 && i + 1 < argc) {
            opt->boot_partition_entry_size = parse_u32(argv[++i], "boot partition entry size");
        } else {
            fprintf(stderr, "mkimage: unknown or incomplete argument: %s\n", argv[i]);
            exit(1);
        }
    }

    if (!opt->boot_path || !opt->loader_path || !opt->kernel_path ||
        !opt->fs_path || !opt->out_path) {
        die("missing required path arguments");
    }

    if (opt->sector_size == 0) {
        die("sector size must be non-zero");
    }
    if (opt->loader_size == 0) {
        die("loader size must be non-zero");
    }
    if (opt->loader_size % opt->sector_size != 0) {
        die("loader size must be sector-aligned");
    }

    if (opt->boot_partition_table_offset == 0) {
        die("boot partition table offset must be non-zero");
    }
    if (opt->boot_partition_entry_size == 0) {
        die("boot partition entry size must be non-zero");
    }
    if (opt->boot_partition_table_offset + 2 * opt->boot_partition_entry_size > opt->sector_size) {
        die("boot partition table does not fit in boot sector");
    }
}

/*
 * Read a whole file into memory.
 *
 * This is simple and fine here because the inputs are small build artifacts,
 * not arbitrary multi-gigabyte images.
 */
static void read_file(const char* path, u8** out_buf, size_t* out_size) {
    FILE* f = fopen(path, "rb");
    if (!f) die_errno("cannot open", path);

    if (fseek(f, 0, SEEK_END) != 0) die_errno("cannot seek", path);
    long size = ftell(f);
    if (size < 0) die_errno("cannot tell size of", path);
    if (fseek(f, 0, SEEK_SET) != 0) die_errno("cannot seek", path);

    u8* buf = (u8*)malloc((size_t)size);
    if (!buf && size != 0) die("out of memory");

    if (size != 0 && fread(buf, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        die_errno("cannot read", path);
    }

    fclose(f);
    *out_buf = buf;
    *out_size = (size_t)size;
}

/* Write a full buffer or fail. */
static void write_all(FILE* f, const u8* buf, size_t size, const char* out_path) {
    if (size == 0) return;
    if (fwrite(buf, 1, size, f) != size) {
        die_errno("cannot write", out_path);
    }
}

/*
 * Append zero padding.
 *
 * Used to round kernel.bin up to a whole number of sectors before the
 * filesystem image is appended, so it starts at a clean LBA boundary.
 */
static void write_zeroes(FILE* f, size_t count, const char* out_path) {
    static const u8 zeros[4096] = {0};
    while (count > 0) {
        size_t chunk = count < sizeof(zeros) ? count : sizeof(zeros);
        if (fwrite(zeros, 1, chunk, f) != chunk) {
            die_errno("cannot write", out_path);
        }
        count -= chunk;
    }
}

static u32 read_u32_le(const u8* buf, u32 offset) {
    return ((u32)buf[offset + 0]) |
           ((u32)buf[offset + 1] << 8) |
           ((u32)buf[offset + 2] << 16) |
           ((u32)buf[offset + 3] << 24);
}

static void patch_u32_le(u8* buf, u32 offset, u32 value) {
    buf[offset + 0] = (u8)(value & 0xFF);
    buf[offset + 1] = (u8)((value >> 8) & 0xFF);
    buf[offset + 2] = (u8)((value >> 16) & 0xFF);
    buf[offset + 3] = (u8)((value >> 24) & 0xFF);
}

static void patch_loader2_layout(u8* loader, size_t loader_size,
                                 u32 kernel_lba, u32 kernel_sectors,
                                 u32 fs_lba, u32 fs_sectors) {
    int found = 0;
    u32 patch_offset = 0;

    if (loader_size < 16) {
        die("loader image is too small for layout patch");
    }

    for (size_t off = 0; off + 16 <= loader_size; off++) {
        if (read_u32_le(loader, (u32)off + 0) == LOADER2_PATCH_KERNEL_LBA &&
            read_u32_le(loader, (u32)off + 4) == LOADER2_PATCH_KERNEL_SECTORS &&
            read_u32_le(loader, (u32)off + 8) == LOADER2_PATCH_FS_LBA &&
            read_u32_le(loader, (u32)off + 12) == LOADER2_PATCH_FS_SECTORS) {
            found++;
            patch_offset = (u32)off;
        }
    }

    if (found != 1) {
        fprintf(stderr, "mkimage: expected one loader2 layout patch slot, found %d\n", found);
        exit(1);
    }

    patch_u32_le(loader, patch_offset + 0, kernel_lba);
    patch_u32_le(loader, patch_offset + 4, kernel_sectors);
    patch_u32_le(loader, patch_offset + 8, fs_lba);
    patch_u32_le(loader, patch_offset + 12, fs_sectors);
}

static void write_partition_entry(u8* boot, u32 entry_offset, u8 bootable, u8 type,
                                  u32 lba_start, u32 sectors) {
    boot[entry_offset + 0] = bootable;
    boot[entry_offset + 1] = 0;
    boot[entry_offset + 2] = 0;
    boot[entry_offset + 3] = 0;
    boot[entry_offset + 4] = type;
    boot[entry_offset + 5] = 0;
    boot[entry_offset + 6] = 0;
    boot[entry_offset + 7] = 0;
    patch_u32_le(boot, entry_offset + 8, lba_start);
    patch_u32_le(boot, entry_offset + 12, sectors);
}

int main(int argc, char** argv) {
    Options opt;
    parse_args(argc, argv, &opt);

    u8 *boot = NULL, *loader = NULL, *kernel = NULL, *fs = NULL;
    size_t boot_size = 0, loader_size = 0, kernel_size = 0, fs_size = 0;

    read_file(opt.boot_path, &boot, &boot_size);
    read_file(opt.loader_path, &loader, &loader_size);
    read_file(opt.kernel_path, &kernel, &kernel_size);
    read_file(opt.fs_path, &fs, &fs_size);

    /*
     * Validate fixed-layout invariants before building the final image.
     *
     * boot.bin must occupy exactly one sector.
     * loader2.bin must match the size contract owned by loader2.asm.
     */
    if (boot_size != opt.sector_size) {
        fprintf(stderr, "mkimage: boot image must be %u bytes, got %zu\n",
                opt.sector_size, boot_size);
        return 1;
    }
    if (loader_size != opt.loader_size) {
        fprintf(stderr, "mkimage: loader image must be %u bytes, got %zu\n",
                opt.loader_size, loader_size);
        return 1;
    }

    /*
     * Final image layout:
     *   [boot.bin]
     *   [loader2.bin]
     *   [kernel.bin]
     *   [zero padding to next sector boundary]
     *   [filesystem image]
     *
     * The MBR partition table records the kernel and filesystem ranges so stage 2
     * and the kernel can discover them without any boot-sector patch fields.
     */
    size_t padded_kernel_size =
        ((kernel_size + opt.sector_size - 1) / opt.sector_size) * opt.sector_size;
    size_t kernel_pad = padded_kernel_size - kernel_size;
    u32 kernel_sectors = (u32)(padded_kernel_size / opt.sector_size);

    u32 loader_sectors = (u32)(opt.loader_size / opt.sector_size);
    u32 kernel_lba = 1u + loader_sectors;

    if (kernel_sectors > 0xFFFFFFFFu - kernel_lba) {
        die("computed filesystem LBA overflows u32");
    }
    u32 fs_lba = kernel_lba + kernel_sectors;
    u32 fs_sectors = (u32)(fs_size / opt.sector_size);
    /* Empty space the filesystem can grow into. Stage 2 need not know. */
    u32 room_sectors = opt.fs_room_mb * (1024u * 1024u / opt.sector_size);

    /*
     * Populate the MBR partition table entries.
     *
     * Entry 0: kernel image partition
     * Entry 1: ext2 filesystem partition
     */
    write_partition_entry(boot,
                          opt.boot_partition_table_offset + 0u * opt.boot_partition_entry_size,
                          0x80u, 0x83u, kernel_lba, kernel_sectors);
    write_partition_entry(boot,
                          opt.boot_partition_table_offset + 1u * opt.boot_partition_entry_size,
                          0x00u, 0x83u, fs_lba, fs_sectors + room_sectors);
    patch_loader2_layout(loader, loader_size, kernel_lba, kernel_sectors, fs_lba, fs_sectors);

    FILE* out = fopen(opt.out_path, "wb");
    if (!out) die_errno("cannot open output", opt.out_path);

    write_all(out, boot, boot_size, opt.out_path);
    write_all(out, loader, loader_size, opt.out_path);
    write_all(out, kernel, kernel_size, opt.out_path);
    write_zeroes(out, kernel_pad, opt.out_path);
    write_all(out, fs, fs_size, opt.out_path);
    if (room_sectors &&
        (fseek(out, (long)((fs_lba + fs_sectors + room_sectors) * (unsigned long long)opt.sector_size - 1u),
               SEEK_SET) != 0 || fputc(0, out) == EOF)) {
        die("cannot extend the image");
    }

    if (fclose(out) != 0) {
        die_errno("cannot close output", opt.out_path);
    }

    /*
     * Reporting is based on actual artifact sizes, not duplicated constants.
     * That keeps the output honest even if FAT image size changes later.
     */
    printf("kernel:  %zu bytes (%u sectors, LBA %u)\n",
           kernel_size, kernel_sectors, kernel_lba);
    printf("ext2:    %u sectors (%zu MB), LBA %u\n",
           fs_sectors,
           fs_size / (1024u * 1024u),
           fs_lba);
    printf("boot:    partition table offset %u\n",
           opt.boot_partition_table_offset);
    printf("boot:    kernel partition  LBA %u size %u sectors\n",
           kernel_lba, kernel_sectors);
    printf("boot:    ext2 partition    LBA %u size %u sectors\n",
           fs_lba, fs_sectors + room_sectors);

    free(boot);
    free(loader);
    free(kernel);
    free(fs);
    return 0;
}
