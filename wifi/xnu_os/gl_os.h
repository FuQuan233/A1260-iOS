/*
 * POSIX / Darwin (iOS 6.1.3 userspace) OS abstraction header overriding
 * MediaTek MT6580 Gen2 WLAN Linux gl_os.h so all 35 upstream core files
 * (common/, nic/, mgmt/) compile unmodified into mt6580_wifid.
 */
#ifndef _GL_OS_H
#define _GL_OS_H

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* Avoid collision with wlan_lib.c's internal INT_8 atoi(UCHAR ch) helper */
#define atoi mtk_wlan_atoi

/* ---- Basic Linux kernel types & helpers ---- */
typedef uint8_t  u8,  __u8;
typedef uint16_t u16, __u16, __be16, __le16;
typedef uint32_t u32, __u32, __be32, __le32;
typedef uint64_t u64, __u64, __be64, __le64;
typedef int8_t   s8,  __s8;
typedef int16_t  s16, __s16;
typedef int32_t  s32, __s32;
typedef int64_t  s64, __s64;
typedef uint32_t dma_addr_t;
typedef int      irqreturn_t;
typedef uint32_t gfp_t;
typedef uint32_t __wsum;

#define __user
#define __iomem
#define __init
#define __exit
#define __maybe_unused __attribute__((unused))
#define __packed       __attribute__((packed))
#define __aligned(x)   __attribute__((aligned(x)))
#define likely(x)      __builtin_expect(!!(x), 1)
#define unlikely(x)    __builtin_expect(!!(x), 0)
#define IRQ_HANDLED    1
#define IRQ_NONE       0
#define GFP_KERNEL     0
#define GFP_ATOMIC     0
#define HZ             1000
#define USEC_PER_MSEC  1000UL
#define MSEC_PER_SEC   1000UL
#define NSEC_PER_MSEC  1000000ULL
#define ETH_ALEN       6
#define IFNAMSIZ       16
#define MAX_ERRNO      4095
#define IS_ERR_VALUE(x) unlikely((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline int IS_ERR(const void *ptr) { return IS_ERR_VALUE((unsigned long)ptr); }
static inline void *ERR_PTR(long error) { return (void *)error; }
static inline long PTR_ERR(const void *ptr) { return (long)ptr; }

#define KERN_EMERG   ""
#define KERN_ALERT   ""
#define KERN_CRIT    ""
#define KERN_ERR     ""
#define KERN_WARNING ""
#define KERN_NOTICE  ""
#define KERN_INFO    ""
#define KERN_DEBUG   ""
#define KERN_CONT    ""

#ifndef BIT
#define BIT(n)       (1U << (n))
#endif
#ifndef BIT_ULL
#define BIT_ULL(n)   (1ULL << (n))
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef ALIGN
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))
#endif
#ifndef container_of
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))
#endif
#ifndef FIELD_SIZEOF
#define FIELD_SIZEOF(t, f) (sizeof(((t *)0)->f))
#endif

#define __constant_htons(x) ((uint16_t)((((uint16_t)(x) & 0xff00U) >> 8) | (((uint16_t)(x) & 0x00ffU) << 8)))
#define __constant_ntohs(x) __constant_htons(x)
#define cpu_to_le16(x) ((uint16_t)(x))
#define le16_to_cpu(x) ((uint16_t)(x))
#define cpu_to_le32(x) ((uint32_t)(x))
#define le32_to_cpu(x) ((uint32_t)(x))
#define cpu_to_be16(x) htons(x)
#define be16_to_cpu(x) ntohs(x)
#define cpu_to_be32(x) htonl(x)
#define be32_to_cpu(x) ntohl(x)

#define LINUX_VERSION_CODE 0x060c00
#define KERNEL_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + (c))
#define MODULE_LICENSE(x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define EXPORT_SYMBOL(x)
#define EXPORT_SYMBOL_GPL(x)

/* ---- Memory allocation & barriers ---- */
static inline void *kmalloc(size_t sz, gfp_t g) { (void)g; return malloc(sz ? sz : 1); }
static inline void *kzalloc(size_t sz, gfp_t g) { (void)g; return calloc(1, sz ? sz : 1); }
static inline void *vmalloc(size_t sz) { return malloc(sz ? sz : 1); }
static inline void *vzalloc(size_t sz) { return calloc(1, sz ? sz : 1); }
static inline void kfree(const void *p) { free((void *)p); }
static inline void vfree(const void *p) { free((void *)p); }
#define mb()  __sync_synchronize()
#define rmb() __sync_synchronize()
#define wmb() __sync_synchronize()
#define smp_mb() __sync_synchronize()

/* ---- Logging & assertions ---- */
extern int xnu_wlan_log_level;
static inline int printk(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
    return r;
}
#define pr_info  printk
#define pr_err   printk
#define pr_warn  printk
#define pr_debug printk
#define BUG()    do { fprintf(stderr, "WLAN BUG at %s:%d\n", __FILE__, __LINE__); abort(); } while (0)
#define BUG_ON(c) do { if (unlikely(c)) BUG(); } while (0)
#define WARN_ON(c) (unlikely(c) ? (fprintf(stderr, "WLAN WARN at %s:%d\n", __FILE__, __LINE__), 1) : 0)
#define WARN_ON_ONCE(c) WARN_ON(c)
#define panic(...) do { fprintf(stderr, __VA_ARGS__); abort(); } while (0)

/* ---- Time / jiffies / delays ---- */
extern uint32_t xnu_get_time_ms(void);
extern uint64_t xnu_get_time_us(void);
#define jiffies ((unsigned long)xnu_get_time_ms())
static inline uint32_t jiffies_to_msecs(unsigned long j) { return (uint32_t)j; }
static inline unsigned long msecs_to_jiffies(uint32_t m) { return (unsigned long)m; }
static inline int time_before(unsigned long a, unsigned long b) { return ((long)(a - b) < 0); }
static inline int time_after(unsigned long a, unsigned long b) { return time_before(b, a); }
static inline int time_before_eq(unsigned long a, unsigned long b) { return ((long)(a - b) <= 0); }
static inline int time_after_eq(unsigned long a, unsigned long b) { return time_before_eq(b, a); }
static inline void udelay(unsigned long us) { usleep((useconds_t)us); }
static inline void mdelay(unsigned long ms) { usleep((useconds_t)(ms * 1000UL)); }
static inline void msleep(unsigned int ms)  { usleep((useconds_t)(ms * 1000U)); }
static inline void usleep_range(unsigned long lo, unsigned long hi) { (void)hi; usleep((useconds_t)lo); }
static inline void do_gettimeofday(struct timeval *tv) { gettimeofday(tv, NULL); }
struct timespec64 { int64_t tv_sec; long tv_nsec; };
static inline void ktime_get_boottime_ts64(struct timespec64 *ts)
{
    uint64_t us = xnu_get_time_us();
    ts->tv_sec = (int64_t)(us / 1000000ULL);
    ts->tv_nsec = (long)((us % 1000000ULL) * 1000ULL);
}
static inline uint64_t ktime_get_boottime_ns(void) { return xnu_get_time_us() * 1000ULL; }
static inline uint64_t sched_clock(void) { return xnu_get_time_us() * 1000ULL; }
static inline uint64_t div_u64(uint64_t n, uint32_t d) { return d ? (n / d) : 0; }
#define do_div(n, base) ({ uint32_t __r = (uint32_t)((n) % (base)); (n) = (n) / (base); __r; })

/* ---- Atomics & bitops ---- */
typedef struct { volatile int counter; } atomic_t;
#define ATOMIC_INIT(i) { (i) }
static inline int atomic_read(const atomic_t *v) { return __sync_add_and_fetch((volatile int *)&v->counter, 0); }
static inline void atomic_set(atomic_t *v, int i) { v->counter = i; __sync_synchronize(); }
static inline int atomic_inc_return(atomic_t *v) { return __sync_add_and_fetch(&v->counter, 1); }
static inline int atomic_dec_return(atomic_t *v) { return __sync_sub_and_fetch(&v->counter, 1); }
static inline void atomic_inc(atomic_t *v) { __sync_add_and_fetch(&v->counter, 1); }
static inline void atomic_dec(atomic_t *v) { __sync_sub_and_fetch(&v->counter, 1); }
static inline void atomic_add(int i, atomic_t *v) { __sync_add_and_fetch(&v->counter, i); }
static inline void atomic_sub(int i, atomic_t *v) { __sync_sub_and_fetch(&v->counter, i); }
static inline void set_bit(int nr, volatile unsigned long *addr) { __sync_fetch_and_or(addr, 1UL << nr); }
static inline void clear_bit(int nr, volatile unsigned long *addr) { __sync_fetch_and_and(addr, ~(1UL << nr)); }
static inline int test_bit(int nr, const volatile unsigned long *addr) { return ((*addr) >> nr) & 1; }
static inline int test_and_set_bit(int nr, volatile unsigned long *addr)
{
    unsigned long m = 1UL << nr;
    return (__sync_fetch_and_or(addr, m) & m) != 0;
}
static inline int test_and_clear_bit(int nr, volatile unsigned long *addr)
{
    unsigned long m = 1UL << nr;
    return (__sync_fetch_and_and(addr, ~m) & m) != 0;
}
static inline unsigned long simple_strtoul(const char *cp, char **endp, unsigned int base) { return strtoul(cp, endp, (int)base); }
static inline long simple_strtol(const char *cp, char **endp, unsigned int base) { return strtol(cp, endp, (int)base); }
static inline char *strnchr(const char *s, size_t count, int c)
{
    for (; count-- && *s != '\0'; ++s) if (*s == (char)c) return (char *)s;
    return NULL;
}
static inline void get_random_bytes(void *buf, int nbytes)
{
    uint8_t *p = (uint8_t *)buf;
    for (int i = 0; i < nbytes; ++i) p[i] = (uint8_t)(rand() & 0xff);
}
static inline uint32_t random32(void) { return (uint32_t)rand(); }
static inline uint32_t prandom_u32(void) { return (uint32_t)rand(); }
static inline unsigned long copy_from_user(void *to, const void *from, unsigned long n) { memcpy(to, from, n); return 0; }
static inline unsigned long copy_to_user(void *to, const void *from, unsigned long n) { memcpy(to, from, n); return 0; }
static inline void eth_random_addr(uint8_t *addr)
{
    get_random_bytes(addr, 6);
    addr[0] &= 0xfe;
    addr[0] |= 0x02;
}
static inline int is_valid_ether_addr(const uint8_t *addr)
{
    return !(addr[0] & 1) && (addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]);
}

/* ---- Locks, completions, waitqueues, timers ---- */
typedef pthread_mutex_t spinlock_t;
static inline void spin_lock_init(spinlock_t *l)
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(l, &attr);
    pthread_mutexattr_destroy(&attr);
}
#define spin_lock(l)               pthread_mutex_lock(l)
#define spin_unlock(l)             pthread_mutex_unlock(l)
#define spin_lock_bh(l)            pthread_mutex_lock(l)
#define spin_unlock_bh(l)          pthread_mutex_unlock(l)
#define spin_lock_irqsave(l, f)    do { (void)(f); pthread_mutex_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); pthread_mutex_unlock(l); } while (0)
#define in_interrupt()             (0)

struct semaphore { pthread_mutex_t m; };
struct completion { pthread_mutex_t m; pthread_cond_t c; int done; };
typedef struct { pthread_mutex_t m; pthread_cond_t c; } wait_queue_head_t;
struct work_struct { int dummy; };
struct task_struct { pthread_t tid; uint32_t flags; };
struct timer_list {
    uint64_t expires_ms;
    int      active;
    void (*fn)(unsigned long);
    unsigned long data;
};
struct wakeup_source { int dummy; };
struct firmware { size_t size; const uint8_t *data; };
struct clk { int dummy; };
struct device { int dummy; };
struct kfifo { int dummy; };
struct cdev { int dummy; };
struct proc_dir_entry { int dummy; };

/* ---- Lightweight sk_buff & net_device / wireless stubs ---- */
struct net_device_stats {
    unsigned long rx_packets, tx_packets, rx_bytes, tx_bytes;
    unsigned long rx_errors, tx_errors, rx_dropped, tx_dropped;
    unsigned long multicast, collisions;
};
struct iw_statistics { int dummy; };
struct net_device {
    char name[IFNAMSIZ];
    uint8_t dev_addr[ETH_ALEN];
    void *priv;
    struct net_device_stats stats;
};
static inline void *netdev_priv(const struct net_device *dev) { return dev ? dev->priv : NULL; }

struct sk_buff {
    struct sk_buff *next, *prev;
    struct net_device *dev;
    uint8_t  cb[48];
    uint8_t *head;
    uint8_t *data;
    uint8_t *tail;
    uint8_t *end;
    uint32_t len;
    uint16_t protocol;
    uint8_t  ip_summed;
    uint8_t  priority;
    uint32_t capacity;
};
#define CHECKSUM_NONE         0
#define CHECKSUM_UNNECESSARY  1
#define CHECKSUM_COMPLETE     2
#define CHECKSUM_PARTIAL      3

struct cfg80211_scan_request { int dummy; };
struct cfg80211_sched_scan_request { int dummy; };
struct cfg80211_bss { int dummy; };
struct ieee80211_channel { int band; int center_freq; int hw_value; };
enum nl80211_band { NL80211_BAND_2GHZ = 0, NL80211_BAND_5GHZ = 1 };
enum nl80211_iftype { NL80211_IFTYPE_UNSPECIFIED = 0, NL80211_IFTYPE_ADHOC = 1, NL80211_IFTYPE_STATION = 2, NL80211_IFTYPE_AP = 3 };
#define WLAN_CIPHER_SUITE_USE_GROUP 0x000FAC00
#define WLAN_CIPHER_SUITE_WEP40     0x000FAC01
#define WLAN_CIPHER_SUITE_TKIP      0x000FAC02
#define WLAN_CIPHER_SUITE_CCMP      0x000FAC04
#define WLAN_CIPHER_SUITE_WEP104    0x000FAC05
#define WLAN_CIPHER_SUITE_AES_CMAC  0x000FAC06
#define WLAN_AKM_SUITE_8021X        0x000FAC01
#define WLAN_AKM_SUITE_PSK          0x000FAC02
#define IW_ENCODE_SEQ_MAX_SIZE      8
#define ETH_P_IPV6                  0x86DD
#define ETH_P_8021Q                 0x8100
#define MAX_ADDR_LEN                32
#define NET_IP_ALIGN                2

/* ---- MT6580 Driver OS-dependent flags & constants (exact match to upstream gl_os.h) ---- */
#define CFG_MAX_WLAN_DEVICES                    1
#define CFG_MAX_TXQ_NUM                         4
#define CFG_USE_SPIN_LOCK_BOTTOM_HALF           0
#define CFG_TX_PADDING_SMALL_ETH_PACKET         0
#define CFG_TX_STOP_NETIF_QUEUE_THRESHOLD       256
#define CFG_TX_STOP_NETIF_PER_QUEUE_THRESHOLD   256
#define CFG_TX_START_NETIF_PER_QUEUE_THRESHOLD  128

#define ETH_P_1X                                0x888E
#define IPTOS_PREC_OFFSET                       5
#define USER_PRIORITY_DEFAULT                   0
#define ETH_WPI_1X                              0x88B4
#define ETH_HLEN                                14
#define ETH_TYPE_LEN_OFFSET                     12
#define ETH_P_IP                                0x0800
#define ETH_P_PRE_1X                            0x88C7
#define ETH_P_ARP                               0x0806
#define ARP_PRO_REQ                             1
#define ARP_PRO_RSP                             2
#define IPVERSION                               4
#define IP_HEADER_LEN                           20
#define IP_PRO_ICMP                             0x01
#define IP_PRO_UDP                              0x11
#define IP_PRO_TCP                              0x06
#define UDP_PORT_DHCPS                          0x43
#define UDP_PORT_DHCPC                          0x44
#define UDP_PORT_DNS                            0x35
#define IPVH_VERSION_OFFSET                     4
#define IPVH_VERSION_MASK                       0xF0
#define IPTOS_PREC_MASK                         0xE0
#define SOURCE_PORT_LEN                         2
#define LOOK_AHEAD_LEN                          (ETH_HLEN + IP_HEADER_LEN + SOURCE_PORT_LEN)
#define ETH_LLC_OFFSET                          (ETH_HLEN)
#define ETH_LLC_LEN                             3
#define ETH_LLC_DSAP_SNAP                       0xAA
#define ETH_LLC_SSAP_SNAP                       0xAA
#define ETH_LLC_CONTROL_UNNUMBERED_INFORMATION  0x03
#define ETH_SNAP_OFFSET                         (ETH_HLEN + ETH_LLC_LEN)
#define ETH_SNAP_LEN                            5
#define ETH_SNAP_BT_SIG_OUI_0                   0x00
#define ETH_SNAP_BT_SIG_OUI_1                   0x19
#define ETH_SNAP_BT_SIG_OUI_2                   0x58
#define BOW_PROTOCOL_ID_SECURITY_FRAME          0x0003
#define CHIP_NAME                               "MT6580"
#define DRV_NAME                                "[MT6580]: "
#define CONFIG_ANDROID                          0
#define CFG_CFG80211_IE_BUF_LEN                 (512)
#define GLUE_INFO_WSCIE_LENGTH                  500

#include "version.h"
#include "config.h"
#include "gl_typedef.h"
#include "typedef.h"
#include "queue.h"
#include "gl_kal.h"
#include "hif.h"
#if CFG_CHIP_RESET_SUPPORT
#include "gl_rst.h"
#endif
#if (CFG_SUPPORT_TDLS == 1)
#include "tdls_extr.h"
#endif
#include "debug.h"
#include "wlan_lib.h"
#include "wlan_oid.h"

extern BOOLEAN fgIsBusAccessFailed;

#define GLUE_FLAG_HALT                  BIT(0)
#define GLUE_FLAG_INT                   BIT(1)
#define GLUE_FLAG_OID                   BIT(2)
#define GLUE_FLAG_TIMEOUT               BIT(3)
#define GLUE_FLAG_TXREQ                 BIT(4)
#define GLUE_FLAG_SUB_MOD_INIT          BIT(5)
#define GLUE_FLAG_SUB_MOD_EXIT          BIT(6)
#define GLUE_FLAG_SUB_MOD_MULTICAST     BIT(7)
#define GLUE_FLAG_FRAME_FILTER          BIT(8)
#define GLUE_FLAG_FRAME_FILTER_AIS      BIT(9)
#define GLUE_FLAG_HIF_LOOPBK_AUTO       BIT(10)
#define GLUE_FLAG_HALT_BIT              (0)
#define GLUE_FLAG_INT_BIT               (1)
#define GLUE_FLAG_OID_BIT               (2)
#define GLUE_FLAG_TIMEOUT_BIT           (3)
#define GLUE_FLAG_TXREQ_BIT             (4)
#define GLUE_FLAG_SUB_MOD_INIT_BIT      (5)
#define GLUE_FLAG_SUB_MOD_EXIT_BIT      (6)
#define GLUE_FLAG_SUB_MOD_MULTICAST_BIT (7)
#define GLUE_FLAG_FRAME_FILTER_BIT      (8)
#define GLUE_FLAG_FRAME_FILTER_AIS_BIT  (9)
#define GLUE_FLAG_HIF_LOOPBK_AUTO_BIT   (10)

typedef struct _GL_WPA_INFO_T {
    UINT_32 u4WpaVersion;
    UINT_32 u4KeyMgmt;
    UINT_32 u4CipherGroup;
    UINT_32 u4CipherPairwise;
    UINT_32 u4AuthAlg;
    BOOLEAN fgPrivacyInvoke;
#if CFG_SUPPORT_802_11W
    UINT_32 u4Mfp;
#endif
} GL_WPA_INFO_T, *P_GL_WPA_INFO_T;

typedef enum _ENUM_RSSI_TRIGGER_TYPE {
    ENUM_RSSI_TRIGGER_NONE,
    ENUM_RSSI_TRIGGER_GREATER,
    ENUM_RSSI_TRIGGER_LESS,
    ENUM_RSSI_TRIGGER_TRIGGERED,
    ENUM_RSSI_TRIGGER_NUM
} ENUM_RSSI_TRIGGER_TYPE;

typedef struct _GL_IO_REQ_T {
    QUE_ENTRY_T rQueEntry;
    BOOLEAN fgRead;
    BOOLEAN fgWaitResp;
#if CFG_ENABLE_WIFI_DIRECT
    BOOLEAN fgIsP2pOid;
#endif
    P_ADAPTER_T prAdapter;
    PFN_OID_HANDLER_FUNC pfnOidHandler;
    PVOID pvInfoBuf;
    UINT_32 u4InfoBufLen;
    PUINT_32 pu4QryInfoLen;
    WLAN_STATUS rStatus;
    UINT_32 u4Flag;
} GL_IO_REQ_T, *P_GL_IO_REQ_T;

typedef struct _GL_P2P_INFO_T GL_P2P_INFO_T, *P_GL_P2P_INFO_T;

struct _GLUE_INFO_T {
    struct net_device *prDevHandler;
    INT_32 i4DevIdx;
    struct net_device_stats rNetDevStats;
    struct iw_statistics rIwStats;
    spinlock_t rSpinLock[SPIN_LOCK_NUM];
    struct semaphore ioctl_sem;
    UINT_64 u8Cookie;
    ULONG ulFlag;
    UINT_32 u4PendFlag;
    UINT_32 u4OidCompleteFlag;
    UINT_32 u4ReadyFlag;
    UINT_32 u4OsMgmtFrameFilter;
    INT_32 ai4TxPendingFrameNumPerQueue[4][CFG_MAX_TXQ_NUM];
    INT_32 i4TxPendingFrameNum;
    INT_32 i4TxPendingSecurityFrameNum;
    GL_IO_REQ_T OidEntry;
    REG_INFO_T rRegInfo;
    struct firmware *prFw;
    GL_HIF_INFO_T rHifInfo;
    GL_WPA_INFO_T rWpaInfo;
    P_ADAPTER_T prAdapter;
    ENUM_PARAM_MEDIA_STATE_T eParamMediaStateIndicated;
    PARAM_DEVICE_POWER_STATE ePowerState;
    struct completion rScanComp;
    struct completion rHaltComp;
    struct completion rPendComp;
    WLAN_STATUS rPendStatus;
    QUE_T rTxQueue;
    QUE_T rCmdQueue;
    wait_queue_head_t waitq;
    struct task_struct *main_thread;
    bool cfg_connected;
    bool cfg_connecting;
    struct timer_list tickfn;
    void (*timer_handler)(unsigned long);
#if CFG_SUPPORT_EXT_CONFIG
    UINT_16 au2ExtCfg[256];
    UINT_32 u4ExtCfgLength;
#endif
    UINT_8 aucWapiAssocInfoIEs[42];
    UINT_16 u2WapiAssocInfoIESz;
    BOOLEAN fgWpsActive;
    UINT_8 aucWSCIE[GLUE_INFO_WSCIE_LENGTH];
    UINT_16 u2WSCIELen;
    UINT_8 aucWSCAssocInfoIE[200];
    UINT_16 u2WSCAssocInfoIELen;
    BOOLEAN fgNvramAvailable;
    BOOLEAN fgMcrAccessAllowed;
    BOOLEAN fgIsMacAddrOverride;
    PARAM_MAC_ADDRESS rMacAddrOverride;
    SET_TXPWR_CTRL_T rTxPwr;
    struct cfg80211_scan_request *prScanRequest;
    struct cfg80211_sched_scan_request *prSchedScanRequest;
    BOOLEAN fgIsRegistered;
    UINT_32 u4RspIeLength;
    UINT_8 aucRspIe[CFG_CFG80211_IE_BUF_LEN];
    UINT_32 u4ReqIeLength;
    UINT_8 aucReqIe[CFG_CFG80211_IE_BUF_LEN];
    KAL_WAKE_LOCK_T rAhbIsrWakeLock;
    BOOLEAN fgPoorlinkValid;
    UINT_64 u8Statistic[2];
    UINT_64 u8TotalFailCnt;
    UINT_32 u4LinkspeedThreshold;
    INT_32 i4RssiThreshold;
    INT_32 i4RssiCache;
    UINT_32 u4LinkSpeedCache;

    /* XNU userspace bridge context */
    void *xnu_bridge;
    int   scan_done_flag;
    int   media_connected;
    void (*rx_eth_cb)(void *ctx, const uint8_t *buf, uint32_t len);
    void *rx_eth_ctx;
};

typedef irqreturn_t(*PFN_WLANISR) (int irq, void *dev_id, void *regs);
typedef void (*PFN_LINUX_TIMER_FUNC) (unsigned long);

#define GLUE_SPIN_LOCK_DECLARATION()                        unsigned long __u4Flags = 0
#define GLUE_ACQUIRE_SPIN_LOCK(prGlueInfo, rLockCategory)   \
    do { if ((rLockCategory) < SPIN_LOCK_NUM) spin_lock_irqsave(&(prGlueInfo)->rSpinLock[rLockCategory], __u4Flags); } while (0)
#define GLUE_RELEASE_SPIN_LOCK(prGlueInfo, rLockCategory)   \
    do { if ((rLockCategory) < SPIN_LOCK_NUM) spin_unlock_irqrestore(&(prGlueInfo)->rSpinLock[rLockCategory], __u4Flags); } while (0)
#define GLUE_ACQUIRE_THE_SPIN_LOCK(prLock)                  spin_lock_irqsave(prLock, __u4Flags)
#define GLUE_RELEASE_THE_SPIN_LOCK(prLock)                  spin_unlock_irqrestore(prLock, __u4Flags)

#define GLUE_CB_OFFSET 4
#define GLUE_GET_PKT_QUEUE_ENTRY(_p)            (&(((struct sk_buff *)(_p))->cb[0]))
#define GLUE_GET_PKT_DESCRIPTOR(_prQueueEntry)  ((P_NATIVE_PACKET)((ULONG)(_prQueueEntry) - offsetof(struct sk_buff, cb[0])))
#define GLUE_SET_PKT_FLAG_802_11(_p)            (*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4])) |= BIT(7))
#define GLUE_SET_PKT_FLAG_1X(_p)                (*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4])) |= BIT(6))
#define GLUE_SET_PKT_FLAG_PAL(_p)               (*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4])) |= BIT(5))
#define GLUE_SET_PKT_FLAG_P2P(_p)               (*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4])) |= BIT(4))
#define GLUE_SET_PKT_TID(_p, _tid)              (*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4])) |= (((UINT_8)((_tid) & (BITS(0, 3))))))
#define GLUE_SET_PKT_FRAME_LEN(_p, _len)        (*((PUINT_16)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+6])) = (UINT_16)(_len))
#define GLUE_GET_PKT_FRAME_LEN(_p)              (*((PUINT_16)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+6])))
#define GLUE_GET_PKT_IS_802_11(_p)              ((*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4]))) & BIT(7))
#define GLUE_GET_PKT_IS_1X(_p)                  ((*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4]))) & BIT(6))
#define GLUE_GET_PKT_TID(_p)                    ((*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4]))) & BITS(0, 3))
#define GLUE_GET_PKT_IS_PAL(_p)                 ((*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4]))) & BIT(5))
#define GLUE_GET_PKT_IS_P2P(_p)                 ((*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+4]))) & BIT(4))
#define GLUE_SET_PKT_HEADER_LEN(_p, _l)         (*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+5])) = (UINT_8)(_l))
#define GLUE_GET_PKT_HEADER_LEN(_p)             (*((PUINT_8)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+5])))
#define GLUE_SET_PKT_ARRIVAL_TIME(_p, _t)       (*((POS_SYSTIME)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+8])) = (OS_SYSTIME)(_t))
#define GLUE_GET_PKT_ARRIVAL_TIME(_p)           (*((POS_SYSTIME)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+8])))
#define GLUE_SET_PKT_XTIME(_p, _t)              (*((UINT_64 *)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+16])) = (UINT_64)(_t))
#define GLUE_GET_PKT_XTIME(_p)                  (*((UINT_64 *)&(((struct sk_buff *)(_p))->cb[GLUE_CB_OFFSET+16])))

#define GLUE_CHK_DEV(prDev)                     ((prDev && *((P_GLUE_INFO_T *)netdev_priv(prDev))) ? TRUE : FALSE)
#define GLUE_SET_EVENT(pr)                      kalSetEvent(pr)
#define GLUE_INC_REF_CNT(_refCount)             atomic_inc((atomic_t *)&(_refCount))
#define GLUE_DEC_REF_CNT(_refCount)             atomic_dec((atomic_t *)&(_refCount))
#define DbgPrint(...)

#endif /* _GL_OS_H */
