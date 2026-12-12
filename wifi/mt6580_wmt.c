/*
 * Minimal standalone MT6580 WMT + STP (BTIF Full Mode) CONNSYS bring-up.
 *
 * Implements the exact verified MT6580 init sequence from Linux kernel7
 * drivers/misc/mediatek/mt6580-connectivity/core/{wmt_ic_soc.c,stp_core.c}:
 *   1. CONNSYS hardware power-on + EMI-MPU region5/6 (via MT6580WiFiBridge)
 *   2. BTIF PIO open + STP negotiation (raw -> BTIF full mode with CRC-16)
 *   3. DLM power-on, VCN28 ON, MCU clock 138.67 MHz
 *   4. Multi-patch download: ROMv2_lm_patch_1_0_hdr.bin & ROMv2_lm_patch_1_1_hdr.bin
 *   5. MCU clock 26 MHz, real RF EFUSE VCN33 read & voltage apply (3.3..3.6V)
 *   6. LTE/Wi-Fi coex, shared-rail RF calibration (VCN33_BT + VCN33_WIFI)
 *   7. Co-clock=1, FM strap, VCN33_WIFI ON -> AHB WLAN (0x180f0000) ready!
 */

#include "mt6580_wifi_bridge.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WMT_TASK_INDX 4U

typedef struct {
    a1260_wifi_bridge_t *b;
    int     stp_full;
    int     debug;
    uint8_t txseq;
    uint8_t txack;
    uint8_t expected_rxseq;
    uint8_t rxbuf[4096];
    uint32_t rxlen;
} stp_ctx_t;

/* Exact CRC-16/IBM (poly 0x8005 reflected = 0xa001, init 0x0000) from osal.c */
static uint16_t stp_crc16(const uint8_t *buf, uint32_t len)
{
    uint16_t crc = 0;
    for (uint32_t i = 0; i < len; ++i) {
        crc ^= buf[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc & 1U) ? (uint16_t)((crc >> 1) ^ 0xa001U) : (uint16_t)(crc >> 1);
    }
    return crc;
}

static int stp_fill_rx(stp_ctx_t *s, uint32_t want, uint32_t timeout_ms)
{
    uint32_t elapsed = 0;
    while (s->rxlen < want) {
        uint32_t rem = (timeout_ms > elapsed) ? (timeout_ms - elapsed) : 0;
        if (rem == 0) return -1;
        uint32_t step = rem > 200U ? 200U : rem;
        uint32_t space = (uint32_t)sizeof(s->rxbuf) - s->rxlen;
        if (space == 0) return -1;
        int n = wifi_bridge_btif_rx(s->b, s->rxbuf + s->rxlen, space, step);
        if (n < 0) return -1;
        if (n > 0) {
            s->rxlen += (uint32_t)n;
        } else {
            elapsed += step;
        }
    }
    return 0;
}

static void stp_consume_rx(stp_ctx_t *s, uint32_t n)
{
    if (n >= s->rxlen) {
        s->rxlen = 0;
    } else {
        memmove(s->rxbuf, s->rxbuf + n, s->rxlen - n);
        s->rxlen -= n;
    }
}

static int stp_send_ack(stp_ctx_t *s)
{
    uint8_t hdr[4];
    hdr[0] = (uint8_t)(0x80U | (s->txack & 7U));
    hdr[1] = 0x00U;
    hdr[2] = 0x00U;
    hdr[3] = (uint8_t)((hdr[0] + hdr[1] + hdr[2]) & 0xffU);
    return (wifi_bridge_btif_tx(s->b, hdr, 4) == 4) ? 0 : -1;
}

static int wmt_tx(stp_ctx_t *s, const uint8_t *cmd, uint32_t len)
{
    uint8_t pkt[1536];
    if (4U + len + 2U > sizeof(pkt)) return -1;
    if (!s->stp_full) {
        /* MTKSTP_BTIF_MAND_MODE (stp_core.c:830-851): header[3]=0, crc=00 00 */
        pkt[0] = 0x80U;
        pkt[1] = (uint8_t)((WMT_TASK_INDX << 4) | ((len >> 8) & 0x0fU));
        pkt[2] = (uint8_t)(len & 0xffU);
        pkt[3] = 0x00U;
        memcpy(pkt + 4, cmd, len);
        pkt[4 + len]     = 0x00U;
        pkt[4 + len + 1] = 0x00U;
        return (wifi_bridge_btif_tx(s->b, pkt, 4U + len + 2U) == (int)(4U + len + 2U)) ? 0 : -1;
    }
    pkt[0] = (uint8_t)(0x80U | ((s->txseq & 7U) << 3) | (s->txack & 7U));
    pkt[1] = (uint8_t)((WMT_TASK_INDX << 4) | ((len >> 8) & 0x0fU));
    pkt[2] = (uint8_t)(len & 0xffU);
    pkt[3] = (uint8_t)((pkt[0] + pkt[1] + pkt[2]) & 0xffU);
    memcpy(pkt + 4, cmd, len);
    uint16_t crc = stp_crc16(cmd, len);
    pkt[4 + len]     = (uint8_t)(crc & 0xffU);
    pkt[4 + len + 1] = (uint8_t)(crc >> 8);
    s->txseq = (uint8_t)((s->txseq + 1U) & 7U);
    return (wifi_bridge_btif_tx(s->b, pkt, 4U + len + 2U) == (int)(4U + len + 2U)) ? 0 : -1;
}

static int wmt_rx(stp_ctx_t *s, uint8_t *evt, uint32_t max_len, uint32_t *out_len, uint32_t timeout_ms)
{
    if (!s->stp_full) {
        /* MTKSTP_BTIF_MAND_MODE RX: [0x80, type<<4|len_hi, len_lo, 0x00, payload..., 0x00, 0x00] */
        for (int tries = 0; tries < 16; ++tries) {
            if (stp_fill_rx(s, 4, timeout_ms) != 0) return -1;
            while (s->rxlen >= 4) {
                if (s->rxbuf[0] == 0x80U && s->rxbuf[3] == 0x00U)
                    break;
                stp_consume_rx(s, 1);
                if (s->rxlen < 4 && stp_fill_rx(s, 4, timeout_ms) != 0)
                    return -1;
            }
            uint8_t type  = (s->rxbuf[1] >> 4) & 0x0fU;
            uint32_t plen = (((uint32_t)(s->rxbuf[1] & 0x0fU)) << 8) | (uint32_t)s->rxbuf[2];
            uint32_t total = 4U + plen + 2U;
            if (stp_fill_rx(s, total, timeout_ms) != 0) return -1;
            if (type == WMT_TASK_INDX) {
                if (plen > max_len) { stp_consume_rx(s, total); return -1; }
                memcpy(evt, s->rxbuf + 4, plen);
                stp_consume_rx(s, total);
                if (out_len) *out_len = plen;
                return 0;
            }
            stp_consume_rx(s, total);
        }
        return -1;
    }

    /* STP Full Mode parser loop: skip pure ACK frames, return next WMT payload */
    for (int tries = 0; tries < 32; ++tries) {
        if (stp_fill_rx(s, 4, timeout_ms) != 0) return -1;
        /* Resync to 0x80..0xff header with valid checksum */
        while (s->rxlen >= 4) {
            uint8_t h0 = s->rxbuf[0], h1 = s->rxbuf[1], h2 = s->rxbuf[2], h3 = s->rxbuf[3];
            if ((h0 & 0x80U) && (((h0 + h1 + h2) & 0xffU) == h3))
                break;
            stp_consume_rx(s, 1);
            if (s->rxlen < 4 && stp_fill_rx(s, 4, timeout_ms) != 0)
                return -1;
        }
        uint8_t h0 = s->rxbuf[0], h1 = s->rxbuf[1], h2 = s->rxbuf[2];
        uint8_t rxseq = (h0 >> 3) & 7U;
        uint8_t type  = (h1 >> 4) & 0x0fU;
        uint32_t plen = (((uint32_t)(h1 & 0x0fU)) << 8) | (uint32_t)h2;
        if (s->debug) {
            printf("  [stp-rx] hdr=%02x %02x %02x %02x rxseq=%u exp=%u type=%u plen=%u\n",
                   h0, h1, h2, s->rxbuf[3], rxseq, s->expected_rxseq, type, plen);
            fflush(stdout);
        }
        if (plen == 0) {
            /* Pure STP ACK packet (4 bytes) */
            stp_consume_rx(s, 4);
            continue;
        }
        uint32_t total = 4U + plen + 2U;
        if (stp_fill_rx(s, total, timeout_ms) != 0) return -1;
        if (rxseq != s->expected_rxseq) {
            /* Duplicate retransmission from CONNSYS: re-ACK last received rxseq and ignore! */
            stp_send_ack(s);
            stp_consume_rx(s, total);
            continue;
        }
        s->txack = rxseq;
        s->expected_rxseq = (uint8_t)((rxseq + 1U) & 7U);
        stp_send_ack(s);
        if (type == WMT_TASK_INDX) {
            if (plen > max_len) { stp_consume_rx(s, total); return -1; }
            memcpy(evt, s->rxbuf + 4, plen);
            stp_consume_rx(s, total);
            if (out_len) *out_len = plen;
            return 0;
        }
        stp_consume_rx(s, total);
    }
    return -1;
}

static int wmt_cmd_expect(stp_ctx_t *s, const char *name,
                          const uint8_t *cmd, uint32_t cmd_len,
                          const uint8_t *exp, uint32_t exp_len,
                          uint32_t cmp_len, uint32_t timeout_ms)
{
    uint8_t rx[2048];
    memset(rx, 0, 16);
    uint32_t rx_len = 0;
    if (wmt_tx(s, cmd, cmd_len) != 0) {
        fprintf(stderr, "WMT [%s]: TX failed\n", name);
        return -1;
    }
    if (wmt_rx(s, rx, sizeof(rx), &rx_len, timeout_ms) != 0) {
        fprintf(stderr, "WMT [%s]: RX timeout (rxbuf=%u)\n", name, s->rxlen);
        return -1;
    }
    if (rx_len != exp_len || (cmp_len > 0 && memcmp(rx, exp, cmp_len) != 0)) {
        fprintf(stderr, "WMT [%s]: mismatch len=%u (exp %u) rx=%02x %02x %02x %02x %02x %02x %02x %02x\n",
                name, rx_len, exp_len, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7]);
        if (s->debug && rx_len >= 16) {
            printf("  [wmt-rx] first 64 bytes: ");
            for (uint32_t i = 0; i < (rx_len < 64 ? rx_len : 64); ++i)
                printf("%02x", rx[i]);
            printf("\n");
        }
        return -1;
    }
    return 0;
}

static uint8_t *read_file_all(const char *path, size_t *sz_out)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) { close(fd); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)st.st_size);
    if (!buf) { close(fd); return NULL; }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) { free(buf); close(fd); return NULL; }
        got += (size_t)n;
    }
    close(fd);
    *sz_out = got;
    return buf;
}

static int wmt_download_patch_buf(stp_ctx_t *s, const char *name, const uint8_t *raw, size_t fsz, int idx)
{
    if (!raw || fsz <= 28) {
        fprintf(stderr, "WMT: invalid patch %s\n", name);
        return -1;
    }

    /* Header bytes 25..27 -> address[1..3], address[0]=0 (matching launcher.c:112) */
    uint8_t addr4[4] = { 0x00, raw[25], raw[26], raw[27] };
    uint32_t body_len = (uint32_t)(fsz - 28);
    const uint8_t *body = raw + 28;

    /* MT6580 patch address commands (wmt_ic_soc.c:143,152,2031-2032) */
    uint8_t patch_addr_cmd[20] = {
        0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
        0x40, 0x02, 0x09, 0x02, 0x00, 0x00, 0x00, 0x00,
        0xff, 0xff, 0xff, 0xff
    };
    uint8_t patch_p_addr_cmd[20] = {
        0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
        0xc8, 0x04, 0x09, 0x02, addr4[0], addr4[1], addr4[2], addr4[3],
        0xff, 0xff, 0xff, 0xff
    };
    const uint8_t patch_addr_evt[8] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };
    const uint8_t patch_evt[5]      = { 0x02, 0x01, 0x01, 0x00, 0x00 };
    const uint8_t reset_cmd[5]      = { 0x01, 0x07, 0x01, 0x00, 0x04 };
    const uint8_t reset_evt[5]      = { 0x02, 0x07, 0x01, 0x00, 0x00 };

    printf("WMT: downloading patch #%d (%s, %u bytes, seq=%u/%u, addr=%02x%02x%02x%02x)...\n",
           idx + 1, name, body_len, (unsigned)(raw[24] & 15U), (unsigned)(raw[24] >> 4),
           addr4[0], addr4[1], addr4[2], addr4[3]);

    if (wmt_cmd_expect(s, "patch_addr", patch_addr_cmd, sizeof(patch_addr_cmd),
                       patch_addr_evt, sizeof(patch_addr_evt), sizeof(patch_addr_evt), 2000) != 0 ||
        wmt_cmd_expect(s, "patch_p_addr", patch_p_addr_cmd, sizeof(patch_p_addr_cmd),
                       patch_addr_evt, sizeof(patch_addr_evt), sizeof(patch_addr_evt), 2000) != 0) {
        return -1;
    }

    const uint32_t frag_sz = 1000U;
    uint32_t frag_num = (body_len + frag_sz - 1U) / frag_sz;
    uint8_t frag_buf[5 + 1000];
    for (uint32_t seq = 0; seq < frag_num; ++seq) {
        uint32_t off = seq * frag_sz;
        uint32_t n = (body_len - off > frag_sz) ? frag_sz : (body_len - off);
        uint16_t cmd_len = (uint16_t)(1U + n);
        frag_buf[0] = 0x01;
        frag_buf[1] = 0x01;
        frag_buf[2] = (uint8_t)(cmd_len & 0xffU);
        frag_buf[3] = (uint8_t)(cmd_len >> 8);
        frag_buf[4] = (seq == frag_num - 1U) ? 0x03 : ((seq == 0U) ? 0x01 : 0x02);
        memcpy(frag_buf + 5, body + off, n);
        if (wmt_cmd_expect(s, "patch_frag", frag_buf, 5U + n,
                           patch_evt, sizeof(patch_evt), sizeof(patch_evt), 2000) != 0) {
            fprintf(stderr, "WMT: patch #%d failed at frag %u/%u\n", idx + 1, seq + 1, frag_num);
            return -1;
        }
    }

    if (wmt_cmd_expect(s, "wmt_reset", reset_cmd, sizeof(reset_cmd),
                       reset_evt, sizeof(reset_evt), sizeof(reset_evt), 2000) != 0)
        return -1;

    printf("WMT: patch #%d OK (%u frags)\n", idx + 1, frag_num);
    return 0;
}

int mt6580_wmt_bringup_wifi(a1260_wifi_bridge_t *b, const char *fw_dir)
{
    /* Pre-load both ROM patches from eMMC before powering CONNSYS/STP so zero disk latency occurs mid-STP */
    char p0_path[256], p1_path[256];
    snprintf(p0_path, sizeof(p0_path), "%s/ROMv2_lm_patch_1_0_hdr.bin", fw_dir);
    snprintf(p1_path, sizeof(p1_path), "%s/ROMv2_lm_patch_1_1_hdr.bin", fw_dir);
    size_t sz0 = 0, sz1 = 0;
    uint8_t *raw0 = read_file_all(p0_path, &sz0);
    uint8_t *raw1 = read_file_all(p1_path, &sz1);
    if (!raw0 || !raw1 || sz0 <= 28 || sz1 <= 28) {
        fprintf(stderr, "WMT: failed to read ROM patch files from %s\n", fw_dir);
        free(raw0); free(raw1);
        return -1;
    }
    /* Order by header[24] & 0xf sequence number (1 then 2), matching launcher.c:100 */
    const uint8_t *ordered_buf[2]  = { NULL, NULL };
    size_t         ordered_sz[2]   = { 0, 0 };
    const char    *ordered_name[2] = { NULL, NULL };
    uint8_t *raws[2] = { raw0, raw1 };
    size_t   szs[2]  = { sz0, sz1 };
    const char *names[2] = { p0_path, p1_path };
    for (int i = 0; i < 2; ++i) {
        unsigned seq = raws[i][24] & 15U;
        if (seq == 1 || seq == 2) {
            ordered_buf[seq - 1]  = raws[i];
            ordered_sz[seq - 1]   = szs[i];
            ordered_name[seq - 1] = names[i];
        }
    }
    if (!ordered_buf[0] || !ordered_buf[1]) {
        ordered_buf[0] = raw0; ordered_sz[0] = sz0; ordered_name[0] = p0_path;
        ordered_buf[1] = raw1; ordered_sz[1] = sz1; ordered_name[1] = p1_path;
    }

    /* Ensure clean cold state before powering CONNSYS on */
    wifi_bridge_btif_cmd(b, BTIF_OP_CLOSE);
    wifi_bridge_consys_pwr(b, 0, NULL);
    usleep(30000);

    uint32_t chip_id = 0;
    if (wifi_bridge_consys_pwr(b, 1, &chip_id) != 0 || chip_id != 0x6580U) {
        fprintf(stderr, "WMT: CONNSYS power-on failed (chip=0x%x)\n", chip_id);
        free(raw0); free(raw1);
        return -1;
    }
    printf("WMT: CONNSYS powered ON (chip=0x%x, emi=0x%08x)\n", chip_id, b->emi_base);

    if (wifi_bridge_btif_cmd(b, BTIF_OP_OPEN) != 0) {
        fprintf(stderr, "WMT: BTIF open failed\n");
        return -1;
    }

    stp_ctx_t s;
    memset(&s, 0, sizeof(s));
    s.b = b;

    /* 1. Query STP default (raw) */
    const uint8_t q_stp_cmd[] = { 0x01, 0x04, 0x01, 0x00, 0x04 };
    const uint8_t q_stp_def[] = { 0x02, 0x04, 0x06, 0x00, 0x00, 0x04, 0x11, 0x00, 0x00, 0x00 };
    const uint8_t set_stp_cmd[] = { 0x01, 0x04, 0x05, 0x00, 0x03, 0xDF, 0x0E, 0x68, 0x01 };
    const uint8_t set_stp_evt[] = { 0x02, 0x04, 0x02, 0x00, 0x00, 0x03 };
    const uint8_t q_stp_full[]  = { 0x02, 0x04, 0x06, 0x00, 0x00, 0x04, 0xDF, 0x0E, 0x68, 0x01 };

    if (wmt_cmd_expect(&s, "query_stp_default", q_stp_cmd, sizeof(q_stp_cmd),
                       q_stp_def, sizeof(q_stp_def), sizeof(q_stp_def), 2000) != 0)
        return -1;
    if (wmt_cmd_expect(&s, "set_stp_full", set_stp_cmd, sizeof(set_stp_cmd),
                       set_stp_evt, sizeof(set_stp_evt), sizeof(set_stp_evt), 2000) != 0)
        return -1;

    s.stp_full = 1;
    s.txseq = 0;
    s.txack = 7;
    s.expected_rxseq = 0;
    usleep(10000);

    if (wmt_cmd_expect(&s, "query_stp_full", q_stp_cmd, sizeof(q_stp_cmd),
                       q_stp_full, sizeof(q_stp_full), sizeof(q_stp_full), 2000) != 0)
        return -1;
    printf("WMT: STP BTIF Full Mode active!\n");

    /* 2. Power on DLM */
    const uint8_t dlm1[] = { 0x01,0x08,0x10,0x00, 0x01,0x01,0x00,0x01, 0x60,0x00,0x10,0x80, 0x00,0x00,0x00,0x00, 0x00,0x0f,0x00,0x00 };
    const uint8_t dlm2[] = { 0x01,0x08,0x10,0x00, 0x01,0x01,0x00,0x01, 0x60,0x00,0x10,0x80, 0x00,0x00,0x00,0x00, 0xf0,0x00,0x00,0x00 };
    const uint8_t dlm3[] = { 0x01,0x08,0x10,0x00, 0x01,0x01,0x00,0x01, 0x60,0x00,0x10,0x80, 0x00,0x00,0x00,0x00, 0x08,0x00,0x00,0x00 };
    const uint8_t reg_evt[] = { 0x02,0x08,0x04,0x00, 0x00,0x00,0x00,0x01 };
    if (wmt_cmd_expect(&s, "dlm1", dlm1, sizeof(dlm1), reg_evt, sizeof(reg_evt), 8, 2000) != 0 ||
        wmt_cmd_expect(&s, "dlm2", dlm2, sizeof(dlm2), reg_evt, sizeof(reg_evt), 8, 2000) != 0 ||
        wmt_cmd_expect(&s, "dlm3", dlm3, sizeof(dlm3), reg_evt, sizeof(reg_evt), 8, 2000) != 0)
        return -1;

    /* 3. Enable VCN28 for EFUSE window + boost MCU clock for patch download */
    if (wifi_bridge_paldo(b, PALDO_VCN28, 1, NULL) != 0) {
        fprintf(stderr, "WMT: VCN28 ON failed\n");
        return -1;
    }

    const uint8_t clk_en[]  = { 0x01,0x08,0x10,0x00, 0x01,0x01,0x00,0x01, 0x34,0x03,0x00,0x80, 0x00,0x00,0x01,0x00, 0xff,0xff,0xff,0xff };
    const uint8_t clk_138[] = { 0x01,0x08,0x10,0x00, 0x01,0x01,0x00,0x01, 0x0c,0x01,0x00,0x80, 0x59,0x4d,0x84,0x00, 0xff,0xff,0xff,0xff };
    const uint8_t clk_26[]  = { 0x01,0x08,0x10,0x00, 0x01,0x01,0x00,0x01, 0x0c,0x01,0x00,0x80, 0x00,0x4d,0x84,0x00, 0xff,0xff,0xff,0xff };
    const uint8_t clk_dis[] = { 0x01,0x08,0x10,0x00, 0x01,0x01,0x00,0x01, 0x34,0x03,0x00,0x80, 0x00,0x00,0x00,0x00, 0xff,0xff,0xff,0xff };

    if (wmt_cmd_expect(&s, "clk_en", clk_en, sizeof(clk_en), reg_evt, sizeof(reg_evt), 8, 2000) != 0 ||
        wmt_cmd_expect(&s, "clk_138", clk_138, sizeof(clk_138), reg_evt, sizeof(reg_evt), 8, 2000) != 0)
        return -1;

    /* 4. Download both ROM patches in sequence (1 then 2) */
    int dl_rc = wmt_download_patch_buf(&s, ordered_name[0], ordered_buf[0], ordered_sz[0], 0);
    if (dl_rc == 0)
        dl_rc = wmt_download_patch_buf(&s, ordered_name[1], ordered_buf[1], ordered_sz[1], 1);
    free(raw0);
    free(raw1);
    if (dl_rc != 0)
        return -1;

    if (wmt_cmd_expect(&s, "clk_26", clk_26, sizeof(clk_26), reg_evt, sizeof(reg_evt), 8, 2000) != 0 ||
        wmt_cmd_expect(&s, "clk_dis", clk_dis, sizeof(clk_dis), reg_evt, sizeof(reg_evt), 8, 2000) != 0)
        return -1;

    /* 5. Read real RF EFUSE VCN33 selector and apply to MT6350 */
    const uint8_t efuse_cmd[] = { 0x01, 0x12, 0x02, 0x00, 0x04, 0x00 };
    const uint8_t efuse_pfx[] = { 0x02, 0x12, 0x02, 0x00, 0x04 };
    uint8_t efuse_evt[16] = {0};
    uint32_t efuse_len = 0;
    if (wmt_tx(&s, efuse_cmd, sizeof(efuse_cmd)) != 0 ||
        wmt_rx(&s, efuse_evt, sizeof(efuse_evt), &efuse_len, 2000) != 0 ||
        efuse_len != 6 || memcmp(efuse_evt, efuse_pfx, 5) != 0) {
        fprintf(stderr, "WMT: EFUSE VCN33 read failed (len=%u)\n", efuse_len);
        wifi_bridge_paldo(b, PALDO_VCN28, 0, NULL);
        return -1;
    }
    uint32_t vcn33_lv = efuse_evt[5] & 3U;
    printf("WMT: real RF EFUSE VCN33 level=%u (%u mV)\n", vcn33_lv, 3300U + vcn33_lv * 100U);
    if (wifi_bridge_set_vcn33(b, vcn33_lv) != 0) {
        fprintf(stderr, "WMT: set_vcn33 failed\n");
        wifi_bridge_paldo(b, PALDO_VCN28, 0, NULL);
        return -1;
    }
    wifi_bridge_paldo(b, PALDO_VCN28, 0, NULL);

    /* 5b. Wi-Fi/LTE coex filter spec + freq table + is_lte (exact wmt_ic_soc.c:1069-1077) */
    const uint8_t lte_spec[] = {
        0x01, 0x10, 0x45, 0x00, 0x11, 0x00, 0x00, 0x01,
        0x00, 0x11, 0x11, 0x16, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x63, 0x63, 0x63, 0x00, 0x39, 0x43, 0x63,
        0x63, 0x02, 0x02, 0x03, 0x00, 0x01, 0x01, 0x01,
        0x01, 0x0E, 0x0E, 0x0E, 0x00, 0x0A, 0x0C, 0x0E,
        0x0E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00
    };
    const uint8_t lte_freq[] = {
        0x01, 0x10, 0x21, 0x00, 0x12, 0xFC, 0x08, 0x15,
        0x09, 0x2E, 0x09, 0x47, 0x09, 0xC4, 0x09, 0xD4,
        0x09, 0xE3, 0x09, 0x5A, 0x0A, 0x14, 0x09, 0x2D,
        0x09, 0x46, 0x09, 0x60, 0x09, 0xD3, 0x09, 0xE2,
        0x09, 0x59, 0x0A, 0x8B, 0x0A
    };
    const uint8_t lte_proj[] = { 0x01, 0x10, 0x02, 0x00, 0x15, 0x01 };
    const uint8_t lte_evt[]  = { 0x02, 0x10, 0x01, 0x00, 0x00 };
    usleep(5000);
    if (wmt_cmd_expect(&s, "lte_spec", lte_spec, sizeof(lte_spec), lte_evt, sizeof(lte_evt), 5, 2000) != 0 ||
        wmt_cmd_expect(&s, "lte_freq", lte_freq, sizeof(lte_freq), lte_evt, sizeof(lte_evt), 5, 2000) != 0 ||
        wmt_cmd_expect(&s, "lte_proj", lte_proj, sizeof(lte_proj), lte_evt, sizeof(lte_evt), 5, 2000) != 0)
        return -1;
    printf("WMT: LTE coex tables OK\n");

    /* 6. Shared-rail RF calibration (BT + Wi-Fi VCN33 ON -> cal -> OFF) */
    /* Response is 02 14 <len_lo> <len_hi> 00 01 <624B cal data> (630 bytes total) */
    const uint8_t cal_cmd[] = { 0x01, 0x14, 0x01, 0x00, 0x01 };
    if (wifi_bridge_paldo(b, PALDO_VCN33_BT, 1, NULL) != 0 ||
        wifi_bridge_paldo(b, PALDO_VCN33_WIFI, 1, NULL) != 0) {
        fprintf(stderr, "WMT: VCN33 ON for RF cal failed\n");
        return -1;
    }
    uint8_t cal_rx[1024];
    uint32_t cal_len = 0;
    int cal_rc = -1;
    if (wmt_tx(&s, cal_cmd, sizeof(cal_cmd)) == 0 &&
        wmt_rx(&s, cal_rx, sizeof(cal_rx), &cal_len, 8000) == 0 &&
        cal_len >= 6 && cal_rx[0] == 0x02 && cal_rx[1] == 0x14 && cal_rx[4] == 0x00) {
        cal_rc = 0;
    } else {
        fprintf(stderr, "WMT [rf_cal]: failed (len=%u)\n", cal_len);
    }
    wifi_bridge_paldo(b, PALDO_VCN33_WIFI, 0, NULL);
    wifi_bridge_paldo(b, PALDO_VCN33_BT, 0, NULL);
    if (cal_rc != 0) return -1;
    printf("WMT: RF calibration OK (%u bytes)!\n", cal_len);

    /* 7. Coex + co-clock=1 + FM strap */
    const uint8_t coex_cmd[]  = { 0x01, 0x10, 0x02, 0x00, 0x01, 0x01 }; /* coex_wmt_ant_mode=1 */
    const uint8_t coex_evt[]  = { 0x02, 0x10, 0x01, 0x00, 0x00 };
    const uint8_t coclk_cmd[] = { 0x01, 0x0a, 0x02, 0x00, 0x08, 0x03 };
    const uint8_t coclk_evt[] = { 0x02, 0x0a, 0x01, 0x00, 0x00 };
    const uint8_t fm_cmd[]    = { 0x01, 0x05, 0x02, 0x00, 0x02, 0x02 };
    const uint8_t fm_evt[]    = { 0x02, 0x05, 0x02, 0x00, 0x00, 0x02 };
    if (wmt_cmd_expect(&s, "coex", coex_cmd, sizeof(coex_cmd), coex_evt, sizeof(coex_evt), 5, 2000) != 0 ||
        wmt_cmd_expect(&s, "co_clock", coclk_cmd, sizeof(coclk_cmd), coclk_evt, sizeof(coclk_evt), 5, 2000) != 0 ||
        wmt_cmd_expect(&s, "fm_strap", fm_cmd, sizeof(fm_cmd), fm_evt, sizeof(fm_evt), 6, 2000) != 0)
        return -1;

    /* 8. Power Wi-Fi PA LDO ON for AHB WLAN operation */
    if (wifi_bridge_paldo(b, PALDO_VCN33_WIFI, 1, NULL) != 0) {
        fprintf(stderr, "WMT: VCN33_WIFI ON failed\n");
        return -1;
    }

    printf("WMT: CONNSYS + Wi-Fi radio fully initialized!\n");
    return 0;
}

void mt6580_wmt_shutdown_wifi(a1260_wifi_bridge_t *b)
{
    wifi_bridge_paldo(b, PALDO_VCN33_WIFI, 0, NULL);
    wifi_bridge_btif_cmd(b, BTIF_OP_CLOSE);
    wifi_bridge_consys_pwr(b, 0, NULL);
}
