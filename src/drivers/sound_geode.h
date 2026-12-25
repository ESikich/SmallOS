/* Geode CS5535/CS5536 AC'97. Included by sound.c. The controller uses a
 * single I/O BAR, byte lengths, and a jump PRD instead of Intel's LVI.
 * Use the same identity-mapped DMA buffers as the other PCM backends. */
#ifndef SOUND_GEODE_H
#define SOUND_GEODE_H

enum {
    GX_DAC_HZ = 48000,
    GX_PERIOD = 512,
    GX_PERIODS = 16,
    GX_FRAMES = GX_PERIOD * GX_PERIODS,
    GX_MASK = GX_FRAMES - 1,
    GX_LEAD = 2048,
    GX_CMD = 0x20,
    GX_PRD = 0x24,
    GX_CURRENT = 0x60
};

static unsigned short gx_base;
static unsigned int gx_played, gx_underruns;
static unsigned int gx_head, gx_count, gx_phase, gx_write, gx_read, gx_width;

static int gx_wait(unsigned short port, unsigned int mask, unsigned int value) {
    for (unsigned int i = 0; i < 200000u; ++i) {
        if ((inl(port) & mask) == value) return 1;
    }
    return 0;
}

static int gx_codec(unsigned short base, unsigned int reg, unsigned int value) {
    outl(base + 0x0c, (reg << 24) | 0x10000u | value);
    return gx_wait(base + 0x0c, 0x10000u, 0);
}

static int gx_probe(void) {
    pci_device_t dev;
    if (!pci_find_device(0x1022, 0x2093, &dev) &&
        !pci_find_device(0x100b, 0x002e, &dev)) return 0;
    unsigned int bar = sound_ac97_io_bar(&dev, 0x10);
    if (!bar || bar > 0xff80u) return 0;
    unsigned short base = (unsigned short)bar;
    unsigned short cmd = pci_read_config_word(dev.bus, dev.slot, dev.func, 4);
    unsigned short enable = AC97_PCI_COMMAND_IO | AC97_PCI_COMMAND_BUS_MASTER;
    pci_write_config_word(dev.bus, dev.slot, dev.func, 4, cmd | enable);
    if ((pci_read_config_word(dev.bus, dev.slot, dev.func, 4) & enable) != enable)
        return 0;

    outb(base + GX_CMD, 0);
    if (!(inl(base + 8) & 0x800000u)) outl(base + 12, 0x20000u);
    if (!gx_wait(base + 8, 0x800000u, 0x800000u) ||
        !gx_codec(base, AC97_MIX_POWERDOWN, 0) ||
        !gx_codec(base, AC97_MIX_EXT_AUDIO_CTRL, 0) ||
        !gx_codec(base, AC97_MIX_PCM_OUT_VOLUME, 0x0808) ||
        !gx_codec(base, AC97_MIX_MASTER_VOLUME, 0x0808) ||
        !gx_codec(base, 0x04, 0x0808) || !gx_codec(base, 0x06, 0x0008))
        return 0;

    for (unsigned int i = 0; i < GX_PERIODS; ++i) {
        s_sound_ac97_bd[i].addr = (unsigned int)&s_sound_ac97_pcm_buf[i * GX_PERIOD * 4];
        s_sound_ac97_bd[i].ctl_len = GX_PERIOD * 4;
    }
    s_sound_ac97_bd[GX_PERIODS].addr = (unsigned int)s_sound_ac97_bd;
    s_sound_ac97_bd[GX_PERIODS].ctl_len = 0x20000000u;
    gx_base = base;
    return 1;
}

static void gx_stop(void) {
    outb(gx_base + GX_CMD, 0);
    gx_count = 0;
}

static int gx_sample(unsigned int index) {
    if (gx_width == 1) return ((int)s_sound_pcm_buf[index] - 128) * 256;
    unsigned int p = index * 2;
    return (short)(s_sound_pcm16_buf[p] | (s_sound_pcm16_buf[p + 1] << 8));
}

/* Keep a real reserve of up to 43 ms of audio. A gap between submissions
 * consumes that reserve instead of permanently inserting a gap of silence.
 * Clear played frames so that the circular PRD list cannot replay old notes. */
static void gx_tick(void) {
    unsigned int offset = inl(gx_base + GX_CURRENT) - (unsigned int)s_sound_ac97_pcm_buf;
    if (offset >= GX_FRAMES * 4u) return;
    unsigned int read = offset / 4u;
    unsigned int elapsed = (read - gx_read) & GX_MASK;
    if (elapsed > GX_FRAMES - 256u) return;
    unsigned int first = GX_FRAMES - gx_read;
    if (first > elapsed) first = elapsed;
    k_memset(s_sound_ac97_pcm_buf + gx_read * 4, 0, first * 4);
    if (first < elapsed) k_memset(s_sound_ac97_pcm_buf, 0, (elapsed - first) * 4);
    gx_read = read;
    gx_played += elapsed;

    unsigned int ahead = (gx_write - read) & GX_MASK;
    if (ahead > GX_LEAD || ahead < 64u) {
        ++gx_underruns;
        gx_write = (read + GX_LEAD) & GX_MASK;
        return;
    }
    /* 16-bit mono to fixed 48 kHz stereo. Retain fractional phase across
       packets. Halving the fraction bounds the signed product on i486. */
    for (; ahead < GX_LEAD && gx_count; ++ahead) {
        int value = gx_sample(gx_head);
        unsigned int next = (gx_head + 1) % SYS_SOUND_PCM_MAX_SAMPLES;
        if (gx_count > 1 && gx_width == 2)
            value += (gx_sample(next) - value) * (int)(gx_phase >> 1) / (GX_DAC_HZ / 2);
        unsigned char* frame = &s_sound_ac97_pcm_buf[gx_write * 4];
        frame[0] = frame[2] = (unsigned char)value;
        frame[1] = frame[3] = (unsigned char)((unsigned short)value >> 8);
        gx_write = (gx_write + 1) & GX_MASK;
        gx_phase += s_sound_pcm_last_hz;
        if (gx_phase >= GX_DAC_HZ) {
            gx_phase -= GX_DAC_HZ;
            gx_head = next;
            --gx_count;
        }
    }
    sound_dma_fence();
}

/* Snapshot both queues at the last DMA service boundary. The circular
 * hardware queue includes the initial silent lead-in. */
static void gx_clock(sys_sound_pcm_clock_t* clock) {
    unsigned int flags = irq_save();
    unsigned int ahead = (gx_write - gx_read) & GX_MASK;
    clock->played = gx_played;
    clock->queued = ahead + gx_count * GX_DAC_HZ / s_sound_pcm_last_hz;
    clock->hz = GX_DAC_HZ;
    clock->underruns = gx_underruns;
    irq_restore(flags);
}

static int gx_play(const unsigned char* samples, unsigned int count, unsigned int hz,
                   unsigned int width) {
    unsigned int flags = irq_save();
    int start = !s_sound_pcm_active || s_sound_pcm_backend != SOUND_PCM_BACKEND_AC97 ||
                width != gx_width || hz != s_sound_pcm_last_hz ||
                count > SYS_SOUND_PCM_MAX_SAMPLES - gx_count;
    if (start) {
        if (s_sound_pcm_backend == SOUND_PCM_BACKEND_SB16) sound_sb_stop();
        gx_stop();
        gx_head = gx_phase = gx_read = 0;
        gx_played = gx_underruns = 0;
        gx_width = width;
        gx_write = GX_LEAD;
        k_memset(s_sound_ac97_pcm_buf, 0, GX_FRAMES * 4);
    }
    unsigned int tail = (gx_head + gx_count) % SYS_SOUND_PCM_MAX_SAMPLES;
    unsigned int first = SYS_SOUND_PCM_MAX_SAMPLES - tail;
    if (first > count) first = count;
    unsigned char* buf = width == 2 ? s_sound_pcm16_buf : s_sound_pcm_buf;
    k_memcpy(buf + tail * width, samples, first * width);
    if (first < count) k_memcpy(buf, samples + first * width, (count - first) * width);
    gx_count += count;
    s_sound_active = s_sound_seq_active = s_sound_pcm_streaming = 0;
    s_sound_pcm_last_hz = hz;
    s_sound_pcm_last_count = count;
    s_sound_pcm_deadline_tick = timer_get_ticks() + sound_pcm_deadline_ticks(gx_count, hz);
    s_sound_pcm_backend = SOUND_PCM_BACKEND_AC97;
    s_sound_pcm_active = 1u;
    if (start) {
        sound_dma_fence();
        outl(gx_base + GX_PRD, (unsigned int)&s_sound_ac97_bd[GX_PERIODS]);
        outb(gx_base + GX_CMD, 1);
    }
    irq_restore(flags);
    return 0;
}

#endif
