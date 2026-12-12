/*
 * Minimal L2 DHCPv4 client + Darwin/XNU BSD en0 IPv4/route configurator.
 */

#include "en0_net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* Exact Darwin/XNU BSD routing socket definitions (iPhoneOS SDK omits net/route.h) */
#ifndef RTM_VERSION
#define RTM_VERSION 5
#define RTM_ADD     0x1
#define RTM_CHANGE  0x3
#define RTF_UP      0x1
#define RTF_GATEWAY 0x2
#define RTF_STATIC  0x800
#define RTA_DST     0x1
#define RTA_GATEWAY 0x2
#define RTA_NETMASK 0x4
struct rt_metrics {
    uint32_t rmx_locks, rmx_mtu, rmx_hopcount;
    int32_t  rmx_expire;
    uint32_t rmx_recvpipe, rmx_sendpipe, rmx_ssthresh;
    uint32_t rmx_rtt, rmx_rttvar, rmx_pksent, rmx_filler[4];
};
struct rt_msghdr {
    unsigned short rtm_msglen;
    unsigned char  rtm_version;
    unsigned char  rtm_type;
    unsigned short rtm_index;
    int            rtm_flags;
    int            rtm_addrs;
    pid_t          rtm_pid;
    int            rtm_seq;
    int            rtm_errno;
    int            rtm_use;
    uint32_t       rtm_inits;
    struct rt_metrics rtm_rmx;
};
#endif

static uint16_t ip_cksum(const uint8_t *buf, size_t len)
{
    uint32_t sum = 0;
    for (size_t i = 0; i + 1 < len; i += 2)
        sum += (uint32_t)((buf[i] << 8) | buf[i + 1]);
    if (len & 1) sum += (uint32_t)(buf[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xffffU) + (sum >> 16);
    return (uint16_t)(~sum & 0xffffU);
}

void dhcp_init(dhcp_ctx_t *d, const uint8_t mac[6], dhcp_tx_fn tx_cb, void *tx_ctx)
{
    memset(d, 0, sizeof(*d));
    memcpy(d->mac, mac, 6);
    d->xid = 0xA1260000U | ((uint32_t)rand() & 0xffffU);
    d->tx_cb = tx_cb;
    d->tx_ctx = tx_ctx;
}

static int dhcp_send_pkt(dhcp_ctx_t *d, uint8_t msg_type, uint32_t req_ip_be, uint32_t srv_ip_be)
{
    uint8_t frame[600];
    memset(frame, 0, sizeof(frame));

    /* Ethernet header: dst=ff:ff:ff:ff:ff:ff, src=mac, type=0x0800 */
    memset(frame + 0, 0xff, 6);
    memcpy(frame + 6, d->mac, 6);
    frame[12] = 0x08; frame[13] = 0x00;

    /* BOOTP/DHCP payload starts at 14 + 20 + 8 = 42 */
    uint8_t *bp = frame + 42;
    bp[0] = 1; /* BOOTREQUEST */
    bp[1] = 1; /* Ethernet */
    bp[2] = 6; /* hlen */
    bp[3] = 0;
    bp[4] = (uint8_t)(d->xid >> 24);
    bp[5] = (uint8_t)(d->xid >> 16);
    bp[6] = (uint8_t)(d->xid >> 8);
    bp[7] = (uint8_t)(d->xid);
    bp[10] = 0x80; bp[11] = 0x00; /* Broadcast flag */
    memcpy(bp + 28, d->mac, 6);

    /* DHCP magic cookie 99.130.83.99 */
    bp[236] = 99; bp[237] = 130; bp[238] = 83; bp[239] = 99;
    uint32_t opt = 240;
    bp[opt++] = 53; bp[opt++] = 1; bp[opt++] = msg_type; /* DHCP Message Type */
    if (msg_type == 3 && req_ip_be) {
        bp[opt++] = 50; bp[opt++] = 4; memcpy(bp + opt, &req_ip_be, 4); opt += 4;
        if (srv_ip_be) {
            bp[opt++] = 54; bp[opt++] = 4; memcpy(bp + opt, &srv_ip_be, 4); opt += 4;
        }
    }
    /* Parameter request list: Subnet Mask (1), Router (3), DNS (6) */
    bp[opt++] = 55; bp[opt++] = 3; bp[opt++] = 1; bp[opt++] = 3; bp[opt++] = 6;
    bp[opt++] = 255; /* End */
    if (opt < 300) opt = 300; /* Min BOOTP size */

    uint16_t udp_len = (uint16_t)(8 + opt);
    uint16_t ip_len  = (uint16_t)(20 + udp_len);

    /* IPv4 header at frame+14 */
    uint8_t *ip = frame + 14;
    ip[0] = 0x45; ip[1] = 0x00;
    ip[2] = (uint8_t)(ip_len >> 8); ip[3] = (uint8_t)(ip_len);
    ip[4] = 0x12; ip[5] = 0x34;
    ip[8] = 64;   ip[9] = 17; /* UDP */
    /* src 0.0.0.0, dst 255.255.255.255 */
    memset(ip + 16, 0xff, 4);
    uint16_t cks = ip_cksum(ip, 20);
    ip[10] = (uint8_t)(cks >> 8); ip[11] = (uint8_t)(cks);

    /* UDP header at frame+34: 68 -> 67, checksum 0 (optional in IPv4) */
    uint8_t *udp = frame + 34;
    udp[0] = 0; udp[1] = 68;
    udp[2] = 0; udp[3] = 67;
    udp[4] = (uint8_t)(udp_len >> 8); udp[5] = (uint8_t)(udp_len);
    udp[6] = 0; udp[7] = 0;

    return d->tx_cb ? d->tx_cb(d->tx_ctx, frame, 14U + ip_len) : -1;
}

int dhcp_send_discover(dhcp_ctx_t *d)
{
    d->state = 1;
    printf("DHCP: sending DISCOVER (xid=0x%08x)...\n", d->xid);
    return dhcp_send_pkt(d, 1, 0, 0);
}

int dhcp_rx_eth(dhcp_ctx_t *d, const uint8_t *eth, uint32_t len)
{
    if (!d || d->state == 0 || d->state == 3) return 0;
    if (!eth || len < 42 + 244) return 0;
    if (eth[12] != 0x08 || eth[13] != 0x00) return 0;
    const uint8_t *ip = eth + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 17) return 0;
    uint32_t ihl = (uint32_t)(ip[0] & 0x0fU) * 4U;
    if (14 + ihl + 8 + 244 > len) return 0;
    const uint8_t *udp = ip + ihl;
    uint16_t sport = (uint16_t)((udp[0] << 8) | udp[1]);
    uint16_t dport = (uint16_t)((udp[2] << 8) | udp[3]);
    if (sport != 67 || dport != 68) return 0;

    const uint8_t *bp = udp + 8;
    uint32_t bp_len = len - (14 + ihl + 8);
    if (bp[0] != 2) return 0; /* BOOTREPLY */
    uint32_t xid = ((uint32_t)bp[4] << 24) | ((uint32_t)bp[5] << 16) |
                   ((uint32_t)bp[6] << 8) | (uint32_t)bp[7];
    if (xid != d->xid) return 0;
    if (bp[236] != 99 || bp[237] != 130 || bp[238] != 83 || bp[239] != 99) return 0;

    uint32_t yiaddr = 0;
    memcpy(&yiaddr, bp + 16, 4);
    uint8_t msg_type = 0;
    uint32_t srv_id = 0, mask = 0, router = 0, dns = 0;
    memcpy(&srv_id, bp + 20, 4); /* siaddr fallback */

    uint32_t pos = 240;
    while (pos < bp_len) {
        uint8_t code = bp[pos++];
        if (code == 0) continue;
        if (code == 255) break;
        if (pos >= bp_len) break;
        uint8_t olen = bp[pos++];
        if (pos + olen > bp_len) break;
        if (code == 53 && olen >= 1) msg_type = bp[pos];
        else if (code == 1 && olen >= 4) memcpy(&mask, bp + pos, 4);
        else if (code == 3 && olen >= 4) memcpy(&router, bp + pos, 4);
        else if (code == 6 && olen >= 4) memcpy(&dns, bp + pos, 4);
        else if (code == 54 && olen >= 4) memcpy(&srv_id, bp + pos, 4);
        pos += olen;
    }

    char ip_s[32], gw_s[32];
    inet_ntop(AF_INET, &yiaddr, ip_s, sizeof(ip_s));
    inet_ntop(AF_INET, &router, gw_s, sizeof(gw_s));

    if (msg_type == 2 && d->state == 1 && yiaddr) {
        d->offered_ip = yiaddr;
        d->server_ip  = srv_id;
        d->netmask    = mask ? mask : htonl(0xffffff00U);
        d->router_ip  = router;
        d->dns_ip     = dns ? dns : router;
        d->state      = 2;
        printf("DHCP: got OFFER ip=%s gw=%s -> sending REQUEST...\n", ip_s, gw_s);
        dhcp_send_pkt(d, 3, d->offered_ip, d->server_ip);
        return 1;
    }
    if (msg_type == 5 && d->state == 2 && yiaddr) {
        d->offered_ip = yiaddr;
        if (mask)   d->netmask   = mask;
        if (router) d->router_ip = router;
        if (dns)    d->dns_ip    = dns;
        d->state = 3;
        printf("DHCP: BOUND ip=%s gw=%s!\n", ip_s, gw_s);
        return 1;
    }
    return 0;
}

int en0_set_up(const char *ifname, int up)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(s, SIOCGIFFLAGS, &ifr) != 0) { close(s); return -1; }
    if (up) ifr.ifr_flags |= (IFF_UP | IFF_RUNNING);
    else    ifr.ifr_flags &= ~IFF_UP;
    int rc = ioctl(s, SIOCSIFFLAGS, &ifr);
    close(s);
    return rc;
}

static int add_default_route(uint32_t gw_be)
{
    int s = socket(PF_ROUTE, SOCK_RAW, AF_INET);
    if (s < 0) return -1;
    struct {
        struct rt_msghdr rtm;
        struct sockaddr_in dst;
        struct sockaddr_in gw;
        struct sockaddr_in mask;
    } msg;
    memset(&msg, 0, sizeof(msg));
    msg.rtm.rtm_msglen  = sizeof(msg);
    msg.rtm.rtm_version = RTM_VERSION;
    msg.rtm.rtm_type    = RTM_ADD;
    msg.rtm.rtm_flags   = RTF_UP | RTF_GATEWAY | RTF_STATIC;
    msg.rtm.rtm_addrs   = RTA_DST | RTA_GATEWAY | RTA_NETMASK;
    msg.rtm.rtm_pid     = getpid();
    msg.rtm.rtm_seq     = 1;

    msg.dst.sin_len    = sizeof(struct sockaddr_in);
    msg.dst.sin_family = AF_INET;
    msg.gw.sin_len     = sizeof(struct sockaddr_in);
    msg.gw.sin_family  = AF_INET;
    msg.gw.sin_addr.s_addr = gw_be;
    msg.mask.sin_len    = sizeof(struct sockaddr_in);
    msg.mask.sin_family = AF_INET;

    ssize_t w = write(s, &msg, sizeof(msg));
    if (w < 0 && errno == EEXIST) {
        msg.rtm.rtm_type = RTM_CHANGE;
        msg.rtm.rtm_seq  = 2;
        w = write(s, &msg, sizeof(msg));
    }
    close(s);
    return (w > 0) ? 0 : -1;
}

int en0_configure_ipv4(const char *ifname, uint32_t ip_be, uint32_t mask_be,
                       uint32_t gw_be, uint32_t dns_be)
{
    en0_set_up(ifname, 1);

    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;

    struct ifaliasreq ifra;
    memset(&ifra, 0, sizeof(ifra));
    strncpy(ifra.ifra_name, ifname, IFNAMSIZ - 1);

    struct sockaddr_in *a = (struct sockaddr_in *)&ifra.ifra_addr;
    a->sin_len = sizeof(*a); a->sin_family = AF_INET; a->sin_addr.s_addr = ip_be;

    struct sockaddr_in *m = (struct sockaddr_in *)&ifra.ifra_mask;
    m->sin_len = sizeof(*m); m->sin_family = AF_INET; m->sin_addr.s_addr = mask_be;

    struct sockaddr_in *b = (struct sockaddr_in *)&ifra.ifra_broadaddr;
    b->sin_len = sizeof(*b); b->sin_family = AF_INET; b->sin_addr.s_addr = (ip_be & mask_be) | (~mask_be);

    int rc = ioctl(s, SIOCAIFADDR, &ifra);
    close(s);
    if (rc != 0) {
        perror("en0 SIOCAIFADDR");
        return -1;
    }

    if (gw_be) {
        if (add_default_route(gw_be) != 0)
            perror("en0 add_default_route");
    }

    if (dns_be) {
        char dns_s[32];
        inet_ntop(AF_INET, &dns_be, dns_s, sizeof(dns_s));
        FILE *fp = fopen("/etc/resolv.conf", "w");
        if (fp) {
            fprintf(fp, "nameserver %s\n", dns_s);
            fclose(fp);
        }
    }

    char ip_s[32], mask_s[32], gw_s[32];
    inet_ntop(AF_INET, &ip_be, ip_s, sizeof(ip_s));
    inet_ntop(AF_INET, &mask_be, mask_s, sizeof(mask_s));
    inet_ntop(AF_INET, &gw_be, gw_s, sizeof(gw_s));
    printf("NET: %s configured ip=%s mask=%s gw=%s\n", ifname, ip_s, mask_s, gw_s);
    return 0;
}
