#include "display.h"
#include "fb_console.h"
#include "terminal.h"
#include "uapi_display.h"
#include "../kernel/process.h"

static process_t* s_display_owner = 0;
static int s_restore_console;

int display_available(void) {
    unsigned int width = 0;
    unsigned int height = 0;

    return fb_console_info(&width, &height, 0, 0) &&
           width > 0 && height > 0;
}

int display_acquire(process_t* owner) {
    if (!owner) {
        return 0;
    }
    if (!display_available()) {
        return 0;
    }
    if (s_display_owner && s_display_owner != owner) {
        return 0;
    }

    if (!s_display_owner) {
        s_restore_console = terminal_set_display_enabled(0);
    }
    s_display_owner = owner;
    return 1;
}

void display_release(process_t* owner) {
    if (!s_display_owner || (owner && s_display_owner != owner)) {
        return;
    }

    s_display_owner = 0;
    fb_console_reset_scanout();
    terminal_set_display_enabled(s_restore_console);
    if (s_restore_console) terminal_clear();
}

int display_get_info(display_info_t* out) {
    unsigned int width = 0;
    unsigned int height = 0;
    unsigned int pitch = 0;
    unsigned int bpp = 0;

    if (!out || !fb_console_info(&width, &height, &pitch, &bpp)) {
        return 0;
    }

    out->width = width;
    out->height = height;
    out->pitch = pitch;
    out->bpp = bpp;
    out->format = SYS_DISPLAY_FORMAT_XRGB8888;
    return 1;
}

int display_map(process_t* owner, sys_display_map_info_t* out) {
    unsigned int base = 0;
    unsigned int page_bytes = 0;
    unsigned int page_count = 0;
    unsigned int draw_page = 0;
    display_info_t info;

    if (!owner || s_display_owner != owner || !out) {
        return 0;
    }
    if (!display_get_info(&info)) {
        return 0;
    }
    if (!fb_console_map_user(owner->pd, &base, &page_bytes, &page_count,
                             &draw_page)) {
        return 0;
    }

    out->base = base;
    out->width = info.width;
    out->height = info.height;
    out->pitch = info.pitch;
    out->bpp = info.bpp;
    out->format = info.format;
    out->page_bytes = page_bytes;
    out->page_count = page_count;
    out->draw_page = draw_page;
    return 1;
}

int display_present_page(process_t* owner, sys_display_present_page_t* req) {
    unsigned int next_page = 0;

    if (!owner || s_display_owner != owner || !req) {
        return 0;
    }
    if (!fb_console_present_page(req->page, &next_page)) {
        return 0;
    }
    req->next_page = next_page;
    return 1;
}

int display_fill(process_t* owner, u32 x, u32 y, u32 w, u32 h, u32 color) {
    if (!owner || s_display_owner != owner) {
        return 0;
    }
    return fb_console_fill(x, y, w, h, color);
}

int display_blit(process_t* owner, u32 x, u32 y, u32 w, u32 h, const u32* pixels) {
    if (!owner || s_display_owner != owner) {
        return 0;
    }
    return fb_console_blit(x, y, w, h, pixels);
}

int display_blit_stride(process_t* owner, u32 x, u32 y, u32 w, u32 h,
                        u32 pitch_pixels, const u32* pixels) {
    if (!owner || s_display_owner != owner) {
        return 0;
    }
    return fb_console_blit_stride(x, y, w, h, pitch_pixels, pixels);
}
