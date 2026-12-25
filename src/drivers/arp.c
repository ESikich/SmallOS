#include "arp.h"

#include "ext2.h"
#include "nic.h"
#include "net.h"
#include "../kernel/klib.h"
#include "terminal.h"

#define ARP_ETHERTYPE      0x0806u
#define ARP_HTYPE_ETHERNET 0x0001u
#define ARP_PTYPE_IPV4     0x0800u
#define ARP_OP_REQUEST     0x0001u
#define ARP_OP_REPLY       0x0002u

#define ARP_FRAME_SIZE     42u
#define ARP_MAX_POLL_COUNT 200u
#define ARP_LOG_PATH       "/var/log/net.log"

static int s_arp_cache_valid;
static u32 s_arp_cache_sender_ip;
static u32 s_arp_cache_target_ip;
static u8 s_arp_cache_mac[6];

static void arp_write_u16_be(u8* buf, u32 off, u16 value) {
    buf[off] = (u8)(value >> 8);
    buf[off + 1] = (u8)(value & 0xFFu);
}

static void arp_write_u32_be(u8* buf, u32 off, u32 value) {
    buf[off]     = (u8)((value >> 24) & 0xFFu);
    buf[off + 1] = (u8)((value >> 16) & 0xFFu);
    buf[off + 2] = (u8)((value >> 8) & 0xFFu);
    buf[off + 3] = (u8)(value & 0xFFu);
}

static u16 arp_read_u16_be(const u8* buf, u32 off) {
    return (u16)(((u16)buf[off] << 8) | (u16)buf[off + 1]);
}

static u32 arp_read_u32_be(const u8* buf, u32 off) {
    return ((u32)buf[off] << 24)
         | ((u32)buf[off + 1] << 16)
         | ((u32)buf[off + 2] << 8)
         | (u32)buf[off + 3];
}

static void arp_reply(const u8* frame) {
    u8 reply[ARP_FRAME_SIZE];
    const u8* src_mac = nic_mac();
    u32 local_ip = net_ipv4_local_ip();

    k_memset(reply, 0, sizeof(reply));

    for (unsigned int i = 0; i < 6; i++) {
        reply[i] = frame[6 + i];
        reply[6 + i] = src_mac[i];
    }

    arp_write_u16_be(reply, 12, ARP_ETHERTYPE);
    arp_write_u16_be(reply, 14, ARP_HTYPE_ETHERNET);
    arp_write_u16_be(reply, 16, ARP_PTYPE_IPV4);
    reply[18] = 6;
    reply[19] = 4;
    arp_write_u16_be(reply, 20, ARP_OP_REPLY);

    for (unsigned int i = 0; i < 6; i++) {
        reply[22 + i] = src_mac[i];
    }
    arp_write_u32_be(reply, 28, local_ip);

    for (unsigned int i = 0; i < 6; i++) {
        reply[32 + i] = frame[22 + i];
    }
    arp_write_u32_be(reply, 38, arp_read_u32_be(frame, 28));

    nic_send(reply, sizeof(reply));
}

void arp_print_ip(u32 ip) {
    terminal_put_uint((ip >> 24) & 0xFFu);
    terminal_putc('.');
    terminal_put_uint((ip >> 16) & 0xFFu);
    terminal_putc('.');
    terminal_put_uint((ip >> 8) & 0xFFu);
    terminal_putc('.');
    terminal_put_uint(ip & 0xFFu);
}

static void arp_print_mac(const u8* mac) {
    static const char hex[] = "0123456789ABCDEF";
    for (unsigned int i = 0; i < 6; i++) {
        terminal_putc(hex[mac[i] >> 4]);
        terminal_putc(hex[mac[i] & 0xF]);
        if (i != 5) {
            terminal_putc(':');
        }
    }
}

static void arp_log_append_char(char* buf, unsigned int cap, unsigned int* pos, char ch) {
    if (!buf || !pos || *pos + 1u >= cap) return;
    buf[(*pos)++] = ch;
    buf[*pos] = '\0';
}

static void arp_log_append_str(char* buf, unsigned int cap, unsigned int* pos, const char* s) {
    if (!s) return;
    while (*s) {
        arp_log_append_char(buf, cap, pos, *s++);
    }
}

static void arp_log_append_uint(char* buf, unsigned int cap, unsigned int* pos, u32 value) {
    char digits[10];
    unsigned int n = 0;

    if (value == 0u) {
        arp_log_append_char(buf, cap, pos, '0');
        return;
    }

    while (value > 0u && n < sizeof(digits)) {
        digits[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (n > 0u) {
        arp_log_append_char(buf, cap, pos, digits[--n]);
    }
}

static void arp_log_append_ip(char* buf, unsigned int cap, unsigned int* pos, u32 ip) {
    arp_log_append_uint(buf, cap, pos, (ip >> 24) & 0xFFu);
    arp_log_append_char(buf, cap, pos, '.');
    arp_log_append_uint(buf, cap, pos, (ip >> 16) & 0xFFu);
    arp_log_append_char(buf, cap, pos, '.');
    arp_log_append_uint(buf, cap, pos, (ip >> 8) & 0xFFu);
    arp_log_append_char(buf, cap, pos, '.');
    arp_log_append_uint(buf, cap, pos, ip & 0xFFu);
}

static void arp_log_reply(u32 remote_ip) {
    char line[48];
    unsigned int pos = 0;
    unsigned int flags;
    u32 size = 0;

    if (ext2_is_read_only()) return;

    arp_log_append_str(line, sizeof(line), &pos, "arp: reply to ");
    arp_log_append_ip(line, sizeof(line), &pos, remote_ip);
    arp_log_append_char(line, sizeof(line), &pos, '\n');

    flags = ext2_lock();
    (void)ext2_stat(ARP_LOG_PATH, &size);
    (void)ext2_write_at_path(ARP_LOG_PATH, size, (const u8*)line, pos, &size, 1);
    ext2_unlock(flags);
}

static void arp_wait(void) {
    /*
     * Give the guest a chance to advance timers and device emulation
     * instead of burning the whole poll window in a tight busy loop.
     */
    __asm__ __volatile__("sti; hlt; cli");
}

int arp_lookup(u32 sender_ip, u32 target_ip, u8* out_mac) {
    if (!out_mac || !s_arp_cache_valid) {
        return 0;
    }
    if (s_arp_cache_sender_ip != sender_ip || s_arp_cache_target_ip != target_ip) {
        return 0;
    }

    for (unsigned int i = 0; i < 6; i++) {
        out_mac[i] = s_arp_cache_mac[i];
    }
    return 1;
}

int arp_cache_get(u32* out_sender_ip, u32* out_target_ip, u8* out_mac) {
    if (!s_arp_cache_valid) {
        return 0;
    }
    if (out_sender_ip) *out_sender_ip = s_arp_cache_sender_ip;
    if (out_target_ip) *out_target_ip = s_arp_cache_target_ip;
    if (out_mac) {
        for (unsigned int i = 0; i < 6; i++) {
            out_mac[i] = s_arp_cache_mac[i];
        }
    }
    return 1;
}

static int arp_send_request(u32 sender_ip, u32 target_ip) {
    u8 frame[ARP_FRAME_SIZE];
    const u8* src_mac = nic_mac();

    k_memset(frame, 0, sizeof(frame));

    /* Ethernet broadcast destination. */
    for (unsigned int i = 0; i < 6; i++) {
        frame[i] = 0xFF;
    }

    /* Source MAC from the NIC. */
    for (unsigned int i = 0; i < 6; i++) {
        frame[6 + i] = src_mac[i];
    }

    /* Ethernet type = ARP. */
    arp_write_u16_be(frame, 12, ARP_ETHERTYPE);

    /* ARP payload. */
    arp_write_u16_be(frame, 14, ARP_HTYPE_ETHERNET);
    arp_write_u16_be(frame, 16, ARP_PTYPE_IPV4);
    frame[18] = 6;
    frame[19] = 4;
    arp_write_u16_be(frame, 20, ARP_OP_REQUEST);

    for (unsigned int i = 0; i < 6; i++) {
        frame[22 + i] = src_mac[i];
    }

    arp_write_u32_be(frame, 28, sender_ip);
    /* target MAC stays zero */
    arp_write_u32_be(frame, 38, target_ip);

    return nic_send(frame, sizeof(frame));
}

int arp_resolve(u32 sender_ip, u32 target_ip, u8* out_mac) {
    if (!out_mac) {
        return 0;
    }

    if (arp_lookup(sender_ip, target_ip, out_mac)) {
        return 1;
    }

    if (!arp_send_request(sender_ip, target_ip)) {
        return 0;
    }

    for (unsigned int i = 0; i < ARP_MAX_POLL_COUNT; i++) {
        if (arp_lookup(sender_ip, target_ip, out_mac)) {
            return 1;
        }

        if (!net_poll_once()) {
            arp_wait();
            continue;
        }

        if (arp_lookup(sender_ip, target_ip, out_mac)) {
            return 1;
        }
    }

    return 0;
}

int arp_handle_frame(const u8* frame, u32 len) {
    if (!frame || len < ARP_FRAME_SIZE) {
        return 0;
    }

    if (arp_read_u16_be(frame, 12) != ARP_ETHERTYPE) {
        return 0;
    }
    if (arp_read_u16_be(frame, 14) != ARP_HTYPE_ETHERNET) {
        return 0;
    }
    if (arp_read_u16_be(frame, 16) != ARP_PTYPE_IPV4) {
        return 0;
    }
    if (frame[18] != 6 || frame[19] != 4) {
        return 0;
    }
    if (arp_read_u16_be(frame, 20) == ARP_OP_REPLY) {
        s_arp_cache_sender_ip = arp_read_u32_be(frame, 38);
        s_arp_cache_target_ip = arp_read_u32_be(frame, 28);
        for (unsigned int i = 0; i < 6; i++) {
            s_arp_cache_mac[i] = frame[22 + i];
        }
        s_arp_cache_valid = 1;
        return 1;
    }
    if (arp_read_u16_be(frame, 20) != ARP_OP_REQUEST) {
        return 0;
    }
    if (!net_ipv4_is_configured() || arp_read_u32_be(frame, 38) != net_ipv4_local_ip()) {
        return 0;
    }

    arp_reply(frame);
    arp_log_reply(arp_read_u32_be(frame, 28));
    return 1;
}
