/*
 * a1260sh - Standalone zero-dependency ARMv7 Darwin mini-shell for A1260 iOS 6.1.3.
 *
 * Built as a static ARMv7 Mach-O using direct BSD syscalls (svc #0x80) so it runs
 * on stock iOS 6.1.3 without any dylib or shared-cache stubs, while supporting
 * fork+execve of any stock iOS binary (/bin/launchctl, /usr/sbin/nvram, scutil, ...).
 */

#include <stdint.h>

/* Darwin ARM BSD syscall numbers (from xnu bsd/kern/syscalls.master) */
#define SYS_exit             1
#define SYS_fork             2
#define SYS_read             3
#define SYS_write            4
#define SYS_open             5
#define SYS_close            6
#define SYS_wait4            7
#define SYS_unlink           10
#define SYS_chdir            12
#define SYS_chmod            15
#define SYS_getpid           20
#define SYS_getuid           24
#define SYS_kill             37
#define SYS_dup2             90
#define SYS_symlink          57
#define SYS_readlink         58
#define SYS_execve           59
#define SYS_rename           128
#define SYS_mkdir            136
#define SYS_rmdir            137
#define SYS_sysctl           202
#define SYS_stat64           338
#define SYS_lstat64          340
#define SYS_getdirentries64  344

/* Darwin open(2) flags */
#define O_RDONLY    0x0000
#define O_WRONLY    0x0001
#define O_RDWR      0x0002
#define O_APPEND    0x0008
#define O_CREAT     0x0200
#define O_TRUNC     0x0400

/* File mode bits */
#define S_IFMT      0170000
#define S_IFIFO     0010000
#define S_IFCHR     0020000
#define S_IFDIR     0040000
#define S_IFBLK     0060000
#define S_IFREG     0100000
#define S_IFLNK     0120000
#define S_IFSOCK    0140000

/* Darwin 64-bit dirent (getdirentries64) */
struct darwin_dirent64 {
    uint64_t d_ino;
    uint64_t d_seekoff;
    uint16_t d_reclen;
    uint16_t d_namlen;
    uint8_t  d_type;
    char     d_name[1024];
};

/* Darwin 32-bit ARM user32_stat64 (4-byte aligned 64-bit fields on armv7-apple-ios) */
struct darwin_stat64 {
    int32_t  st_dev;
    uint16_t st_mode;
    uint16_t st_nlink;
    uint64_t st_ino;
    uint32_t st_uid;
    uint32_t st_gid;
    int32_t  st_rdev;
    int32_t  st_atime_sec, st_atime_nsec;
    int32_t  st_mtime_sec, st_mtime_nsec;
    int32_t  st_ctime_sec, st_ctime_nsec;
    int32_t  st_btime_sec, st_btime_nsec;
    int64_t  st_size;
    int64_t  st_blocks;
    int32_t  st_blksize;
    uint32_t st_flags;
    uint32_t st_gen;
    int32_t  st_lspare;
    int64_t  st_qspare[2];
};

static int g_errno = 0;

static long sc6(int num, long a0, long a1, long a2, long a3, long a4, long a5)
{
    register long r0 __asm__("r0") = a0;
    register long r1 __asm__("r1") = a1;
    register long r2 __asm__("r2") = a2;
    register long r3 __asm__("r3") = a3;
    register long r4 __asm__("r4") = a4;
    register long r5 __asm__("r5") = a5;
    register long r12 __asm__("r12") = num;
    long err_flag = 0;
    __asm__ volatile(
        "svc #0x80\n\t"
        "mov %1, #0\n\t"
        "movcs %1, #1\n\t"
        : "+r"(r0), "=r"(err_flag), "+r"(r1)
        : "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r12)
        : "memory", "cc"
    );
    if (err_flag) {
        g_errno = (int)r0;
        return -1;
    }
    g_errno = 0;
    return r0;
}

static long sc0(int num) { return sc6(num, 0, 0, 0, 0, 0, 0); }
static long sc1(int num, long a0) { return sc6(num, a0, 0, 0, 0, 0, 0); }
static long sc2(int num, long a0, long a1) { return sc6(num, a0, a1, 0, 0, 0, 0); }
static long sc3(int num, long a0, long a1, long a2) { return sc6(num, a0, a1, a2, 0, 0, 0); }
static long sc4(int num, long a0, long a1, long a2, long a3) { return sc6(num, a0, a1, a2, a3, 0, 0); }

/* Darwin ARM fork(): carry=0 -> r1==1 in child (return 0), r1==0 in parent (return r0=child_pid) */
static int sys_fork(void)
{
    register long r0 __asm__("r0") = 0;
    register long r1 __asm__("r1") = 0;
    register long r12 __asm__("r12") = SYS_fork;
    long err_flag = 0;
    __asm__ volatile(
        "svc #0x80\n\t"
        "mov %2, #0\n\t"
        "movcs %2, #1\n\t"
        : "+r"(r0), "+r"(r1), "=r"(err_flag)
        : "r"(r12)
        : "memory", "cc"
    );
    if (err_flag) {
        g_errno = (int)r0;
        return -1;
    }
    g_errno = 0;
    return r1 ? 0 : (int)r0;
}

static void sys_exit(int code) { sc1(SYS_exit, code); for (;;) {} }
static long sys_read(int fd, void *buf, uint32_t n) { return sc3(SYS_read, fd, (long)buf, (long)n); }
static long sys_write(int fd, const void *buf, uint32_t n) { return sc3(SYS_write, fd, (long)buf, (long)n); }
static int  sys_open(const char *p, int fl, int mode) { return (int)sc3(SYS_open, (long)p, fl, mode); }
static int  sys_close(int fd) { return (int)sc1(SYS_close, fd); }
static int  sys_wait4(int pid, int *st, int opt) { return (int)sc4(SYS_wait4, pid, (long)st, opt, 0); }
static int  sys_unlink(const char *p) { return (int)sc1(SYS_unlink, (long)p); }
static int  sys_chdir(const char *p) { return (int)sc1(SYS_chdir, (long)p); }
static int  sys_chmod(const char *p, int m) { return (int)sc2(SYS_chmod, (long)p, m); }
static int  sys_getpid(void) { return (int)sc0(SYS_getpid); }
static int  sys_getuid(void) { return (int)sc0(SYS_getuid); }
static int  sys_kill(int pid, int sig) { return (int)sc3(SYS_kill, pid, sig, 1); }
static int  sys_dup2(int a, int b) { return (int)sc2(SYS_dup2, a, b); }
static int  sys_symlink(const char *t, const char *l) { return (int)sc2(SYS_symlink, (long)t, (long)l); }
static long sys_readlink(const char *p, char *b, int n) { return sc3(SYS_readlink, (long)p, (long)b, n); }
static int  sys_execve(const char *p, char *const argv[], char *const envp[]) { return (int)sc3(SYS_execve, (long)p, (long)argv, (long)envp); }
static int  sys_rename(const char *a, const char *b) { return (int)sc2(SYS_rename, (long)a, (long)b); }
static int  sys_mkdir(const char *p, int m) { return (int)sc2(SYS_mkdir, (long)p, m); }
static int  sys_rmdir(const char *p) { return (int)sc1(SYS_rmdir, (long)p); }
static int  sys_sysctl(int *name, uint32_t nlen, void *oldp, uint32_t *oldlenp, void *newp, uint32_t newlen) {
    return (int)sc6(SYS_sysctl, (long)name, (long)nlen, (long)oldp, (long)oldlenp, (long)newp, (long)newlen);
}
static int  sys_stat64(const char *p, struct darwin_stat64 *st) { return (int)sc2(SYS_stat64, (long)p, (long)st); }
static int  sys_lstat64(const char *p, struct darwin_stat64 *st) { return (int)sc2(SYS_lstat64, (long)p, (long)st); }
static long sys_getdirentries64(int fd, void *buf, uint32_t n, int64_t *pos) {
    return sc4(SYS_getdirentries64, fd, (long)buf, (long)n, (long)pos);
}

/* Minimal freestanding string/memory helpers (avoid any libgcc/libc refs) */
void *memcpy(void *dst, const void *src, unsigned long n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int v, unsigned long n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n--) *d++ = (uint8_t)v;
    return dst;
}

static uint32_t s_len(const char *s)
{
    uint32_t n = 0;
    while (s && s[n]) ++n;
    return n;
}

static int s_cmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

static int s_ncmp(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) {
        if (a[i] != b[i] || !a[i])
            return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
    }
    return 0;
}

static void s_cpy(char *dst, const char *src, uint32_t cap)
{
    if (cap == 0) return;
    uint32_t i = 0;
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

static void s_cat(char *dst, const char *src, uint32_t cap)
{
    uint32_t d = s_len(dst);
    uint32_t i = 0;
    while (src[i] && d + i + 1 < cap) { dst[d + i] = src[i]; ++i; }
    if (d + i < cap) dst[d + i] = '\0';
}

static const char *s_chr(const char *s, char c)
{
    while (*s) { if (*s == c) return s; ++s; }
    return 0;
}

/* Software u32/u64 divmod by 10 (no __aeabi_uidiv dependency) */
static uint32_t u64_div10(uint64_t *vp)
{
    uint64_t v = *vp;
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; --i) {
        r = (r << 1) | ((v >> i) & 1ULL);
        if (r >= 10ULL) {
            r -= 10ULL;
            q |= (1ULL << i);
        }
    }
    *vp = q;
    return (uint32_t)r;
}

static void out_buf(int fd, const char *s, uint32_t n)
{
    uint32_t off = 0;
    while (off < n) {
        long w = sys_write(fd, s + off, n - off);
        if (w <= 0) break;
        off += (uint32_t)w;
    }
}

static void out_str(int fd, const char *s) { out_buf(fd, s, s_len(s)); }
static void out_c(int fd, char c) { out_buf(fd, &c, 1); }

static void out_u64(int fd, uint64_t v, int width)
{
    char tmp[24];
    int n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    } else {
        while (v > 0 && n < 22)
            tmp[n++] = (char)('0' + u64_div10(&v));
    }
    while (n < width) { out_c(fd, ' '); --width; }
    while (n > 0) out_c(fd, tmp[--n]);
}

static void out_i64(int fd, int64_t v)
{
    if (v < 0) { out_c(fd, '-'); out_u64(fd, (uint64_t)(-v), 0); }
    else out_u64(fd, (uint64_t)v, 0);
}

static void out_hex(int fd, uint32_t v, int digits)
{
    static const char hx[] = "0123456789abcdef";
    char tmp[10];
    for (int i = digits - 1; i >= 0; --i) {
        tmp[i] = hx[v & 0xfu];
        v >>= 4;
    }
    out_buf(fd, tmp, (uint32_t)digits);
}

static void out_oct(int fd, uint32_t v, int digits)
{
    char tmp[12];
    for (int i = digits - 1; i >= 0; --i) {
        tmp[i] = (char)('0' + (v & 7u));
        v >>= 3;
    }
    out_buf(fd, tmp, (uint32_t)digits);
}

static int parse_u32(const char *s, uint32_t *out, int base)
{
    if (!s || !*s) return 0;
    uint32_t v = 0;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0' && s[1] >= '0' && s[1] <= '7') { base = 8; s += 1; }
        else base = 10;
    }
    int any = 0;
    while (*s) {
        int d = -1;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = 10 + (*s - 'a');
        else if (*s >= 'A' && *s <= 'F') d = 10 + (*s - 'A');
        if (d < 0 || d >= base) return 0;
        v = v * (uint32_t)base + (uint32_t)d;
        any = 1;
        ++s;
    }
    *out = v;
    return any;
}

/* Environment management */
#define MAX_ENV 64
static char g_env_store[MAX_ENV][256];
static char *g_envp[MAX_ENV + 1];
static int g_env_count = 0;
static char g_cwd[512] = "/";

static void env_set(const char *kv)
{
    const char *eq = s_chr(kv, '=');
    if (!eq) return;
    uint32_t klen = (uint32_t)(eq - kv + 1);
    for (int i = 0; i < g_env_count; ++i) {
        if (s_ncmp(g_env_store[i], kv, klen) == 0) {
            s_cpy(g_env_store[i], kv, sizeof(g_env_store[i]));
            return;
        }
    }
    if (g_env_count < MAX_ENV) {
        s_cpy(g_env_store[g_env_count], kv, sizeof(g_env_store[0]));
        g_envp[g_env_count] = g_env_store[g_env_count];
        ++g_env_count;
        g_envp[g_env_count] = 0;
    }
}

static void init_env(char **envp)
{
    g_env_count = 0;
    g_envp[0] = 0;
    if (envp) {
        for (int i = 0; envp[i] && g_env_count < MAX_ENV; ++i)
            env_set(envp[i]);
    }
    env_set("PATH=/bin:/sbin:/usr/bin:/usr/sbin:/usr/libexec");
    env_set("HOME=/var/root");
    env_set("TERM=vt100");
    env_set("SHELL=/bin/sh");
}

static void cwd_normalize_and_set(const char *target)
{
    char tmp[512];
    if (target[0] == '/') {
        s_cpy(tmp, target, sizeof(tmp));
    } else {
        s_cpy(tmp, g_cwd, sizeof(tmp));
        if (s_len(tmp) > 1) s_cat(tmp, "/", sizeof(tmp));
        s_cat(tmp, target, sizeof(tmp));
    }
    /* Collapse /./ and /../ segments */
    char parts[32][64];
    int depth = 0;
    const char *p = tmp;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        char seg[64];
        uint32_t k = 0;
        while (*p && *p != '/' && k + 1 < sizeof(seg)) seg[k++] = *p++;
        seg[k] = '\0';
        if (s_cmp(seg, ".") == 0) continue;
        if (s_cmp(seg, "..") == 0) {
            if (depth > 0) --depth;
        } else if (depth < 32) {
            s_cpy(parts[depth++], seg, sizeof(parts[0]));
        }
    }
    if (depth == 0) {
        s_cpy(g_cwd, "/", sizeof(g_cwd));
    } else {
        g_cwd[0] = '\0';
        for (int i = 0; i < depth; ++i) {
            s_cat(g_cwd, "/", sizeof(g_cwd));
            s_cat(g_cwd, parts[i], sizeof(g_cwd));
        }
    }
}

static void format_mode(uint16_t m, char out[11])
{
    switch (m & S_IFMT) {
    case S_IFDIR:  out[0] = 'd'; break;
    case S_IFCHR:  out[0] = 'c'; break;
    case S_IFBLK:  out[0] = 'b'; break;
    case S_IFLNK:  out[0] = 'l'; break;
    case S_IFIFO:  out[0] = 'p'; break;
    case S_IFSOCK: out[0] = 's'; break;
    default:       out[0] = '-'; break;
    }
    out[1] = (m & 0400) ? 'r' : '-';
    out[2] = (m & 0200) ? 'w' : '-';
    out[3] = (m & 0100) ? 'x' : '-';
    out[4] = (m & 0040) ? 'r' : '-';
    out[5] = (m & 0020) ? 'w' : '-';
    out[6] = (m & 0010) ? 'x' : '-';
    out[7] = (m & 0004) ? 'r' : '-';
    out[8] = (m & 0002) ? 'w' : '-';
    out[9] = (m & 0001) ? 'x' : '-';
    out[10] = '\0';
}

static void cmd_ls(int argc, char **argv)
{
    int long_fmt = 0;
    int show_all = 0;
    const char *path = ".";
    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] == '-') {
            for (const char *f = argv[i] + 1; *f; ++f) {
                if (*f == 'l') long_fmt = 1;
                else if (*f == 'a') show_all = 1;
            }
        } else {
            path = argv[i];
        }
    }
    struct darwin_stat64 st;
    if (sys_stat64(path, &st) < 0) {
        out_str(2, "ls: cannot access "); out_str(2, path); out_str(2, " (errno="); out_i64(2, g_errno); out_str(2, ")\n");
        return;
    }
    if ((st.st_mode & S_IFMT) != S_IFDIR) {
        if (long_fmt) {
            char mb[11]; format_mode(st.st_mode, mb);
            out_str(1, mb); out_c(1, ' '); out_u64(1, (uint64_t)st.st_size, 9); out_c(1, ' ');
        }
        out_str(1, path); out_c(1, '\n');
        return;
    }
    int fd = sys_open(path, O_RDONLY, 0);
    if (fd < 0) {
        out_str(2, "ls: open failed errno="); out_i64(2, g_errno); out_c(2, '\n');
        return;
    }
    static uint8_t dbuf[4096];
    int64_t pos = 0;
    for (;;) {
        long n = sys_getdirentries64(fd, dbuf, sizeof(dbuf), &pos);
        if (n <= 0) break;
        long off = 0;
        while (off < n) {
            struct darwin_dirent64 *de = (struct darwin_dirent64 *)(dbuf + off);
            if (de->d_reclen == 0) break;
            if (de->d_ino != 0 && (show_all || de->d_name[0] != '.')) {
                if (long_fmt) {
                    char full[512];
                    s_cpy(full, path, sizeof(full));
                    if (s_cmp(full, "/") != 0) s_cat(full, "/", sizeof(full));
                    s_cat(full, de->d_name, sizeof(full));
                    struct darwin_stat64 est;
                    if (sys_lstat64(full, &est) == 0) {
                        char mb[11]; format_mode(est.st_mode, mb);
                        out_str(1, mb); out_c(1, ' ');
                        out_u64(1, est.st_uid, 3); out_c(1, ' ');
                        out_u64(1, (uint64_t)est.st_size, 9); out_c(1, ' ');
                        out_str(1, de->d_name);
                        if ((est.st_mode & S_IFMT) == S_IFLNK) {
                            char lbuf[256];
                            long ln = sys_readlink(full, lbuf, (int)sizeof(lbuf) - 1);
                            if (ln > 0) {
                                lbuf[ln] = '\0';
                                out_str(1, " -> "); out_str(1, lbuf);
                            }
                        }
                        out_c(1, '\n');
                    } else {
                        out_str(1, "??????????           "); out_str(1, de->d_name); out_c(1, '\n');
                    }
                } else {
                    out_str(1, de->d_name);
                    if (de->d_type == 4) out_c(1, '/');
                    else if (de->d_type == 10) out_c(1, '@');
                    out_c(1, '\n');
                }
            }
            off += de->d_reclen;
        }
    }
    sys_close(fd);
}

static void cmd_cat(int argc, char **argv)
{
    static char buf[2048];
    if (argc < 2) return;
    for (int i = 1; i < argc; ++i) {
        int fd = sys_open(argv[i], O_RDONLY, 0);
        if (fd < 0) {
            out_str(2, "cat: "); out_str(2, argv[i]); out_str(2, ": errno="); out_i64(2, g_errno); out_c(2, '\n');
            continue;
        }
        for (;;) {
            long n = sys_read(fd, buf, sizeof(buf));
            if (n <= 0) break;
            out_buf(1, buf, (uint32_t)n);
        }
        sys_close(fd);
    }
}

static void cmd_hexdump(int argc, char **argv)
{
    if (argc < 2) { out_str(2, "usage: hexdump <file> [max_bytes]\n"); return; }
    uint32_t max_b = 256;
    if (argc >= 3) (void)parse_u32(argv[2], &max_b, 0);
    int fd = sys_open(argv[1], O_RDONLY, 0);
    if (fd < 0) { out_str(2, "hexdump: open errno="); out_i64(2, g_errno); out_c(2, '\n'); return; }
    uint8_t row[16];
    uint32_t off = 0;
    while (off < max_b) {
        uint32_t want = (max_b - off) < 16u ? (max_b - off) : 16u;
        long n = sys_read(fd, row, want);
        if (n <= 0) break;
        out_hex(1, off, 8); out_str(1, "  ");
        for (int i = 0; i < 16; ++i) {
            if (i < n) { out_hex(1, row[i], 2); out_c(1, ' '); }
            else out_str(1, "   ");
            if (i == 7) out_c(1, ' ');
        }
        out_str(1, " |");
        for (int i = 0; i < n; ++i)
            out_c(1, (row[i] >= 0x20 && row[i] < 0x7f) ? (char)row[i] : '.');
        out_str(1, "|\n");
        off += (uint32_t)n;
    }
    sys_close(fd);
}

static void cmd_cp(int argc, char **argv)
{
    if (argc < 3) { out_str(2, "usage: cp <src> <dst>\n"); return; }
    int sfd = sys_open(argv[1], O_RDONLY, 0);
    if (sfd < 0) { out_str(2, "cp: src errno="); out_i64(2, g_errno); out_c(2, '\n'); return; }
    struct darwin_stat64 st;
    int mode = 0644;
    if (sys_stat64(argv[1], &st) == 0) mode = st.st_mode & 0777;
    int dfd = sys_open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (dfd < 0) { sys_close(sfd); out_str(2, "cp: dst errno="); out_i64(2, g_errno); out_c(2, '\n'); return; }
    static char buf[4096];
    for (;;) {
        long n = sys_read(sfd, buf, sizeof(buf));
        if (n <= 0) break;
        out_buf(dfd, buf, (uint32_t)n);
    }
    sys_close(dfd);
    sys_close(sfd);
}

static void cmd_sysctl_one(const char *name)
{
    int q[2] = { 0, 3 }; /* CTL_SYSCTL_NAME2OID */
    int oid[16];
    uint32_t oid_len = sizeof(oid);
    if (sys_sysctl(q, 2, oid, &oid_len, (void *)(uintptr_t)name, s_len(name)) < 0) {
        out_str(2, "sysctl: unknown "); out_str(2, name); out_str(2, " (errno="); out_i64(2, g_errno); out_str(2, ")\n");
        return;
    }
    uint8_t val[256];
    uint32_t vlen = sizeof(val) - 1;
    if (sys_sysctl(oid, oid_len / 4u, val, &vlen, 0, 0) < 0) {
        out_str(2, "sysctl: read failed errno="); out_i64(2, g_errno); out_c(2, '\n');
        return;
    }
    out_str(1, name); out_str(1, ": ");
    if (vlen == 4 && (val[0] < 0x20 || val[3] == 0)) {
        /* Heuristic: check if printable ASCII string vs int32 */
        int printable = 1;
        for (uint32_t i = 0; i < vlen && val[i]; ++i)
            if (val[i] < 0x20 || val[i] >= 0x7f) printable = 0;
        if (!printable || val[0] == 0) {
            int32_t iv = *(int32_t *)val;
            out_i64(1, iv);
            out_c(1, '\n');
            return;
        }
    }
    val[vlen] = 0;
    out_str(1, (const char *)val);
    out_c(1, '\n');
}

static void cmd_uname(void)
{
    static const char *keys[] = { "kern.ostype", "kern.osrelease", "hw.machine", "hw.model" };
    for (int i = 0; i < 4; ++i) {
        int q[2] = { 0, 3 };
        int oid[16];
        uint32_t oid_len = sizeof(oid);
        if (sys_sysctl(q, 2, oid, &oid_len, (void *)(uintptr_t)keys[i], s_len(keys[i])) == 0) {
            char val[128];
            uint32_t vlen = sizeof(val) - 1;
            if (sys_sysctl(oid, oid_len / 4u, val, &vlen, 0, 0) == 0) {
                val[vlen] = '\0';
                if (i > 0) out_c(1, ' ');
                out_str(1, val);
            }
        }
    }
    out_c(1, '\n');
}

static int resolve_exec_path(const char *cmd, char *out, uint32_t cap)
{
    struct darwin_stat64 st;
    if (s_chr(cmd, '/')) {
        s_cpy(out, cmd, cap);
        return sys_stat64(out, &st) == 0;
    }
    static const char *dirs[] = { "/bin", "/sbin", "/usr/bin", "/usr/sbin", "/usr/libexec", "/var/root" };
    for (int i = 0; i < 6; ++i) {
        s_cpy(out, dirs[i], cap);
        s_cat(out, "/", cap);
        s_cat(out, cmd, cap);
        if (sys_stat64(out, &st) == 0)
            return 1;
    }
    return 0;
}

static int run_single(char *cmdline)
{
    char *argv[48];
    int argc = 0;
    const char *redir_out = 0;
    int redir_append = 0;
    int redir_err_to_out = 0;

    char *p = cmdline;
    while (*p && argc < 47) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p || *p == '#') break;
        if (p[0] == '2' && p[1] == '>' && p[2] == '&' && p[3] == '1' && (p[4] == '\0' || p[4] == ' ')) {
            redir_err_to_out = 1;
            p += 4;
            continue;
        }
        if (*p == '>') {
            redir_append = (p[1] == '>');
            p += redir_append ? 2 : 1;
            while (*p == ' ' || *p == '\t') ++p;
            char *start = p;
            while (*p && *p != ' ' && *p != '\t') ++p;
            if (*p) *p++ = '\0';
            redir_out = start;
            continue;
        }
        char *dst = p;
        argv[argc++] = dst;
        while (*p && *p != ' ' && *p != '\t') {
            if (*p == '\'' || *p == '"') {
                char q = *p++;
                while (*p && *p != q) *dst++ = *p++;
                if (*p == q) ++p;
            } else {
                *dst++ = *p++;
            }
        }
        if (*p) ++p;
        *dst = '\0';
    }
    argv[argc] = 0;
    if (argc == 0) return 0;

    /* Handle stdout redirection if requested */
    int saved_out = -1, saved_err = -1;
    if (redir_out) {
        int fl = O_WRONLY | O_CREAT | (redir_append ? O_APPEND : O_TRUNC);
        int fd = sys_open(redir_out, fl, 0644);
        if (fd < 0) {
            out_str(2, "sh: cannot open "); out_str(2, redir_out); out_str(2, " errno="); out_i64(2, g_errno); out_c(2, '\n');
            return 1;
        }
        saved_out = 10;
        sys_dup2(1, saved_out);
        sys_dup2(fd, 1);
        if (redir_err_to_out) {
            saved_err = 11;
            sys_dup2(2, saved_err);
            sys_dup2(1, 2);
        }
        sys_close(fd);
    }

    int rc = 0;
    const char *c = argv[0];
    if (s_cmp(c, "help") == 0) {
        out_str(1,
            "a1260sh built-ins:\n"
            "  ls [-l] [-a] [path]  cd [dir]  pwd  cat <f...>  hexdump <f> [n]\n"
            "  stat <p>  cp <a> <b>  mv <a> <b>  rm <f...>  mkdir <d>  rmdir <d>\n"
            "  chmod <oct> <p>  ln -s <tgt> <lnk>  echo [...]  id  uname\n"
            "  sysctl <key...>  kill [-sig] <pid>  env  export K=V  exec <cmd>  exit\n"
            "Any other command runs via fork+execve from PATH (e.g. launchctl list, nvram -p, scutil).\n");
    } else if (s_cmp(c, "exit") == 0) {
        uint32_t code = 0;
        if (argc >= 2) (void)parse_u32(argv[1], &code, 10);
        sys_exit((int)code);
    } else if (s_cmp(c, "pwd") == 0) {
        out_str(1, g_cwd); out_c(1, '\n');
    } else if (s_cmp(c, "cd") == 0) {
        const char *dir = (argc >= 2) ? argv[1] : "/var/root";
        if (sys_chdir(dir) < 0) {
            out_str(2, "cd: "); out_str(2, dir); out_str(2, ": errno="); out_i64(2, g_errno); out_c(2, '\n');
            rc = 1;
        } else {
            cwd_normalize_and_set(dir);
        }
    } else if (s_cmp(c, "ls") == 0) {
        cmd_ls(argc, argv);
    } else if (s_cmp(c, "cat") == 0) {
        cmd_cat(argc, argv);
    } else if (s_cmp(c, "hexdump") == 0) {
        cmd_hexdump(argc, argv);
    } else if (s_cmp(c, "stat") == 0) {
        if (argc < 2) { out_str(2, "usage: stat <path>\n"); rc = 1; }
        else {
            struct darwin_stat64 st;
            if (sys_lstat64(argv[1], &st) < 0) {
                out_str(2, "stat: errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1;
            } else {
                char mb[11]; format_mode(st.st_mode, mb);
                out_str(1, "mode="); out_str(1, mb); out_str(1, " (0"); out_oct(1, st.st_mode & 07777u, 4);
                out_str(1, ") size="); out_u64(1, (uint64_t)st.st_size, 0);
                out_str(1, " uid="); out_u64(1, st.st_uid, 0);
                out_str(1, " gid="); out_u64(1, st.st_gid, 0);
                out_str(1, " ino="); out_u64(1, st.st_ino, 0); out_c(1, '\n');
            }
        }
    } else if (s_cmp(c, "echo") == 0) {
        for (int i = 1; i < argc; ++i) {
            if (i > 1) out_c(1, ' ');
            out_str(1, argv[i]);
        }
        out_c(1, '\n');
    } else if (s_cmp(c, "id") == 0) {
        out_str(1, "uid="); out_i64(1, sys_getuid());
        out_str(1, " pid="); out_i64(1, sys_getpid()); out_c(1, '\n');
    } else if (s_cmp(c, "uname") == 0) {
        cmd_uname();
    } else if (s_cmp(c, "sysctl") == 0) {
        for (int i = 1; i < argc; ++i) cmd_sysctl_one(argv[i]);
    } else if (s_cmp(c, "mkdir") == 0) {
        for (int i = 1; i < argc; ++i)
            if (sys_mkdir(argv[i], 0755) < 0) { out_str(2, "mkdir: errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1; }
    } else if (s_cmp(c, "rmdir") == 0) {
        for (int i = 1; i < argc; ++i)
            if (sys_rmdir(argv[i]) < 0) { out_str(2, "rmdir: errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1; }
    } else if (s_cmp(c, "rm") == 0) {
        for (int i = 1; i < argc; ++i) {
            if (argv[i][0] == '-') continue;
            if (sys_unlink(argv[i]) < 0) { out_str(2, "rm: "); out_str(2, argv[i]); out_str(2, " errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1; }
        }
    } else if (s_cmp(c, "mv") == 0) {
        if (argc < 3 || sys_rename(argv[1], argv[2]) < 0) { out_str(2, "mv: errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1; }
    } else if (s_cmp(c, "cp") == 0) {
        cmd_cp(argc, argv);
    } else if (s_cmp(c, "chmod") == 0) {
        uint32_t m = 0;
        if (argc < 3 || !parse_u32(argv[1], &m, 8) || sys_chmod(argv[2], (int)m) < 0) {
            out_str(2, "chmod: failed errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1;
        }
    } else if (s_cmp(c, "ln") == 0) {
        if (argc >= 4 && s_cmp(argv[1], "-s") == 0) {
            if (sys_symlink(argv[2], argv[3]) < 0) { out_str(2, "ln: errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1; }
        } else {
            out_str(2, "usage: ln -s <target> <link>\n"); rc = 1;
        }
    } else if (s_cmp(c, "kill") == 0) {
        uint32_t sig = 15, pid = 0;
        int idx = 1;
        if (idx < argc && argv[idx][0] == '-') {
            (void)parse_u32(argv[idx] + 1, &sig, 10);
            ++idx;
        }
        if (idx < argc && parse_u32(argv[idx], &pid, 10)) {
            if (sys_kill((int)pid, (int)sig) < 0) { out_str(2, "kill: errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 1; }
        } else {
            out_str(2, "usage: kill [-sig] <pid>\n"); rc = 1;
        }
    } else if (s_cmp(c, "env") == 0) {
        for (int i = 0; i < g_env_count; ++i) { out_str(1, g_env_store[i]); out_c(1, '\n'); }
    } else if (s_cmp(c, "export") == 0) {
        for (int i = 1; i < argc; ++i) env_set(argv[i]);
    } else if (s_cmp(c, "exec") == 0 && argc >= 2) {
        char path[256];
        if (!resolve_exec_path(argv[1], path, sizeof(path))) {
            out_str(2, "exec: not found: "); out_str(2, argv[1]); out_c(2, '\n'); rc = 127;
        } else {
            sys_execve(path, &argv[1], g_envp);
            out_str(2, "exec: errno="); out_i64(2, g_errno); out_c(2, '\n'); rc = 126;
        }
    } else {
        char path[256];
        if (!resolve_exec_path(c, path, sizeof(path))) {
            out_str(2, "sh: not found: "); out_str(2, c); out_c(2, '\n');
            rc = 127;
        } else {
            int pid = sys_fork();
            if (pid < 0) {
                out_str(2, "sh: fork failed errno="); out_i64(2, g_errno); out_c(2, '\n');
                rc = 1;
            } else if (pid == 0) {
                sys_execve(path, argv, g_envp);
                out_str(2, "sh: exec "); out_str(2, path); out_str(2, " errno="); out_i64(2, g_errno); out_c(2, '\n');
                sys_exit(126);
            } else {
                int st = 0;
                while (sys_wait4(pid, &st, 0) < 0 && g_errno == 4 /* EINTR */) {}
                rc = (st >> 8) & 0xff;
            }
        }
    }

    if (saved_out >= 0) {
        sys_dup2(saved_out, 1);
        sys_close(saved_out);
    }
    if (saved_err >= 0) {
        sys_dup2(saved_err, 2);
        sys_close(saved_err);
    }
    return rc;
}

static int run_line(char *line)
{
    int rc = 0;
    char *p = line;
    while (*p) {
        /* Split on unquoted ';' */
        char *start = p;
        char q = 0;
        while (*p) {
            if (!q && (*p == '\'' || *p == '"')) q = *p;
            else if (q && *p == q) q = 0;
            else if (!q && *p == ';') break;
            ++p;
        }
        if (*p == ';') *p++ = '\0';
        rc = run_single(start);
    }
    return rc;
}

static int read_interactive_line(char *buf, uint32_t cap)
{
    uint32_t len = 0;
    int last_cr = 0;
    for (;;) {
        char c = 0;
        long n = sys_read(0, &c, 1);
        if (n <= 0) return -1;
        if (c == '\n' && last_cr) { last_cr = 0; continue; }
        last_cr = (c == '\r');
        if (c == '\r' || c == '\n') {
            out_c(1, '\n');
            buf[len] = '\0';
            return (int)len;
        } else if (c == 0x03) { /* Ctrl-C */
            out_str(1, "^C\n");
            buf[0] = '\0';
            return 0;
        } else if (c == 0x04 && len == 0) { /* Ctrl-D */
            out_str(1, "exit\n");
            return -1;
        } else if (c == 0x7f || c == '\b') {
            if (len > 0) {
                --len;
                out_str(1, "\b \b");
            }
        } else if ((uint8_t)c >= 0x20 && (uint8_t)c < 0x7f) {
            if (len + 1 < cap) {
                buf[len++] = c;
                out_c(1, c);
            }
        }
    }
}

int sh_main(int argc, char **argv, char **envp)
{
    init_env(envp);
    if (sys_chdir("/var/root") == 0)
        s_cpy(g_cwd, "/var/root", sizeof(g_cwd));

    /* Support '/bin/sh -c "<cmd>"' */
    if (argc >= 3 && s_cmp(argv[1], "-c") == 0) {
        static char cbuf[1024];
        s_cpy(cbuf, argv[2], sizeof(cbuf));
        return run_line(cbuf);
    }

    int tty_daemon = (argc >= 2 && s_cmp(argv[1], "--tty") == 0);
    if (argc >= 1 && argv[0]) {
        uint32_t a0n = s_len(argv[0]);
        if (a0n >= 9 && s_cmp(argv[0] + a0n - 9, "mount_nfs") == 0)
            tty_daemon = 1;
    }

    /* Support '/bin/sh <script_file>' (including #!/bin/sh shebang scripts) */
    if (!tty_daemon && argc >= 2 && argv[1][0] != '-') {
        int sfd = sys_open(argv[1], O_RDONLY, 0);
        if (sfd < 0) {
            out_str(2, "sh: cannot open "); out_str(2, argv[1]); out_c(2, '\n');
            return 127;
        }
        static char sbuf[4096];
        long sn = sys_read(sfd, sbuf, sizeof(sbuf) - 1);
        sys_close(sfd);
        if (sn <= 0) return 0;
        sbuf[sn] = '\0';
        int last_rc = 0;
        char *p = sbuf;
        while (*p) {
            char *line_s = p;
            while (*p && *p != '\n' && *p != '\r') ++p;
            while (*p == '\n' || *p == '\r') *p++ = '\0';
            if (line_s[0] != '\0' && line_s[0] != '#')
                last_rc = run_line(line_s);
        }
        return last_rc;
    }

    /* When launched by launchd (--tty or no args), bind stdio to /dev/ttyUSB0 */
    if (tty_daemon || argc == 1) {
        int tfd = sys_open("/dev/ttyUSB0", O_RDWR, 0);
        if (tfd >= 0) {
            sys_dup2(tfd, 0);
            sys_dup2(tfd, 1);
            sys_dup2(tfd, 2);
            if (tfd > 2) sys_close(tfd);
        }
    }

    out_str(1, "\nA1260 iOS 6.1.3 root shell (a1260sh, pid=");
    out_i64(1, sys_getpid());
    out_str(1, ", type 'help' for built-ins)\n");

    static char line[512];
    for (;;) {
        out_str(1, "a1260:");
        out_str(1, g_cwd);
        out_str(1, "# ");
        int r = read_interactive_line(line, sizeof(line));
        if (r < 0) {
            if (tty_daemon) continue;
            break;
        }
        if (r > 0) run_line(line);
    }
    return 0;
}

__asm__(
    ".syntax unified\n"
    ".arm\n"
    ".text\n"
    ".globl _start\n"
    ".p2align 2\n"
    "_start:\n"
    "    ldr r0, [sp]\n"
    "    add r1, sp, #4\n"
    "    add r2, r0, #1\n"
    "    add r2, r1, r2, lsl #2\n"
    "    bic sp, sp, #7\n"
    "    bl _sh_main\n"
    "    mov r12, #1\n"
    "    svc #0x80\n"
    "    udf #0\n"
);
