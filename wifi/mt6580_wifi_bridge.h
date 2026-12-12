#ifndef A1260_MT6580_WIFI_BRIDGE_H
#define A1260_MT6580_WIFI_BRIDGE_H

#include <stdint.h>
#include <stddef.h>

/* Must match MT6580WiFi.cpp selectors & ops */
enum {
    WIFI_SEL_GET_INFO       = 0,
    WIFI_SEL_CONNSYS_PWR    = 1,
    WIFI_SEL_PALDO_CTRL     = 2,
    WIFI_SEL_SET_VCN33      = 3,
    WIFI_SEL_BTIF_OP        = 4,
    WIFI_SEL_WLAN_REG       = 5,
    WIFI_SEL_WAIT_IRQ       = 6,
    WIFI_SEL_EN0_CTRL       = 7,
    WIFI_SEL_EN0_RX         = 8,
    WIFI_SEL_EN0_TX_DEQUEUE = 9,
    WIFI_SEL_A80211_DEQUEUE = 10,
    WIFI_SEL_A80211_REPLY   = 11,
    WIFI_SEL_A80211_EVENT   = 12,
    WIFI_SEL_A80211_PUBLISH = 13,
};

typedef struct a1260_a80211_msg_hdr {
    uint32_t seq;
    uint32_t is_set;
    int32_t  req_type;
    int32_t  req_val;
    uint32_t req_len;
    int32_t  err;
} a1260_a80211_msg_hdr_t;

#define A1260_A80211_MAX_DATA 3584U

enum {
    PALDO_VCN18      = 0,
    PALDO_VCN28      = 1,
    PALDO_VCN33_WIFI = 2,
    PALDO_VCN33_BT   = 3,
    PALDO_PMIC_CID   = 4,
};

enum {
    BTIF_OP_OPEN    = 0,
    BTIF_OP_CLOSE   = 1,
    BTIF_OP_TX      = 2,
    BTIF_OP_RX      = 3,
    BTIF_OP_WAKE    = 4,
    BTIF_OP_SLEEP   = 5,
    BTIF_OP_FLUSH   = 6,
};

enum {
    WLAN_OP_READ32      = 0,
    WLAN_OP_WRITE32     = 1,
    WLAN_OP_BURST_READ  = 2,
    WLAN_OP_BURST_WRITE = 3,
    WLAN_OP_IRQ_ENABLE  = 4,
    WLAN_OP_IRQ_DISABLE = 5,
    WLAN_OP_MCU_READ32  = 6,
    WLAN_OP_MCU_WRITE32 = 7,
};

typedef struct a1260_wifi_bridge {
    uint32_t conn;
    uint32_t emi_base;
    void    *emi_r6_va;
    uint32_t emi_r6_size;
} a1260_wifi_bridge_t;

int  wifi_bridge_open(a1260_wifi_bridge_t *b);
void wifi_bridge_close(a1260_wifi_bridge_t *b);
int  wifi_bridge_get_info(a1260_wifi_bridge_t *b, uint64_t out[8]);
int  wifi_bridge_consys_pwr(a1260_wifi_bridge_t *b, int on, uint32_t *chip_id);
int  wifi_bridge_paldo(a1260_wifi_bridge_t *b, uint32_t type, int on, uint32_t *val_out);
int  wifi_bridge_set_vcn33(a1260_wifi_bridge_t *b, uint32_t level);
int  wifi_bridge_btif_cmd(a1260_wifi_bridge_t *b, uint32_t op);
int  wifi_bridge_btif_tx(a1260_wifi_bridge_t *b, const uint8_t *buf, uint32_t len);
int  wifi_bridge_btif_rx(a1260_wifi_bridge_t *b, uint8_t *buf, uint32_t cap, uint32_t timeout_ms);
int  wifi_bridge_wlan_rd32(a1260_wifi_bridge_t *b, uint32_t off, uint32_t *val);
int  wifi_bridge_wlan_wr32(a1260_wifi_bridge_t *b, uint32_t off, uint32_t val);
int  wifi_bridge_wlan_burst_rd(a1260_wifi_bridge_t *b, uint32_t off, void *buf, uint32_t len);
int  wifi_bridge_wlan_burst_wr(a1260_wifi_bridge_t *b, uint32_t off, const void *buf, uint32_t len);
int  wifi_bridge_wlan_irq_en(a1260_wifi_bridge_t *b, int en);
int  wifi_bridge_mcu_rd32(a1260_wifi_bridge_t *b, uint32_t off, uint32_t *val);
int  wifi_bridge_wait_irq(a1260_wifi_bridge_t *b, uint32_t which, uint32_t last_seq, uint32_t timeout_ms, uint32_t *new_seq);
int  wifi_bridge_en0_set_mac(a1260_wifi_bridge_t *b, const uint8_t mac[6]);
int  wifi_bridge_en0_set_link(a1260_wifi_bridge_t *b, int up);
int  wifi_bridge_en0_rx(a1260_wifi_bridge_t *b, const void *buf, uint32_t len);
int  wifi_bridge_en0_tx_dequeue(a1260_wifi_bridge_t *b, void *buf, uint32_t cap, uint32_t timeout_ms, uint32_t *out_len);
int  wifi_bridge_a80211_dequeue(a1260_wifi_bridge_t *b, void *buf, uint32_t cap, uint32_t timeout_ms, uint32_t *out_len);
int  wifi_bridge_a80211_reply(a1260_wifi_bridge_t *b, const void *buf, uint32_t len);
int  wifi_bridge_a80211_event(a1260_wifi_bridge_t *b, uint32_t event_code, const void *payload, uint32_t payload_len);
int  wifi_bridge_a80211_publish(a1260_wifi_bridge_t *b);

/* WMT/STP CONNSYS bring-up (mt6580_wmt.c) */
int  mt6580_wmt_bringup_wifi(a1260_wifi_bridge_t *b, const char *fw_dir);
void mt6580_wmt_shutdown_wifi(a1260_wifi_bridge_t *b);

#endif
