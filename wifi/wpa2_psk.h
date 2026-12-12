#ifndef A1260_WPA2_PSK_H
#define A1260_WPA2_PSK_H

#include <stdint.h>
#include <stddef.h>

typedef int (*wpa2_tx_fn)(void *ctx, const uint8_t *eth_frame, uint32_t len);
typedef int (*wpa2_set_key_fn)(void *ctx, int pairwise, uint8_t key_idx,
                               const uint8_t *mac, const uint8_t *key, uint32_t key_len);

typedef struct {
    uint8_t  pmk[32];
    uint8_t  spa[6];      /* our STA MAC */
    uint8_t  aa[6];       /* AP BSSID */
    uint8_t  anonce[32];
    uint8_t  snonce[32];
    uint8_t  kck[16];
    uint8_t  kek[16];
    uint8_t  tk[16];
    uint8_t  rsn_ie[64];
    uint8_t  rsn_ie_len;
    int      ptk_ready;
    int      handshake_done;

    wpa2_tx_fn      tx_cb;
    wpa2_set_key_fn set_key_cb;
    void           *cb_ctx;
} wpa2_ctx_t;

void wpa2_init(wpa2_ctx_t *w,
               const char *ssid, size_t ssid_len,
               const char *passphrase,
               const uint8_t spa[6], const uint8_t aa[6],
               const uint8_t *rsn_ie, uint8_t rsn_ie_len,
               wpa2_tx_fn tx_cb, wpa2_set_key_fn set_key_cb, void *cb_ctx);

void wpa2_init_pmk(wpa2_ctx_t *w,
                   const uint8_t pmk[32],
                   const uint8_t spa[6], const uint8_t aa[6],
                   const uint8_t *rsn_ie, uint8_t rsn_ie_len,
                   wpa2_tx_fn tx_cb, wpa2_set_key_fn set_key_cb, void *cb_ctx);

/* Feed an incoming Ethernet frame with ethertype 0x888E (EAPOL). Returns 1 if handled. */
int wpa2_rx_eapol(wpa2_ctx_t *w, const uint8_t *eth_frame, uint32_t len);

#endif
