/*
 * Self-contained IEEE 802.11i WPA2-PSK (RSN CCMP/TKIP-group) 4-Way & Group
 * Key Handshake implementation (SHA-1, HMAC-SHA1, PBKDF2-SHA1, PRF-384,
 * AES-128 Key Unwrap RFC 3394).
 */

#include "wpa2_psk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- SHA-1 ---------------- */
typedef struct {
    uint32_t h[5];
    uint64_t len;
    uint8_t  buf[64];
    size_t   pos;
} sha1_ctx_t;

static inline uint32_t rol32(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

static void sha1_transform(uint32_t h[5], const uint8_t blk[64])
{
    uint32_t w[80];
    for (int i = 0; i < 16; ++i)
        w[i] = ((uint32_t)blk[i*4] << 24) | ((uint32_t)blk[i*4+1] << 16) |
               ((uint32_t)blk[i*4+2] << 8) | (uint32_t)blk[i*4+3];
    for (int i = 16; i < 80; ++i)
        w[i] = rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999U; }
        else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1U; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCU; }
        else             { f = b ^ c ^ d;            k = 0xCA62C1D6U; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static void sha1_init(sha1_ctx_t *c)
{
    c->h[0] = 0x67452301U; c->h[1] = 0xEFCDAB89U; c->h[2] = 0x98BADCFEU;
    c->h[3] = 0x10325476U; c->h[4] = 0xC3D2E1F0U;
    c->len = 0; c->pos = 0;
}

static void sha1_update(sha1_ctx_t *c, const uint8_t *data, size_t len)
{
    c->len += len;
    while (len > 0) {
        size_t n = 64 - c->pos;
        if (n > len) n = len;
        memcpy(c->buf + c->pos, data, n);
        c->pos += n; data += n; len -= n;
        if (c->pos == 64) {
            sha1_transform(c->h, c->buf);
            c->pos = 0;
        }
    }
}

static void sha1_final(sha1_ctx_t *c, uint8_t out[20])
{
    uint64_t bits = c->len * 8ULL;
    uint8_t pad = 0x80;
    sha1_update(c, &pad, 1);
    pad = 0x00;
    while (c->pos != 56) sha1_update(c, &pad, 1);
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i) len_be[i] = (uint8_t)(bits >> (56 - i * 8));
    sha1_update(c, len_be, 8);
    for (int i = 0; i < 5; ++i) {
        out[i*4+0] = (uint8_t)(c->h[i] >> 24);
        out[i*4+1] = (uint8_t)(c->h[i] >> 16);
        out[i*4+2] = (uint8_t)(c->h[i] >> 8);
        out[i*4+3] = (uint8_t)(c->h[i]);
    }
}

static void hmac_sha1_vec(const uint8_t *key, size_t key_len,
                          int nvec, const uint8_t **vec, const size_t *vlen,
                          uint8_t out[20])
{
    uint8_t kbuf[64], ipad[64], opad[64];
    memset(kbuf, 0, sizeof(kbuf));
    if (key_len > 64) {
        sha1_ctx_t tc; sha1_init(&tc); sha1_update(&tc, key, key_len); sha1_final(&tc, kbuf);
    } else {
        memcpy(kbuf, key, key_len);
    }
    for (int i = 0; i < 64; ++i) { ipad[i] = kbuf[i] ^ 0x36U; opad[i] = kbuf[i] ^ 0x5CU; }

    sha1_ctx_t ic; sha1_init(&ic); sha1_update(&ic, ipad, 64);
    for (int i = 0; i < nvec; ++i) sha1_update(&ic, vec[i], vlen[i]);
    uint8_t inner[20]; sha1_final(&ic, inner);

    sha1_ctx_t oc; sha1_init(&oc); sha1_update(&oc, opad, 64); sha1_update(&oc, inner, 20);
    sha1_final(&oc, out);
}

static void hmac_sha1(const uint8_t *key, size_t key_len,
                      const uint8_t *msg, size_t msg_len, uint8_t out[20])
{
    const uint8_t *v[1] = { msg };
    size_t l[1] = { msg_len };
    hmac_sha1_vec(key, key_len, 1, v, l, out);
}

static void pbkdf2_sha1(const char *pass, const uint8_t *salt, size_t salt_len,
                        int iter, uint8_t out[32])
{
    size_t plen = strlen(pass);
    for (uint32_t blk = 1; blk <= 2; ++blk) {
        uint8_t be[4] = { 0, 0, 0, (uint8_t)blk };
        const uint8_t *v[2] = { salt, be };
        size_t l[2] = { salt_len, 4 };
        uint8_t u[20], t[20];
        hmac_sha1_vec((const uint8_t *)pass, plen, 2, v, l, u);
        memcpy(t, u, 20);
        for (int i = 1; i < iter; ++i) {
            hmac_sha1((const uint8_t *)pass, plen, u, 20, u);
            for (int j = 0; j < 20; ++j) t[j] ^= u[j];
        }
        size_t off = (blk - 1) * 20;
        size_t copy = (blk == 1) ? 20 : 12;
        memcpy(out + off, t, copy);
    }
}

/* PRF-384 for WPA2 PTK (48 bytes = 16B KCK + 16B KEK + 16B TK) */
static void prf_384(const uint8_t pmk[32], const uint8_t data[76], uint8_t out[48])
{
    static const uint8_t label[] = "Pairwise key expansion";
    uint8_t zero = 0;
    uint8_t full[60];
    for (uint8_t ctr = 0; ctr < 3; ++ctr) {
        const uint8_t *v[4] = { label, &zero, data, &ctr };
        size_t l[4] = { sizeof(label) - 1, 1, 76, 1 };
        hmac_sha1_vec(pmk, 32, 4, v, l, full + ctr * 20);
    }
    memcpy(out, full, 48);
}

/* ---------------- AES-128 decrypt + RFC 3394 Key Unwrap ---------------- */
static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};
static const uint8_t aes_rsbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};
static const uint8_t aes_rcon[11] = { 0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36 };

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1) p ^= a;
        uint8_t hi = a & 0x80;
        a <<= 1;
        if (hi) a ^= 0x1b;
        b >>= 1;
    }
    return p;
}

static void aes128_expand_key(const uint8_t key[16], uint8_t rk[176])
{
    memcpy(rk, key, 16);
    for (int i = 4; i < 44; ++i) {
        uint8_t t[4];
        memcpy(t, rk + (i - 1) * 4, 4);
        if ((i % 4) == 0) {
            uint8_t x = t[0];
            t[0] = aes_sbox[t[1]] ^ aes_rcon[i / 4];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[x];
        }
        for (int j = 0; j < 4; ++j)
            rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
    }
}

static void aes128_decrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; ++i) s[i] = in[i] ^ rk[160 + i];
    for (int r = 9; r >= 0; --r) {
        /* InvShiftRows */
        uint8_t t;
        t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        /* InvSubBytes + AddRoundKey */
        for (int i = 0; i < 16; ++i) s[i] = aes_rsbox[s[i]] ^ rk[r * 16 + i];
        if (r > 0) {
            /* InvMixColumns */
            for (int c = 0; c < 4; ++c) {
                uint8_t a0 = s[c*4+0], a1 = s[c*4+1], a2 = s[c*4+2], a3 = s[c*4+3];
                s[c*4+0] = gmul(a0,14) ^ gmul(a1,11) ^ gmul(a2,13) ^ gmul(a3,9);
                s[c*4+1] = gmul(a0,9)  ^ gmul(a1,14) ^ gmul(a2,11) ^ gmul(a3,13);
                s[c*4+2] = gmul(a0,13) ^ gmul(a1,9)  ^ gmul(a2,14) ^ gmul(a3,11);
                s[c*4+3] = gmul(a0,11) ^ gmul(a1,13) ^ gmul(a2,9)  ^ gmul(a3,14);
            }
        }
    }
    memcpy(out, s, 16);
}

static int aes_key_unwrap(const uint8_t kek[16], const uint8_t *cipher, size_t n_blocks, uint8_t *plain)
{
    uint8_t rk[176], a[8], b[16];
    aes128_expand_key(kek, rk);
    memcpy(a, cipher, 8);
    memcpy(plain, cipher + 8, n_blocks * 8);
    for (int j = 5; j >= 0; --j) {
        for (size_t i = n_blocks; i >= 1; --i) {
            uint64_t t = (uint64_t)n_blocks * (uint64_t)j + (uint64_t)i;
            memcpy(b, a, 8);
            for (int k = 0; k < 8; ++k) b[7 - k] ^= (uint8_t)((t >> (k * 8)) & 0xffU);
            memcpy(b + 8, plain + (i - 1) * 8, 8);
            aes128_decrypt_block(rk, b, b);
            memcpy(a, b, 8);
            memcpy(plain + (i - 1) * 8, b + 8, 8);
        }
    }
    for (int i = 0; i < 8; ++i)
        if (a[i] != 0xA6U) return -1;
    return 0;
}

/* ---------------- WPA2-PSK 4-Way & Group Handshake ---------------- */
void wpa2_init_pmk(wpa2_ctx_t *w,
                   const uint8_t pmk[32],
                   const uint8_t spa[6], const uint8_t aa[6],
                   const uint8_t *rsn_ie, uint8_t rsn_ie_len,
                   wpa2_tx_fn tx_cb, wpa2_set_key_fn set_key_cb, void *cb_ctx)
{
    memset(w, 0, sizeof(*w));
    memcpy(w->pmk, pmk, 32);
    memcpy(w->spa, spa, 6);
    memcpy(w->aa, aa, 6);
    if (rsn_ie && rsn_ie_len > 0 && rsn_ie_len <= sizeof(w->rsn_ie)) {
        memcpy(w->rsn_ie, rsn_ie, rsn_ie_len);
        w->rsn_ie_len = rsn_ie_len;
    } else {
        static const uint8_t def_rsn[22] = {
            0x30, 0x14, 0x01, 0x00,
            0x00, 0x0f, 0xac, 0x04,
            0x01, 0x00, 0x00, 0x0f, 0xac, 0x04,
            0x01, 0x00, 0x00, 0x0f, 0xac, 0x02,
            0x00, 0x00
        };
        memcpy(w->rsn_ie, def_rsn, sizeof(def_rsn));
        w->rsn_ie_len = sizeof(def_rsn);
    }
    w->tx_cb = tx_cb;
    w->set_key_cb = set_key_cb;
    w->cb_ctx = cb_ctx;
}

void wpa2_init(wpa2_ctx_t *w,
               const char *ssid, size_t ssid_len,
               const char *passphrase,
               const uint8_t spa[6], const uint8_t aa[6],
               const uint8_t *rsn_ie, uint8_t rsn_ie_len,
               wpa2_tx_fn tx_cb, wpa2_set_key_fn set_key_cb, void *cb_ctx)
{
    uint8_t pmk[32];
    pbkdf2_sha1(passphrase, (const uint8_t *)ssid, ssid_len, 4096, pmk);
    wpa2_init_pmk(w, pmk, spa, aa, rsn_ie, rsn_ie_len, tx_cb, set_key_cb, cb_ctx);
}

static void wpa2_derive_ptk(wpa2_ctx_t *w)
{
    uint8_t data[76];
    if (memcmp(w->aa, w->spa, 6) < 0) {
        memcpy(data + 0, w->aa, 6);
        memcpy(data + 6, w->spa, 6);
    } else {
        memcpy(data + 0, w->spa, 6);
        memcpy(data + 6, w->aa, 6);
    }
    if (memcmp(w->anonce, w->snonce, 32) < 0) {
        memcpy(data + 12, w->anonce, 32);
        memcpy(data + 44, w->snonce, 32);
    } else {
        memcpy(data + 12, w->snonce, 32);
        memcpy(data + 44, w->anonce, 32);
    }
    uint8_t ptk[48];
    prf_384(w->pmk, data, ptk);
    memcpy(w->kck, ptk + 0,  16);
    memcpy(w->kek, ptk + 16, 16);
    memcpy(w->tk,  ptk + 32, 16);
    w->ptk_ready = 1;
}

static int wpa2_verify_mic(const uint8_t kck[16], const uint8_t *eapol, uint32_t eapol_len)
{
    if (eapol_len < 99) return -1;
    uint8_t tmp[512];
    if (eapol_len > sizeof(tmp)) return -1;
    memcpy(tmp, eapol, eapol_len);
    uint8_t rx_mic[16];
    memcpy(rx_mic, tmp + 81, 16);
    memset(tmp + 81, 0, 16);
    uint8_t calc[20];
    hmac_sha1(kck, 16, tmp, eapol_len, calc);
    return (memcmp(rx_mic, calc, 16) == 0) ? 0 : -1;
}

static int wpa2_send_eapol_key(wpa2_ctx_t *w, uint16_t key_info, uint16_t key_len,
                               const uint8_t replay[8], const uint8_t nonce[32],
                               const uint8_t *kdata, uint16_t kdata_len)
{
    uint8_t frame[512];
    uint32_t body_len = 95U + (uint32_t)kdata_len;
    uint32_t eapol_len = 4U + body_len;
    if (14U + eapol_len > sizeof(frame)) return -1;

    memset(frame, 0, 14U + eapol_len);
    /* Ethernet header */
    memcpy(frame + 0, w->aa, 6);
    memcpy(frame + 6, w->spa, 6);
    frame[12] = 0x88; frame[13] = 0x8e;

    /* EAPOL header */
    uint8_t *ep = frame + 14;
    ep[0] = 0x01; /* 802.1X-2001 */
    ep[1] = 0x03; /* EAPOL-Key */
    ep[2] = (uint8_t)(body_len >> 8);
    ep[3] = (uint8_t)(body_len & 0xffU);

    /* EAPOL-Key body */
    ep[4] = 0x02; /* RSN key descriptor */
    ep[5] = (uint8_t)(key_info >> 8);
    ep[6] = (uint8_t)(key_info & 0xffU);
    ep[7] = (uint8_t)(key_len >> 8);
    ep[8] = (uint8_t)(key_len & 0xffU);
    memcpy(ep + 9, replay, 8);
    if (nonce) memcpy(ep + 17, nonce, 32);
    ep[97] = (uint8_t)(kdata_len >> 8);
    ep[98] = (uint8_t)(kdata_len & 0xffU);
    if (kdata && kdata_len > 0) memcpy(ep + 99, kdata, kdata_len);

    /* Compute HMAC-SHA1-128 MIC over EAPOL frame with MIC field zeroed */
    uint8_t mic[20];
    hmac_sha1(w->kck, 16, ep, eapol_len, mic);
    memcpy(ep + 81, mic, 16);

    return w->tx_cb ? w->tx_cb(w->cb_ctx, frame, 14U + eapol_len) : -1;
}

static int wpa2_extract_and_install_gtk(wpa2_ctx_t *w, const uint8_t *plain, size_t plen)
{
    size_t pos = 0;
    while (pos + 2 <= plen) {
        uint8_t tag = plain[pos];
        if (tag == 0xdd) {
            uint8_t len = plain[pos + 1];
            if (pos + 2 + len > plen) break;
            const uint8_t *v = plain + pos + 2;
            /* GTK KDE: OUI 00:0f:ac, type 0x01, [keyid(2b)|tx(1b)], rsv, GTK... */
            if (len >= 6 && v[0] == 0x00 && v[1] == 0x0f && v[2] == 0xac && v[3] == 0x01) {
                uint8_t key_idx = v[4] & 0x03U;
                uint32_t gtk_len = (uint32_t)(len - 6);
                const uint8_t *gtk = v + 6;
                printf("WPA2: extracted GTK idx=%u len=%u\n", key_idx, gtk_len);
                if (w->set_key_cb) {
                    static const uint8_t bcast[6] = { 0xff,0xff,0xff,0xff,0xff,0xff };
                    w->set_key_cb(w->cb_ctx, 0, key_idx, bcast, gtk, gtk_len);
                }
                return 0;
            }
            pos += 2 + len;
        } else if (tag == 0x00) {
            break; /* padding */
        } else {
            uint8_t len = plain[pos + 1];
            if (pos + 2 + len > plen) break;
            pos += 2 + len;
        }
    }
    return -1;
}

int wpa2_rx_eapol(wpa2_ctx_t *w, const uint8_t *eth_frame, uint32_t len)
{
    if (!w || !eth_frame || len < 14 + 99) return 0;
    if (eth_frame[12] != 0x88 || eth_frame[13] != 0x8e) return 0;

    const uint8_t *ep = eth_frame + 14;
    if (ep[1] != 0x03) return 1; /* Only EAPOL-Key */
    uint16_t body_len = (uint16_t)((ep[2] << 8) | ep[3]);
    uint32_t eapol_len = 4U + body_len;
    if (14U + eapol_len > len || body_len < 95) return 1;

    uint8_t  desc_type = ep[4];
    uint16_t key_info  = (uint16_t)((ep[5] << 8) | ep[6]);
    uint16_t key_len   = (uint16_t)((ep[7] << 8) | ep[8]);
    const uint8_t *replay = ep + 9;
    const uint8_t *nonce  = ep + 17;
    uint16_t kdata_len = (uint16_t)((ep[97] << 8) | ep[98]);
    const uint8_t *kdata  = ep + 99;
    if (95U + kdata_len > body_len) return 1;

    uint16_t ver      = key_info & 0x0007U;
    int pairwise      = (key_info & 0x0008U) != 0;
    int install       = (key_info & 0x0040U) != 0;
    int ack           = (key_info & 0x0080U) != 0;
    int mic           = (key_info & 0x0100U) != 0;
    int secure        = (key_info & 0x0200U) != 0;
    int enc_kdata     = (key_info & 0x1000U) != 0;

    /* Update AP BSSID from Ethernet SA if needed */
    memcpy(w->aa, eth_frame + 6, 6);

    printf("WPA2: RX EAPOL-Key desc=%u ver=%u pw=%d inst=%d ack=%d mic=%d sec=%d enc=%d klen=%u kdlen=%u\n",
           desc_type, ver, pairwise, install, ack, mic, secure, enc_kdata, key_len, kdata_len);

    if (pairwise && ack && !mic) {
        /* ---- Message 1/4 ---- */
        memcpy(w->anonce, nonce, 32);
        for (int i = 0; i < 32; ++i) w->snonce[i] = (uint8_t)(rand() & 0xff);
        wpa2_derive_ptk(w);
        uint16_t m2_info = (uint16_t)(ver | 0x0008U /* pairwise */ | 0x0100U /* MIC */);
        printf("WPA2: sending M2/4 (rsn_ie_len=%u)...\n", w->rsn_ie_len);
        wpa2_send_eapol_key(w, m2_info, 0, replay, w->snonce, w->rsn_ie, w->rsn_ie_len);
        return 1;
    }

    if (pairwise && ack && mic && w->ptk_ready) {
        /* ---- Message 3/4 ---- */
        if (wpa2_verify_mic(w->kck, ep, eapol_len) != 0) {
            fprintf(stderr, "WPA2: M3/4 MIC verification FAILED (wrong password?)\n");
            return 1;
        }
        printf("WPA2: M3/4 MIC verified! Sending M4/4 and installing PTK+GTK...\n");
        uint16_t m4_info = (uint16_t)(ver | 0x0008U /* pairwise */ | 0x0100U /* MIC */ | 0x0200U /* Secure */);
        wpa2_send_eapol_key(w, m4_info, 0, replay, NULL, NULL, 0);

        /* Install PTK (pairwise key_idx=0, 16 bytes AES-CCMP) */
        if (install && w->set_key_cb) {
            w->set_key_cb(w->cb_ctx, 1, 0, w->aa, w->tk, 16);
        }
        /* Unwrap & install GTK from M3 Key Data */
        if (enc_kdata && kdata_len >= 16 && (kdata_len % 8) == 0) {
            uint8_t plain[256];
            size_t nblk = (kdata_len / 8) - 1;
            if (nblk * 8 <= sizeof(plain) && aes_key_unwrap(w->kek, kdata, nblk, plain) == 0) {
                wpa2_extract_and_install_gtk(w, plain, nblk * 8);
            } else {
                fprintf(stderr, "WPA2: M3 GTK unwrap failed\n");
            }
        }
        w->handshake_done = 1;
        printf("WPA2: 4-way handshake COMPLETE!\n");
        return 1;
    }

    if (!pairwise && ack && mic && secure && w->ptk_ready) {
        /* ---- Group Key Handshake M1/2 ---- */
        if (wpa2_verify_mic(w->kck, ep, eapol_len) != 0) {
            fprintf(stderr, "WPA2: Group M1 MIC failed\n");
            return 1;
        }
        if (enc_kdata && kdata_len >= 16 && (kdata_len % 8) == 0) {
            uint8_t plain[256];
            size_t nblk = (kdata_len / 8) - 1;
            if (nblk * 8 <= sizeof(plain) && aes_key_unwrap(w->kek, kdata, nblk, plain) == 0) {
                wpa2_extract_and_install_gtk(w, plain, nblk * 8);
            }
        }
        uint16_t g2_info = (uint16_t)(ver | 0x0100U /* MIC */ | 0x0200U /* Secure */);
        wpa2_send_eapol_key(w, g2_info, 0, replay, NULL, NULL, 0);
        printf("WPA2: Group key updated!\n");
        return 1;
    }

    return 1;
}
