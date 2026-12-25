/* gcc -m32 -std=c11 -O2 -Wall -Wextra -Werror tests/geode_display.c -o build/gx-display && build/gx-display */
#include <assert.h>
#include <stdio.h>
#include "../src/kernel/uapi_display.h"
typedef unsigned u32;
static u32 regs[64] __attribute__((aligned(4096)));
static struct { u32 page_bytes, visible_page; } state={3145728,0}, *fb=&state;
static u32 ticks, mapped, fences;
#define PAGE_SIZE 4096u
#define PAGE_WRITE 2u
#define PAGE_PCD 16u
#define PAGE_PWT 8u
#define FB_MAX_BYTES (16u*1024*1024)
#define FB_CONSOLE_VIRT_BASE ((u32)regs - FB_MAX_BYTES)
#define timer_get_ticks() ticks
#define timer_get_hz() 300u
#define cpu_write_fence() (++fences)
#define fb_irq_save() 0u
#define fb_irq_restore(flags) ((void)(flags))
#define fb_irq_enable() ((void)0)
static u32 pci_read_config_dword(unsigned bus,unsigned slot,unsigned fn,unsigned off) {
    if (bus || slot!=1 || fn!=1) return ~0u;
    return off==0 ? 0x0030100bu : off==4 ? 2 : off==0x10 ? 0x40000008 : 0x50000000;
}
static void paging_map_kernel_range(u32 alias,u32 bar,u32 size,u32 flags) {
    assert(alias==(u32)regs && bar==0x50000000 && size==4096 && flags==26);
    ++mapped;
}
#include "../src/drivers/fb_geode.h"
int main(void) {
    unsigned next;
    assert(!gx_display_probe(0x40000000,4096,fb->page_bytes));
    regs[GX_DC_PITCH]=512;
    regs[GX_DC_CONFIG]=0x361;
    assert(!gx_display_probe(0x40100000,4096,fb->page_bytes));
    assert(gx_display_probe(0x40000000,4096,fb->page_bytes) && mapped==3);
    assert(!gx_present_page(2,&next));
    assert(gx_present_page(SYS_DISPLAY_PAGE_ASYNC|1u,&next));
    assert(next==SYS_DISPLAY_PAGE_PENDING && gx_pending && fences==1);
    assert(regs[GX_DC_CONFIG]==0x301 && regs[GX_DC_UNLOCK]==0);
    assert(regs[GX_DC_START]==fb->page_bytes);
    assert(!gx_present_page(SYS_DISPLAY_PAGE_ASYNC,&next));
    assert(gx_present_page(SYS_DISPLAY_PAGE_PENDING,&next) && next==SYS_DISPLAY_PAGE_PENDING);
    regs[GX_DC_STATUS]=GX_DC_LATCHED;
    assert(gx_present_page(SYS_DISPLAY_PAGE_PENDING,&next) && next==0);
    assert(gx_present_page(0,&next) && next==1);
    regs[GX_DC_STATUS]=0;
    assert(gx_present_page(SYS_DISPLAY_PAGE_ASYNC|1u,&next));
    ticks=16;
    assert(!gx_present_page(SYS_DISPLAY_PAGE_PENDING,&next));
    regs[GX_DC_STATUS]=GX_DC_LATCHED;
    gx_restore_page();
    assert(!gx_pending && !fb->visible_page && !regs[GX_DC_START]);
    puts("PASS GX register and stride checks, pending flips, latch timeout and console reset");
}
