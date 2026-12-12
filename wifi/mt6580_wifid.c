/*
 * mt6580_wifid — Native iOS 6.1.3 userspace Wi-Fi daemon for MT6580 CONNSYS + AHB WLAN.
 *
 * Modes:
 *   mt6580_wifid --scan
 *   mt6580_wifid --connect <SSID> [PASS] [--httpd <PORT>] [--static <IP> <MASK> <GW>]
 */

#include "mt6580_wifi_bridge.h"
#include "wpa2_psk.h"
#include "en0_net.h"
#include "apple80211_xnu.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

/* From xnu_kal.c */
typedef struct _GLUE_INFO_T *P_GLUE_INFO_T;
extern P_GLUE_INFO_T xnu_wlan_start(a1260_wifi_bridge_t *b, const char *fw_dir,
                                    void (*rx_eth_cb)(void *, const uint8_t *, uint32_t), void *rx_eth_ctx);
extern void    xnu_wlan_stop(P_GLUE_INFO_T g);
extern int     xnu_wlan_scan_sync(P_GLUE_INFO_T g, uint32_t timeout_ms);
extern int     xnu_scan_get_entry(int idx, uint8_t bssid[6], char ssid[33],
                                  uint8_t *ch, int32_t *rssi, uint16_t *cap,
                                  uint8_t *has_rsn, uint8_t *has_wpa);
extern int     xnu_scan_find_ssid(const char *ssid, uint8_t bssid_out[6], uint8_t *ch_out,
                                  uint8_t *has_rsn_out, uint8_t *group_cipher_out);
extern int     xnu_wlan_connect(P_GLUE_INFO_T g, const char *ssid, const uint8_t bssid[6],
                                uint8_t ch, int is_wpa2, uint8_t group_cipher);
extern int     xnu_wlan_add_key(P_GLUE_INFO_T g, int pairwise, uint8_t key_idx,
                                const uint8_t mac[6], const uint8_t *key, uint32_t key_len);
extern int     xnu_wlan_send_eth(P_GLUE_INFO_T g, const uint8_t *buf, uint32_t len);
extern void    xnu_wlan_get_mac(P_GLUE_INFO_T g, uint8_t mac_out[6]);
extern int     xnu_wlan_is_connected(P_GLUE_INFO_T g);
extern uint8_t xnu_wlan_get_assoc_rsn_ie(P_GLUE_INFO_T g, uint8_t *out, uint8_t max_len);

static volatile int g_stop = 0;
static void on_sig(int sig) { (void)sig; g_stop = 1; }

/* ---- Async EAPOL worker queue (prevents calling kalIoctl inside tx_thread) ---- */
#define EAPOL_Q_CAP 16
typedef struct {
    uint8_t  data[512];
    uint32_t len;
} eapol_item_t;

typedef struct {
    a1260_wifi_bridge_t *bridge;
    P_GLUE_INFO_T        glue;
    int                  use_wpa2;
    wpa2_ctx_t           wpa2;
    dhcp_ctx_t           dhcp;
    int                  dhcp_enabled;

    pthread_mutex_t      eq_lock;
    pthread_cond_t       eq_cond;
    eapol_item_t         eq[EAPOL_Q_CAP];
    int                  eq_head, eq_tail;

    uint64_t             rx_frames;
    uint64_t             tx_frames;
} daemon_ctx_t;

static int cb_wlan_tx(void *ctx, const uint8_t *eth, uint32_t len)
{
    daemon_ctx_t *d = (daemon_ctx_t *)ctx;
    return xnu_wlan_send_eth(d->glue, eth, len);
}

static int cb_wpa2_set_key(void *ctx, int pairwise, uint8_t key_idx,
                           const uint8_t *mac, const uint8_t *key, uint32_t key_len)
{
    daemon_ctx_t *d = (daemon_ctx_t *)ctx;
    return xnu_wlan_add_key(d->glue, pairwise, key_idx, mac, key, key_len);
}

static void on_rx_eth(void *ctx, const uint8_t *buf, uint32_t len)
{
    daemon_ctx_t *d = (daemon_ctx_t *)ctx;
    if (!d || !buf || len < 14) return;

    uint16_t etype = (uint16_t)((buf[12] << 8) | buf[13]);
    if (etype == 0x888EU && d->use_wpa2 && len <= sizeof(d->eq[0].data)) {
        pthread_mutex_lock(&d->eq_lock);
        int nxt = (d->eq_head + 1) % EAPOL_Q_CAP;
        if (nxt != d->eq_tail) {
            memcpy(d->eq[d->eq_head].data, buf, len);
            d->eq[d->eq_head].len = len;
            d->eq_head = nxt;
            pthread_cond_signal(&d->eq_cond);
        }
        pthread_mutex_unlock(&d->eq_lock);
        return;
    }

    if (d->dhcp_enabled && d->dhcp.state != 3) {
        dhcp_rx_eth(&d->dhcp, buf, len);
    }

    wifi_bridge_en0_rx(d->bridge, buf, len);
    d->rx_frames++;
}

static void *eapol_thread(void *arg)
{
    daemon_ctx_t *d = (daemon_ctx_t *)arg;
    while (!g_stop) {
        eapol_item_t item;
        int got = 0;
        pthread_mutex_lock(&d->eq_lock);
        while (!g_stop && d->eq_head == d->eq_tail) {
            struct timespec ts;
            struct timeval tv;
            gettimeofday(&tv, NULL);
            ts.tv_sec = tv.tv_sec + 1;
            ts.tv_nsec = tv.tv_usec * 1000L;
            pthread_cond_timedwait(&d->eq_cond, &d->eq_lock, &ts);
        }
        if (d->eq_head != d->eq_tail) {
            item = d->eq[d->eq_tail];
            d->eq_tail = (d->eq_tail + 1) % EAPOL_Q_CAP;
            got = 1;
        }
        pthread_mutex_unlock(&d->eq_lock);

        if (got) {
            /* Update exact AssocReq RSN IE on first M1 if captured by driver */
            uint8_t ie[64];
            uint8_t ielen = xnu_wlan_get_assoc_rsn_ie(d->glue, ie, sizeof(ie));
            if (ielen > 0 && !d->wpa2.ptk_ready) {
                memcpy(d->wpa2.rsn_ie, ie, ielen);
                d->wpa2.rsn_ie_len = ielen;
            }
            wpa2_rx_eapol(&d->wpa2, item.data, item.len);
        }
    }
    return NULL;
}

static void *en0_tx_thread(void *arg)
{
    daemon_ctx_t *d = (daemon_ctx_t *)arg;
    uint8_t buf[1600];
    while (!g_stop) {
        uint32_t out_len = 0;
        int rc = wifi_bridge_en0_tx_dequeue(d->bridge, buf, sizeof(buf), 200, &out_len);
        if (rc == 0 && out_len >= 14) {
            if (xnu_wlan_send_eth(d->glue, buf, out_len) == 0)
                d->tx_frames++;
        }
    }
    return NULL;
}

/* ---- Optional tiny high-speed HTTP PUT/GET file server (for fast LAN transfer) ---- */
static void handle_http_client(int cfd)
{
    char hdr[4096];
    size_t hlen = 0;
    char *body_start = NULL;
    while (hlen + 1 < sizeof(hdr)) {
        ssize_t n = read(cfd, hdr + hlen, sizeof(hdr) - 1 - hlen);
        if (n <= 0) break;
        hlen += (size_t)n;
        hdr[hlen] = '\0';
        body_start = strstr(hdr, "\r\n\r\n");
        if (body_start) { body_start += 4; break; }
    }
    if (!body_start) { close(cfd); return; }

    char method[16] = {0}, path[512] = {0};
    if (sscanf(hdr, "%15s %511s", method, path) != 2 || path[0] != '/') {
        const char *r = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
        (void)write(cfd, r, strlen(r));
        close(cfd);
        return;
    }

    if (strcmp(method, "PUT") == 0) {
        long long content_len = -1;
        const char *cl = strcasestr(hdr, "Content-Length:");
        if (cl) content_len = atoll(cl + 15);
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            const char *r = "HTTP/1.1 500 Open Failed\r\nContent-Length: 0\r\n\r\n";
            (void)write(cfd, r, strlen(r));
            close(cfd);
            return;
        }
        size_t pre = hlen - (size_t)(body_start - hdr);
        long long written = 0;
        if (pre > 0) {
            ssize_t w = write(fd, body_start, pre);
            if (w > 0) written += w;
        }
        uint8_t io[32768];
        while (content_len < 0 || written < content_len) {
            size_t want = sizeof(io);
            if (content_len >= 0 && (long long)want > (content_len - written))
                want = (size_t)(content_len - written);
            ssize_t n = read(cfd, io, want);
            if (n <= 0) break;
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(fd, io + off, (size_t)(n - off));
                if (w <= 0) break;
                off += w;
            }
            written += off;
        }
        close(fd);
        char resp[256];
        int rl = snprintf(resp, sizeof(resp),
                          "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\n\r\nOK %lld %s\n",
                          snprintf(NULL, 0, "OK %lld %s\n", written, path), written, path);
        (void)write(cfd, resp, (size_t)rl);
        printf("HTTPD: PUT %s (%lld bytes)\n", path, written);
    } else if (strcmp(method, "GET") == 0) {
        int fd = open(path, O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) != 0) {
            if (fd >= 0) close(fd);
            const char *r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
            (void)write(cfd, r, strlen(r));
            close(cfd);
            return;
        }
        char resp[256];
        int rl = snprintf(resp, sizeof(resp),
                          "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lld\r\n\r\n",
                          (long long)st.st_size);
        (void)write(cfd, resp, (size_t)rl);
        uint8_t io[32768];
        ssize_t n;
        while ((n = read(fd, io, sizeof(io))) > 0) {
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(cfd, io + off, (size_t)(n - off));
                if (w <= 0) { n = -1; break; }
                off += w;
            }
            if (n < 0) break;
        }
        close(fd);
        printf("HTTPD: GET %s (%lld bytes)\n", path, (long long)st.st_size);
    } else {
        const char *r = "HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\n\r\n";
        (void)write(cfd, r, strlen(r));
    }
    close(cfd);
}

static void *httpd_thread(void *arg)
{
    int port = *(int *)arg;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { perror("httpd socket"); return NULL; }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_len = sizeof(sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = INADDR_ANY;
    if (bind(s, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(s, 8) != 0) {
        perror("httpd bind/listen");
        close(s);
        return NULL;
    }
    printf("HTTPD: listening on 0.0.0.0:%d (PUT /path to upload, GET /path to download)\n", port);
    while (!g_stop) {
        fd_set rfds;
        FD_ZERO(&rfds); FD_SET(s, &rfds);
        struct timeval tv = { 0, 500000 };
        if (select(s + 1, &rfds, NULL, NULL, &tv) > 0) {
            int c = accept(s, NULL, NULL);
            if (c >= 0) handle_http_client(c);
        }
    }
    close(s);
    return NULL;
}

int main(int argc, char **argv)
{
    const char *fw_dir = "/etc/firmware";
    const char *ssid = NULL;
    const char *pass = NULL;
    const char *cfg_path = NULL;
    const char *static_ip = NULL, *static_mask = NULL, *static_gw = NULL;
    char cfg_ssid[128] = {0}, cfg_pass[128] = {0};
    int do_scan = 0;
    int ios_driver = 0;
    int httpd_port = 0;
    int daemonize = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--scan") == 0) {
            do_scan = 1;
        } else if (strcmp(argv[i], "--ios-driver") == 0) {
            ios_driver = 1;
        } else if (strcmp(argv[i], "--fw-dir") == 0 && i + 1 < argc) {
            fw_dir = argv[++i];
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            cfg_path = argv[++i];
        } else if (strcmp(argv[i], "--connect") == 0 && i + 1 < argc) {
            ssid = argv[++i];
            if (i + 1 < argc && strncmp(argv[i + 1], "--", 2) != 0)
                pass = argv[++i];
        } else if (strcmp(argv[i], "--httpd") == 0 && i + 1 < argc) {
            httpd_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--daemon") == 0) {
            daemonize = 1;
        } else if (strcmp(argv[i], "--static") == 0 && i + 3 < argc) {
            static_ip = argv[++i];
            static_mask = argv[++i];
            static_gw = argv[++i];
        }
    }
    if (cfg_path) {
        FILE *fp = fopen(cfg_path, "r");
        if (!fp) { fprintf(stderr, "mt6580_wifid: failed to open %s\n", cfg_path); return 1; }
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            size_t l = strlen(line);
            while (l > 0 && (line[l-1] == '\n' || line[l-1] == '\r')) line[--l] = '\0';
            if (strncmp(line, "ssid=", 5) == 0) {
                strncpy(cfg_ssid, line + 5, sizeof(cfg_ssid) - 1);
                ssid = cfg_ssid;
            } else if (strncmp(line, "pass=", 5) == 0) {
                strncpy(cfg_pass, line + 5, sizeof(cfg_pass) - 1);
                pass = cfg_pass;
            } else if (strncmp(line, "httpd=", 6) == 0 && !httpd_port) {
                httpd_port = atoi(line + 6);
            }
        }
        fclose(fp);
    }
    if (!ssid && !do_scan && !ios_driver) do_scan = 1;

    if (daemonize) {
        /* Gracefully terminate any previous mt6580_wifid instance */
        FILE *pf = fopen("/tmp/mt6580_wifid.pid", "r");
        if (pf) {
            int old_pid = 0;
            if (fscanf(pf, "%d", &old_pid) == 1 && old_pid > 1) {
                kill((pid_t)old_pid, SIGTERM);
                for (int w = 0; w < 30 && kill((pid_t)old_pid, 0) == 0; ++w)
                    usleep(100000);
                if (kill((pid_t)old_pid, 0) == 0) {
                    kill((pid_t)old_pid, SIGKILL);
                    usleep(200000);
                }
            }
            fclose(pf);
        }
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 1; }
        if (pid > 0) {
            FILE *wf = fopen("/tmp/mt6580_wifid.pid", "w");
            if (wf) { fprintf(wf, "%d\n", (int)pid); fclose(wf); }
            printf("mt6580_wifid: spawned background daemon pid=%d (log /tmp/wifi.log)\n", (int)pid);
            return 0;
        }
        setsid();
        int lfd = open("/tmp/wifi.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lfd >= 0) {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            close(lfd);
        }
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IONBF, 0);
    srand((unsigned)time(NULL) ^ (unsigned)getpid());

    a1260_wifi_bridge_t b;
    if (wifi_bridge_open(&b) != 0) {
        fprintf(stderr, "mt6580_wifid: failed to open MT6580WiFiBridge\n");
        return 1;
    }

    if (mt6580_wmt_bringup_wifi(&b, fw_dir) != 0) {
        fprintf(stderr, "mt6580_wifid: WMT bring-up failed\n");
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 1;
    }

    daemon_ctx_t d;
    memset(&d, 0, sizeof(d));
    d.bridge = &b;
    pthread_mutex_init(&d.eq_lock, NULL);
    pthread_cond_init(&d.eq_cond, NULL);

    d.glue = xnu_wlan_start(&b, fw_dir, on_rx_eth, &d);
    if (!d.glue) {
        fprintf(stderr, "mt6580_wifid: WLAN adapter start failed\n");
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 1;
    }

    /* Always run initial scan so MT6580 BSS table is fresh */
    printf("mt6580_wifid: running 2.4 GHz Wi-Fi scan...\n");
    int n = xnu_wlan_scan_sync(d.glue, 8000);
    printf("mt6580_wifid: scan complete — found %d AP(s):\n", n);
    for (int i = 0; i < n; ++i) {
        uint8_t bssid[6], ch = 0, rsn = 0, wpa = 0;
        char ap_ssid[33];
        int32_t rssi = 0;
        uint16_t cap = 0;
        if (xnu_scan_get_entry(i, bssid, ap_ssid, &ch, &rssi, &cap, &rsn, &wpa) == 0) {
            const char *sec = rsn ? (wpa ? "WPA/WPA2" : "WPA2") : (wpa ? "WPA" : ((cap & 0x0010) ? "WEP" : "OPEN"));
            printf("  [%2d] %02x:%02x:%02x:%02x:%02x:%02x  ch=%2u  rssi=%4d dBm  %-8s  \"%s\"\n",
                   i + 1, bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
                   ch, (int)rssi, sec, ap_ssid[0] ? ap_ssid : "<hidden>");
        }
    }

    if (ios_driver) {
        uint8_t sta_mac[6] = {0};
        xnu_wlan_get_mac(d.glue, sta_mac);
        wifi_bridge_en0_set_mac(&b, sta_mac);

        pthread_t eapol_tid = 0, tx_tid = 0, http_tid = 0;
        pthread_create(&eapol_tid, NULL, eapol_thread, &d);
        pthread_create(&tx_tid, NULL, en0_tx_thread, &d);
        if (httpd_port > 0) {
            pthread_create(&http_tid, NULL, httpd_thread, &httpd_port);
        }

        apple80211_xnu_cfg_t acfg;
        memset(&acfg, 0, sizeof(acfg));
        acfg.bridge          = &b;
        acfg.glue            = d.glue;
        acfg.stop_flag       = &g_stop;
        acfg.use_wpa2_ptr    = &d.use_wpa2;
        acfg.wpa2_ptr        = &d.wpa2;
        acfg.wlan_tx_cb      = cb_wlan_tx;
        acfg.wpa2_set_key_cb = cb_wpa2_set_key;
        acfg.cb_ctx          = &d;
        acfg.rx_frames_ptr   = &d.rx_frames;
        acfg.tx_frames_ptr   = &d.tx_frames;

        printf("mt6580_wifid: entering native iOS 6.1.3 Apple80211 driver mode...\n");
        apple80211_xnu_run(&acfg);

        printf("mt6580_wifid: shutting down iOS driver (rx=%llu tx=%llu)...\n",
               (unsigned long long)d.rx_frames, (unsigned long long)d.tx_frames);
        wifi_bridge_en0_set_link(&b, 0);
        if (http_tid) pthread_join(http_tid, NULL);
        pthread_join(tx_tid, NULL);
        pthread_join(eapol_tid, NULL);
        xnu_wlan_stop(d.glue);
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 0;
    }

    if (!ssid) {
        xnu_wlan_stop(d.glue);
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 0;
    }

    /* Locate target AP */
    uint8_t target_bssid[6] = {0};
    uint8_t target_ch = 0, has_rsn = 0, grp_cipher = 4;
    if (xnu_scan_find_ssid(ssid, target_bssid, &target_ch, &has_rsn, &grp_cipher) != 0) {
        fprintf(stderr, "mt6580_wifid: SSID \"%s\" not found in scan results\n", ssid);
        xnu_wlan_stop(d.glue);
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 1;
    }

    uint8_t sta_mac[6] = {0};
    xnu_wlan_get_mac(d.glue, sta_mac);
    wifi_bridge_en0_set_mac(&b, sta_mac);

    int is_wpa2 = (pass && pass[0] != '\0');
    d.use_wpa2 = is_wpa2;

    pthread_t eapol_tid = 0, tx_tid = 0, http_tid = 0;
    if (is_wpa2) {
        printf("mt6580_wifid: deriving WPA2-PSK PMK (PBKDF2-SHA1 x4096) for \"%s\"...\n", ssid);
        wpa2_init(&d.wpa2, ssid, strlen(ssid), pass, sta_mac, target_bssid,
                  NULL, 0, cb_wlan_tx, cb_wpa2_set_key, &d);
        pthread_create(&eapol_tid, NULL, eapol_thread, &d);
    }

    printf("mt6580_wifid: connecting to \"%s\" (%02x:%02x:%02x:%02x:%02x:%02x ch=%u %s grp=%u)...\n",
           ssid, target_bssid[0], target_bssid[1], target_bssid[2],
           target_bssid[3], target_bssid[4], target_bssid[5],
           target_ch, is_wpa2 ? "WPA2-PSK" : "OPEN", grp_cipher);

    if (xnu_wlan_connect(d.glue, ssid, target_bssid, target_ch, is_wpa2, grp_cipher) != 0) {
        fprintf(stderr, "mt6580_wifid: connect OID failed\n");
        g_stop = 1;
        if (is_wpa2) pthread_join(eapol_tid, NULL);
        xnu_wlan_stop(d.glue);
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 1;
    }

    /* Wait up to 12s for 802.11 association (+ WPA2 4-way handshake if encrypted) */
    for (int i = 0; i < 120 && !g_stop; ++i) {
        if (xnu_wlan_is_connected(d.glue) && (!is_wpa2 || d.wpa2.handshake_done))
            break;
        usleep(100000);
    }

    if (!xnu_wlan_is_connected(d.glue)) {
        fprintf(stderr, "mt6580_wifid: timed out waiting for 802.11 association!\n");
        g_stop = 1;
        if (is_wpa2) pthread_join(eapol_tid, NULL);
        xnu_wlan_stop(d.glue);
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 1;
    }
    if (is_wpa2 && !d.wpa2.handshake_done) {
        fprintf(stderr, "mt6580_wifid: timed out waiting for WPA2 4-way handshake!\n");
        g_stop = 1;
        pthread_join(eapol_tid, NULL);
        xnu_wlan_stop(d.glue);
        mt6580_wmt_shutdown_wifi(&b);
        wifi_bridge_close(&b);
        return 1;
    }

    /* Link is encrypted & ready — bring BSD en0 UP and start TX bridge! */
    wifi_bridge_en0_set_link(&b, 1);
    en0_set_up("en0", 1);
    pthread_create(&tx_tid, NULL, en0_tx_thread, &d);

    if (static_ip && static_mask && static_gw) {
        struct in_addr ia, ma, ga;
        inet_aton(static_ip, &ia);
        inet_aton(static_mask, &ma);
        inet_aton(static_gw, &ga);
        en0_configure_ipv4("en0", ia.s_addr, ma.s_addr, ga.s_addr, ga.s_addr);
    } else {
        /* Run built-in DHCPv4 client */
        dhcp_init(&d.dhcp, sta_mac, cb_wlan_tx, &d);
        d.dhcp_enabled = 1;
        for (int attempt = 0; attempt < 5 && d.dhcp.state != 3 && !g_stop; ++attempt) {
            if (d.dhcp.state != 2)
                dhcp_send_discover(&d.dhcp);
            for (int w = 0; w < 20 && d.dhcp.state != 3 && !g_stop; ++w)
                usleep(100000);
        }
        if (d.dhcp.state == 3) {
            en0_configure_ipv4("en0", d.dhcp.offered_ip, d.dhcp.netmask,
                               d.dhcp.router_ip, d.dhcp.dns_ip);
        } else {
            fprintf(stderr, "mt6580_wifid: DHCP timed out (en0 L2 bridge still active)\n");
        }
    }

    if (httpd_port > 0) {
        pthread_create(&http_tid, NULL, httpd_thread, &httpd_port);
    }

    printf("mt6580_wifid: ONLINE! Bridging en0 <-> MT6580 WLAN (Ctrl-C/SIGTERM to stop)\n");
    while (!g_stop) {
        sleep(1);
    }

    printf("mt6580_wifid: shutting down (rx=%llu tx=%llu)...\n",
           (unsigned long long)d.rx_frames, (unsigned long long)d.tx_frames);
    wifi_bridge_en0_set_link(&b, 0);
    if (http_tid) pthread_join(http_tid, NULL);
    pthread_join(tx_tid, NULL);
    if (is_wpa2) pthread_join(eapol_tid, NULL);
    xnu_wlan_stop(d.glue);
    mt6580_wmt_shutdown_wifi(&b);
    wifi_bridge_close(&b);
    return 0;
}
