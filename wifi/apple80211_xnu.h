#ifndef A1260_APPLE80211_XNU_H
#define A1260_APPLE80211_XNU_H

#include "mt6580_wifi_bridge.h"
#include "wpa2_psk.h"
#include <stdint.h>

typedef struct _GLUE_INFO_T *P_GLUE_INFO_T;

typedef struct {
    a1260_wifi_bridge_t *bridge;
    P_GLUE_INFO_T        glue;
    volatile int        *stop_flag;

    /* Shared with mt6580_wifid RX/EAPOL/TX path */
    int                 *use_wpa2_ptr;
    wpa2_ctx_t          *wpa2_ptr;
    wpa2_tx_fn           wlan_tx_cb;
    wpa2_set_key_fn      wpa2_set_key_cb;
    void                *cb_ctx;
    uint64_t            *rx_frames_ptr;
    uint64_t            *tx_frames_ptr;
} apple80211_xnu_cfg_t;

/* Runs the Apple80211 ioctl + event server until *stop_flag becomes non-zero. */
int apple80211_xnu_run(const apple80211_xnu_cfg_t *cfg);

#endif
