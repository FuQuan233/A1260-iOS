#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/../../.." && pwd)"
CLANG="${A1260_CLANG_BIN:-/home/fuquan/buildtools/linux-x86/clang-r547379/bin}/clang"
LD64="${A1260_LD64:-$WORKSPACE/work/a1260-darwin-build/cctools-build/ld64/src/ld/ld}"
export LD_LIBRARY_PATH="${A1260_LD64_LIBS:-$WORKSPACE/work/a1260-darwin-build/deps/usr/lib/x86_64-linux-gnu:$WORKSPACE/work/a1260-darwin-build/deps/usr/lib}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

STUB_DIR="$WORKSPACE/work/a1260-tools/stubs"
mkdir -p "$STUB_DIR"

# Bootstrap tiny libsystem_kernel stub (exempted by ld64's libSystem check)
printf 'void __a1260_boot_stub(void) {}\n' > "$STUB_DIR/_boot.c"
"$CLANG" --target=armv7-apple-ios6.0 -marm -O1 -c "$STUB_DIR/_boot.c" -o "$STUB_DIR/_boot.o"
"$LD64" -arch armv7 -iphoneos_version_min 6.0 -dylib -Z \
    -install_name /usr/lib/system/libsystem_kernel.dylib \
    "$STUB_DIR/_boot.o" -o "$STUB_DIR/libsystem_kernel.dylib"

build_stub() {
    local name="$1"
    local install_name="$2"
    local src="$3"
    local cfile="$STUB_DIR/${name}.c"
    local ofile="$STUB_DIR/${name}.o"
    local dylib="$STUB_DIR/${name}.dylib"
    printf '%s\n' "$src" > "$cfile"
    "$CLANG" --target=armv7-apple-ios6.0 -marm -O1 -fno-builtin -c "$cfile" -o "$ofile"
    local extra_libs=()
    if [[ "$name" == "libSystem.B" ]]; then
        extra_libs+=("$STUB_DIR/libsystem_kernel.dylib")
    else
        extra_libs+=("$STUB_DIR/libSystem.B.dylib")
    fi
    "$LD64" -arch armv7 -iphoneos_version_min 6.0 -dylib -Z -install_name "$install_name" \
        "$ofile" "${extra_libs[@]}" -o "$dylib"
    echo "Built stub: $dylib ($install_name)"
}

build_stub libSystem.B /usr/lib/libSystem.B.dylib '
__asm__(".globl dyld_stub_binder\ndyld_stub_binder: bx lr\n");
unsigned int mach_task_self_ = 0;
void *__stdinp = 0;
void *__stdoutp = 0;
void *__stderrp = 0;
int printf(const char *f, ...) { (void)f; return 0; }
int fprintf(void *s, const char *f, ...) { (void)s; (void)f; return 0; }
int snprintf(char *b, unsigned long n, const char *f, ...) { (void)b; (void)n; (void)f; return 0; }
int puts(const char *s) { (void)s; return 0; }
int putchar(int c) { return c; }
int fflush(void *s) { (void)s; return 0; }
void *malloc(unsigned long n) { (void)n; return 0; }
void *calloc(unsigned long a, unsigned long b) { (void)a; (void)b; return 0; }
void *realloc(void *p, unsigned long n) { (void)p; (void)n; return 0; }
void free(void *p) { (void)p; }
void *memset(void *p, int c, unsigned long n) { (void)c; (void)n; return p; }
void memset_pattern4(void *b, const void *p, unsigned long n) { (void)b; (void)p; (void)n; }
void memset_pattern8(void *b, const void *p, unsigned long n) { (void)b; (void)p; (void)n; }
void memset_pattern16(void *b, const void *p, unsigned long n) { (void)b; (void)p; (void)n; }
void *memcpy(void *d, const void *s, unsigned long n) { (void)s; (void)n; return d; }
void *memmove(void *d, const void *s, unsigned long n) { (void)s; (void)n; return d; }
int memcmp(const void *a, const void *b, unsigned long n) { (void)a; (void)b; (void)n; return 0; }
unsigned long strlen(const char *s) { (void)s; return 0; }
int strcmp(const char *a, const char *b) { (void)a; (void)b; return 0; }
int strncmp(const char *a, const char *b, unsigned long n) { (void)a; (void)b; (void)n; return 0; }
char *strncpy(char *d, const char *s, unsigned long n) { (void)s; (void)n; return d; }
void exit(int c) { (void)c; for(;;){} }
void _exit(int c) { (void)c; for(;;){} }
void abort(void) { for(;;){} }
int open(const char *p, int f, ...) { (void)p; (void)f; return -1; }
int close(int fd) { (void)fd; return 0; }
long read(int fd, void *b, unsigned long n) { (void)fd; (void)b; (void)n; return 0; }
long write(int fd, const void *b, unsigned long n) { (void)fd; (void)b; (void)n; return 0; }
int usleep(unsigned int u) { (void)u; return 0; }
unsigned int sleep(unsigned int s) { (void)s; return 0; }
int getpid(void) { return 0; }
unsigned long long mach_absolute_time(void) { return 0; }
int mach_timebase_info(void *i) { (void)i; return 0; }
void *dlopen(const char *p, int m) { (void)p; (void)m; return 0; }
void *dlsym(void *h, const char *s) { (void)h; (void)s; return 0; }
const char *dlerror(void) { return 0; }
int pthread_mutex_init(void *m, const void *a) { (void)m; (void)a; return 0; }
int pthread_mutex_lock(void *m) { (void)m; return 0; }
int pthread_mutex_unlock(void *m) { (void)m; return 0; }
int pthread_mutex_destroy(void *m) { (void)m; return 0; }
void bzero(void *p, unsigned long n) { (void)p; (void)n; }
float sinf(float x) { return x; }
float cosf(float x) { return x; }
float sqrtf(float x) { return x; }
float floorf(float x) { return x; }
float ceilf(float x) { return x; }
'

build_stub IOKit /System/Library/Frameworks/IOKit.framework/IOKit '
unsigned int kIOMasterPortDefault = 0;
void *IOServiceMatching(const char *name) { (void)name; return 0; }
unsigned int IOServiceGetMatchingService(unsigned int mp, void *matching) { (void)mp; (void)matching; return 0; }
int IOServiceOpen(unsigned int svc, unsigned int task, unsigned int type, unsigned int *conn) { (void)svc; (void)task; (void)type; (void)conn; return 0; }
int IOServiceClose(unsigned int conn) { (void)conn; return 0; }
int IOObjectRelease(unsigned int obj) { (void)obj; return 0; }
int IOConnectCallMethod(unsigned int conn, unsigned int sel,
    const unsigned long long *in, unsigned int inCnt,
    const void *inStruct, unsigned long inStructCnt,
    unsigned long long *out, unsigned int *outCnt,
    void *outStruct, unsigned long *outStructCnt) {
    (void)conn; (void)sel; (void)in; (void)inCnt; (void)inStruct; (void)inStructCnt;
    (void)out; (void)outCnt; (void)outStruct; (void)outStructCnt; return 0;
}
int IOConnectCallScalarMethod(unsigned int conn, unsigned int sel,
    const unsigned long long *in, unsigned int inCnt,
    unsigned long long *out, unsigned int *outCnt) {
    (void)conn; (void)sel; (void)in; (void)inCnt; (void)out; (void)outCnt; return 0;
}
int IOConnectCallStructMethod(unsigned int conn, unsigned int sel,
    const void *inStruct, unsigned long inStructCnt,
    void *outStruct, unsigned long *outStructCnt) {
    (void)conn; (void)sel; (void)inStruct; (void)inStructCnt; (void)outStruct; (void)outStructCnt; return 0;
}
int IOConnectMapMemory(unsigned int conn, unsigned int memType, unsigned int intoTask,
    unsigned long *atAddr, unsigned long *ofSize, unsigned int options) {
    (void)conn; (void)memType; (void)intoTask; (void)atAddr; (void)ofSize; (void)options; return 0;
}
int IOConnectUnmapMemory(unsigned int conn, unsigned int memType, unsigned int fromTask, unsigned long atAddr) {
    (void)conn; (void)memType; (void)fromTask; (void)atAddr; return 0;
}
'

build_stub CoreFoundation /System/Library/Frameworks/CoreFoundation.framework/CoreFoundation '
void *kCFAllocatorDefault = 0;
void CFRelease(void *cf) { (void)cf; }
void *CFStringCreateWithCString(void *alloc, const char *cStr, unsigned int enc) { (void)alloc; (void)cStr; (void)enc; return 0; }
'

build_stub IOSurface /System/Library/PrivateFrameworks/IOSurface.framework/IOSurface '
void *IOSurfaceLookup(unsigned int id) { (void)id; return 0; }
unsigned int IOSurfaceGetID(void *s) { (void)s; return 0; }
void *IOSurfaceGetBaseAddress(void *s) { (void)s; return 0; }
unsigned long IOSurfaceGetWidth(void *s) { (void)s; return 0; }
unsigned long IOSurfaceGetHeight(void *s) { (void)s; return 0; }
unsigned long IOSurfaceGetBytesPerRow(void *s) { (void)s; return 0; }
int IOSurfaceLock(void *s, unsigned int opts, unsigned int *seed) { (void)s; (void)opts; (void)seed; return 0; }
int IOSurfaceUnlock(void *s, unsigned int opts, unsigned int *seed) { (void)s; (void)opts; (void)seed; return 0; }
'
