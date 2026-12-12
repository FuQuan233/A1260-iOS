/*
 * POSIX / Darwin (iOS 6.1.3 userspace) Kernel Abstraction Layer (KAL) for
 * MediaTek MT6580 Gen2 WLAN core (35 upstream common/nic/mgmt C files).
 */

#include "precomp.h"
#include "mt6580_wifi_bridge.h"

#include <mach/mach_time.h>
#include <sys/stat.h>

/* Debug level array expected by debug.h / DBGLOG */
UINT_8 aucDebugModule[DBG_MODULE_NUM] = { 0 };
int xnu_wlan_log_level = 0;

/* Monotonic time helpers using Mach absolute time */
static mach_timebase_info_data_t g_tb = { 0, 0 };
static uint64_t g_t0_ns = 0;

uint64_t xnu_get_time_us(void)
{
    if (g_tb.denom == 0) {
        mach_timebase_info(&g_tb);
        g_t0_ns = (mach_absolute_time() * g_tb.numer) / g_tb.denom;
    }
    uint64_t now_ns = (mach_absolute_time() * g_tb.numer) / g_tb.denom;
    return (now_ns - g_t0_ns) / 1000ULL;
}

uint32_t xnu_get_time_ms(void)
{
    return (uint32_t)(xnu_get_time_us() / 1000ULL);
}

uint64_t ktime_get_ns(void)
{
    return xnu_get_time_us() * 1000ULL;
}

bool ether_addr_equal(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

int of_machine_is_compatible(const char *compat)
{
    return (compat && strstr(compat, "mt6580") != NULL) ? 1 : 0;
}

struct wakeup_source *wakeup_source_register(struct device *dev, const char *name)
{
    (void)dev; (void)name;
    return (struct wakeup_source *)calloc(1, sizeof(struct wakeup_source));
}

void wakeup_source_unregister(struct wakeup_source *ws)
{
    free(ws);
}

/* ---- Scan result collector ---- */
typedef struct {
    uint8_t  bssid[6];
    char     ssid[33];
    uint8_t  ssid_len;
    uint8_t  channel;
    int32_t  rssi;
    uint16_t cap;
    uint16_t beacon_int;
    uint8_t  is_probe_resp;
    uint8_t  has_rsn;
    uint8_t  has_wpa;
    uint8_t  rsn_ie[256];
    uint8_t  rsn_ie_len;
    uint8_t  raw_ies[1024];
    uint16_t raw_ies_len;
    uint32_t seen_ms;
} xnu_scan_bss_t;

#define XNU_MAX_SCAN_BSS 64
static xnu_scan_bss_t g_scan_bss[XNU_MAX_SCAN_BSS];
static int g_scan_bss_cnt = 0;
static pthread_mutex_t g_scan_lock = PTHREAD_MUTEX_INITIALIZER;

void xnu_scan_reset(void)
{
    pthread_mutex_lock(&g_scan_lock);
    g_scan_bss_cnt = 0;
    memset(g_scan_bss, 0, sizeof(g_scan_bss));
    pthread_mutex_unlock(&g_scan_lock);
}

int xnu_scan_get_count(void)
{
    pthread_mutex_lock(&g_scan_lock);
    int n = g_scan_bss_cnt;
    pthread_mutex_unlock(&g_scan_lock);
    return n;
}

int xnu_scan_get_entry(int idx, uint8_t bssid[6], char ssid[33],
                       uint8_t *ch, int32_t *rssi, uint16_t *cap,
                       uint8_t *has_rsn, uint8_t *has_wpa)
{
    pthread_mutex_lock(&g_scan_lock);
    if (idx < 0 || idx >= g_scan_bss_cnt) {
        pthread_mutex_unlock(&g_scan_lock);
        return -1;
    }
    xnu_scan_bss_t *e = &g_scan_bss[idx];
    if (bssid) memcpy(bssid, e->bssid, 6);
    if (ssid) { memcpy(ssid, e->ssid, 33); }
    if (ch) *ch = e->channel;
    if (rssi) *rssi = e->rssi;
    if (cap) *cap = e->cap;
    if (has_rsn) *has_rsn = e->has_rsn;
    if (has_wpa) *has_wpa = e->has_wpa;
    pthread_mutex_unlock(&g_scan_lock);
    return 0;
}

int xnu_scan_get_entry_full(int idx, uint8_t bssid[6], uint8_t ssid[32], uint8_t *ssid_len,
                            uint8_t *ch, int32_t *rssi, uint16_t *cap, uint16_t *beacon_int,
                            uint8_t *is_probe_resp, uint32_t *age_ms,
                            uint8_t *raw_ies, uint16_t raw_ies_cap, uint16_t *raw_ies_len)
{
    pthread_mutex_lock(&g_scan_lock);
    if (idx < 0 || idx >= g_scan_bss_cnt) {
        pthread_mutex_unlock(&g_scan_lock);
        return -1;
    }
    xnu_scan_bss_t *e = &g_scan_bss[idx];
    if (bssid) memcpy(bssid, e->bssid, 6);
    if (ssid) { memset(ssid, 0, 32); memcpy(ssid, e->ssid, e->ssid_len <= 32 ? e->ssid_len : 32); }
    if (ssid_len) *ssid_len = e->ssid_len;
    if (ch) *ch = e->channel;
    if (rssi) *rssi = e->rssi;
    if (cap) *cap = e->cap;
    if (beacon_int) *beacon_int = e->beacon_int ? e->beacon_int : 100;
    if (is_probe_resp) *is_probe_resp = e->is_probe_resp;
    if (age_ms) {
        uint32_t now = xnu_get_time_ms();
        *age_ms = (now >= e->seen_ms) ? (now - e->seen_ms) : 0;
    }
    if (raw_ies && raw_ies_len) {
        uint16_t n = e->raw_ies_len;
        if (n > raw_ies_cap) n = raw_ies_cap;
        if (n > 0) memcpy(raw_ies, e->raw_ies, n);
        *raw_ies_len = n;
    }
    pthread_mutex_unlock(&g_scan_lock);
    return 0;
}

/* ---- Spinlocks ---- */
VOID kalAcquireSpinLock(IN P_GLUE_INFO_T prGlueInfo,
                        IN ENUM_SPIN_LOCK_CATEGORY_E rLockCategory,
                        OUT unsigned long *pu4Flags)
{
    if (pu4Flags) *pu4Flags = 0;
    if (prGlueInfo && rLockCategory < SPIN_LOCK_NUM)
        pthread_mutex_lock(&prGlueInfo->rSpinLock[rLockCategory]);
}

VOID kalReleaseSpinLock(IN P_GLUE_INFO_T prGlueInfo,
                        IN ENUM_SPIN_LOCK_CATEGORY_E rLockCategory,
                        IN UINT_32 u4Flags)
{
    (void)u4Flags;
    if (prGlueInfo && rLockCategory < SPIN_LOCK_NUM)
        pthread_mutex_unlock(&prGlueInfo->rSpinLock[rLockCategory]);
}

/* ---- Packet (sk_buff) management ---- */
PVOID kalPacketAlloc(IN P_GLUE_INFO_T prGlueInfo, IN UINT_32 u4Size, OUT PUINT_8 *ppucData)
{
    (void)prGlueInfo;
    uint32_t cap = u4Size + 128U;
    struct sk_buff *skb = (struct sk_buff *)calloc(1, sizeof(struct sk_buff));
    if (!skb) return NULL;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) { free(skb); return NULL; }
    skb->head = buf;
    skb->data = buf + 32;
    skb->tail = skb->data;
    skb->end  = buf + cap;
    skb->len  = 0;
    skb->capacity = cap;
    if (ppucData) *ppucData = skb->data;
    return skb;
}

VOID kalPacketFree(IN P_GLUE_INFO_T prGlueInfo, IN PVOID pvPacket)
{
    (void)prGlueInfo;
    struct sk_buff *skb = (struct sk_buff *)pvPacket;
    if (!skb) return;
    free(skb->head);
    free(skb);
}

PVOID kalAllocateIOBuffer(IN UINT_32 u4Size)
{
    return calloc(1, u4Size ? u4Size : 1);
}

VOID kalReleaseIOBuffer(IN PVOID pvAddr, IN UINT_32 u4Size)
{
    (void)u4Size;
    free(pvAddr);
}

/* ---- Firmware & NVRAM loading ---- */
static const char *g_fw_dir = "/etc/firmware";
static uint8_t g_nvram[512];
static int g_nvram_loaded = 0;
static uint8_t g_factory_mac[6] = { 0x02, 0x65, 0x80, 0xa1, 0x26, 0x00 };
static int g_has_factory_mac = 0;

void xnu_kal_set_fw_dir(const char *dir)
{
    if (dir && *dir) g_fw_dir = dir;
}

static uint8_t *xnu_read_file(const char *path, size_t *out_sz)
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
    *out_sz = got;
    return buf;
}

int xnu_kal_load_nvram_file(P_GLUE_INFO_T prGlueInfo)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/mt6580-wifi-nvram.bin", g_fw_dir);
    size_t sz = 0;
    uint8_t *raw = xnu_read_file(path, &sz);
    if (!raw || sz < 512) {
        fprintf(stderr, "KAL: failed to load %s (sz=%zu)\n", path, sz);
        free(raw);
        return -1;
    }
    memcpy(g_nvram, raw, 512);
    free(raw);
    g_nvram_loaded = 1;
    if (prGlueInfo) {
        prGlueInfo->fgNvramAvailable = TRUE;
    }
    /* Check factory MAC in NVRAM offset 4..9 (WIFI_CFG_PARAM_STRUCT.aucMacAddress) */
    uint8_t *m = g_nvram + OFFSET_OF(WIFI_CFG_PARAM_STRUCT, aucMacAddress);
    if (is_valid_ether_addr(m)) {
        memcpy(g_factory_mac, m, 6);
        g_has_factory_mac = 1;
    }
    return 0;
}

PVOID kalFirmwareImageMapping(IN P_GLUE_INFO_T prGlueInfo, OUT PPVOID ppvMapFileBuf, OUT PUINT_32 pu4FileLength)
{
    (void)prGlueInfo;
    char path[256];
    snprintf(path, sizeof(path), "%s/WIFI_RAM_CODE_6580", g_fw_dir);
    size_t sz = 0;
    uint8_t *buf = xnu_read_file(path, &sz);
    if (!buf) {
        fprintf(stderr, "KAL: failed to open %s\n", path);
        return NULL;
    }
    *ppvMapFileBuf = buf;
    *pu4FileLength = (UINT_32)sz;
    return buf;
}

VOID kalFirmwareImageUnmapping(IN P_GLUE_INFO_T prGlueInfo, IN PVOID prFwHandle, IN PVOID pvMapFileBuf)
{
    (void)prGlueInfo; (void)prFwHandle;
    free(pvMapFileBuf);
}

UINT_32 kalGetFwLoadAddress(IN P_GLUE_INFO_T prGlueInfo)
{
    return prGlueInfo ? prGlueInfo->rRegInfo.u4LoadAddress : CFG_FW_LOAD_ADDRESS;
}

UINT_32 kalGetFwStartAddress(IN P_GLUE_INFO_T prGlueInfo)
{
    return prGlueInfo ? prGlueInfo->rRegInfo.u4StartAddress : CFG_FW_START_ADDRESS;
}

BOOLEAN kalIsConfigurationExist(IN P_GLUE_INFO_T prGlueInfo)
{
    return (prGlueInfo && prGlueInfo->fgNvramAvailable) ? TRUE : (g_nvram_loaded ? TRUE : FALSE);
}

P_REG_INFO_T kalGetConfiguration(IN P_GLUE_INFO_T prGlueInfo)
{
    return prGlueInfo ? &prGlueInfo->rRegInfo : NULL;
}

BOOLEAN kalCfgDataRead16(IN P_GLUE_INFO_T prGlueInfo, IN UINT_32 u4Offset, OUT PUINT_16 pu2Data)
{
    (void)prGlueInfo;
    if (!g_nvram_loaded || !pu2Data || u4Offset + 2 > sizeof(g_nvram))
        return FALSE;
    memcpy(pu2Data, g_nvram + u4Offset, 2);
    return TRUE;
}

BOOLEAN kalCfgDataWrite16(IN P_GLUE_INFO_T prGlueInfo, IN UINT_32 u4Offset, IN UINT_16 u2Data)
{
    (void)prGlueInfo;
    if (!g_nvram_loaded || u4Offset + 2 > sizeof(g_nvram))
        return FALSE;
    memcpy(g_nvram + u4Offset, &u2Data, 2);
    return TRUE;
}

VOID kalGetConfigurationVersion(IN P_GLUE_INFO_T prGlueInfo,
                                OUT PUINT_16 pu2Part1CfgOwnVersion,
                                OUT PUINT_16 pu2Part1CfgPeerVersion,
                                OUT PUINT_16 pu2Part2CfgOwnVersion,
                                OUT PUINT_16 pu2Part2CfgPeerVersion)
{
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, u2Part1OwnVersion), pu2Part1CfgOwnVersion);
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, u2Part1PeerVersion), pu2Part1CfgPeerVersion);
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, u2Part2OwnVersion), pu2Part2CfgOwnVersion);
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, u2Part2PeerVersion), pu2Part2CfgPeerVersion);
}

BOOLEAN mt6580_get_factory_mac(u8 *address)
{
    if (!address || !g_has_factory_mac) return FALSE;
    memcpy(address, g_factory_mac, 6);
    return TRUE;
}

VOID mt6580_get_fallback_mac(u8 *address)
{
    if (!address) return;
    static const uint8_t fb[6] = { 0x02, 0x65, 0x80, 0xa1, 0x26, 0x00 };
    memcpy(address, fb, 6);
}

BOOLEAN kalRetrieveNetworkAddress(IN P_GLUE_INFO_T prGlueInfo, IN OUT PARAM_MAC_ADDRESS *prMacAddr)
{
    if (!prMacAddr) return FALSE;
    if (prGlueInfo && prGlueInfo->fgIsMacAddrOverride) {
        memcpy(prMacAddr, prGlueInfo->rMacAddrOverride, 6);
        return TRUE;
    }
    if (mt6580_get_factory_mac((u8 *)prMacAddr))
        return TRUE;
    return FALSE;
}

VOID kalUpdateMACAddress(IN P_GLUE_INFO_T prGlueInfo, IN PUINT_8 pucMacAddr)
{
    if (!pucMacAddr) return;
    if (prGlueInfo && prGlueInfo->prDevHandler)
        memcpy(prGlueInfo->prDevHandler->dev_addr, pucMacAddr, 6);
    if (prGlueInfo && prGlueInfo->xnu_bridge)
        wifi_bridge_en0_set_mac((a1260_wifi_bridge_t *)prGlueInfo->xnu_bridge, pucMacAddr);
    printf("WLAN: MAC = %02x:%02x:%02x:%02x:%02x:%02x\n",
           pucMacAddr[0], pucMacAddr[1], pucMacAddr[2],
           pucMacAddr[3], pucMacAddr[4], pucMacAddr[5]);
}

/* ---- Event wakeup & OS timer ---- */
VOID kalSetEvent(P_GLUE_INFO_T prGlueInfo)
{
    if (!prGlueInfo) return;
    pthread_mutex_lock(&prGlueInfo->waitq.m);
    set_bit(GLUE_FLAG_TXREQ_BIT, &prGlueInfo->ulFlag);
    pthread_cond_signal(&prGlueInfo->waitq.c);
    pthread_mutex_unlock(&prGlueInfo->waitq.m);
}

void xnu_kal_signal_flag(P_GLUE_INFO_T prGlueInfo, int bit)
{
    if (!prGlueInfo) return;
    pthread_mutex_lock(&prGlueInfo->waitq.m);
    set_bit(bit, &prGlueInfo->ulFlag);
    pthread_cond_signal(&prGlueInfo->waitq.c);
    pthread_mutex_unlock(&prGlueInfo->waitq.m);
}

VOID kalOsTimerInitialize(IN P_GLUE_INFO_T prGlueInfo, IN PVOID prTimerHandler)
{
    if (!prGlueInfo) return;
    prGlueInfo->tickfn.fn = (void (*)(unsigned long))prTimerHandler;
    prGlueInfo->tickfn.data = (unsigned long)prGlueInfo;
    prGlueInfo->tickfn.active = 0;
    prGlueInfo->tickfn.expires_ms = 0;
}

BOOLEAN kalSetTimer(IN P_GLUE_INFO_T prGlueInfo, IN OS_SYSTIME rInterval)
{
    if (!prGlueInfo) return FALSE;
    pthread_mutex_lock(&prGlueInfo->waitq.m);
    prGlueInfo->tickfn.expires_ms = (uint64_t)xnu_get_time_ms() + (uint64_t)(rInterval ? rInterval : 1);
    prGlueInfo->tickfn.active = 1;
    pthread_cond_signal(&prGlueInfo->waitq.c);
    pthread_mutex_unlock(&prGlueInfo->waitq.m);
    return TRUE;
}

BOOLEAN kalCancelTimer(IN P_GLUE_INFO_T prGlueInfo)
{
    if (!prGlueInfo) return FALSE;
    pthread_mutex_lock(&prGlueInfo->waitq.m);
    prGlueInfo->tickfn.active = 0;
    pthread_mutex_unlock(&prGlueInfo->waitq.m);
    return TRUE;
}

/* ---- Command & TX queue helpers ---- */
VOID kalEnqueueCommand(IN P_GLUE_INFO_T prGlueInfo, IN P_QUE_ENTRY_T prQueueEntry)
{
    GLUE_SPIN_LOCK_DECLARATION();
    GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_CMD_QUE);
    QUEUE_INSERT_TAIL(&prGlueInfo->rCmdQueue, prQueueEntry);
    GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_CMD_QUE);
    kalSetEvent(prGlueInfo);
}

UINT_32 kalGetTxPendingFrameCount(IN P_GLUE_INFO_T prGlueInfo)
{
    return prGlueInfo ? (UINT_32)prGlueInfo->i4TxPendingFrameNum : 0;
}

UINT_32 kalGetTxPendingCmdCount(IN P_GLUE_INFO_T prGlueInfo)
{
    return prGlueInfo ? prGlueInfo->rCmdQueue.u4NumElem : 0;
}

VOID kalSendCompleteAndAwakeQueue(IN P_GLUE_INFO_T prGlueInfo, IN PVOID pvPacket)
{
    if (prGlueInfo && prGlueInfo->i4TxPendingFrameNum > 0)
        GLUE_DEC_REF_CNT(prGlueInfo->i4TxPendingFrameNum);
    kalPacketFree(prGlueInfo, pvPacket);
}

VOID kalSecurityFrameSendComplete(IN P_GLUE_INFO_T prGlueInfo, IN PVOID pvPacket, IN WLAN_STATUS rStatus)
{
    (void)rStatus;
    if (prGlueInfo && prGlueInfo->i4TxPendingSecurityFrameNum > 0)
        GLUE_DEC_REF_CNT(prGlueInfo->i4TxPendingSecurityFrameNum);
    kalPacketFree(prGlueInfo, pvPacket);
}

VOID kalFlushPendingTxPackets(IN P_GLUE_INFO_T prGlueInfo)
{
    if (!prGlueInfo) return;
    P_QUE_ENTRY_T entry = NULL;
    GLUE_SPIN_LOCK_DECLARATION();
    for (;;) {
        GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
        QUEUE_REMOVE_HEAD(&prGlueInfo->rTxQueue, entry, P_QUE_ENTRY_T);
        GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
        if (!entry) break;
        struct sk_buff *skb = (struct sk_buff *)GLUE_GET_PKT_DESCRIPTOR(entry);
        kalSendCompleteAndAwakeQueue(prGlueInfo, skb);
    }
}

VOID kalClearSecurityFrames(IN P_GLUE_INFO_T prGlueInfo)
{
    (void)prGlueInfo;
}

VOID kalClearSecurityFramesByNetType(IN P_GLUE_INFO_T prGlueInfo, IN ENUM_NETWORK_TYPE_INDEX_T eNetworkTypeIdx)
{
    (void)prGlueInfo; (void)eNetworkTypeIdx;
}

VOID kalClearMgmtFrames(IN P_GLUE_INFO_T prGlueInfo)
{
    (void)prGlueInfo;
}

/* ---- RX & TX packet classification ---- */
WLAN_STATUS kalProcessRxPacket(IN P_GLUE_INFO_T prGlueInfo, IN PVOID pvPacket,
                               IN PUINT_8 pucPacketStart, IN UINT_32 u4PacketLen,
                               IN BOOLEAN fgIsRetain, IN ENUM_CSUM_RESULT_T aeCSUM[])
{
    (void)prGlueInfo; (void)fgIsRetain; (void)aeCSUM;
    struct sk_buff *skb = (struct sk_buff *)pvPacket;
    if (!skb) return WLAN_STATUS_FAILURE;
    skb->data = pucPacketStart;
    skb->tail = pucPacketStart + u4PacketLen;
    skb->len  = u4PacketLen;
    return WLAN_STATUS_SUCCESS;
}

WLAN_STATUS kalRxIndicatePkts(IN P_GLUE_INFO_T prGlueInfo, IN PVOID apvPkts[], IN UINT_8 ucPktNum)
{
    for (UINT_8 i = 0; i < ucPktNum; ++i) {
        struct sk_buff *skb = (struct sk_buff *)apvPkts[i];
        if (!skb) continue;
        if (prGlueInfo && prGlueInfo->rx_eth_cb && skb->data && skb->len >= ETH_HLEN) {
            prGlueInfo->rx_eth_cb(prGlueInfo->rx_eth_ctx, skb->data, skb->len);
        }
        kalPacketFree(prGlueInfo, skb);
        if (prGlueInfo && prGlueInfo->prAdapter)
            wlanReturnPacket(prGlueInfo->prAdapter, NULL);
    }
    return WLAN_STATUS_SUCCESS;
}

BOOLEAN kalQoSFrameClassifierAndPacketInfo(IN P_GLUE_INFO_T prGlueInfo,
                                           IN P_NATIVE_PACKET prPacket,
                                           OUT PUINT_8 pucPriorityParam,
                                           OUT PUINT_32 pu4PacketLen,
                                           OUT PUINT_8 pucEthDestAddr,
                                           OUT PBOOLEAN pfgIs1X,
                                           OUT PBOOLEAN pfgIsPAL,
                                           OUT PUINT_8 pucNetworkType)
{
    (void)prGlueInfo;
    struct sk_buff *skb = (struct sk_buff *)prPacket;
    if (!skb || !skb->data || skb->len < ETH_HLEN)
        return FALSE;

    const uint8_t *d = skb->data;
    uint16_t etype = (uint16_t)((d[12] << 8) | d[13]);
    uint8_t up = USER_PRIORITY_DEFAULT;
    BOOLEAN is1x = FALSE;

    if (etype == ETH_P_IP && skb->len >= LOOK_AHEAD_LEN) {
        if (((d[ETH_HLEN] & IPVH_VERSION_MASK) >> IPVH_VERSION_OFFSET) == IPVERSION)
            up = (uint8_t)((d[ETH_HLEN + 1] & IPTOS_PREC_MASK) >> IPTOS_PREC_OFFSET);
    } else if (etype == ETH_P_1X || etype == ETH_P_PRE_1X) {
        is1x = TRUE;
    }

    if (pucPriorityParam) *pucPriorityParam = up;
    if (pu4PacketLen)     *pu4PacketLen = skb->len;
    if (pucEthDestAddr)   memcpy(pucEthDestAddr, d, 6);
    if (pfgIs1X)          *pfgIs1X = is1x;
    if (pfgIsPAL)         *pfgIsPAL = FALSE;
    if (pucNetworkType)   *pucNetworkType = NETWORK_TYPE_AIS_INDEX;
    return TRUE;
}

VOID kalQueryTxChksumOffloadParam(IN PVOID pvPacket, OUT PUINT_8 pucFlag)
{
    (void)pvPacket;
    if (pucFlag) *pucFlag = 0;
}

/* ---- OID / ioctl synchronization ---- */
static void xnu_comp_init(struct completion *c)
{
    pthread_mutex_init(&c->m, NULL);
    pthread_cond_init(&c->c, NULL);
    c->done = 0;
}

static void xnu_comp_reset(struct completion *c)
{
    pthread_mutex_lock(&c->m);
    c->done = 0;
    pthread_mutex_unlock(&c->m);
}

static void xnu_comp_complete(struct completion *c)
{
    pthread_mutex_lock(&c->m);
    c->done = 1;
    pthread_cond_broadcast(&c->c);
    pthread_mutex_unlock(&c->m);
}

static int xnu_comp_wait_ms(struct completion *c, uint32_t timeout_ms)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct timespec ts;
    uint64_t end_us = (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec + (uint64_t)timeout_ms * 1000ULL;
    ts.tv_sec = (time_t)(end_us / 1000000ULL);
    ts.tv_nsec = (long)((end_us % 1000000ULL) * 1000ULL);

    pthread_mutex_lock(&c->m);
    while (!c->done) {
        int rc = pthread_cond_timedwait(&c->c, &c->m, &ts);
        if (rc == ETIMEDOUT) break;
    }
    int ok = c->done;
    pthread_mutex_unlock(&c->m);
    return ok ? 0 : -1;
}

WLAN_STATUS kalIoctl(IN P_GLUE_INFO_T prGlueInfo,
                     IN PFN_OID_HANDLER_FUNC pfnOidHandler,
                     IN PVOID pvInfoBuf,
                     IN UINT_32 u4InfoBufLen,
                     IN BOOLEAN fgRead,
                     IN BOOLEAN fgWaitResp,
                     IN BOOLEAN fgCmd,
                     IN BOOLEAN fgIsP2pOid,
                     OUT PUINT_32 pu4QryInfoLen)
{
    (void)fgCmd; (void)fgIsP2pOid;
    if (!prGlueInfo || !prGlueInfo->prAdapter || !pfnOidHandler)
        return WLAN_STATUS_FAILURE;

    pthread_mutex_lock(&prGlueInfo->ioctl_sem.m);

    P_GL_IO_REQ_T req = &prGlueInfo->OidEntry;
    memset(req, 0, sizeof(*req));
    req->prAdapter     = prGlueInfo->prAdapter;
    req->pfnOidHandler = pfnOidHandler;
    req->pvInfoBuf     = pvInfoBuf;
    req->u4InfoBufLen  = u4InfoBufLen;
    req->pu4QryInfoLen = pu4QryInfoLen;
    req->fgRead        = fgRead ? TRUE : FALSE;
    req->fgWaitResp    = fgWaitResp ? TRUE : FALSE;
    req->rStatus       = WLAN_STATUS_PENDING;

    xnu_comp_reset(&prGlueInfo->rPendComp);
    prGlueInfo->u4OidCompleteFlag = 0;
    prGlueInfo->u4PendFlag = 1;

    xnu_kal_signal_flag(prGlueInfo, GLUE_FLAG_OID_BIT);

    if (xnu_comp_wait_ms(&prGlueInfo->rPendComp, 10000) != 0) {
        fprintf(stderr, "KAL: kalIoctl timed out!\n");
        prGlueInfo->u4PendFlag = 0;
        pthread_mutex_unlock(&prGlueInfo->ioctl_sem.m);
        return WLAN_STATUS_FAILURE;
    }

    WLAN_STATUS st = req->rStatus;
    prGlueInfo->u4PendFlag = 0;
    pthread_mutex_unlock(&prGlueInfo->ioctl_sem.m);
    return st;
}

VOID kalOidComplete(IN P_GLUE_INFO_T prGlueInfo, IN BOOLEAN fgSetQuery,
                    IN UINT_32 u4SetQueryInfoLen, IN WLAN_STATUS rOidStatus)
{
    (void)fgSetQuery;
    if (!prGlueInfo) return;
    if (prGlueInfo->OidEntry.pu4QryInfoLen)
        *prGlueInfo->OidEntry.pu4QryInfoLen = u4SetQueryInfoLen;
    prGlueInfo->OidEntry.rStatus = rOidStatus;
    prGlueInfo->u4OidCompleteFlag = 1;
    xnu_comp_complete(&prGlueInfo->rPendComp);
}

VOID kalOidClearance(IN P_GLUE_INFO_T prGlueInfo)
{
    (void)prGlueInfo;
}

VOID kalOidCmdClearance(IN P_GLUE_INFO_T prGlueInfo)
{
    (void)prGlueInfo;
}

/* ---- Status, Scan, and Association Indications ---- */
ENUM_PARAM_MEDIA_STATE_T kalGetMediaStateIndicated(IN P_GLUE_INFO_T prGlueInfo)
{
    return prGlueInfo ? prGlueInfo->eParamMediaStateIndicated : PARAM_MEDIA_STATE_DISCONNECTED;
}

VOID kalSetMediaStateIndicated(IN P_GLUE_INFO_T prGlueInfo, IN ENUM_PARAM_MEDIA_STATE_T eParamMediaStateIndicate)
{
    if (prGlueInfo) prGlueInfo->eParamMediaStateIndicated = eParamMediaStateIndicate;
}

VOID kalIndicateStatusAndComplete(IN P_GLUE_INFO_T prGlueInfo, IN WLAN_STATUS eStatus,
                                  IN PVOID pvBuf, IN UINT_32 u4BufLen)
{
    (void)pvBuf; (void)u4BufLen;
    if (!prGlueInfo) return;
    if (eStatus == WLAN_STATUS_MEDIA_CONNECT) {
        prGlueInfo->eParamMediaStateIndicated = PARAM_MEDIA_STATE_CONNECTED;
        prGlueInfo->media_connected = 1;
        printf("WLAN: MEDIA CONNECTED!\n");
    } else if (eStatus == WLAN_STATUS_MEDIA_DISCONNECT) {
        prGlueInfo->eParamMediaStateIndicated = PARAM_MEDIA_STATE_DISCONNECTED;
        prGlueInfo->media_connected = 0;
        printf("WLAN: MEDIA DISCONNECTED\n");
    } else if (eStatus == WLAN_STATUS_SCAN_COMPLETE) {
        prGlueInfo->scan_done_flag = 1;
        xnu_comp_complete(&prGlueInfo->rScanComp);
    }
}

VOID kalScanDone(IN P_GLUE_INFO_T prGlueInfo, IN ENUM_KAL_NETWORK_TYPE_INDEX_T eNetTypeIdx, IN WLAN_STATUS status)
{
    (void)eNetTypeIdx;
    if (!prGlueInfo || !prGlueInfo->prAdapter) return;
    P_ADAPTER_T prAdapter = prGlueInfo->prAdapter;
    P_AIS_FSM_INFO_T prAisFsmInfo = &(prAdapter->rWifiVar.rAisFsmInfo);
    printf("KAL: kalScanDone status=0x%x bssList=%u rxPkts=%llu legalCh6=%d\n",
           (unsigned)status,
           (unsigned)prAdapter->rWifiVar.rScanInfo.rBSSDescList.u4NumElem,
           (unsigned long long)prAdapter->rRxCtrl.au8Statistics[RX_MPDU_TOTAL_COUNT],
           (int)rlmDomainIsLegalChannel(prAdapter, BAND_2G4, 6));
    scanReportBss2Cfg80211(prAdapter, BSS_TYPE_INFRASTRUCTURE, NULL);
    cnmTimerStopTimer(prAdapter, &prAisFsmInfo->rScanDoneTimer);
    kalIndicateStatusAndComplete(prGlueInfo, WLAN_STATUS_SCAN_COMPLETE, NULL, 0);
}

VOID kalIndicateBssInfo(IN P_GLUE_INFO_T prGlueInfo, IN PUINT_8 pucBeaconProbeResp,
                        IN UINT_32 u4FrameLen, IN UINT_8 ucChannelNum, IN INT_32 i4SignalStrength)
{
    (void)prGlueInfo;
    /* 802.11 Beacon/ProbeResp: 24B MAC hdr (BSSID at 16..21) + 12B fixed params (bi at 32..33, cap at 34..35) + IEs */
    if (!pucBeaconProbeResp || u4FrameLen < 36) return;
    const uint8_t *bssid = pucBeaconProbeResp + 16;
    uint8_t is_probe_resp = ((pucBeaconProbeResp[0] & 0xf0U) == 0x50U) ? 1U : 0U;
    uint16_t beacon_int = (uint16_t)(pucBeaconProbeResp[32] | (pucBeaconProbeResp[33] << 8));
    uint16_t cap = (uint16_t)(pucBeaconProbeResp[34] | (pucBeaconProbeResp[35] << 8));

    char ssid[33] = {0};
    uint8_t ssid_len = 0;
    uint8_t has_rsn = 0, has_wpa = 0;
    uint8_t rsn_ie[256];
    uint8_t rsn_ie_len = 0;

    uint32_t pos = 36;
    while (pos + 2 <= u4FrameLen) {
        uint8_t id  = pucBeaconProbeResp[pos];
        uint8_t len = pucBeaconProbeResp[pos + 1];
        if (pos + 2 + len > u4FrameLen) break;
        const uint8_t *val = pucBeaconProbeResp + pos + 2;
        if (id == 0 && len <= 32) {
            ssid_len = len;
            memcpy(ssid, val, len);
            ssid[len] = '\0';
        } else if (id == 48) {
            has_rsn = 1;
            rsn_ie_len = (len + 2 <= sizeof(rsn_ie)) ? (uint8_t)(len + 2) : 0;
            if (rsn_ie_len) memcpy(rsn_ie, pucBeaconProbeResp + pos, rsn_ie_len);
        } else if (id == 221 && len >= 4 && val[0] == 0x00 && val[1] == 0x50 && val[2] == 0xf2 && val[3] == 0x01) {
            has_wpa = 1;
        }
        pos += 2 + len;
    }

    pthread_mutex_lock(&g_scan_lock);
    int slot = -1;
    for (int i = 0; i < g_scan_bss_cnt; ++i) {
        if (memcmp(g_scan_bss[i].bssid, bssid, 6) == 0) { slot = i; break; }
    }
    if (slot < 0 && g_scan_bss_cnt < XNU_MAX_SCAN_BSS)
        slot = g_scan_bss_cnt++;
    if (slot >= 0) {
        xnu_scan_bss_t *e = &g_scan_bss[slot];
        memcpy(e->bssid, bssid, 6);
        if (ssid_len > 0 || e->ssid_len == 0) {
            memcpy(e->ssid, ssid, 33);
            e->ssid_len = ssid_len;
        }
        e->channel = ucChannelNum;
        e->rssi = i4SignalStrength;
        e->cap = cap;
        e->beacon_int = beacon_int ? beacon_int : 100;
        if (is_probe_resp) e->is_probe_resp = 1;
        e->seen_ms = xnu_get_time_ms();
        e->has_rsn |= has_rsn;
        e->has_wpa |= has_wpa;
        if (rsn_ie_len) {
            memcpy(e->rsn_ie, rsn_ie, rsn_ie_len);
            e->rsn_ie_len = rsn_ie_len;
        }
        /* Walk valid 802.11 TLV chain so truncated/trailing bytes never confuse Apple80211Parse*IE */
        uint32_t ie_max = u4FrameLen - 36U;
        if (ie_max > sizeof(e->raw_ies)) ie_max = sizeof(e->raw_ies);
        uint32_t ie_valid = 0;
        const uint8_t *ie_base = pucBeaconProbeResp + 36;
        while (ie_valid + 2 <= ie_max) {
            uint8_t elen = ie_base[ie_valid + 1];
            if (ie_valid + 2 + elen > ie_max) break;
            ie_valid += 2 + elen;
        }
        if (ie_valid > 0 && (e->raw_ies_len == 0 || is_probe_resp || ie_valid >= e->raw_ies_len)) {
            memcpy(e->raw_ies, ie_base, ie_valid);
            e->raw_ies_len = (uint16_t)ie_valid;
        }
    }
    pthread_mutex_unlock(&g_scan_lock);
}

VOID kalUpdateReAssocReqInfo(IN P_GLUE_INFO_T prGlueInfo, IN PUINT_8 pucFrameBody,
                             IN UINT_32 u4FrameBodyLen, IN BOOLEAN fgReassocRequest)
{
    (void)fgReassocRequest;
    if (!prGlueInfo || !pucFrameBody) return;
    UINT_32 n = u4FrameBodyLen < sizeof(prGlueInfo->aucReqIe) ? u4FrameBodyLen : sizeof(prGlueInfo->aucReqIe);
    memcpy(prGlueInfo->aucReqIe, pucFrameBody, n);
    prGlueInfo->u4ReqIeLength = n;
}

VOID kalUpdateReAssocRspInfo(IN P_GLUE_INFO_T prGlueInfo, IN PUINT_8 pucFrameBody, IN UINT_32 u4FrameBodyLen)
{
    if (!prGlueInfo || !pucFrameBody) return;
    UINT_32 n = u4FrameBodyLen < sizeof(prGlueInfo->aucRspIe) ? u4FrameBodyLen : sizeof(prGlueInfo->aucRspIe);
    memcpy(prGlueInfo->aucRspIe, pucFrameBody, n);
    prGlueInfo->u4RspIeLength = n;
}

VOID kalHandleAssocInfo(IN P_GLUE_INFO_T prGlueInfo, IN P_EVENT_ASSOC_INFO prAssocInfo)
{
    (void)prGlueInfo; (void)prAssocInfo;
}

VOID kalUpdateRSSI(IN P_GLUE_INFO_T prGlueInfo, IN ENUM_KAL_NETWORK_TYPE_INDEX_T eNetTypeIdx,
                   IN INT_8 cRssi, IN INT_8 cLinkQuality)
{
    (void)eNetTypeIdx; (void)cLinkQuality;
    if (prGlueInfo) prGlueInfo->i4RssiCache = cRssi;
}

/* ---- Miscellaneous stubs ---- */
extern BOOLEAN fgIsResetting;
BOOLEAN kalIsCardRemoved(IN P_GLUE_INFO_T prGlueInfo) { (void)prGlueInfo; return FALSE; }
BOOLEAN kalIsResetting(VOID) { return fgIsResetting; }
BOOLEAN kalWSCGetActiveState(IN P_GLUE_INFO_T prGlueInfo) { return prGlueInfo ? prGlueInfo->fgWpsActive : FALSE; }
UINT_32 kalRandomNumber(VOID) { return (UINT_32)rand(); }
VOID kalReadyOnChannel(IN P_GLUE_INFO_T g, IN UINT_64 c, IN ENUM_BAND_T b, IN ENUM_CHNL_EXT_T s, IN UINT_8 ch, IN UINT_32 d) { (void)g;(void)c;(void)b;(void)s;(void)ch;(void)d; }
VOID kalRemainOnChannelExpired(IN P_GLUE_INFO_T g, IN UINT_64 c, IN ENUM_BAND_T b, IN ENUM_CHNL_EXT_T s, IN UINT_8 ch) { (void)g;(void)c;(void)b;(void)s;(void)ch; }
VOID kalIndicateMgmtTxStatus(IN P_GLUE_INFO_T g, IN UINT_64 c, IN BOOLEAN a, IN PUINT_8 f, IN UINT_32 l) { (void)g;(void)c;(void)a;(void)f;(void)l; }
VOID kalIndicateRxMgmtFrame(IN P_GLUE_INFO_T g, IN P_SW_RFB_T r) { (void)g;(void)r; }
UINT_32 kalWriteToFile(const PUINT_8 pucPath, BOOLEAN fgDoAppend, PUINT_8 pucData, UINT_32 u4Size) { (void)pucPath;(void)fgDoAppend;(void)pucData;(void)u4Size; return 0; }

/* ---- Main tx_thread & WLAN IRQ thread ---- */
static void *xnu_tx_thread(void *arg)
{
    P_GLUE_INFO_T prGlueInfo = (P_GLUE_INFO_T)arg;
    P_QUE_T prTxQueue = &prGlueInfo->rTxQueue;
    P_QUE_T prCmdQue  = &prGlueInfo->rCmdQueue;
    GLUE_SPIN_LOCK_DECLARATION();

    while (1) {
        if (prGlueInfo->ulFlag & GLUE_FLAG_HALT)
            break;

        pthread_mutex_lock(&prGlueInfo->waitq.m);
        while (prGlueInfo->ulFlag == 0) {
            if (prGlueInfo->tickfn.active) {
                uint64_t now = (uint64_t)xnu_get_time_ms();
                if (now >= prGlueInfo->tickfn.expires_ms) {
                    prGlueInfo->tickfn.active = 0;
                    set_bit(GLUE_FLAG_TIMEOUT_BIT, &prGlueInfo->ulFlag);
                    break;
                }
                uint64_t diff_ms = prGlueInfo->tickfn.expires_ms - now;
                if (diff_ms > 500) diff_ms = 500;
                struct timeval tv;
                gettimeofday(&tv, NULL);
                uint64_t end_us = (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec + diff_ms * 1000ULL;
                struct timespec ts;
                ts.tv_sec = (time_t)(end_us / 1000000ULL);
                ts.tv_nsec = (long)((end_us % 1000000ULL) * 1000ULL);
                pthread_cond_timedwait(&prGlueInfo->waitq.c, &prGlueInfo->waitq.m, &ts);
                if (prGlueInfo->tickfn.active && (uint64_t)xnu_get_time_ms() >= prGlueInfo->tickfn.expires_ms) {
                    prGlueInfo->tickfn.active = 0;
                    set_bit(GLUE_FLAG_TIMEOUT_BIT, &prGlueInfo->ulFlag);
                }
            } else {
                pthread_cond_wait(&prGlueInfo->waitq.c, &prGlueInfo->waitq.m);
            }
        }
        pthread_mutex_unlock(&prGlueInfo->waitq.m);

        if (prGlueInfo->ulFlag & GLUE_FLAG_HALT)
            break;

        BOOLEAN fgNeedHwAccess = FALSE;

        /* 1. Handle WLAN HIF interrupt */
        if (test_and_clear_bit(GLUE_FLAG_INT_BIT, &prGlueInfo->ulFlag)) {
            if (!fgNeedHwAccess) {
                fgNeedHwAccess = TRUE;
                wlanAcquirePowerControl(prGlueInfo->prAdapter);
            }
            prGlueInfo->prAdapter->fgIsIntEnable = FALSE;
            if (!(prGlueInfo->ulFlag & GLUE_FLAG_HALT)) {
                wlanIST(prGlueInfo->prAdapter);
            }
            /* Re-enable GIC WLAN IRQ (one-shot in pe_mt6580.c) */
            if (prGlueInfo->xnu_bridge)
                wifi_bridge_wlan_irq_en((a1260_wifi_bridge_t *)prGlueInfo->xnu_bridge, 1);
        }

        /* 2. Handle synchronous OID request */
        if (test_and_clear_bit(GLUE_FLAG_OID_BIT, &prGlueInfo->ulFlag)) {
            P_GL_IO_REQ_T req = &prGlueInfo->OidEntry;
            if (!req->fgRead) {
                req->rStatus = wlanSetInformation(req->prAdapter, req->pfnOidHandler,
                                                  req->pvInfoBuf, req->u4InfoBufLen, req->pu4QryInfoLen);
            } else {
                req->rStatus = wlanQueryInformation(req->prAdapter, req->pfnOidHandler,
                                                    req->pvInfoBuf, req->u4InfoBufLen, req->pu4QryInfoLen);
            }
            if (req->rStatus != WLAN_STATUS_PENDING) {
                xnu_comp_complete(&prGlueInfo->rPendComp);
            } else {
                wlanoidTimeoutCheck(prGlueInfo->prAdapter, req->pfnOidHandler);
            }
        }

        /* 3. Handle Mbox, CMD queue, and TX packets */
        if (test_and_clear_bit(GLUE_FLAG_TXREQ_BIT, &prGlueInfo->ulFlag)) {
            wlanProcessMboxMessage(prGlueInfo->prAdapter);
            if (prCmdQue->u4NumElem > 0) {
                if (!fgNeedHwAccess) {
                    fgNeedHwAccess = TRUE;
                    wlanAcquirePowerControl(prGlueInfo->prAdapter);
                }
                wlanProcessCommandQueue(prGlueInfo->prAdapter, prCmdQue);
            }
            while (QUEUE_IS_NOT_EMPTY(prTxQueue)) {
                P_QUE_ENTRY_T entry = NULL;
                GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
                QUEUE_REMOVE_HEAD(prTxQueue, entry, P_QUE_ENTRY_T);
                GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
                if (!entry) break;
                struct sk_buff *skb = (struct sk_buff *)GLUE_GET_PKT_DESCRIPTOR(entry);
                if (wlanEnqueueTxPacket(prGlueInfo->prAdapter, (P_NATIVE_PACKET)skb) == WLAN_STATUS_RESOURCES) {
                    GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
                    QUEUE_INSERT_HEAD(prTxQueue, entry);
                    GLUE_RELEASE_SPIN_LOCK(prGlueInfo, SPIN_LOCK_TX_QUE);
                    break;
                }
            }
            if (wlanGetTxPendingFrameCount(prGlueInfo->prAdapter) > 0) {
                wlanTxPendingPackets(prGlueInfo->prAdapter, &fgNeedHwAccess);
            }
        }

        if (fgNeedHwAccess)
            wlanReleasePowerControl(prGlueInfo->prAdapter);

        /* 4. Handle cnmTimer timeout */
        if (test_and_clear_bit(GLUE_FLAG_TIMEOUT_BIT, &prGlueInfo->ulFlag)) {
            wlanTimerTimeoutCheck(prGlueInfo->prAdapter);
        }
    }

    kalFlushPendingTxPackets(prGlueInfo);
    xnu_comp_complete(&prGlueInfo->rHaltComp);
    return NULL;
}

static void *xnu_irq_thread(void *arg)
{
    P_GLUE_INFO_T prGlueInfo = (P_GLUE_INFO_T)arg;
    a1260_wifi_bridge_t *b = (a1260_wifi_bridge_t *)prGlueInfo->xnu_bridge;
    uint32_t seq = 0;

    wifi_bridge_wlan_irq_en(b, 1);
    while (!(prGlueInfo->ulFlag & GLUE_FLAG_HALT)) {
        uint32_t new_seq = seq;
        int rc = wifi_bridge_wait_irq(b, 2 /* WLAN */, seq, 250, &new_seq);
        if (prGlueInfo->ulFlag & GLUE_FLAG_HALT) break;
        if (rc == 0 && new_seq != seq) {
            seq = new_seq;
            if (prGlueInfo->u4ReadyFlag) {
                xnu_kal_signal_flag(prGlueInfo, GLUE_FLAG_INT_BIT);
            } else {
                wifi_bridge_wlan_irq_en(b, 1);
            }
        }
    }
    wifi_bridge_wlan_irq_en(b, 0);
    return NULL;
}

/* ---- High-level lifecycle API for mt6580_wifid.c ---- */
static void xnu_load_nvram_into_reginfo(P_GLUE_INFO_T prGlueInfo, P_REG_INFO_T prRegInfo)
{
    UINT_32 i, j;
    UINT_8 aucTmp[2];
    if (!kalCfgDataRead16(prGlueInfo, sizeof(WIFI_CFG_PARAM_STRUCT) - sizeof(UINT_16), (PUINT_16)aucTmp)) {
        prGlueInfo->fgNvramAvailable = FALSE;
        return;
    }
    prGlueInfo->fgNvramAvailable = TRUE;
    for (i = 0; i < PARAM_MAC_ADDR_LEN; i += 2)
        kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, aucMacAddress) + i,
                         (PUINT_16)(prRegInfo->aucMacAddr + i));
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, aucCountryCode[0]), (PUINT_16)aucTmp);
    prRegInfo->au2CountryCode[0] = aucTmp[0];
    prRegInfo->au2CountryCode[1] = aucTmp[1];
    for (i = 0; i < sizeof(TX_PWR_PARAM_T); i += 2)
        kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, rTxPwr) + i,
                         (PUINT_16)(((PUINT_8)&prRegInfo->rTxPwr) + i));
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, ucTxPwrValid), (PUINT_16)aucTmp);
    prRegInfo->ucTxPwrValid = aucTmp[0];
    prRegInfo->ucSupport5GBand = aucTmp[1];
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, uc2G4BwFixed20M), (PUINT_16)aucTmp);
    prRegInfo->uc2G4BwFixed20M = aucTmp[0];
    prRegInfo->uc5GBwFixed20M = aucTmp[1];
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, ucEnable5GBand), (PUINT_16)aucTmp);
    prRegInfo->ucEnable5GBand = aucTmp[0];
    for (i = 0; i < sizeof(prRegInfo->aucEFUSE); i += 2)
        kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, aucEFUSE) + i,
                         (PUINT_16)(prRegInfo->aucEFUSE + i));
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, fg2G4BandEdgePwrUsed), (PUINT_16)aucTmp);
    prRegInfo->fg2G4BandEdgePwrUsed = aucTmp[0];
    if (aucTmp[0]) {
        prRegInfo->cBandEdgeMaxPwrCCK = (INT_8)aucTmp[1];
        kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, cBandEdgeMaxPwrOFDM20), (PUINT_16)aucTmp);
        prRegInfo->cBandEdgeMaxPwrOFDM20 = (INT_8)aucTmp[0];
        prRegInfo->cBandEdgeMaxPwrOFDM40 = (INT_8)aucTmp[1];
    }
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, ucRegChannelListMap), (PUINT_16)aucTmp);
    prRegInfo->eRegChannelListMap = (ENUM_REG_CH_MAP_T)aucTmp[0];
    prRegInfo->ucRegChannelListIndex = aucTmp[1];
    if (prRegInfo->eRegChannelListMap == REG_CH_MAP_CUSTOMIZED) {
        for (i = 0; i < MAX_SUBBAND_NUM; ++i) {
            PUINT_8 dst = (PUINT_8)&prRegInfo->rDomainInfo.rSubBand[i];
            for (j = 0; j < 6; j += 2) {
                kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, aucRegSubbandInfo) + i * 6 + j, (PUINT_16)aucTmp);
                *dst++ = aucTmp[0];
                *dst++ = aucTmp[1];
            }
        }
    }
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, uc2GRssiCompensation), (PUINT_16)aucTmp);
    prRegInfo->uc2GRssiCompensation = aucTmp[0];
    prRegInfo->uc5GRssiCompensation = aucTmp[1];
    kalCfgDataRead16(prGlueInfo, OFFSET_OF(WIFI_CFG_PARAM_STRUCT, fgRssiCompensationValidbit), (PUINT_16)aucTmp);
    prRegInfo->fgRssiCompensationValidbit = aucTmp[0];
    prRegInfo->ucRxAntennanumber = aucTmp[1];
}

static struct net_device g_netdev;
static pthread_t g_tx_tid, g_irq_tid;

extern void xnu_hif_set_bridge(a1260_wifi_bridge_t *b);

P_GLUE_INFO_T xnu_wlan_start(a1260_wifi_bridge_t *b, const char *fw_dir,
                             void (*rx_eth_cb)(void *, const uint8_t *, uint32_t), void *rx_eth_ctx)
{
    xnu_hif_set_bridge(b);
    xnu_kal_set_fw_dir(fw_dir);

    P_GLUE_INFO_T g = (P_GLUE_INFO_T)calloc(1, sizeof(GLUE_INFO_T));
    if (!g) return NULL;
    g->xnu_bridge = b;
    g->rx_eth_cb  = rx_eth_cb;
    g->rx_eth_ctx = rx_eth_ctx;
    g->prDevHandler = &g_netdev;
    strcpy(g_netdev.name, "en0");
    g_netdev.priv = &g; /* netdev_priv points to P_GLUE_INFO_T* */

    for (int i = 0; i < SPIN_LOCK_NUM; ++i)
        spin_lock_init(&g->rSpinLock[i]);
    pthread_mutex_init(&g->ioctl_sem.m, NULL);
    pthread_mutex_init(&g->waitq.m, NULL);
    pthread_cond_init(&g->waitq.c, NULL);
    xnu_comp_init(&g->rScanComp);
    xnu_comp_init(&g->rHaltComp);
    xnu_comp_init(&g->rPendComp);
    QUEUE_INITIALIZE(&g->rCmdQueue);
    QUEUE_INITIALIZE(&g->rTxQueue);

    g->rHifInfo.ChipID = MTK_CHIP_ID_6580;
    g->rHifInfo.fgDmaEnable = FALSE;
    g->rHifInfo.McuRegBaseAddr = (UINT_8 *)(uintptr_t)CONN_MCU_DRV_BASE;
    g->eParamMediaStateIndicated = PARAM_MEDIA_STATE_DISCONNECTED;
    g->ePowerState = ParamDeviceStateD0;

    if (xnu_kal_load_nvram_file(g) != 0) {
        free(g);
        return NULL;
    }

    g->prAdapter = wlanAdapterCreate(g);
    if (!g->prAdapter) {
        fprintf(stderr, "WLAN: wlanAdapterCreate failed\n");
        free(g);
        return NULL;
    }
    kalOsTimerInitialize(g, NULL);
    g->prAdapter->u4CSUMFlags = 0;
    InitDefaultSetting(g->prAdapter);

    P_REG_INFO_T prRegInfo = &g->rRegInfo;
    memset(prRegInfo, 0, sizeof(*prRegInfo));
    prRegInfo->u4StartAddress = CFG_FW_START_ADDRESS;
    prRegInfo->u4LoadAddress  = CFG_FW_LOAD_ADDRESS;
    xnu_load_nvram_into_reginfo(g, prRegInfo);
    prRegInfo->u4PowerMode = Param_PowerModeCAM;
    prRegInfo->fgEnArpFilter = TRUE;

    PVOID fw_buf = NULL;
    UINT_32 fw_sz = 0;
    if (!kalFirmwareImageMapping(g, &fw_buf, &fw_sz)) {
        wlanAdapterDestroy(g->prAdapter);
        free(g);
        return NULL;
    }
    printf("WLAN: starting adapter with WIFI_RAM_CODE_6580 (%u bytes)...\n", fw_sz);
    fflush(stdout);

    WLAN_STATUS st = wlanAdapterStart(g->prAdapter, prRegInfo, fw_buf, fw_sz);
    kalFirmwareImageUnmapping(g, NULL, fw_buf);
    if (st != WLAN_STATUS_SUCCESS) {
        fprintf(stderr, "WLAN: wlanAdapterStart failed (0x%08x)\n", st);
        glDumpConnSysCpuInfo(g);
        wlanAdapterDestroy(g->prAdapter);
        free(g);
        return NULL;
    }

    g->u4ReadyFlag = 1;
    g->fgIsRegistered = TRUE;
    pthread_create(&g_tx_tid, NULL, xnu_tx_thread, g);
    pthread_create(&g_irq_tid, NULL, xnu_irq_thread, g);

    /* Wait briefly for queued startup CMDs to drain, then query real FW MAC via OID
     * (works around upstream wlan_lib.c:2137 passing WIFI_CMD_T header to nicCmdEventQueryAddress) */
    usleep(250000);
    uint8_t fw_mac[6] = {0};
    UINT_32 qlen = 0;
    WLAN_STATUS mst = kalIoctl(g, wlanoidQueryCurrentAddr, fw_mac, sizeof(fw_mac),
                               TRUE, TRUE, TRUE, FALSE, &qlen);
    printf("WLAN: synced FW MAC (st=0x%x): %02x:%02x:%02x:%02x:%02x:%02x\n",
           (unsigned)mst, fw_mac[0], fw_mac[1], fw_mac[2], fw_mac[3], fw_mac[4], fw_mac[5]);

    printf("WLAN: adapter started and threads running!\n");
    fflush(stdout);
    return g;
}

void xnu_wlan_stop(P_GLUE_INFO_T g)
{
    if (!g) return;
    g->u4ReadyFlag = 0;
    xnu_kal_signal_flag(g, GLUE_FLAG_HALT_BIT);
    pthread_join(g_irq_tid, NULL);
    pthread_join(g_tx_tid, NULL);
    wlanAdapterStop(g->prAdapter);
    wlanAdapterDestroy(g->prAdapter);
    free(g);
}

int xnu_wlan_send_eth(P_GLUE_INFO_T g, const uint8_t *buf, uint32_t len)
{
    if (!g || !g->u4ReadyFlag || !buf || len < ETH_HLEN || len > 1600)
        return -1;
    PUINT_8 data = NULL;
    struct sk_buff *skb = (struct sk_buff *)kalPacketAlloc(g, len, &data);
    if (!skb) return -1;
    memcpy(data, buf, len);
    skb->tail = data + len;
    skb->len  = len;

    uint16_t etype = (uint16_t)((buf[12] << 8) | buf[13]);
    if (etype == ETH_P_1X || etype == ETH_P_PRE_1X) {
        GLUE_SET_PKT_FLAG_1X(skb);
    }
    GLUE_SET_PKT_HEADER_LEN(skb, ETH_HLEN);
    GLUE_SET_PKT_FRAME_LEN(skb, len);
    GLUE_SET_PKT_ARRIVAL_TIME(skb, xnu_get_time_ms());

    if (wlanProcessSecurityFrame(g->prAdapter, (P_NATIVE_PACKET)skb) == FALSE) {
        GLUE_INC_REF_CNT(g->i4TxPendingFrameNum);
        GLUE_SPIN_LOCK_DECLARATION();
        GLUE_ACQUIRE_SPIN_LOCK(g, SPIN_LOCK_TX_QUE);
        QUEUE_INSERT_TAIL(&g->rTxQueue, (P_QUE_ENTRY_T)GLUE_GET_PKT_QUEUE_ENTRY(skb));
        GLUE_RELEASE_SPIN_LOCK(g, SPIN_LOCK_TX_QUE);
    } else {
        GLUE_INC_REF_CNT(g->i4TxPendingSecurityFrameNum);
    }
    kalSetEvent(g);
    return 0;
}

int xnu_wlan_scan_sync_ssid(P_GLUE_INFO_T g, const char *ssid, uint32_t ssid_len, uint32_t timeout_ms)
{
    if (!g || !g->u4ReadyFlag) return -1;
    xnu_scan_reset();
    g->scan_done_flag = 0;
    xnu_comp_reset(&g->rScanComp);

    PARAM_SCAN_REQUEST_EXT_T req;
    memset(&req, 0, sizeof(req));
    if (ssid && ssid_len > 0 && ssid_len <= 32) {
        req.rSsid.u4SsidLen = ssid_len;
        memcpy(req.rSsid.aucSsid, ssid, ssid_len);
    }
    UINT_32 set_len = 0;
    WLAN_STATUS st = kalIoctl(g, wlanoidSetBssidListScanExt, &req, sizeof(req),
                              FALSE, FALSE, TRUE, FALSE, &set_len);
    if (st != WLAN_STATUS_SUCCESS && st != WLAN_STATUS_PENDING) {
        fprintf(stderr, "WLAN: scan OID failed (0x%08x)\n", st);
        return -1;
    }
    if (xnu_comp_wait_ms(&g->rScanComp, timeout_ms) != 0) {
        fprintf(stderr, "WLAN: scan wait timed out (%u ms), got %d APs so far\n",
                timeout_ms, xnu_scan_get_count());
    }
    return xnu_scan_get_count();
}

int xnu_wlan_scan_sync(P_GLUE_INFO_T g, uint32_t timeout_ms)
{
    return xnu_wlan_scan_sync_ssid(g, NULL, 0, timeout_ms);
}

int xnu_scan_find_target(const char *ssid, const uint8_t req_bssid[6],
                         uint8_t bssid_out[6], uint8_t *ch_out,
                         uint8_t *has_rsn_out, uint8_t *group_cipher_out, int32_t *rssi_out)
{
    int have_bssid = 0;
    if (req_bssid) {
        for (int k = 0; k < 6; ++k) if (req_bssid[k] != 0) { have_bssid = 1; break; }
    }
    pthread_mutex_lock(&g_scan_lock);
    int best = -1;
    for (int i = 0; i < g_scan_bss_cnt; ++i) {
        if (have_bssid && memcmp(g_scan_bss[i].bssid, req_bssid, 6) == 0) {
            best = i;
            break;
        }
        if (!have_bssid && ssid && strcmp(g_scan_bss[i].ssid, ssid) == 0) {
            if (best < 0 || g_scan_bss[i].rssi > g_scan_bss[best].rssi)
                best = i;
        }
    }
    if (best < 0 && have_bssid && ssid && ssid[0]) {
        for (int i = 0; i < g_scan_bss_cnt; ++i) {
            if (strcmp(g_scan_bss[i].ssid, ssid) == 0) {
                if (best < 0 || g_scan_bss[i].rssi > g_scan_bss[best].rssi)
                    best = i;
            }
        }
    }
    if (best < 0) {
        pthread_mutex_unlock(&g_scan_lock);
        return -1;
    }
    xnu_scan_bss_t *e = &g_scan_bss[best];
    if (bssid_out) memcpy(bssid_out, e->bssid, 6);
    if (ch_out) *ch_out = e->channel;
    if (has_rsn_out) *has_rsn_out = e->has_rsn;
    if (rssi_out) *rssi_out = e->rssi;
    if (group_cipher_out) {
        if (e->rsn_ie_len >= 8 && e->rsn_ie[0] == 0x30)
            *group_cipher_out = e->rsn_ie[7];
        else
            *group_cipher_out = 4;
    }
    pthread_mutex_unlock(&g_scan_lock);
    return 0;
}

int xnu_scan_find_ssid(const char *ssid, uint8_t bssid_out[6], uint8_t *ch_out,
                       uint8_t *has_rsn_out, uint8_t *group_cipher_out)
{
    return xnu_scan_find_target(ssid, NULL, bssid_out, ch_out, has_rsn_out, group_cipher_out, NULL);
}

int xnu_wlan_disconnect(P_GLUE_INFO_T g)
{
    if (!g || !g->prAdapter) return -1;
    UINT_32 u4BufLen = 0;
    WLAN_STATUS st = kalIoctl(g, wlanoidSetDisassociate, NULL, 0,
                              FALSE, FALSE, TRUE, FALSE, &u4BufLen);
    g->media_connected = 0;
    g->eParamMediaStateIndicated = PARAM_MEDIA_STATE_DISCONNECTED;
    return (st == WLAN_STATUS_SUCCESS || st == WLAN_STATUS_PENDING) ? 0 : -1;
}

int32_t xnu_wlan_get_rssi(P_GLUE_INFO_T g)
{
    if (!g || !g->prAdapter || !g->media_connected) return -95;
    PARAM_RSSI rssi = 0;
    UINT_32 qlen = 0;
    WLAN_STATUS st = kalIoctl(g, wlanoidQueryRssi, &rssi, sizeof(rssi),
                              TRUE, TRUE, TRUE, FALSE, &qlen);
    if (st == WLAN_STATUS_SUCCESS && rssi < 0 && rssi > -110)
        return (int32_t)rssi;
    if (g->i4RssiCache < 0 && g->i4RssiCache > -110)
        return (int32_t)g->i4RssiCache;
    return -50;
}

void xnu_wlan_get_mac(P_GLUE_INFO_T g, uint8_t mac_out[6])
{
    if (!g || !mac_out) return;
    if (g->prAdapter)
        memcpy(mac_out, g->prAdapter->rMyMacAddr, 6);
    else if (g->prDevHandler)
        memcpy(mac_out, g->prDevHandler->dev_addr, 6);
}

int xnu_wlan_is_connected(P_GLUE_INFO_T g)
{
    return (g && g->media_connected) ? 1 : 0;
}

uint8_t xnu_wlan_get_assoc_rsn_ie(P_GLUE_INFO_T g, uint8_t *out, uint8_t max_len)
{
    if (!g || !out || g->u4ReqIeLength < 2) return 0;
    const uint8_t *buf = g->aucReqIe;
    uint32_t total = g->u4ReqIeLength;
    uint32_t pos = 0;
    while (pos + 2 <= total) {
        uint8_t id  = buf[pos];
        uint8_t len = buf[pos + 1];
        if (pos + 2 + len > total) break;
        if (id == 48 && (uint32_t)(len + 2) <= max_len) {
            memcpy(out, buf + pos, (size_t)len + 2);
            return (uint8_t)(len + 2);
        }
        pos += 2 + len;
    }
    return 0;
}

int xnu_wlan_connect(P_GLUE_INFO_T g, const char *ssid, const uint8_t bssid[6],
                     uint8_t ch, int is_wpa2, uint8_t group_cipher)
{
    if (!g || !g->prAdapter || !ssid) return -1;
    UINT_32 u4BufLen = 0;

    ENUM_PARAM_OP_MODE_T eOpMode = NET_TYPE_INFRA;
    kalIoctl(g, wlanoidSetInfrastructureMode, &eOpMode, sizeof(eOpMode),
             FALSE, FALSE, TRUE, FALSE, &u4BufLen);

    memset(&g->rWpaInfo, 0, sizeof(g->rWpaInfo));
    ENUM_PARAM_AUTH_MODE_T eAuthMode;
    ENUM_PARAM_ENCRYPTION_STATUS_T eEncStatus;

    if (is_wpa2) {
        uint32_t grp_suite = (group_cipher == 2) ? WLAN_CIPHER_SUITE_TKIP : WLAN_CIPHER_SUITE_CCMP;
        g->rWpaInfo.u4WpaVersion     = 2; /* WPA2 */
        g->rWpaInfo.u4AuthAlg        = 1; /* OPEN */
        g->rWpaInfo.u4CipherPairwise = 16; /* CCMP */
        g->rWpaInfo.u4CipherGroup    = (group_cipher == 2) ? 8 : 16;
        g->rWpaInfo.fgPrivacyInvoke  = TRUE;

        g->prAdapter->rWifiVar.rConnSettings.rRsnInfo.u4GroupKeyCipherSuite = grp_suite;
        g->prAdapter->rWifiVar.rConnSettings.rRsnInfo.au4PairwiseKeyCipherSuite[0] = WLAN_CIPHER_SUITE_CCMP;
        g->prAdapter->rWifiVar.rConnSettings.rRsnInfo.au4AuthKeyMgtSuite[0] = WLAN_AKM_SUITE_PSK;

        eAuthMode  = AUTH_MODE_WPA2_PSK;
        eEncStatus = ENUM_ENCRYPTION3_ENABLED; /* AES-CCMP */
    } else {
        g->rWpaInfo.fgPrivacyInvoke = FALSE;
        eAuthMode  = AUTH_MODE_OPEN;
        eEncStatus = ENUM_ENCRYPTION_DISABLED;
    }

    kalIoctl(g, wlanoidSetAuthMode, &eAuthMode, sizeof(eAuthMode),
             FALSE, FALSE, FALSE, FALSE, &u4BufLen);
    kalIoctl(g, wlanoidSetEncryptionStatus, &eEncStatus, sizeof(eEncStatus),
             FALSE, FALSE, FALSE, FALSE, &u4BufLen);

    PARAM_CONNECT_T conn;
    memset(&conn, 0, sizeof(conn));
    conn.u4CenterFreq = (ch >= 1 && ch <= 13) ? (2407U + (uint32_t)ch * 5U) : (ch == 14 ? 2484U : 0U);
    conn.pucBssid     = (PUINT_8)bssid;
    conn.pucSsid      = (PUINT_8)ssid;
    conn.u4SsidLen    = (UINT_32)strlen(ssid);

    g->media_connected = 0;
    WLAN_STATUS st = kalIoctl(g, wlanoidSetConnect, &conn, sizeof(conn),
                              FALSE, FALSE, TRUE, FALSE, &u4BufLen);
    if (st != WLAN_STATUS_SUCCESS && st != WLAN_STATUS_PENDING) {
        fprintf(stderr, "WLAN: wlanoidSetConnect failed (0x%08x)\n", st);
        return -1;
    }
    return 0;
}

int xnu_wlan_add_key(P_GLUE_INFO_T g, int pairwise, uint8_t key_idx,
                     const uint8_t mac[6], const uint8_t *key, uint32_t key_len)
{
    if (!g || !g->prAdapter || !key || key_len == 0 || key_len > 32) return -1;
    PARAM_KEY_T rKey;
    memset(&rKey, 0, sizeof(rKey));
    rKey.u4KeyIndex = key_idx;

    if (pairwise && mac) {
        memcpy(rKey.arBSSID, mac, 6);
        rKey.u4KeyIndex |= BIT(31) | BIT(30); /* TX + Pairwise */
    } else {
        memset(rKey.arBSSID, 0xff, 6);
    }

    memcpy(rKey.aucKeyMaterial, key, key_len);
    if (key_len == 32) {
        /* TKIP MIC TX/RX half swap matching mtk_cfg80211_add_key */
        uint8_t t1[8], t2[8];
        memcpy(t1, key + 16, 8);
        memcpy(t2, key + 24, 8);
        memcpy(rKey.aucKeyMaterial + 16, t2, 8);
        memcpy(rKey.aucKeyMaterial + 24, t1, 8);
    }

    rKey.u4KeyLength = key_len;
    rKey.u4Length = (UINT_32)offsetof(PARAM_KEY_T, aucKeyMaterial) + key_len;

    UINT_32 u4BufLen = 0;
    WLAN_STATUS st = kalIoctl(g, wlanoidSetAddKey, &rKey, rKey.u4Length,
                              FALSE, FALSE, TRUE, FALSE, &u4BufLen);
    printf("WLAN: add_key pairwise=%d idx=%u len=%u -> 0x%x\n",
           pairwise, key_idx, key_len, (unsigned)st);
    return (st == WLAN_STATUS_SUCCESS) ? 0 : -1;
}
