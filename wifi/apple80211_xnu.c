/*
 * Native iOS 6.1.3 Apple80211 (EmbeddedAirPortLib-61) userspace driver backend
 * for MT6580 CONNSYS + AHB WLAN on A1260 XNU.
 *
 * Receives SIOCGA80211 / SIOCSA80211 ioctls bridged from kernel if_a1260en.c
 * via MT6580WiFiBridge UserClient, drives MT6580 Gen2 WLAN + WPA2-PSK, and
 * emits KEV_IEEE80211_CLASS (APPLE80211_M_*) kernel events back to stock Apple
 * /usr/sbin/wifid, configd / IPConfiguration, Settings.app, and SpringBoard.
 */

#include "apple80211_xnu.h"
#include "en0_net.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

/* From xnu_kal.c */
extern int     xnu_wlan_scan_sync_ssid(P_GLUE_INFO_T g, const char *ssid, uint32_t ssid_len, uint32_t timeout_ms);
extern int     xnu_scan_get_count(void);
extern int     xnu_scan_get_entry_full(int idx, uint8_t bssid[6], uint8_t ssid[32], uint8_t *ssid_len,
                                       uint8_t *ch, int32_t *rssi, uint16_t *cap, uint16_t *beacon_int,
                                       uint8_t *is_probe_resp, uint32_t *age_ms,
                                       uint8_t *raw_ies, uint16_t raw_ies_cap, uint16_t *raw_ies_len);
extern int     xnu_scan_find_target(const char *ssid, const uint8_t req_bssid[6],
                                    uint8_t bssid_out[6], uint8_t *ch_out,
                                    uint8_t *has_rsn_out, uint8_t *group_cipher_out, int32_t *rssi_out);
extern int     xnu_wlan_connect(P_GLUE_INFO_T g, const char *ssid, const uint8_t bssid[6],
                                uint8_t ch, int is_wpa2, uint8_t group_cipher);
extern int     xnu_wlan_disconnect(P_GLUE_INFO_T g);
extern void    xnu_wlan_get_mac(P_GLUE_INFO_T g, uint8_t mac_out[6]);
extern int     xnu_wlan_is_connected(P_GLUE_INFO_T g);
extern int32_t xnu_wlan_get_rssi(P_GLUE_INFO_T g);
extern uint32_t xnu_get_time_ms(void);

/* Apple80211 IOC numbers (verified against iOS 6.1.3 /usr/sbin/wifid) */
enum {
    A11_IOC_SSID               = 1,
    A11_IOC_AUTH_TYPE          = 2,
    A11_IOC_CIPHER_KEY         = 3,
    A11_IOC_CHANNEL            = 4,
    A11_IOC_POWERSAVE          = 5,
    A11_IOC_PROTMODE           = 6,
    A11_IOC_TXPOWER            = 7,
    A11_IOC_RATE               = 8,
    A11_IOC_BSSID              = 9,
    A11_IOC_SCAN_REQ           = 10,
    A11_IOC_SCAN_RESULT        = 11,
    A11_IOC_CARD_CAPABILITIES  = 12,
    A11_IOC_STATE              = 13,
    A11_IOC_PHY_MODE           = 14,
    A11_IOC_OP_MODE            = 15,
    A11_IOC_RSSI               = 16,
    A11_IOC_NOISE              = 17,
    A11_IOC_INT_MIT            = 18,
    A11_IOC_POWER              = 19,
    A11_IOC_ASSOCIATE          = 20,
    A11_IOC_ASSOCIATE_RESULT   = 21,
    A11_IOC_DISASSOCIATE       = 22,
    A11_IOC_STATUS_DEV_NAME    = 23,
    A11_IOC_SUPPORTED_CHANNELS = 27,
    A11_IOC_LOCALE             = 28,
    A11_IOC_DEAUTH             = 29,
    A11_IOC_FRAG_THRESHOLD     = 34,
    A11_IOC_RATE_SET           = 35,
    A11_IOC_SHORT_SLOT         = 36,
    A11_IOC_MULTICAST_RATE     = 37,
    A11_IOC_SHORT_RETRY_LIMIT  = 38,
    A11_IOC_LONG_RETRY_LIMIT   = 39,
    A11_IOC_DRIVER_VERSION     = 43,
    A11_IOC_HARDWARE_VERSION   = 44,
    A11_IOC_RSN_IE             = 46,
    A11_IOC_STATS              = 49,
    A11_IOC_AP_MODE            = 50,
    A11_IOC_COUNTRY_CODE       = 51,
    A11_IOC_LAST_RX_PKT_DATA   = 53,
    A11_IOC_RADIO_INFO         = 54,
    A11_IOC_GUARD_INTERVAL     = 55,
    A11_IOC_MIMO_POWERSAVE     = 56,
    A11_IOC_MCS                = 57,
    A11_IOC_WOW_PARAMETERS     = 69,
    A11_IOC_WOW_ENABLED        = 70,
    A11_IOC_CURRENT_NETWORK    = 0x67,
    A11_IOC_RSSI_BOUNDS        = 0x6a,
};

/* Apple80211 KEV_IEEE80211_CLASS event codes (verified from wifid FUN_000101b8) */
enum {
    A11_M_POWER_CHANGED        = 1,
    A11_M_BSSID_CHANGED        = 3,
    A11_M_LINK_CHANGED         = 4,
    A11_M_MODE_CHANGED         = 8,
    A11_M_ASSOC_DONE           = 9,
    A11_M_SCAN_DONE            = 10,
    A11_M_RSSI_CHANGED         = 0x25,
    A11_M_DRIVER_AVAILABLE     = 0x34,
};

/* Apple80211 states */
enum {
    A11_S_INIT  = 0,
    A11_S_SCAN  = 2,
    A11_S_AUTH  = 3,
    A11_S_RUN   = 4,
};

/* Apple80211 associate results (verified from wifid FUN_00053bf8) */
enum {
    A11_RES_IN_PROGRESS = 0,
    A11_RES_SUCCESS     = 1,
    A11_RES_AUTH_FAIL   = 6,
    A11_RES_TIMEOUT     = 9,
};

#define MAX_SNAP_AP 64

typedef struct {
    uint8_t  bssid[6];
    uint8_t  ssid[32];
    uint8_t  ssid_len;
    uint8_t  channel;
    int32_t  rssi;
    uint16_t cap;
    uint16_t beacon_int;
    uint8_t  is_probe_resp;
    uint32_t age_ms;
    uint8_t  raw_ies[1024];
    uint16_t raw_ies_len;
} snap_ap_t;

typedef struct {
    char     ssid[33];
    uint32_t ssid_len;
    uint8_t  bssid[6];
    uint16_t auth_lower;
    uint16_t auth_upper;
    uint8_t  pmk[32];
    int      has_pmk;
    uint8_t  rsn_ie[64];
    uint8_t  rsn_ie_len;
} assoc_req_t;

typedef struct {
    apple80211_xnu_cfg_t cfg;
    pthread_mutex_t      lock;
    pthread_cond_t       work_cond;

    uint8_t  sta_mac[6];
    int      power_on;
    int      powersave;
    int      connected;
    int      associating;
    int      assoc_result;

    char     cur_ssid[33];
    uint32_t cur_ssid_len;
    uint8_t  cur_bssid[6];
    uint8_t  cur_channel;
    uint32_t cur_auth_lower;
    uint32_t cur_auth_upper;
    int32_t  cur_rssi;

    /* Scan snapshot & async worker state */
    int       scanning;
    int       scan_req_pending;
    char      scan_req_ssid[33];
    uint32_t  scan_req_ssid_len;
    snap_ap_t snap[MAX_SNAP_AP];
    int       snap_count;
    int       snap_cursor;
    uint32_t  last_scan_ms;

    /* Async associate worker state */
    int         assoc_req_pending;
    assoc_req_t pending_assoc;

    /* Track logged unsupported IOC types so log stays clean */
    uint8_t  logged_unhandled[256];
} a11_state_t;

static void post_link_changed(a11_state_t *s, int is_link_down, int32_t rssi)
{
    int32_t payload[5];
    payload[0] = is_link_down ? 1 : 0; /* LINK_CHANGED_IS_LINKDOWN */
    payload[1] = rssi;                 /* LINK_CHANGED_RSSI */
    payload[2] = 0;                    /* LINKDOWN_IS_INVOL */
    payload[3] = 0;                    /* LINKDOWN_REASON_CODE */
    payload[4] = 0;                    /* LINKDOWN_SUBREASON_CODE */
    wifi_bridge_a80211_event(s->cfg.bridge, A11_M_LINK_CHANGED, payload, sizeof(payload));
}

static void refresh_scan_snapshot(a11_state_t *s)
{
    int n = xnu_scan_get_count();
    if (n > MAX_SNAP_AP) n = MAX_SNAP_AP;
    pthread_mutex_lock(&s->lock);
    s->snap_count = 0;
    for (int i = 0; i < n; ++i) {
        snap_ap_t *dst = &s->snap[s->snap_count];
        memset(dst, 0, sizeof(*dst));
        if (xnu_scan_get_entry_full(i, dst->bssid, dst->ssid, &dst->ssid_len,
                                    &dst->channel, &dst->rssi, &dst->cap, &dst->beacon_int,
                                    &dst->is_probe_resp, &dst->age_ms,
                                    dst->raw_ies, sizeof(dst->raw_ies), &dst->raw_ies_len) == 0) {
            s->snap_count++;
        }
    }
    s->snap_cursor = 0;
    s->last_scan_ms = xnu_get_time_ms();
    pthread_mutex_unlock(&s->lock);
}

static void do_disconnect_locked(a11_state_t *s, int post_event)
{
    int was_conn = s->connected;
    s->connected = 0;
    s->associating = 0;
    s->cur_ssid[0] = '\0';
    s->cur_ssid_len = 0;
    memset(s->cur_bssid, 0, 6);
    if (s->cfg.use_wpa2_ptr) *s->cfg.use_wpa2_ptr = 0;
    pthread_mutex_unlock(&s->lock);

    xnu_wlan_disconnect(s->cfg.glue);
    wifi_bridge_en0_set_link(s->cfg.bridge, 0);
    if (post_event && was_conn) {
        post_link_changed(s, 1, -95);
    }

    pthread_mutex_lock(&s->lock);
}

static void *a11_worker_thread(void *arg)
{
    a11_state_t *s = (a11_state_t *)arg;
    while (!*(s->cfg.stop_flag)) {
        int do_scan = 0, do_assoc = 0;
        char scan_ssid[33] = {0};
        uint32_t scan_ssid_len = 0;
        assoc_req_t areq;
        memset(&areq, 0, sizeof(areq));

        pthread_mutex_lock(&s->lock);
        while (!*(s->cfg.stop_flag) && !s->scan_req_pending && !s->assoc_req_pending) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            struct timespec ts = { tv.tv_sec + 1, tv.tv_usec * 1000L };
            pthread_cond_timedwait(&s->work_cond, &s->lock, &ts);
        }
        if (s->assoc_req_pending) {
            do_assoc = 1;
            areq = s->pending_assoc;
            s->assoc_req_pending = 0;
            s->associating = 1;
            s->assoc_result = A11_RES_IN_PROGRESS;
        } else if (s->scan_req_pending) {
            do_scan = 1;
            memcpy(scan_ssid, s->scan_req_ssid, sizeof(scan_ssid));
            scan_ssid_len = s->scan_req_ssid_len;
            s->scan_req_pending = 0;
            s->scanning = 1;
        }
        pthread_mutex_unlock(&s->lock);

        if (*(s->cfg.stop_flag)) break;

        if (do_scan) {
            printf("A80211: executing scan (ssid_len=%u)...\n", scan_ssid_len);
            xnu_wlan_scan_sync_ssid(s->cfg.glue, scan_ssid_len ? scan_ssid : NULL, scan_ssid_len, 6000);
            refresh_scan_snapshot(s);
            pthread_mutex_lock(&s->lock);
            s->scanning = 0;
            int cnt = s->snap_count;
            pthread_mutex_unlock(&s->lock);
            printf("A80211: scan done -> %d AP(s), posting SCAN_DONE\n", cnt);
            wifi_bridge_a80211_event(s->cfg.bridge, A11_M_SCAN_DONE, NULL, 0);
        }

        if (do_assoc) {
            printf("A80211: associating ssid=\"%s\" auth_l=%u auth_u=0x%x has_pmk=%d\n",
                   areq.ssid, (unsigned)areq.auth_lower, (unsigned)areq.auth_upper, areq.has_pmk);

            /* Disconnect cleanly if already connected */
            pthread_mutex_lock(&s->lock);
            if (s->connected) {
                do_disconnect_locked(s, 1);
            }
            pthread_mutex_unlock(&s->lock);

            uint8_t target_bssid[6] = {0};
            uint8_t target_ch = 0, has_rsn = 0, grp_cipher = 4;
            int32_t ap_rssi = -55;

            if (xnu_scan_find_target(areq.ssid, areq.bssid, target_bssid, &target_ch,
                                     &has_rsn, &grp_cipher, &ap_rssi) != 0) {
                printf("A80211: \"%s\" not in scan cache, doing directed scan...\n", areq.ssid);
                xnu_wlan_scan_sync_ssid(s->cfg.glue, areq.ssid, areq.ssid_len, 5000);
                refresh_scan_snapshot(s);
                if (xnu_scan_find_target(areq.ssid, areq.bssid, target_bssid, &target_ch,
                                         &has_rsn, &grp_cipher, &ap_rssi) != 0) {
                    printf("A80211: AP \"%s\" not found!\n", areq.ssid);
                    pthread_mutex_lock(&s->lock);
                    s->associating = 0;
                    s->assoc_result = A11_RES_TIMEOUT;
                    pthread_mutex_unlock(&s->lock);
                    wifi_bridge_a80211_event(s->cfg.bridge, A11_M_ASSOC_DONE, NULL, 0);
                    continue;
                }
            }

            int is_wpa2 = ((areq.auth_upper & (2U | 8U | 0x10U)) != 0 || areq.has_pmk) ? 1 : 0;
            if (is_wpa2 && areq.has_pmk && s->cfg.wpa2_ptr) {
                wpa2_init_pmk(s->cfg.wpa2_ptr, areq.pmk, s->sta_mac, target_bssid,
                              areq.rsn_ie_len ? areq.rsn_ie : NULL, areq.rsn_ie_len,
                              s->cfg.wlan_tx_cb, s->cfg.wpa2_set_key_cb, s->cfg.cb_ctx);
                if (s->cfg.use_wpa2_ptr) *s->cfg.use_wpa2_ptr = 1;
            } else {
                if (s->cfg.use_wpa2_ptr) *s->cfg.use_wpa2_ptr = 0;
            }

            printf("A80211: xnu_wlan_connect \"%s\" %02x:%02x:%02x:%02x:%02x:%02x ch=%u wpa2=%d grp=%u\n",
                   areq.ssid, target_bssid[0], target_bssid[1], target_bssid[2],
                   target_bssid[3], target_bssid[4], target_bssid[5],
                   target_ch, is_wpa2, grp_cipher);

            int ok = 0;
            int assoc_80211 = 0;
            if (xnu_wlan_connect(s->cfg.glue, areq.ssid, target_bssid, target_ch, is_wpa2, grp_cipher) == 0) {
                for (int w = 0; w < 100 && !*(s->cfg.stop_flag); ++w) {
                    if (xnu_wlan_is_connected(s->cfg.glue)) {
                        assoc_80211 = 1;
                        if (!is_wpa2 || (s->cfg.wpa2_ptr && s->cfg.wpa2_ptr->handshake_done)) {
                            ok = 1;
                            break;
                        }
                    }
                    usleep(100000);
                }
            }

            if (ok) {
                int32_t live_rssi = xnu_wlan_get_rssi(s->cfg.glue);
                if (live_rssi <= -95) live_rssi = ap_rssi;

                pthread_mutex_lock(&s->lock);
                memcpy(s->cur_ssid, areq.ssid, sizeof(s->cur_ssid));
                s->cur_ssid_len = areq.ssid_len;
                memcpy(s->cur_bssid, target_bssid, 6);
                s->cur_channel = target_ch;
                s->cur_auth_lower = areq.auth_lower ? areq.auth_lower : 1;
                s->cur_auth_upper = areq.auth_upper;
                s->cur_rssi = live_rssi;
                s->connected = 1;
                s->associating = 0;
                s->assoc_result = A11_RES_SUCCESS;
                pthread_mutex_unlock(&s->lock);

                wifi_bridge_en0_set_link(s->cfg.bridge, 1);
                en0_set_up("en0", 1);

                printf("A80211: CONNECTED \"%s\" (rssi=%d dBm) -> posting ASSOC_DONE + BSSID + LINK_UP!\n",
                       areq.ssid, (int)live_rssi);
                wifi_bridge_a80211_event(s->cfg.bridge, A11_M_ASSOC_DONE, NULL, 0);
                wifi_bridge_a80211_event(s->cfg.bridge, A11_M_BSSID_CHANGED, NULL, 0);
                post_link_changed(s, 0, live_rssi);
            } else {
                printf("A80211: association FAILED for \"%s\" (assoc80211=%d wpa2=%d)\n",
                       areq.ssid, assoc_80211, is_wpa2);
                xnu_wlan_disconnect(s->cfg.glue);
                if (s->cfg.use_wpa2_ptr) *s->cfg.use_wpa2_ptr = 0;
                pthread_mutex_lock(&s->lock);
                s->connected = 0;
                s->associating = 0;
                s->assoc_result = (assoc_80211 && is_wpa2) ? A11_RES_AUTH_FAIL : A11_RES_TIMEOUT;
                pthread_mutex_unlock(&s->lock);
                wifi_bridge_a80211_event(s->cfg.bridge, A11_M_ASSOC_DONE, NULL, 0);
            }
        }
    }
    return NULL;
}

/* Periodic link health & RSSI monitor */
static void *a11_monitor_thread(void *arg)
{
    a11_state_t *s = (a11_state_t *)arg;
    int ticks = 0;
    while (!*(s->cfg.stop_flag)) {
        usleep(500000);
        if (*(s->cfg.stop_flag)) break;
        pthread_mutex_lock(&s->lock);
        int is_conn = s->connected;
        int is_assoc = s->associating;
        pthread_mutex_unlock(&s->lock);

        if (is_conn && !is_assoc) {
            if (!xnu_wlan_is_connected(s->cfg.glue)) {
                printf("A80211: firmware reported link drop!\n");
                pthread_mutex_lock(&s->lock);
                do_disconnect_locked(s, 1);
                pthread_mutex_unlock(&s->lock);
            } else if ((++ticks % 10) == 0) {
                int32_t rssi = xnu_wlan_get_rssi(s->cfg.glue);
                pthread_mutex_lock(&s->lock);
                int32_t prev = s->cur_rssi;
                s->cur_rssi = rssi;
                pthread_mutex_unlock(&s->lock);
                if (abs(rssi - prev) >= 6) {
                    wifi_bridge_a80211_event(s->cfg.bridge, A11_M_RSSI_CHANGED, &rssi, sizeof(rssi));
                }
            }
        }
    }
    return NULL;
}

static void handle_ioctl(a11_state_t *s, const a1260_a80211_msg_hdr_t *req,
                         const uint8_t *in_data, uint32_t in_len)
{
    uint8_t rep_buf[sizeof(a1260_a80211_msg_hdr_t) + A1260_A80211_MAX_DATA];
    a1260_a80211_msg_hdr_t *rep = (a1260_a80211_msg_hdr_t *)rep_buf;
    uint8_t *out = rep_buf + sizeof(*rep);
    uint32_t out_len = 0;

    memset(rep, 0, sizeof(*rep));
    rep->seq      = req->seq;
    rep->is_set   = req->is_set;
    rep->req_type = req->req_type;
    rep->req_val  = req->req_val;
    rep->req_len  = req->req_len;
    rep->err      = 0;

    if (!req->is_set) {
        /* ---- SIOCGA80211 (GET) ---- */
        switch (req->req_type) {
        case A11_IOC_SSID:
            pthread_mutex_lock(&s->lock);
            if (!s->connected || s->cur_ssid_len == 0) {
                rep->req_len = 0;
                out_len = 0;
            } else {
                uint32_t n = s->cur_ssid_len;
                if (n > req->req_len) n = req->req_len;
                memcpy(out, s->cur_ssid, n);
                rep->req_len = n;
                out_len = n;
            }
            pthread_mutex_unlock(&s->lock);
            break;

        case A11_IOC_AUTH_TYPE: {
            uint32_t v[3] = { 1, 1, 0 };
            pthread_mutex_lock(&s->lock);
            v[1] = s->cur_auth_lower ? s->cur_auth_lower : 1;
            v[2] = s->cur_auth_upper;
            pthread_mutex_unlock(&s->lock);
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_CHANNEL: {
            uint32_t v[4] = { 1, 1, 6, 0x0a };
            pthread_mutex_lock(&s->lock);
            v[2] = s->cur_channel ? s->cur_channel : 6;
            pthread_mutex_unlock(&s->lock);
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_POWERSAVE:
            rep->req_val = s->powersave;
            break;

        case A11_IOC_PROTMODE: {
            uint32_t v[3] = { 1, 0, 0 };
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_TXPOWER: {
            uint32_t v[3] = { 1, 100, 1 }; /* 100% / unit=1 (percent) */
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_RATE:
            pthread_mutex_lock(&s->lock);
            rep->req_val = s->connected ? 72 : 0; /* Mbps */
            pthread_mutex_unlock(&s->lock);
            break;

        case A11_IOC_BSSID:
            pthread_mutex_lock(&s->lock);
            if (!s->connected) {
                rep->err = ENOTCONN;
            } else {
                memcpy(out, s->cur_bssid, 6);
                out_len = 6;
                rep->req_len = 6;
            }
            pthread_mutex_unlock(&s->lock);
            break;

        case A11_IOC_SCAN_RESULT:
            pthread_mutex_lock(&s->lock);
            if (s->scanning) {
                rep->err = EBUSY;
                printf("A80211: SCAN_RESULT -> EBUSY (scanning)\n");
            } else if (s->snap_cursor >= s->snap_count) {
                rep->err = EIO; /* EOF sentinel expected by EmbeddedAirPortLib-61 */
                printf("A80211: SCAN_RESULT -> EIO (done, sent %d)\n", s->snap_cursor);
            } else {
                snap_ap_t *e = &s->snap[s->snap_cursor++];
                memset(out, 0, 0x8c);
                uint32_t ver = 1;
                uint32_t ch = e->channel ? e->channel : 6;
                uint32_t ch_flags = 0x0a; /* 2GHz | 20MHz */
                int16_t  noise = -95;
                int16_t  rssi  = (int16_t)e->rssi;
                uint16_t bi    = e->beacon_int ? e->beacon_int : 100;
                uint16_t cap   = e->cap;
                static const uint32_t rates[12] = { 1, 2, 5, 11, 6, 9, 12, 18, 24, 36, 48, 54 };
                uint16_t ie_flags = e->is_probe_resp ? 1 : 0;
                uint16_t ie_len = 0; /* TEST: strip extra IEs first, only copy RSN/WPA if present */
                /* Copy only RSN (48) and WPA (221 OUI 00:50:f2:01) IEs */
                uint32_t pos = 0;
                while (pos + 2 <= e->raw_ies_len) {
                    uint8_t id = e->raw_ies[pos];
                    uint8_t el = e->raw_ies[pos + 1];
                    if (pos + 2 + el > e->raw_ies_len) break;
                    int keep = (id == 7) || (id == 45) || (id == 48) || (id == 61) ||
                               (id == 221 && el >= 4 &&
                                e->raw_ies[pos + 2] == 0x00 && e->raw_ies[pos + 3] == 0x50 &&
                                e->raw_ies[pos + 4] == 0xf2 && e->raw_ies[pos + 5] == 0x01);
                    if (keep && (uint32_t)ie_len + 2U + el <= 1024U) {
                        memcpy(out + 0x8c + ie_len, e->raw_ies + pos, 2U + el);
                        ie_len += (uint16_t)(2U + el);
                    }
                    pos += 2U + el;
                }

                memcpy(out + 0x00, &ver, 4);
                memcpy(out + 0x04, &ver, 4);
                memcpy(out + 0x08, &ch, 4);
                memcpy(out + 0x0c, &ch_flags, 4);
                memcpy(out + 0x10, &noise, 2);
                memcpy(out + 0x12, &rssi, 2);
                memcpy(out + 0x14, &bi, 2);
                memcpy(out + 0x16, &cap, 2);
                memcpy(out + 0x18, e->bssid, 6);
                out[0x1e] = 12;
                memcpy(out + 0x20, rates, sizeof(rates));
                out[0x5c] = e->ssid_len;
                memcpy(out + 0x5d, e->ssid, e->ssid_len <= 32 ? e->ssid_len : 32);
                memcpy(out + 0x80, &e->age_ms, 4);
                memcpy(out + 0x84, &ie_flags, 2);
                memcpy(out + 0x86, &ie_len, 2);
                out_len = 0x8cU + ie_len;
                rep->req_len = 0x8cU;
                if (s->snap_cursor <= 3) {
                    uint16_t in_cap = 0; uint32_t in_ptr = 0;
                    if (in_len >= 0x8c) { memcpy(&in_cap, in_data + 0x86, 2); memcpy(&in_ptr, in_data + 0x88, 4); }
                    printf("A80211: SCAN_RESULT[%d/%d] ssid=\"%.*s\" ch=%u rssi=%d cap=0x%04x ie=%u (in_len=%u in_cap=%u in_ptr=0x%08x)\n",
                           s->snap_cursor, s->snap_count, (int)e->ssid_len, (const char *)e->ssid,
                           (unsigned)ch, (int)rssi, (unsigned)cap, (unsigned)ie_len,
                           (unsigned)in_len, (unsigned)in_cap, (unsigned)in_ptr);
                }
            }
            pthread_mutex_unlock(&s->lock);
            break;

        case A11_IOC_CARD_CAPABILITIES: {
            uint8_t caps[0x88];
            memset(caps, 0, sizeof(caps));
            /* Bit 0=WEP, Bit 1=TKIP, Bit 3=AES_CCM; Bit 13=WPA1, Bit 14=WPA2 */
            caps[0] = 0x0b;
            caps[1] = 0x60;
            uint32_t n = req->req_len;
            if (n == 0 || n > sizeof(caps)) n = sizeof(caps);
            memcpy(out, caps, n);
            out_len = n;
            rep->req_len = n;
            break;
        }

        case A11_IOC_STATE:
            pthread_mutex_lock(&s->lock);
            if (s->connected)        rep->req_val = A11_S_RUN;
            else if (s->associating) rep->req_val = A11_S_AUTH;
            else if (s->scanning)    rep->req_val = A11_S_SCAN;
            else                     rep->req_val = A11_S_INIT;
            pthread_mutex_unlock(&s->lock);
            break;

        case A11_IOC_PHY_MODE: {
            uint32_t v[3] = { 1, 0x1c, 0x10 }; /* supported=B|G|N, active=N */
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_OP_MODE:
            rep->req_val = 1; /* APPLE80211_M_STA */
            break;

        case A11_IOC_RSSI:
        case A11_IOC_NOISE: {
            int32_t val = (req->req_type == A11_IOC_NOISE) ? -95 : s->cur_rssi;
            uint32_t v[13];
            memset(v, 0, sizeof(v));
            v[0] = 1; /* version */
            v[1] = 1; /* num_radios = 1 */
            v[2] = 0; /* unit = dBm */
            v[3] = (uint32_t)val; /* rssi[0] */
            v[7] = (uint32_t)val; /* rssi_agr */
            memcpy(out, v, 0x34);
            out_len = 0x34;
            rep->req_len = 0x34;
            break;
        }

        case A11_IOC_INT_MIT:
            rep->req_val = 0;
            break;

        case A11_IOC_POWER: {
            uint32_t v[6] = { 1, 1, 0, 0, 0, 0 };
            pthread_mutex_lock(&s->lock);
            v[2] = s->power_on ? 1U : 0U;
            pthread_mutex_unlock(&s->lock);
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_ASSOCIATE_RESULT:
            pthread_mutex_lock(&s->lock);
            rep->req_val = s->assoc_result;
            pthread_mutex_unlock(&s->lock);
            break;

        case A11_IOC_SUPPORTED_CHANNELS: {
            memset(out, 0, 0x608);
            uint32_t ver = 1, cnt = 13;
            memcpy(out + 0, &ver, 4);
            memcpy(out + 4, &cnt, 4);
            for (uint32_t i = 0; i < cnt; ++i) {
                uint32_t ch = i + 1;
                uint32_t flags = 0x0a; /* 2GHz | 20MHz */
                uint32_t off = 8U + i * 12U;
                memcpy(out + off + 0, &ver, 4);
                memcpy(out + off + 4, &ch, 4);
                memcpy(out + off + 8, &flags, 4);
            }
            out_len = 0x608;
            rep->req_len = 0x608;
            break;
        }

        case A11_IOC_LOCALE:
            rep->req_val = 0; /* UNKNOWN / WORLD */
            break;

        case A11_IOC_DRIVER_VERSION: {
            const char *ver = "MT6580-XNU-1.0";
            size_t l = strlen(ver) + 1;
            memcpy(out, ver, l);
            out_len = (uint32_t)l;
            rep->req_len = (uint32_t)l;
            break;
        }

        case A11_IOC_HARDWARE_VERSION: {
            const char *hw = "MediaTek MT6580 CONNSYS";
            size_t l = strlen(hw) + 1;
            memcpy(out, hw, l);
            out_len = (uint32_t)l;
            rep->req_len = (uint32_t)l;
            break;
        }

        case A11_IOC_STATS: {
            uint32_t v[5] = {
                1,
                s->cfg.tx_frames_ptr ? (uint32_t)(*s->cfg.tx_frames_ptr) : 0,
                0,
                s->cfg.rx_frames_ptr ? (uint32_t)(*s->cfg.rx_frames_ptr) : 0,
                0
            };
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_AP_MODE:
            rep->req_val = 2; /* INFRA */
            break;

        case A11_IOC_COUNTRY_CODE:
            out[0] = 'C'; out[1] = 'N'; out[2] = '\0';
            out_len = 3;
            rep->req_len = 3;
            break;

        case A11_IOC_MCS:
            rep->req_val = 7;
            break;

        case A11_IOC_GUARD_INTERVAL:
            rep->req_val = 0;
            break;

        case A11_IOC_WOW_ENABLED:
            rep->req_val = 0;
            break;

        case A11_IOC_RSSI_BOUNDS: {
            int32_t v[4] = { 1, -100, -20, -90 }; /* ver, rssi_min, rssi_max, rssi_threshold (dBm) */
            memcpy(out, v, sizeof(v));
            out_len = sizeof(v);
            rep->req_len = sizeof(v);
            break;
        }

        case A11_IOC_CURRENT_NETWORK:
            pthread_mutex_lock(&s->lock);
            if (!s->connected || s->cur_ssid_len == 0) {
                rep->err = ENOTCONN;
            } else {
                memset(out, 0, 0x8c);
                uint32_t ver = 1;
                uint32_t ch = s->cur_channel ? s->cur_channel : 6;
                uint32_t ch_flags = 0x0a;
                int16_t  noise = -95;
                int16_t  rssi  = (int16_t)(s->cur_rssi ? s->cur_rssi : -55);
                uint16_t bi    = 100;
                uint16_t cap   = (s->cur_auth_upper != 0) ? 0x0411 : 0x0401;
                static const uint32_t rates[12] = { 1, 2, 5, 11, 6, 9, 12, 18, 24, 36, 48, 54 };
                uint16_t ie_flags = 0, ie_len = 0;
                memcpy(out + 0x00, &ver, 4);
                memcpy(out + 0x04, &ver, 4);
                memcpy(out + 0x08, &ch, 4);
                memcpy(out + 0x0c, &ch_flags, 4);
                memcpy(out + 0x10, &noise, 2);
                memcpy(out + 0x12, &rssi, 2);
                memcpy(out + 0x14, &bi, 2);
                memcpy(out + 0x16, &cap, 2);
                memcpy(out + 0x18, s->cur_bssid, 6);
                out[0x1e] = 12;
                memcpy(out + 0x20, rates, sizeof(rates));
                out[0x5c] = (uint8_t)s->cur_ssid_len;
                memcpy(out + 0x5d, s->cur_ssid, s->cur_ssid_len <= 32 ? s->cur_ssid_len : 32);
                memcpy(out + 0x84, &ie_flags, 2);
                memcpy(out + 0x86, &ie_len, 2);
                /* Preserve caller's asr_ie_data pointer (offset 0x88) */
                if (in_len >= 0x8c) memcpy(out + 0x88, in_data + 0x88, 4);
                out_len = 0x8c;
                rep->req_len = 0x8c;
            }
            pthread_mutex_unlock(&s->lock);
            break;

        default:
            if (req->req_type >= 0 && req->req_type < 256 && !s->logged_unhandled[req->req_type]) {
                s->logged_unhandled[req->req_type] = 1;
                printf("A80211: unhandled GET type=%d (0x%x) len=%u -> EOPNOTSUPP\n",
                       req->req_type, (unsigned)req->req_type, req->req_len);
            }
            rep->err = EOPNOTSUPP;
            break;
        }
    } else {
        /* ---- SIOCSA80211 (SET) ---- */
        switch (req->req_type) {
        case A11_IOC_POWERSAVE:
            s->powersave = req->req_val;
            break;

        case A11_IOC_POWER: {
            int new_pwr = 1;
            if (in_len >= 12) {
                uint32_t ps = 0;
                memcpy(&ps, in_data + 8, 4);
                new_pwr = ps ? 1 : 0;
            }
            pthread_mutex_lock(&s->lock);
            int changed = (s->power_on != new_pwr);
            s->power_on = new_pwr;
            if (!new_pwr && s->connected) {
                do_disconnect_locked(s, 1);
            }
            pthread_mutex_unlock(&s->lock);
            printf("A80211: SET POWER -> %d (changed=%d)\n", new_pwr, changed);
            wifi_bridge_a80211_event(s->cfg.bridge, A11_M_POWER_CHANGED, NULL, 0);
            break;
        }

        case A11_IOC_SCAN_REQ: {
            uint32_t scan_type = 1;
            uint32_t ssid_len = 0;
            char req_ssid[33] = {0};
            if (in_len >= 0x38) {
                memcpy(&ssid_len, in_data + 0x10, 4);
                if (ssid_len > 32) ssid_len = 32;
                if (ssid_len > 0) memcpy(req_ssid, in_data + 0x14, ssid_len);
                memcpy(&scan_type, in_data + 0x34, 4);
            }
            int32_t rssi_thresh = -999;
            if (in_len >= 0x650) {
                memcpy(&rssi_thresh, in_data + 0x64c, 4);
            }
            printf("A80211: SCAN_REQ type=%u ssid_len=%u rssi_thresh=%d\n",
                   (unsigned)scan_type, (unsigned)ssid_len, (int)rssi_thresh);
            pthread_mutex_lock(&s->lock);
            if (!s->power_on) {
                pthread_mutex_unlock(&s->lock);
                rep->err = EIO;
                break;
            }
            uint32_t now = xnu_get_time_ms();
            if (scan_type == 3 && s->snap_count > 0 && (now - s->last_scan_ms) < 15000U) {
                s->snap_cursor = 0;
                pthread_mutex_unlock(&s->lock);
                wifi_bridge_a80211_event(s->cfg.bridge, A11_M_SCAN_DONE, NULL, 0);
                break;
            }
            if (!s->scanning && !s->scan_req_pending) {
                memcpy(s->scan_req_ssid, req_ssid, sizeof(req_ssid));
                s->scan_req_ssid_len = ssid_len;
                s->scan_req_pending = 1;
                pthread_cond_signal(&s->work_cond);
            }
            pthread_mutex_unlock(&s->lock);
            break;
        }

        case A11_IOC_ASSOCIATE: {
            if (in_len < 0x9c) {
                rep->err = EINVAL;
                break;
            }
            assoc_req_t areq;
            memset(&areq, 0, sizeof(areq));
            memcpy(&areq.auth_lower, in_data + 0x06, 2);
            memcpy(&areq.auth_upper, in_data + 0x08, 2);
            memcpy(&areq.ssid_len,   in_data + 0x0c, 4);
            if (areq.ssid_len > 32) areq.ssid_len = 32;
            memcpy(areq.ssid, in_data + 0x10, areq.ssid_len);
            areq.ssid[areq.ssid_len] = '\0';
            memcpy(areq.bssid, in_data + 0x30, 6);

            uint32_t key_len = 0, cipher_type = 0;
            memcpy(&key_len,     in_data + 0x3c, 4);
            memcpy(&cipher_type, in_data + 0x40, 4);
            if (cipher_type == 6 && key_len == 32) {
                memcpy(areq.pmk, in_data + 0x48, 32);
                areq.has_pmk = 1;
            }
            if (in_len >= 0xa0) {
                uint16_t rsn_len = 0;
                memcpy(&rsn_len, in_data + 0x9c, 2);
                if (rsn_len > 0 && rsn_len <= sizeof(areq.rsn_ie) && (0x9eU + rsn_len) <= in_len) {
                    memcpy(areq.rsn_ie, in_data + 0x9e, rsn_len);
                    areq.rsn_ie_len = (uint8_t)rsn_len;
                }
            }

            pthread_mutex_lock(&s->lock);
            if (!s->power_on) {
                pthread_mutex_unlock(&s->lock);
                rep->err = EIO;
                break;
            }
            s->pending_assoc = areq;
            s->assoc_req_pending = 1;
            s->assoc_result = A11_RES_IN_PROGRESS;
            pthread_cond_signal(&s->work_cond);
            pthread_mutex_unlock(&s->lock);
            break;
        }

        case A11_IOC_DISASSOCIATE:
            printf("A80211: SET DISASSOCIATE\n");
            pthread_mutex_lock(&s->lock);
            do_disconnect_locked(s, 1);
            pthread_mutex_unlock(&s->lock);
            break;

        case A11_IOC_CIPHER_KEY:
        case A11_IOC_AUTH_TYPE:
        case A11_IOC_CHANNEL:
        case A11_IOC_PROTMODE:
        case A11_IOC_TXPOWER:
        case A11_IOC_INT_MIT:
        case A11_IOC_DEAUTH:
        case A11_IOC_WOW_ENABLED:
            /* Accept harmless config setters cleanly */
            break;

        default:
            if (req->req_type >= 0 && req->req_type < 256 && !s->logged_unhandled[req->req_type]) {
                s->logged_unhandled[req->req_type] = 1;
                printf("A80211: unhandled SET type=%d (0x%x) val=%d len=%u -> EOPNOTSUPP\n",
                       req->req_type, (unsigned)req->req_type, req->req_val, req->req_len);
            }
            rep->err = EOPNOTSUPP;
            break;
        }
    }

    wifi_bridge_a80211_reply(s->cfg.bridge, rep_buf, sizeof(*rep) + out_len);
}

int apple80211_xnu_run(const apple80211_xnu_cfg_t *cfg)
{
    a11_state_t *s = (a11_state_t *)calloc(1, sizeof(*s));
    if (!s) return -1;
    s->cfg = *cfg;
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->work_cond, NULL);
    xnu_wlan_get_mac(s->cfg.glue, s->sta_mac);
    s->power_on = 1;
    s->cur_rssi = -60;
    s->cur_channel = 6;
    s->cur_auth_lower = 1;
    s->assoc_result = A11_RES_SUCCESS;

    /* Snapshot initial scan results */
    refresh_scan_snapshot(s);

    pthread_t worker_tid = 0, mon_tid = 0;
    pthread_create(&worker_tid, NULL, a11_worker_thread, s);
    pthread_create(&mon_tid, NULL, a11_monitor_thread, s);

    /* Prime the kernel dequeue once so a1260_a80211_daemon_up = 1 BEFORE publishing IO80211Interface! */
    uint8_t msg_buf[sizeof(a1260_a80211_msg_hdr_t) + A1260_A80211_MAX_DATA];
    uint32_t got = 0;
    wifi_bridge_a80211_dequeue(s->cfg.bridge, msg_buf, sizeof(msg_buf), 1, &got);

    /* Publish IO80211Controller -> IO80211Interface (en0) and notify wifid! */
    if (wifi_bridge_a80211_publish(s->cfg.bridge) == 0) {
        printf("A80211: published IO80211Interface (en0) to iOS wifid & configd!\n");
    } else {
        fprintf(stderr, "A80211: WARNING: publish IO80211Interface failed!\n");
    }
    uint32_t avail = 1;
    wifi_bridge_a80211_event(s->cfg.bridge, A11_M_DRIVER_AVAILABLE, &avail, sizeof(avail));
    wifi_bridge_a80211_event(s->cfg.bridge, A11_M_POWER_CHANGED, NULL, 0);

    while (!*(s->cfg.stop_flag)) {
        got = 0;
        int rc = wifi_bridge_a80211_dequeue(s->cfg.bridge, msg_buf, sizeof(msg_buf), 500, &got);
        if (rc == 0 && got >= sizeof(a1260_a80211_msg_hdr_t)) {
            a1260_a80211_msg_hdr_t *hdr = (a1260_a80211_msg_hdr_t *)msg_buf;
            uint32_t data_len = got - (uint32_t)sizeof(*hdr);
            handle_ioctl(s, hdr, msg_buf + sizeof(*hdr), data_len);
        }
    }

    pthread_mutex_lock(&s->lock);
    pthread_cond_broadcast(&s->work_cond);
    pthread_mutex_unlock(&s->lock);
    pthread_join(mon_tid, NULL);
    pthread_join(worker_tid, NULL);
    free(s);
    return 0;
}
