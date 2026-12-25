/* Geode GX display controller (AMD 31505E). Only the kernel maps the
 * registers. User processes receive the two BIOS-confirmed video pages. */
#ifndef FB_GEODE_H
#define FB_GEODE_H

enum {
    GX_DC_UNLOCK = 0x00/4, GX_DC_CONFIG = 0x04/4, GX_DC_START = 0x10/4,
    GX_DC_PITCH = 0x34/4, GX_DC_STATUS = 0x6c/4, GX_DC_LATCHED = 1u << 27
};

static volatile u32* gx_dc;
static u32 gx_origin, gx_queued_at;
static int gx_pending;

static int gx_display_probe(u32 phys, u32 pitch, u32 bytes) {
    /* The GX integrated display is on bus zero. This runs before pci_init. */
    for (unsigned slot = 0; slot < 32; ++slot) {
        for (unsigned fn = 0; fn < 8; ++fn) {
            if (pci_read_config_dword(0, slot, fn, 0) != 0x0030100bu) continue;
            u32 base = pci_read_config_dword(0, slot, fn, 0x10);
            u32 bar = pci_read_config_dword(0, slot, fn, 0x18);
            if (!(pci_read_config_dword(0, slot, fn, 4) & 2) ||
                (base & 7) || (bar & 7)) continue;
            base &= ~15u;
            bar &= ~15u;
            if (!base || !bar || (bar & (PAGE_SIZE - 1)) || phys < base ||
                (phys & (PAGE_SIZE - 1)) || phys - base > 0x0fffffffu - 2 * bytes ||
                phys > 0xffffffffu - 2 * bytes) continue;
            u32 alias = FB_CONSOLE_VIRT_BASE + FB_MAX_BYTES;
            paging_map_kernel_range(alias, bar, PAGE_SIZE, PAGE_WRITE | PAGE_PCD | PAGE_PWT);
            volatile u32* regs = (volatile u32*)alias;
            if ((regs[GX_DC_PITCH] & 65535u) * 8 != pitch ||
                regs[GX_DC_START] != phys - base) continue;
            gx_dc = regs;
            gx_origin = phys - base;
            return 1;
        }
    }
    return 0;
}

static void gx_queue_page(unsigned page) {
    u32 lock = gx_dc[GX_DC_UNLOCK];
    gx_dc[GX_DC_UNLOCK] = 0x4758;
    /* GX framebuffer compression is only valid at offset zero. */
    if (gx_dc[GX_DC_CONFIG] & 0x60u) gx_dc[GX_DC_CONFIG] &= ~0x60u;
    gx_dc[GX_DC_START] = gx_origin + page * fb->page_bytes;
    (void)gx_dc[GX_DC_START];
    gx_dc[GX_DC_UNLOCK] = lock;
    gx_queued_at = timer_get_ticks();
    gx_pending = 1;
    fb->visible_page = page;
}

/* A pending flip still owns both pages until the next scanout boundary.
 * Bounded waits are for synchronous clients and console restoration. */
static int gx_latched(void) {
    if (gx_pending && (gx_dc[GX_DC_STATUS] & GX_DC_LATCHED)) gx_pending = 0;
    return !gx_pending;
}

static int gx_wait_page(void) {
    unsigned flags = fb_irq_save();
    fb_irq_enable();
    for (unsigned i = 0; i < 2000000u && !gx_latched(); ++i) {
        if (!(i & 255u) && timer_get_ticks() - gx_queued_at > timer_get_hz()/20u) break;
    }
    fb_irq_restore(flags);
    return gx_latched();
}

static void gx_restore_page(void) {
    if (gx_pending) gx_wait_page();
    if (fb->visible_page) {
        gx_queue_page(0);
        gx_wait_page();
    }
    gx_pending = 0;
}

static int gx_present_page(unsigned page, unsigned* next) {
    if (page != SYS_DISPLAY_PAGE_PENDING) {
        int async = (page & SYS_DISPLAY_PAGE_ASYNC) != 0;
        page &= ~SYS_DISPLAY_PAGE_ASYNC;
        if (page > 1 || !gx_latched()) return 0;
        cpu_write_fence();
        gx_queue_page(page);
        if (!async && !gx_wait_page()) return 0;
    }
    if (!gx_latched() && timer_get_ticks() - gx_queued_at > timer_get_hz()/20u) return 0;
    if (next) *next = gx_pending ? SYS_DISPLAY_PAGE_PENDING : 1u - fb->visible_page;
    return 1;
}
#endif
