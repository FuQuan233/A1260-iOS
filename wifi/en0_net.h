#ifndef A1260_EN0_NET_H
#define A1260_EN0_NET_H

#include <stdint.h>

typedef int (*dhcp_tx_fn)(void *ctx, const uint8_t *eth_frame, uint32_t len);

typedef struct {
    uint8_t  mac[6];
    uint32_t xid;
    int      state;        /* 0=idle, 1=discover_sent, 2=request_sent, 3=bound */
    uint32_t offered_ip;   /* network byte order */
    uint32_t server_ip;
    uint32_t netmask;
    uint32_t router_ip;
    uint32_t dns_ip;
    dhcp_tx_fn tx_cb;
    void      *tx_ctx;
} dhcp_ctx_t;

void dhcp_init(dhcp_ctx_t *d, const uint8_t mac[6], dhcp_tx_fn tx_cb, void *tx_ctx);
int  dhcp_send_discover(dhcp_ctx_t *d);
int  dhcp_rx_eth(dhcp_ctx_t *d, const uint8_t *eth, uint32_t len);

/* Configure BSD en0 IPv4 address, netmask, default gateway, and /etc/resolv.conf */
int  en0_configure_ipv4(const char *ifname, uint32_t ip_be, uint32_t mask_be,
                        uint32_t gw_be, uint32_t dns_be);
int  en0_set_up(const char *ifname, int up);

#endif
