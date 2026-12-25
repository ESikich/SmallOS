#include "fb_console.h"
#include "terminal.h"
#include "boot_info.h"
#include "paging.h"
#include "memory.h"
#include "klib.h"
#include "cpu.h"
#include "ports.h"
#include "timer.h"
#include "pci.h"
#include "uapi_display.h"

#define FB_FONT_WIDTH 8u
#define FB_FONT_HEIGHT 16u
#define FB_MAX_COLS 160
#define FB_MAX_ROWS 64
#define FB_MAX_BYTES (16u * 1024u * 1024u)
#define FB_MAX_PAGES 5u
#define FB_COLOR_BG 0x00000000u
#define FB_COLOR_FG 0x00FFFFFFu
#define VGA_INPUT_STATUS_1 0x3dau
#define VGA_STATUS_VRETRACE 0x08u
#define FB_VBLANK_WAIT_LIMIT 100000u
#define BGA_INDEX_PORT 0x01ceu
#define BGA_DATA_PORT 0x01cfu
#define BGA_INDEX_ID 0u
#define BGA_INDEX_XRES 1u
#define BGA_INDEX_YRES 2u
#define BGA_INDEX_BPP 3u
#define BGA_INDEX_ENABLE 4u
#define BGA_INDEX_VIRT_WIDTH 6u
#define BGA_INDEX_VIRT_HEIGHT 7u
#define BGA_INDEX_X_OFFSET 8u
#define BGA_INDEX_Y_OFFSET 9u
#define BGA_INDEX_VIDEO_MEMORY_64K 10u
#define BGA_ID_MIN 0xb0c0u
#define BGA_ID_MAX 0xb0c5u
#define BGA_ENABLE_ENABLED 0x0001u
#define BGA_ENABLE_LFB 0x0040u
#define BGA_ENABLE_NOCLEARMEM 0x0080u

typedef struct {
    volatile u8* base;
    u32 phys;
    u32 width;
    u32 height;
    u32 pitch;
    u32 bpp;
    u32 page_bytes;
    u32 mapped_bytes;
    int page_flip_ready;
    unsigned int page_count;
    unsigned int visible_page;
    unsigned int draw_page;
    int rows;
    int cols;
    int row;
    int col;
    int ready;
    int update_depth;
    int dirty_min_row;
    int dirty_max_row;
    unsigned char dirty[FB_MAX_ROWS][FB_MAX_COLS];
    char cells[FB_MAX_ROWS][FB_MAX_COLS];
} fb_state_t;

static fb_state_t* fb;

static const u8* fb_font(void) {
    return (const u8*)BOOT_FONT_PHYS;
}

static void fb_dirty_reset(void) {
    fb->dirty_min_row = fb->rows;
    fb->dirty_max_row = -1;
    for (int r = 0; r < fb->rows; r++) {
        for (int c = 0; c < fb->cols; c++) {
            fb->dirty[r][c] = 0;
        }
    }
}

static void fb_dirty_cell(int r, int c) {
    if (r < 0 || c < 0 || r >= fb->rows || c >= fb->cols) {
        return;
    }

    fb->dirty[r][c] = 1;
    if (r < fb->dirty_min_row) fb->dirty_min_row = r;
    if (r > fb->dirty_max_row) fb->dirty_max_row = r;
}

static void fb_dirty_all(void) {
    fb->dirty_min_row = 0;
    fb->dirty_max_row = fb->rows - 1;
    for (int r = 0; r < fb->rows; r++) {
        for (int c = 0; c < fb->cols; c++) {
            fb->dirty[r][c] = 1;
        }
    }
}

static void fb_store_words(volatile u32* dst, u32 value, u32 count) {
    void* out = (void*)dst;

    __asm__ __volatile__(
        "cld\n\t"
        "rep stosl"
        : "+D"(out), "+c"(count)
        : "a"(value)
        : "memory");
}

static void fb_copy_words(volatile u32* dst, const u32* src, u32 count) {
    void* out = (void*)dst;
    const void* in = (const void*)src;

    __asm__ __volatile__(
        "cld\n\t"
        "rep movsl"
        : "+D"(out), "+S"(in), "+c"(count)
        :
        : "memory");
}

static unsigned int fb_irq_save(void) {
    unsigned int flags;

    __asm__ __volatile__("pushf; pop %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static void fb_irq_restore(unsigned int flags) {
    __asm__ __volatile__("push %0; popf" :: "r"(flags) : "memory", "cc");
}

static void fb_irq_enable(void) { __asm__ __volatile__("sti" ::: "memory"); }

#include "fb_geode.h"

static int fb_wait_vblank(void) {
    unsigned int flags;
    unsigned int i;

    /*
     * Syscalls enter with IF cleared.  A page flip can wait close to a full
     * refresh interval here, so let IRQs through while polling or SB DMA
     * completion gets delayed and playback fights the renderer.
     *
     * If we happen to arrive during retrace, wait for that retrace to finish
     * and then flip at the start of the next one.  Flipping at the tail end of
     * an existing retrace is still late enough to show a small top-edge tear.
     */
    flags = fb_irq_save();
    fb_irq_enable();
    unsigned start=timer_get_ticks();
    unsigned limit=timer_get_hz()/25u+1u;

    for (i = 0; i < FB_VBLANK_WAIT_LIMIT; i++) {
        if (!(inb(VGA_INPUT_STATUS_1) & VGA_STATUS_VRETRACE)) {
            break;
        }
        if (!(i&255u) && timer_get_ticks()-start>=limit) goto timeout;
        __asm__ __volatile__("pause" ::: "memory");
    }
    if (i==FB_VBLANK_WAIT_LIMIT) goto timeout;
    for (i = 0; i < FB_VBLANK_WAIT_LIMIT; i++) {
        if (inb(VGA_INPUT_STATUS_1) & VGA_STATUS_VRETRACE) {
            break;
        }
        if (!(i&255u) && timer_get_ticks()-start>=limit) goto timeout;
        __asm__ __volatile__("pause" ::: "memory");
    }

    __asm__ __volatile__("cli" ::: "memory");
    fb_irq_restore(flags);
    return i!=FB_VBLANK_WAIT_LIMIT;
timeout:
    fb_irq_restore(flags);
    return 0;
}

static unsigned short fb_bga_read(unsigned short index) {
    outw(BGA_INDEX_PORT, index);
    return inw(BGA_DATA_PORT);
}

static void fb_bga_write(unsigned short index, unsigned short value) {
    outw(BGA_INDEX_PORT, index);
    outw(BGA_DATA_PORT, value);
}

static int fb_bga_detect(void) {
    unsigned short id = fb_bga_read(BGA_INDEX_ID);
    return id >= BGA_ID_MIN && id <= BGA_ID_MAX;
}

static void fb_bga_set_scanout_page(unsigned int page) {
    if (!fb || !fb->page_flip_ready) {
        return;
    }
    fb_wait_vblank();
    fb_bga_write(BGA_INDEX_X_OFFSET, 0u);
    fb_bga_write(BGA_INDEX_Y_OFFSET, (unsigned short)(page * fb->height));
    fb->visible_page = page;
    fb->draw_page = (page + 1u) % fb->page_count;
}

static int fb_bga_try_page_flip(u32 page_bytes, unsigned int page_count) {
    u32 vram_bytes;
    u32 virtual_width;
    u32 virtual_height;
    u32 needed_bytes;

    if (!fb_bga_detect()) {
        return 0;
    }
    if (page_count < 2u || page_count > FB_MAX_PAGES) {
        return 0;
    }
    if (page_bytes == 0u || page_bytes > FB_MAX_BYTES / page_count) {
        return 0;
    }

    needed_bytes = page_bytes * page_count;
    vram_bytes = (u32)fb_bga_read(BGA_INDEX_VIDEO_MEMORY_64K) * 64u * 1024u;
    if (vram_bytes < needed_bytes) {
        return 0;
    }

    virtual_width = fb->pitch / 4u;
    virtual_height = fb->height * page_count;
    if (fb->width > 0xffffu ||
        fb->height > 0xffffu ||
        virtual_width < fb->width ||
        virtual_width > 0xffffu ||
        virtual_height > 0xffffu) {
        return 0;
    }

    fb_bga_write(BGA_INDEX_ENABLE, 0u);
    fb_bga_write(BGA_INDEX_XRES, (unsigned short)fb->width);
    fb_bga_write(BGA_INDEX_YRES, (unsigned short)fb->height);
    fb_bga_write(BGA_INDEX_BPP, 32u);
    fb_bga_write(BGA_INDEX_VIRT_WIDTH, (unsigned short)virtual_width);
    fb_bga_write(BGA_INDEX_VIRT_HEIGHT, (unsigned short)virtual_height);
    fb_bga_write(BGA_INDEX_X_OFFSET, 0u);
    fb_bga_write(BGA_INDEX_Y_OFFSET, 0u);
    fb_bga_write(BGA_INDEX_ENABLE,
                 BGA_ENABLE_ENABLED | BGA_ENABLE_LFB | BGA_ENABLE_NOCLEARMEM);

    if (fb_bga_read(BGA_INDEX_XRES) != (unsigned short)fb->width ||
        fb_bga_read(BGA_INDEX_YRES) != (unsigned short)fb->height ||
        fb_bga_read(BGA_INDEX_BPP) != 32u ||
        fb_bga_read(BGA_INDEX_VIRT_WIDTH) != (unsigned short)virtual_width ||
        fb_bga_read(BGA_INDEX_VIRT_HEIGHT) < (unsigned short)virtual_height) {
        return 0;
    }

    fb->page_bytes = page_bytes;
    fb->mapped_bytes = needed_bytes;
    fb->page_flip_ready = 1;
    fb->page_count = page_count;
    fb->visible_page = 0u;
    fb->draw_page = 1u;
    return 1;
}

static volatile u8* fb_page_base(unsigned int page) {
    return fb->base + (u32)page * fb->page_bytes;
}

static void fb_copy_rect_to_page(unsigned int page, unsigned int x,
                                 unsigned int y, unsigned int w,
                                 unsigned int h,
                                 unsigned int pitch_pixels,
                                 const unsigned int* pixels) {
    volatile u8* base = fb_page_base(page);

    for (unsigned int py = 0; py < h; py++) {
        volatile u32* dst =
            (volatile u32*)(base + (y + py) * fb->pitch + x * 4u);
        const unsigned int* src = pixels + py * pitch_pixels;
        fb_copy_words(dst, src, w);
    }
}

static void fb_copy_visible_to_page(unsigned int page) {
    volatile u8* src_base;
    volatile u8* dst_base;

    if (page == fb->visible_page) {
        return;
    }
    src_base = fb_page_base(fb->visible_page);
    dst_base = fb_page_base(page);
    for (unsigned int y = 0; y < fb->height; y++) {
        volatile u32* dst = (volatile u32*)(dst_base + y * fb->pitch);
        const u32* src = (const u32*)(src_base + y * fb->pitch);
        fb_copy_words(dst, src, fb->width);
    }
}

static int fb_blit_should_present(unsigned int w, unsigned int h) {
    unsigned long long area = (unsigned long long)w * (unsigned long long)h;
    unsigned long long screen =
        (unsigned long long)fb->width * (unsigned long long)fb->height;

    return area * 2ull >= screen;
}

static void fb_clear_rect(u32 x, u32 y, u32 w, u32 h) {
    for (u32 py = 0; py < h && y + py < fb->height; py++) {
        volatile u32* row = (volatile u32*)(fb->base + (y + py) * fb->pitch + x * 4u);
        u32 count = w;
        if (count > fb->width - x) count = fb->width - x;
        fb_store_words(row, FB_COLOR_BG, count);
    }
}

static void fb_draw_cell(int r, int c) {
    if (!fb->ready || r < 0 || c < 0 || r >= fb->rows || c >= fb->cols) {
        return;
    }

    unsigned char ch = (unsigned char)fb->cells[r][c];
    const u8* glyph = fb_font() + (u32)ch * FB_FONT_HEIGHT;
    u32 px0 = (u32)c * FB_FONT_WIDTH;
    u32 py0 = (u32)r * FB_FONT_HEIGHT;

    for (u32 py = 0; py < FB_FONT_HEIGHT; py++) {
        u8 bits = glyph[py];
        volatile u32* out = (volatile u32*)(fb->base + (py0 + py) * fb->pitch + px0 * 4u);
        for (u32 px = 0; px < FB_FONT_WIDTH; px++) {
            u32 mask = 0x80u >> px;
            out[px] = (bits & mask) ? FB_COLOR_FG : FB_COLOR_BG;
        }
    }
}

static void fb_draw_cursor(void) {
    if (!fb->ready || fb->row < 0 || fb->col < 0 ||
        fb->row >= fb->rows || fb->col >= fb->cols) {
        return;
    }

    u32 px0 = (u32)fb->col * FB_FONT_WIDTH;
    u32 py0 = (u32)fb->row * FB_FONT_HEIGHT + FB_FONT_HEIGHT - 2u;

    for (u32 py = 0; py < 2u; py++) {
        volatile u32* out = (volatile u32*)(fb->base + (py0 + py) * fb->pitch + px0 * 4u);
        fb_store_words(out, FB_COLOR_FG, FB_FONT_WIDTH);
    }
}

static void fb_erase_cursor(void) {
    fb_draw_cell(fb->row, fb->col);
}

static void fb_erase_cursor_if_visible(void) {
    if (fb->update_depth == 0) {
        fb_erase_cursor();
    }
}

static void fb_draw_cursor_if_visible(void) {
    if (fb->update_depth == 0) {
        fb_draw_cursor();
    }
}

static void fb_scroll_cells(void) {
    for (int r = 1; r < fb->rows; r++) {
        k_memcpy(fb->cells[r - 1], fb->cells[r], (k_size_t)fb->cols);
    }

    for (int c = 0; c < fb->cols; c++) {
        fb->cells[fb->rows - 1][c] = ' ';
    }
}

static void fb_scroll(void) {
    if (fb->update_depth > 0) {
        fb_scroll_cells();
        fb_dirty_all();
        fb->row = fb->rows - 1;
        fb->col = 0;
        return;
    }

    u32 row_bytes = fb->pitch * FB_FONT_HEIGHT;
    u32 copy_bytes = row_bytes * (u32)(fb->rows - 1);
    volatile u8* dst = fb->base;
    volatile u8* src = fb->base + row_bytes;
    u32 words = copy_bytes / 4u;
    u32 bytes = copy_bytes & 3u;

    fb_copy_words((volatile u32*)dst, (const u32*)src, words);
    for (u32 i = 0; i < bytes; i++) {
        dst[words * 4u + i] = src[words * 4u + i];
    }

    fb_scroll_cells();

    fb_clear_rect(0, (u32)(fb->rows - 1) * FB_FONT_HEIGHT,
                  fb->width, FB_FONT_HEIGHT);
    fb->row = fb->rows - 1;
    fb->col = 0;
}

static void fb_clear(void) {
    if (!fb->ready) {
        return;
    }

    fb_clear_rect(0, 0, fb->width, fb->height);
    for (int r = 0; r < fb->rows; r++) {
        for (int c = 0; c < fb->cols; c++) {
            fb->cells[r][c] = ' ';
        }
    }

    fb->row = 0;
    fb->col = 0;
    fb_dirty_reset();
    fb_draw_cursor();
}

static void fb_flush_dirty(void) {
    if (fb->dirty_max_row < fb->dirty_min_row) {
        return;
    }

    for (int r = fb->dirty_min_row; r <= fb->dirty_max_row; r++) {
        for (int c = 0; c < fb->cols; c++) {
            if (fb->dirty[r][c]) {
                fb_draw_cell(r, c);
            }
        }
    }
    fb_dirty_reset();
}

static void fb_putc(char c) {
    if (!fb->ready) {
        return;
    }

    fb_erase_cursor_if_visible();

    if (c == '\n') {
        fb->col = 0;
        fb->row++;
    } else if (c == '\r') {
        fb->col = 0;
    } else if (c == '\b') {
        if (fb->col > 0) {
            fb->col--;
            fb->cells[fb->row][fb->col] = ' ';
            if (fb->update_depth > 0) {
                fb_dirty_cell(fb->row, fb->col);
            } else {
                fb_draw_cell(fb->row, fb->col);
            }
        }
    } else {
        fb->cells[fb->row][fb->col] = c;
        if (fb->update_depth > 0) {
            fb_dirty_cell(fb->row, fb->col);
        } else {
            fb_draw_cell(fb->row, fb->col);
        }
        fb->col++;
        if (fb->col >= fb->cols) {
            fb->col = 0;
            fb->row++;
        }
    }

    if (fb->row >= fb->rows) {
        fb_scroll();
    }

    fb_draw_cursor_if_visible();
}

static void fb_begin_update(void) {
    if (!fb->ready) {
        return;
    }

    if (fb->update_depth == 0) {
        fb_erase_cursor();
    }
    fb->update_depth++;
}

static void fb_end_update(void) {
    if (!fb->ready || fb->update_depth <= 0) {
        return;
    }

    fb->update_depth--;
    if (fb->update_depth == 0) {
        fb_flush_dirty();
        fb_draw_cursor();
    }
}

static int fb_rows(void) {
    return fb->rows;
}

static int fb_cols(void) {
    return fb->cols;
}

static int fb_row(void) {
    return fb->row;
}

static int fb_col(void) {
    return fb->col;
}

static void fb_set_cursor(int row, int col) {
    if (!fb->ready) {
        return;
    }

    fb_erase_cursor_if_visible();

    if (row < 0) row = 0;
    if (row >= fb->rows) row = fb->rows - 1;
    if (col < 0) col = 0;
    if (col >= fb->cols) col = fb->cols - 1;

    fb->row = row;
    fb->col = col;
    fb_draw_cursor_if_visible();
}

static void fb_write_at(int row, int col, char c) {
    if (!fb->ready || row < 0 || col < 0 || row >= fb->rows || col >= fb->cols) {
        return;
    }

    fb_erase_cursor_if_visible();
    fb->cells[row][col] = c;
    fb_draw_cell(row, col);
    fb_draw_cursor_if_visible();
}

static const terminal_backend_t framebuffer_backend = {
    .clear = fb_clear,
    .putc = fb_putc,
    .begin_update = fb_begin_update,
    .end_update = fb_end_update,
    .rows = fb_rows,
    .cols = fb_cols,
    .row = fb_row,
    .col = fb_col,
    .set_cursor = fb_set_cursor,
    .write_at = fb_write_at,
};

int fb_console_init(void) {
    const boot_info_t* info = boot_info_get();
    u32 bytes;

#ifdef SMALLOS_FORCE_VGA_BACKEND
    terminal_puts("boot: PASS terminal: VGA text forced\n");
    return 0;
#endif

    if (!info->framebuffer_valid ||
        info->framebuffer_phys == 0u ||
        info->framebuffer_width < FB_FONT_WIDTH ||
        info->framebuffer_height < FB_FONT_HEIGHT ||
        info->framebuffer_bpp != 32u ||
        info->framebuffer_pitch < info->framebuffer_width * 4u) {
        return 0;
    }

    bytes = info->framebuffer_pitch * info->framebuffer_height;
    if (bytes == 0u || bytes > FB_MAX_BYTES) {
        return 0;
    }

    if (!fb) {
        fb = (fb_state_t*)kmalloc(sizeof(*fb));
        if (!fb) {
            return 0;
        }
    }

    k_memset(fb, 0, sizeof(*fb));
    fb->phys = info->framebuffer_phys;
    fb->width = info->framebuffer_width;
    fb->height = info->framebuffer_height;
    fb->pitch = info->framebuffer_pitch;
    fb->bpp = info->framebuffer_bpp;
    fb->cols = (int)(fb->width / FB_FONT_WIDTH);
    fb->rows = (int)(fb->height / FB_FONT_HEIGHT);
    if (fb->cols > FB_MAX_COLS) fb->cols = FB_MAX_COLS;
    if (fb->rows > FB_MAX_ROWS) fb->rows = FB_MAX_ROWS;
    if (fb->cols <= 0 || fb->rows <= 0) {
        return 0;
    }

    fb->page_bytes = bytes;
    fb->mapped_bytes = bytes;
    fb->page_count = 1u;
    for (unsigned int pages = FB_MAX_PAGES; pages >= 2u; pages--) {
        if (fb_bga_try_page_flip(bytes, pages)) {
            terminal_puts("boot: PASS framebuffer: VRAM ");
            terminal_put_uint(pages);
            terminal_puts("-page flipping enabled\n");
            break;
        }
    }

    /* Keep the ordinary terminal and blit path on page zero. Only an
       explicit display mapping opts into Geode page flipping. */
    if (!fb->page_flip_ready && info->framebuffer_pages == 2 &&
        bytes <= FB_MAX_BYTES/2 && gx_display_probe(fb->phys, fb->pitch, bytes)) {
        fb->mapped_bytes = bytes * 2;
        terminal_puts("boot: PASS framebuffer: Geode GX double buffering available\n");
    }

    paging_map_kernel_range(FB_CONSOLE_VIRT_BASE,
                            fb->phys,
                            fb->mapped_bytes,
                            PAGE_WRITE |
                            (cpu_write_combining_enabled()
                                ? PAGE_WRITE_COMBINE
                                : 0u));
    fb->base = (volatile u8*)FB_CONSOLE_VIRT_BASE;
    fb->ready = 1;
    fb_dirty_reset();
    if (cpu_write_combining_enabled()) {
        terminal_puts("boot: PASS framebuffer: write-combining enabled\n");
    } else {
        terminal_puts("boot: WARN framebuffer: write-combining unavailable\n");
    }

    terminal_set_backend(&framebuffer_backend);
    terminal_clear();
    return 1;
}

int fb_console_info(unsigned int* width, unsigned int* height,
                    unsigned int* pitch, unsigned int* bpp) {
    if (!fb || !fb->ready) {
        return 0;
    }
    if (width) *width = fb->width;
    if (height) *height = fb->height;
    if (pitch) *pitch = fb->pitch;
    if (bpp) *bpp = fb->bpp;
    return 1;
}

int fb_console_map_user(u32* pd, unsigned int* out_base,
                        unsigned int* out_page_bytes,
                        unsigned int* out_page_count,
                        unsigned int* out_draw_page) {
    u32 flags;

    if (!fb || !fb->ready || (!fb->page_flip_ready && !gx_dc) || !pd) {
        return 0;
    }

    flags = PAGE_WRITE | PAGE_USER |
            (cpu_write_combining_enabled() ? PAGE_WRITE_COMBINE : 0u);
    paging_map_kernel_range(FB_CONSOLE_VIRT_BASE,
                            fb->phys,
                            fb->mapped_bytes,
                            PAGE_WRITE |
                            (cpu_write_combining_enabled()
                                ? PAGE_WRITE_COMBINE
                                : 0u));
    for (u32 mapped = 0; mapped < fb->mapped_bytes; mapped += PAGE_SIZE) {
        paging_map_page(pd,
                        FB_CONSOLE_USER_BASE + mapped,
                        fb->phys + mapped,
                        flags);
    }

    if (out_base) *out_base = FB_CONSOLE_USER_BASE;
    if (out_page_bytes) *out_page_bytes = fb->page_bytes;
    if (out_page_count) *out_page_count = gx_dc ? 2u : fb->page_count;
    if (out_draw_page) *out_draw_page = gx_dc ? 1u - fb->visible_page : fb->draw_page;
    return 1;
}

int fb_console_present_page(unsigned int page, unsigned int* out_next_page) {
    if (gx_dc) return gx_present_page(page, out_next_page);
    if (page == SYS_DISPLAY_PAGE_PENDING && fb && fb->page_flip_ready) {
        if (out_next_page) *out_next_page = fb->draw_page;
        return 1;
    }
    page &= ~SYS_DISPLAY_PAGE_ASYNC;
    if (!fb || !fb->ready || !fb->page_flip_ready || page >= fb->page_count) {
        return 0;
    }

    cpu_write_fence();
    fb_bga_set_scanout_page(page);
    if (out_next_page) *out_next_page = fb->draw_page;
    return 1;
}

int fb_console_fill(unsigned int x, unsigned int y, unsigned int w,
                    unsigned int h, unsigned int color) {
    if (!fb || !fb->ready) {
        return 0;
    }
    if (x >= fb->width || y >= fb->height) {
        return 1;
    }
    if (w > fb->width - x) {
        w = fb->width - x;
    }
    if (h > fb->height - y) {
        h = fb->height - y;
    }

    for (unsigned int page = 0; page < fb->page_count; page++) {
        volatile u8* base = fb->page_flip_ready ? fb_page_base(page) : fb->base;

        for (unsigned int py = 0; py < h; py++) {
            volatile u32* row =
                (volatile u32*)(base + (y + py) * fb->pitch + x * 4u);
            fb_store_words(row, color, w);
        }
    }
    cpu_write_fence();
    return 1;
}

int fb_console_blit(unsigned int x, unsigned int y, unsigned int w,
                    unsigned int h, const unsigned int* pixels) {
    return fb_console_blit_stride(x, y, w, h, w, pixels);
}

int fb_console_blit_stride(unsigned int x, unsigned int y, unsigned int w,
                           unsigned int h, unsigned int pitch_pixels,
                           const unsigned int* pixels) {
    if (!fb || !fb->ready || !pixels) {
        return 0;
    }
    if (pitch_pixels < w) {
        return 0;
    }
    if (x >= fb->width || y >= fb->height) {
        return 1;
    }
    if (w > fb->width - x) {
        w = fb->width - x;
    }
    if (h > fb->height - y) {
        h = fb->height - y;
    }

    if (fb->page_flip_ready) {
        if (fb_blit_should_present(w, h)) {
            unsigned int presented_page = fb->draw_page;

            fb_copy_visible_to_page(presented_page);
            fb_copy_rect_to_page(presented_page, x, y, w, h, pitch_pixels,
                                 pixels);
            cpu_write_fence();
            fb_bga_set_scanout_page(presented_page);
            for (unsigned int page = 0; page < fb->page_count; page++) {
                if (page != fb->visible_page) {
                    fb_copy_rect_to_page(page, x, y, w, h, pitch_pixels,
                                         pixels);
                }
            }
            cpu_write_fence();
            return 1;
        }

        for (unsigned int page = 0; page < fb->page_count; page++) {
            fb_copy_rect_to_page(page, x, y, w, h, pitch_pixels, pixels);
        }
        cpu_write_fence();
        return 1;
    }

#ifndef WYSE_TIMED_BLIT
    /* Some VBE linear modes have no live VGA retrace status. After two
       failed edge probes, back off for one second before checking again. */
    static unsigned misses, retry_tick;
    if (misses<2 || (int)(timer_get_ticks()-retry_tick)>=0) {
        if (fb_wait_vblank()) misses=0;
        else {
            if (misses<2) ++misses;
            retry_tick=timer_get_ticks()+timer_get_hz();
        }
    }
#else
    /* The Wyse guest paces video in userspace. Keep the timer and audio
       service running while a scrolling frame crosses the slow VBE bus. */
    unsigned int flags = fb_irq_save();
    fb_irq_enable();
#endif
    for (unsigned int py = 0; py < h; py++) {
        volatile u32* dst =
            (volatile u32*)(fb->base + (y + py) * fb->pitch + x * 4u);
        const unsigned int* src = pixels + py * pitch_pixels;
        fb_copy_words(dst, src, w);
    }
    cpu_write_fence();
#ifdef WYSE_TIMED_BLIT
    fb_irq_restore(flags);
#endif
    return 1;
}

void fb_console_reset_scanout(void) {
    if (gx_dc) {
        gx_restore_page();
        return;
    }
    if (!fb || !fb->ready || !fb->page_flip_ready) {
        return;
    }

    fb_bga_set_scanout_page(0u);
}
