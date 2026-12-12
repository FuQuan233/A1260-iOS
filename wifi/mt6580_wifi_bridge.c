#include "mt6580_wifi_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Minimal IOKit + CoreFoundation declarations (matching tools/mali_test.c) */
typedef int kern_return_t;
typedef uint32_t mach_port_t;
typedef uint32_t io_object_t;
typedef uint32_t io_service_t;
typedef uint32_t io_connect_t;
typedef const void *CFDictionaryRef;

extern mach_port_t mach_task_self_;
extern CFDictionaryRef IOServiceMatching(const char *name);
extern io_service_t IOServiceGetMatchingService(mach_port_t masterPort, CFDictionaryRef matching);
extern kern_return_t IOServiceOpen(io_service_t service, mach_port_t owningTask, uint32_t type, io_connect_t *connect);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IOConnectMapMemory(io_connect_t connect, uint32_t memoryType,
                                        mach_port_t intoTask, uint32_t *atAddress,
                                        uint32_t *ofSize, uint32_t options);
extern kern_return_t IOConnectCallMethod(io_connect_t connection, uint32_t selector,
                                         const uint64_t *input, uint32_t inputCnt,
                                         const void *inputStruct, size_t inputStructCnt,
                                         uint64_t *output, uint32_t *outputCnt,
                                         void *outputStruct, size_t *outputStructCnt);

int wifi_bridge_open(a1260_wifi_bridge_t *b)
{
    memset(b, 0, sizeof(*b));
    CFDictionaryRef match = IOServiceMatching("MT6580WiFiBridge");
    if (!match) return -1;
    io_service_t svc = IOServiceGetMatchingService(0, match);
    if (!svc) {
        fprintf(stderr, "wifi_bridge: MT6580WiFiBridge service not found\n");
        return -1;
    }
    io_connect_t conn = 0;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self_, 0, &conn);
    IOObjectRelease(svc);
    if (kr != 0 || !conn) {
        fprintf(stderr, "wifi_bridge: IOServiceOpen failed (0x%x)\n", kr);
        return -1;
    }
    b->conn = conn;
    uint64_t info[8] = {0};
    if (wifi_bridge_get_info(b, info) == 0)
        b->emi_base = (uint32_t)info[0];
    uint32_t addr = 0, sz = 0;
    if (IOConnectMapMemory(conn, 0, mach_task_self_, &addr, &sz, 1) == 0 && addr && sz) {
        b->emi_r6_va = (void *)(uintptr_t)addr;
        b->emi_r6_size = sz;
    }
    return 0;
}

void wifi_bridge_close(a1260_wifi_bridge_t *b)
{
    if (b && b->conn) {
        IOServiceClose(b->conn);
        b->conn = 0;
    }
}

int wifi_bridge_get_info(a1260_wifi_bridge_t *b, uint64_t out[8])
{
    uint32_t cnt = 8;
    return IOConnectCallMethod(b->conn, WIFI_SEL_GET_INFO, NULL, 0, NULL, 0, out, &cnt, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_consys_pwr(a1260_wifi_bridge_t *b, int on, uint32_t *chip_id)
{
    uint64_t in = on ? 1ULL : 0ULL;
    uint64_t out[2] = {0, 0};
    uint32_t cnt = 2;
    kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_CONNSYS_PWR, &in, 1, NULL, 0, out, &cnt, NULL, NULL);
    if (kr != 0) return -1;
    if (chip_id) *chip_id = (uint32_t)out[0];
    return 0;
}

int wifi_bridge_paldo(a1260_wifi_bridge_t *b, uint32_t type, int on, uint32_t *val_out)
{
    uint64_t in[2] = { type, on ? 1ULL : 0ULL };
    uint64_t out[1] = { 0 };
    uint32_t cnt = 1;
    kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_PALDO_CTRL, in, 2, NULL, 0, out, &cnt, NULL, NULL);
    if (kr != 0) return -1;
    if (val_out) *val_out = (uint32_t)out[0];
    return 0;
}

int wifi_bridge_set_vcn33(a1260_wifi_bridge_t *b, uint32_t level)
{
    uint64_t in = level;
    return IOConnectCallMethod(b->conn, WIFI_SEL_SET_VCN33, &in, 1, NULL, 0, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_btif_cmd(a1260_wifi_bridge_t *b, uint32_t op)
{
    uint64_t in[2] = { op, 0 };
    return IOConnectCallMethod(b->conn, WIFI_SEL_BTIF_OP, in, 2, NULL, 0, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_btif_tx(a1260_wifi_bridge_t *b, const uint8_t *buf, uint32_t len)
{
    uint32_t off = 0;
    while (off < len) {
        uint32_t chunk = len - off;
        if (chunk > 2048U) chunk = 2048U;
        uint64_t in[2] = { BTIF_OP_TX, 0 };
        uint64_t out[1] = { 0 };
        uint32_t cnt = 1;
        kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_BTIF_OP, in, 2,
                                               buf + off, chunk, out, &cnt, NULL, NULL);
        if (kr != 0 || out[0] != chunk) return -1;
        off += chunk;
    }
    return (int)len;
}

int wifi_bridge_btif_rx(a1260_wifi_bridge_t *b, uint8_t *buf, uint32_t cap, uint32_t timeout_ms)
{
    if (cap > 2048U) cap = 2048U;
    uint64_t in[2] = { BTIF_OP_RX, timeout_ms };
    uint64_t out[1] = { 0 };
    uint32_t cnt = 1;
    size_t out_sz = cap;
    kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_BTIF_OP, in, 2,
                                           NULL, 0, out, &cnt, buf, &out_sz);
    if (kr != 0) return -1;
    return (int)out_sz;
}

int wifi_bridge_wlan_rd32(a1260_wifi_bridge_t *b, uint32_t off, uint32_t *val)
{
    uint64_t in[3] = { WLAN_OP_READ32, off, 0 };
    uint64_t out[1] = { 0 };
    uint32_t cnt = 1;
    kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_WLAN_REG, in, 3, NULL, 0, out, &cnt, NULL, NULL);
    if (kr != 0) return -1;
    if (val) *val = (uint32_t)out[0];
    return 0;
}

int wifi_bridge_wlan_wr32(a1260_wifi_bridge_t *b, uint32_t off, uint32_t val)
{
    uint64_t in[3] = { WLAN_OP_WRITE32, off, val };
    return IOConnectCallMethod(b->conn, WIFI_SEL_WLAN_REG, in, 3, NULL, 0, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_wlan_burst_rd(a1260_wifi_bridge_t *b, uint32_t off, void *buf, uint32_t len)
{
    uint8_t *dst = (uint8_t *)buf;
    uint32_t done = 0;
    while (done < len) {
        uint32_t chunk = len - done;
        if (chunk > 2048U) chunk = 2048U;
        uint64_t in[3] = { WLAN_OP_BURST_READ, off, 0 };
        size_t out_sz = chunk;
        kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_WLAN_REG, in, 3,
                                               NULL, 0, NULL, NULL, dst + done, &out_sz);
        if (kr != 0) return -1;
        done += chunk;
    }
    return 0;
}

int wifi_bridge_wlan_burst_wr(a1260_wifi_bridge_t *b, uint32_t off, const void *buf, uint32_t len)
{
    const uint8_t *src = (const uint8_t *)buf;
    uint32_t done = 0;
    while (done < len) {
        uint32_t chunk = len - done;
        if (chunk > 2048U) chunk = 2048U;
        uint64_t in[3] = { WLAN_OP_BURST_WRITE, off, 0 };
        kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_WLAN_REG, in, 3,
                                               src + done, chunk, NULL, NULL, NULL, NULL);
        if (kr != 0) return -1;
        done += chunk;
    }
    return 0;
}

int wifi_bridge_wlan_irq_en(a1260_wifi_bridge_t *b, int en)
{
    uint64_t in[3] = { en ? WLAN_OP_IRQ_ENABLE : WLAN_OP_IRQ_DISABLE, 0, 0 };
    return IOConnectCallMethod(b->conn, WIFI_SEL_WLAN_REG, in, 3, NULL, 0, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_mcu_rd32(a1260_wifi_bridge_t *b, uint32_t off, uint32_t *val)
{
    uint64_t in[3] = { WLAN_OP_MCU_READ32, off, 0 };
    uint64_t out[1] = { 0 };
    uint32_t cnt = 1;
    if (IOConnectCallMethod(b->conn, WIFI_SEL_WLAN_REG, in, 3, NULL, 0, out, &cnt, NULL, NULL) != 0)
        return -1;
    if (val) *val = (uint32_t)out[0];
    return 0;
}

int wifi_bridge_wait_irq(a1260_wifi_bridge_t *b, uint32_t which, uint32_t last_seq, uint32_t timeout_ms, uint32_t *new_seq)
{
    uint64_t in[3] = { which, last_seq, timeout_ms };
    uint64_t out[1] = { 0 };
    uint32_t cnt = 1;
    kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_WAIT_IRQ, in, 3, NULL, 0, out, &cnt, NULL, NULL);
    if (kr != 0) return -1;
    if (new_seq) *new_seq = (uint32_t)out[0];
    return 0;
}

int wifi_bridge_en0_set_mac(a1260_wifi_bridge_t *b, const uint8_t mac[6])
{
    uint64_t in = 0;
    return IOConnectCallMethod(b->conn, WIFI_SEL_EN0_CTRL, &in, 1, mac, 6, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_en0_set_link(a1260_wifi_bridge_t *b, int up)
{
    uint64_t in = up ? 1ULL : 2ULL;
    return IOConnectCallMethod(b->conn, WIFI_SEL_EN0_CTRL, &in, 1, NULL, 0, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_en0_rx(a1260_wifi_bridge_t *b, const void *buf, uint32_t len)
{
    return IOConnectCallMethod(b->conn, WIFI_SEL_EN0_RX, NULL, 0, buf, len, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_en0_tx_dequeue(a1260_wifi_bridge_t *b, void *buf, uint32_t cap, uint32_t timeout_ms, uint32_t *out_len)
{
    uint64_t in = timeout_ms;
    size_t sz = cap;
    kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_EN0_TX_DEQUEUE, &in, 1, NULL, 0, NULL, NULL, buf, &sz);
    if (kr != 0) return -1;
    if (out_len) *out_len = (uint32_t)sz;
    return 0;
}

int wifi_bridge_a80211_dequeue(a1260_wifi_bridge_t *b, void *buf, uint32_t cap, uint32_t timeout_ms, uint32_t *out_len)
{
    uint64_t in = timeout_ms;
    size_t sz = cap;
    kern_return_t kr = IOConnectCallMethod(b->conn, WIFI_SEL_A80211_DEQUEUE, &in, 1, NULL, 0, NULL, NULL, buf, &sz);
    if (kr != 0) return -1;
    if (out_len) *out_len = (uint32_t)sz;
    return 0;
}

int wifi_bridge_a80211_reply(a1260_wifi_bridge_t *b, const void *buf, uint32_t len)
{
    return IOConnectCallMethod(b->conn, WIFI_SEL_A80211_REPLY, NULL, 0, buf, len, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_a80211_event(a1260_wifi_bridge_t *b, uint32_t event_code, const void *payload, uint32_t payload_len)
{
    uint64_t in = event_code;
    return IOConnectCallMethod(b->conn, WIFI_SEL_A80211_EVENT, &in, 1,
                               payload, payload_len, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}

int wifi_bridge_a80211_publish(a1260_wifi_bridge_t *b)
{
    return IOConnectCallMethod(b->conn, WIFI_SEL_A80211_PUBLISH, NULL, 0, NULL, 0, NULL, NULL, NULL, NULL) == 0 ? 0 : -1;
}
