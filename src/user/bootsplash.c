#include "fcntl.h"
#include "image_bmp.h"
#include "gfx.h"
#include "stdlib.h"
#include "sys/stat.h"
#include "unistd.h"
#ifdef WYSE_PACKED_SPLASH
#include "puff.h"

/* The image builder uses gzip -n, a single member with a fixed header. */
static int unpack_splash(unsigned char** data, unsigned int* size) {
    const unsigned char* src = *data;
    if (*size < 18 || src[2] != 8 || src[3] != 0) return 0;
    const unsigned char* end = src + *size;
    unsigned long expected = end[-4] | ((unsigned long)end[-3] << 8) |
                             ((unsigned long)end[-2] << 16) | ((unsigned long)end[-1] << 24);
    if (expected < 54 || expected > 16u * 1024u * 1024u) return 0;
    unsigned char* bmp = malloc(expected);
    unsigned long written = expected;
    unsigned long consumed = *size - 18;
    if (!bmp || puff(bmp, &written, src + 10, &consumed) ||
        written != expected || consumed != *size - 18) {
        free(bmp);
        return 0;
    }
    free(*data);
    *data = bmp;
    *size = written;
    return 1;
}
#endif

static int read_file(const char* path, unsigned char** out_data, unsigned int* out_size) {
    struct stat st;

    if (stat(path, &st) < 0 || S_ISDIR(st.st_mode) || st.st_size <= 0) {
        return 0;
    }

    unsigned int size = (unsigned int)st.st_size;
    unsigned char* data = (unsigned char*)malloc(size);
    if (!data) {
        return 0;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        free(data);
        return 0;
    }

    unsigned int pos = 0;
    while (pos < size) {
        int n = read(fd, data + pos, size - pos);
        if (n <= 0) {
            close(fd);
            free(data);
            return 0;
        }
        pos += (unsigned int)n;
    }
    close(fd);

    *out_data = data;
    *out_size = size;
    return 1;
}

static void fit_to_display(unsigned int src_w,
                           unsigned int src_h,
                           unsigned int max_w,
                           unsigned int max_h,
                           unsigned int* out_w,
                           unsigned int* out_h) {
    unsigned int dest_w = src_w;
    unsigned int dest_h = src_h;

    if (dest_w > max_w || dest_h > max_h) {
        if (src_w * max_h > src_h * max_w) {
            dest_w = max_w;
            dest_h = (src_h * dest_w) / src_w;
        } else {
            dest_h = max_h;
            dest_w = (src_w * dest_h) / src_h;
        }
        if (dest_w == 0) dest_w = 1;
        if (dest_h == 0) dest_h = 1;
    }

    *out_w = dest_w;
    *out_h = dest_h;
}

static void scale_row_nearest(const unsigned int* src,
                              unsigned int src_w,
                              unsigned int* dst,
                              unsigned int dst_w) {
    for (unsigned int x = 0; x < dst_w; x++) {
        unsigned int src_x = (x * src_w) / dst_w;
        dst[x] = src[src_x];
    }
}

static int render_bmp(const bmp_image_t* bmp, gfx_surface_t* dst) {
    unsigned int dest_w = 0;
    unsigned int dest_h = 0;
    unsigned int x0;
    unsigned int y0;
    unsigned int* src_row;
    unsigned int last_src_y = 0xFFFFFFFFu;

    fit_to_display(bmp->width, bmp->height, dst->width, dst->height,
                   &dest_w, &dest_h);

    x0 = (dst->width - dest_w) / 2u;
    y0 = (dst->height - dest_h) / 2u;

    src_row = (unsigned int*)malloc(bmp->width * sizeof(unsigned int));
    if (!src_row) {
        return 0;
    }

    gfx_clear(dst, 0);
    for (unsigned int y = 0; y < dest_h; y++) {
        unsigned int src_y = y * bmp->height / dest_h;
        if (src_y != last_src_y) {
            if (bmp_decode_row_xrgb8888(bmp, src_y, src_row, bmp->width) != BMP_OK) {
                free(src_row);
                return 0;
            }
            last_src_y = src_y;
        }

        scale_row_nearest(src_row, bmp->width,
                          dst->pixels + (y0 + y) * dst->pitch_pixels + x0,
                          dest_w);
    }

    free(src_row);
    return 1;
}

static int show_splash(const char* path) {
    unsigned char* data = 0;
    unsigned int size = 0;
    bmp_image_t bmp;
    gfx_context_t gfx;

    if (!read_file(path, &data, &size)) {
        return 0;
    }
#ifdef WYSE_PACKED_SPLASH
    if (size >= 2 && data[0] == 0x1f && data[1] == 0x8b && !unpack_splash(&data, &size)) {
        free(data);
        return 0;
    }
#endif
    if (bmp_parse(data, size, &bmp) != BMP_OK) {
        free(data);
        return 0;
    }
    if (gfx_open(&gfx) < 0) {
        free(data);
        return 0;
    }
    if (!render_bmp(&bmp, &gfx.backbuffer)) {
        gfx_close(&gfx);
        free(data);
        return 0;
    }

    int presented = gfx_present(&gfx) >= 0;
    gfx_close(&gfx);
    free(data);
    return presented;
}

void _start(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "boot/splash.bmp";

    exit(show_splash(path) ? 0 : 1);
}
