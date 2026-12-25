/* gcc -m32 -std=c11 -O2 -Wall -Wextra -Werror tests/geode_pcm.c -o build/geode-pcm && build/geode-pcm
 * Drive the actual Geode routines with a simulated PCI function and DMA cursor. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/kernel/uapi_sound.h"

enum { BASE = 0x1400, AC97_PCI_COMMAND_IO = 1, AC97_PCI_COMMAND_BUS_MASTER = 4,
       AC97_MIX_POWERDOWN = 0x26, AC97_MIX_EXT_AUDIO_CTRL = 0x2a,
       AC97_MIX_PCM_OUT_VOLUME = 0x18, AC97_MIX_MASTER_VOLUME = 2,
       SOUND_PCM_BACKEND_SB16 = 1, SOUND_PCM_BACKEND_AC97 = 2 };
typedef struct { unsigned bus, slot, func; } pci_device_t;
static unsigned command, enabled, cursor, prd, busy, codec_writes, starts;
static unsigned s_sound_pcm_backend, s_sound_pcm_active, s_sound_pcm_last_hz;
static unsigned s_sound_pcm_last_count, s_sound_pcm_deadline_tick;
static unsigned s_sound_active, s_sound_seq_active, s_sound_pcm_streaming;
static unsigned char s_sound_pcm16_buf[SYS_SOUND_PCM_MAX_SAMPLES * 2];
static unsigned char s_sound_pcm_buf[SYS_SOUND_PCM_MAX_SAMPLES];
static unsigned char s_sound_ac97_pcm_buf[SYS_SOUND_PCM_MAX_SAMPLES * 4];
static struct { unsigned addr, ctl_len; } s_sound_ac97_bd[32];
static int pci_find_device(unsigned v, unsigned d, pci_device_t* dev) {
    *dev = (pci_device_t){0, 15, 3};
    return v == 0x1022 && d == 0x2093;
}
#define pci_read_config_word(b,s,f,r) (command)
#define pci_write_config_word(b,s,f,r,c) (command = (c))
#define sound_ac97_io_bar(dev,offset) BASE
#define k_memcpy memcpy
#define k_memset memset
#define irq_save() 0u
#define irq_restore(flags) ((void)(flags))
#define sound_dma_fence() ((void)0)
#define sound_sb_stop() assert(0)
#define timer_get_ticks() 0u
#define sound_pcm_deadline_ticks(count,hz) (count)
static unsigned inl(unsigned port) {
    if (port == BASE + 8) return 0x800000;
    if (port == BASE + 12) return busy;
    assert(port == BASE + 0x60);
    return cursor;
}
static void outl(unsigned port, unsigned value) {
    if (port == BASE + 12) {
        assert(value & 0x10000);
        ++codec_writes;
    } else {
        assert(port == BASE + 0x24);
        prd = value;
    }
}
static void outb(unsigned port, unsigned value) {
    assert(port == BASE + 0x20);
    enabled = value;
    starts += value;
}
#include "../src/drivers/sound_geode.h"

static void advance(unsigned frame) {
    cursor = (unsigned)s_sound_ac97_pcm_buf + 4 * (frame & GX_MASK);
    gx_tick();
}

int main(void) {
    busy = 0x10000;
    assert(!gx_probe() && !gx_base && !enabled);
    busy = codec_writes = 0;
    assert(gx_probe() && codec_writes == 6 && command == 5);
    for (unsigned i = 0; i < GX_PERIODS; ++i) {
        assert(s_sound_ac97_bd[i].addr == (unsigned)s_sound_ac97_pcm_buf + i * GX_PERIOD * 4);
        assert(s_sound_ac97_bd[i].ctl_len == GX_PERIOD * 4);
    }
    assert(s_sound_ac97_bd[GX_PERIODS].addr == (unsigned)s_sound_ac97_bd);
    assert(s_sound_ac97_bd[GX_PERIODS].ctl_len == 0x20000000);
    unsigned char block[2205];
    unsigned frame = 0;
    for (unsigned n = 0; n < 40; ++n) {
        memset(block, n, sizeof(block));
        assert(gx_play(block, sizeof(block), 44100, 1) == 0);
        assert(enabled && starts == 1 && prd == (unsigned)&s_sound_ac97_bd[GX_PERIODS]);
        for (unsigned i = 0; i < 15; ++i) {
            unsigned start = gx_write;
            advance(frame += 160);
            for (unsigned j = 0; j < 160; ++j) {
                unsigned char* p = &s_sound_ac97_pcm_buf[((start + j) & GX_MASK) * 4];
                assert(!p[0] && !p[2] && p[1] == (n ^ 128) && p[3] == p[1]);
            }
        }
        assert(!gx_count && !gx_phase);
    }
    sys_sound_pcm_clock_t clock;
    gx_clock(&clock);
    assert(clock.hz == 48000 && clock.played == 96000 && !clock.underruns);
    assert(clock.queued == GX_LEAD);
    for (unsigned i = 0; i < 52; ++i) advance(frame += 160);
    gx_clock(&clock);
    assert(clock.underruns && clock.played == frame);
    for (unsigned i = 0; i < GX_FRAMES * 4; ++i) assert(!s_sound_ac97_pcm_buf[i]);
    gx_play(block, sizeof(block), 4000, 1);
    assert(starts == 2);
    advance(480);
    assert(gx_count == sizeof(block) - 40);
    /* One late video frame must still produce a continuous waveform. */
    short tone[735];
    for (unsigned i = 0; i < 735; i++) tone[i] = -12345;
    gx_play((const unsigned char*)tone, 735, 44100, 2);
    for (unsigned i = 1; i <= 10; ++i) advance(i * 160);
    assert(gx_write == GX_LEAD + 800 && !gx_count);
    gx_play((const unsigned char*)tone, 735, 44100, 2);
    gx_clock(&clock);
    assert(!clock.underruns && clock.queued == GX_LEAD);
    advance(1760);
    assert(gx_write == GX_LEAD + 1600 && !gx_count);
    for (unsigned i = GX_LEAD; i < GX_LEAD + 1600; ++i) {
        unsigned char* p = s_sound_ac97_pcm_buf + 4 * i;
        assert((short)(p[0] | p[1] << 8) == -12345);
        assert(p[0] == p[2] && p[1] == p[3]);
    }
    gx_stop();
    assert(!enabled && !gx_count);
    /* One simulated minute at 60 Hz. A 33 ms scrolling frame every
       half second must be absorbed while normal work takes 10 ms. */
    s_sound_pcm_active = 0;
    frame = 0;
    for (unsigned i = 0; i < 3600; ++i) {
        gx_play((const unsigned char*)tone, 735, 44100, 2);
        gx_clock(&clock);
        while (clock.queued > clock.hz * 43 / 1000) {
            advance(frame += 160);
            gx_clock(&clock);
            assert(frame <= (i + 2) * 800);
        }
        assert(!clock.underruns && clock.played == frame);
        assert(clock.queued >= 5 * 160 && clock.queued <= GX_LEAD);
        unsigned ticks = i % 30 == 15 ? 10 : 3;
        while (ticks--) advance(frame += 160);
    }
    assert(frame == 3600 * 800 + 480);
    gx_stop();
    puts("PASS Geode probe, DMA, conversion, clock, stalls, underrun and stop");
}
