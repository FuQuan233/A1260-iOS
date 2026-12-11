/*
 * drm_xnu_shim.c — Linux DRM / Lima IOCTL shim over XNU MT6580MaliAccelerator IOUserClient
 *
 * Translates Mesa 23.3.6 Gallium Lima DRM ioctls, syncobjs, and BO mappings directly
 * into IOKit IOConnectCallMethod / IOConnectMapMemory calls on our native XNU Mali-400 MP2
 * kernel driver (MT6580MaliGPU.cpp).
 */

#include "drm_xnu_shim.h"

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <pthread.h>

#include "xf86drm.h"
#include "drm-uapi/lima_drm.h"

/* Minimal IOKit / Mach prototypes matching iOS 6.1.3 IOKit.framework */
extern unsigned int mach_task_self_;
extern unsigned int kIOMasterPortDefault;
extern void *IOServiceMatching(const char *name);
extern unsigned int IOServiceGetMatchingService(unsigned int mp, void *matching);
extern int IOServiceOpen(unsigned int svc, unsigned int task, unsigned int type, unsigned int *conn);
extern int IOServiceClose(unsigned int conn);
extern int IOConnectCallMethod(unsigned int conn, unsigned int sel,
    const uint64_t *in, uint32_t inCnt,
    const void *inStruct, size_t inStructCnt,
    uint64_t *out, uint32_t *outCnt,
    void *outStruct, size_t *outStructCnt);
extern int IOConnectMapMemory(unsigned int conn, uint32_t memType, unsigned int intoTask,
    unsigned long *atAddr, unsigned long *ofSize, uint32_t options);
extern int IOConnectUnmapMemory(unsigned int conn, uint32_t memType, unsigned int intoTask,
    unsigned long atAddr);

#define XNU_DRM_VIRTUAL_FD  0x4d41  /* 'MA' */
#define XNU_MAX_BOS         896
#define XNU_MASK_WORDS      14 /* 14 * 64 = 896 bits */
#define XNU_MAX_SYNCOBJS    256

/* MT6580MaliUserClient selectors */
#define MALI_SEL_GET_INFO          0
#define MALI_SEL_ALLOC_BO          1
#define MALI_SEL_FREE_BO           2
#define MALI_SEL_SUBMIT_GP         3
#define MALI_SEL_SUBMIT_PP         4
#define MALI_SEL_SYNC_BO           5
#define MALI_SEL_MAP_IOSURFACE     6
#define MALI_SEL_PRESENT_IOSURFACE 7

struct xnu_bo_entry {
    int      in_use;
    uint32_t handle;
    uint32_t gpu_va;
    uint32_t size;
    void    *cpu_map;
    uint32_t map_refcnt;
    uint32_t open_refcnt;
    uint8_t  cpu_dirty;
    uint8_t  is_gp_bo;
    uint32_t last_flush_seq;
};

static pthread_mutex_t g_shim_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned int g_conn = 0;
static int g_refcnt = 0;
static uint64_t g_hw_info[6] = { 0 };
static struct xnu_bo_entry g_bos[XNU_MAX_BOS];
static uint32_t g_next_ctx_id = 1;
static uint32_t g_submit_seq = 1;
static uint32_t g_last_gp_upload_h = 0;
static uint32_t g_gp_err_cnt = 0;
static uint32_t g_pp_err_cnt = 0;
static uint64_t g_stat_gp_us = 0;
static uint64_t g_stat_pp_us = 0;
static uint32_t g_stat_gp_cnt = 0;
static uint32_t g_stat_pp_cnt = 0;
static uint64_t g_stat_flush_bytes = 0;

void xnu_drm_take_stats(uint64_t *gp_us, uint64_t *pp_us,
                        uint32_t *gp_cnt, uint32_t *pp_cnt,
                        uint64_t *flush_bytes)
{
    if (gp_us) *gp_us = g_stat_gp_us;
    if (pp_us) *pp_us = g_stat_pp_us;
    if (gp_cnt) *gp_cnt = g_stat_gp_cnt;
    if (pp_cnt) *pp_cnt = g_stat_pp_cnt;
    if (flush_bytes) *flush_bytes = g_stat_flush_bytes;
    g_stat_gp_us = 0;
    g_stat_pp_us = 0;
    g_stat_gp_cnt = 0;
    g_stat_pp_cnt = 0;
    g_stat_flush_bytes = 0;
}
static uint8_t g_syncobjs[XNU_MAX_SYNCOBJS];

int xnu_drm_open(unsigned int svc)
{
    pthread_mutex_lock(&g_shim_lock);
    if (g_conn) {
        g_refcnt++;
        pthread_mutex_unlock(&g_shim_lock);
        return XNU_DRM_VIRTUAL_FD;
    }

    if (!svc) {
        svc = IOServiceGetMatchingService(kIOMasterPortDefault,
                                          IOServiceMatching("MT6580MaliAccelerator"));
    }
    if (!svc) {
        pthread_mutex_unlock(&g_shim_lock);
        return -1;
    }

    unsigned int conn = 0;
    int kr = IOServiceOpen(svc, mach_task_self_, 0, &conn);
    if (kr != 0 || !conn) {
        pthread_mutex_unlock(&g_shim_lock);
        return -1;
    }

    uint32_t out_cnt = 6;
    memset(g_hw_info, 0, sizeof(g_hw_info));
    IOConnectCallMethod(conn, MALI_SEL_GET_INFO,
                        NULL, 0, NULL, 0,
                        g_hw_info, &out_cnt, NULL, NULL);

    memset(g_bos, 0, sizeof(g_bos));
    memset(g_syncobjs, 0, sizeof(g_syncobjs));
    g_conn = conn;
    g_refcnt = 1;
    pthread_mutex_unlock(&g_shim_lock);
    return XNU_DRM_VIRTUAL_FD;
}

void xnu_drm_close(int fd)
{
    (void)fd;
    pthread_mutex_lock(&g_shim_lock);
    if (g_refcnt > 0 && --g_refcnt == 0 && g_conn) {
        IOServiceClose(g_conn);
        g_conn = 0;
        memset(g_bos, 0, sizeof(g_bos));
    }
    pthread_mutex_unlock(&g_shim_lock);
}

void xnu_drm_get_hw_info(int fd, uint32_t *num_pp, uint32_t *gp_ver, uint32_t *pp_ver)
{
    (void)fd;
    if (num_pp) *num_pp = g_hw_info[1] ? (uint32_t)g_hw_info[1] : 2U;
    if (gp_ver) *gp_ver = (uint32_t)g_hw_info[2];
    if (pp_ver) *pp_ver = (uint32_t)g_hw_info[3];
}

void xnu_drm_get_err_counts(uint32_t *gp_err, uint32_t *pp_err)
{
    if (gp_err) *gp_err = g_gp_err_cnt;
    if (pp_err) *pp_err = g_pp_err_cnt;
}

int xnu_drm_map_iosurface(int fd, uint32_t surface_id,
                          uint32_t *out_handle, uint32_t *out_gpu_va,
                          uint32_t *out_w, uint32_t *out_h,
                          uint32_t *out_row_bytes, uint32_t *out_size)
{
    (void)fd;
    pthread_mutex_lock(&g_shim_lock);
    if (!g_conn || !surface_id) {
        pthread_mutex_unlock(&g_shim_lock);
        return -EINVAL;
    }

    uint64_t in[1] = { surface_id };
    uint64_t out[6] = { 0 };
    uint32_t out_cnt = 6;
    int kr = IOConnectCallMethod(g_conn, MALI_SEL_MAP_IOSURFACE,
                                 in, 1, NULL, 0,
                                 out, &out_cnt, NULL, NULL);
    if (kr != 0 || out[0] == 0 || out[0] >= XNU_MAX_BOS) {
        pthread_mutex_unlock(&g_shim_lock);
        return -EIO;
    }

    uint32_t h = (uint32_t)out[0];
    uint32_t aligned = ((uint32_t)out[5] + 4095U) & ~4095U;
    if (aligned == 0)
        aligned = (((uint32_t)out[4] * (uint32_t)out[3]) + 4095U) & ~4095U;

    g_bos[h].in_use = 1;
    g_bos[h].handle = h;
    g_bos[h].gpu_va = (uint32_t)out[1];
    g_bos[h].size = aligned;
    g_bos[h].cpu_map = NULL;
    g_bos[h].map_refcnt = 0;
    g_bos[h].open_refcnt = 1;
    g_bos[h].cpu_dirty = 1;

    if (out_handle)    *out_handle    = h;
    if (out_gpu_va)    *out_gpu_va    = (uint32_t)out[1];
    if (out_w)         *out_w         = (uint32_t)out[2];
    if (out_h)         *out_h         = (uint32_t)out[3];
    if (out_row_bytes) *out_row_bytes = (uint32_t)out[4];
    if (out_size)      *out_size      = aligned;

    pthread_mutex_unlock(&g_shim_lock);
    return 0;
}

int xnu_drm_present_iosurface(int fd, uint32_t surface_id)
{
    (void)fd;
    pthread_mutex_lock(&g_shim_lock);
    unsigned int conn = g_conn;
    pthread_mutex_unlock(&g_shim_lock);
    if (!conn || !surface_id)
        return -EINVAL;
    uint64_t in[1] = { surface_id };
    int kr = IOConnectCallMethod(conn, MALI_SEL_PRESENT_IOSURFACE,
                                 in, 1, NULL, 0, NULL, NULL, NULL, NULL);
    return kr == 0 ? 0 : -EIO;
}

void *xnu_drm_bo_map(int fd, uint32_t handle, uint32_t size)
{
    (void)fd; (void)size;
    pthread_mutex_lock(&g_shim_lock);
    if (!g_conn || handle == 0 || handle >= XNU_MAX_BOS || !g_bos[handle].in_use) {
        pthread_mutex_unlock(&g_shim_lock);
        return NULL;
    }
    if (g_bos[handle].cpu_map) {
        g_bos[handle].map_refcnt++;
        g_bos[handle].cpu_dirty = 1;
        void *p = g_bos[handle].cpu_map;
        pthread_mutex_unlock(&g_shim_lock);
        return p;
    }
    unsigned long addr = 0;
    unsigned long mapped_size = 0;
    int kr = IOConnectMapMemory(g_conn, handle, mach_task_self_,
                                &addr, &mapped_size, 1 /* kIOMapAnywhere */);
    if (kr != 0 || addr == 0) {
        pthread_mutex_unlock(&g_shim_lock);
        return NULL;
    }
    g_bos[handle].cpu_map = (void *)addr;
    g_bos[handle].map_refcnt = 1;
    g_bos[handle].cpu_dirty = 1;
    pthread_mutex_unlock(&g_shim_lock);
    return (void *)addr;
}

void xnu_drm_bo_unmap(int fd, uint32_t handle, void *ptr, uint32_t size)
{
    (void)fd; (void)ptr; (void)size;
    pthread_mutex_lock(&g_shim_lock);
    if (handle > 0 && handle < XNU_MAX_BOS && g_bos[handle].in_use && g_bos[handle].map_refcnt > 0) {
        if (--g_bos[handle].map_refcnt == 0 && g_bos[handle].cpu_map && g_conn) {
            IOConnectUnmapMemory(g_conn, handle, mach_task_self_,
                                 (unsigned long)g_bos[handle].cpu_map);
            g_bos[handle].cpu_map = NULL;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);
}

void xnu_drm_mark_dirty(int fd, uint32_t handle)
{
    (void)fd;
    if (handle > 0 && handle < XNU_MAX_BOS && g_bos[handle].in_use)
        g_bos[handle].cpu_dirty = 1;
}

/* ---- Standard libdrm APIs called by Mesa Gallium Lima ---- */

int drmIoctl(int fd, unsigned long request, void *arg)
{
    (void)fd;
    if (!arg) {
        errno = EINVAL;
        return -1;
    }

    pthread_mutex_lock(&g_shim_lock);
    unsigned int conn = g_conn;
    if (!conn) {
        pthread_mutex_unlock(&g_shim_lock);
        errno = ENODEV;
        return -1;
    }

    switch (request) {
    case DRM_IOCTL_LIMA_GET_PARAM: {
        struct drm_lima_get_param *p = (struct drm_lima_get_param *)arg;
        switch (p->param) {
        case DRM_LIMA_PARAM_GPU_ID:
            p->value = DRM_LIMA_PARAM_GPU_ID_MALI400;
            break;
        case DRM_LIMA_PARAM_NUM_PP:
            p->value = g_hw_info[1] ? g_hw_info[1] : 2ULL;
            break;
        case DRM_LIMA_PARAM_GP_VERSION:
            p->value = g_hw_info[2];
            break;
        case DRM_LIMA_PARAM_PP_VERSION:
            p->value = g_hw_info[3];
            break;
        default:
            pthread_mutex_unlock(&g_shim_lock);
            errno = EINVAL;
            return -1;
        }
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_LIMA_GEM_CREATE: {
        struct drm_lima_gem_create *req = (struct drm_lima_gem_create *)arg;
        uint32_t sz = (req->size + 4095U) & ~4095U;
        if (sz == 0) sz = 4096U;
        uint64_t in[1] = { sz };
        uint64_t out[3] = { 0 };
        uint32_t out_cnt = 3;
        int kr = IOConnectCallMethod(conn, MALI_SEL_ALLOC_BO,
                                     in, 1, NULL, 0,
                                     out, &out_cnt, NULL, NULL);
        if (kr != 0 || out[0] == 0 || out[0] >= XNU_MAX_BOS) {
            pthread_mutex_unlock(&g_shim_lock);
            errno = ENOMEM;
            return -1;
        }
        uint32_t h = (uint32_t)out[0];
        g_bos[h].in_use = 1;
        g_bos[h].handle = h;
        g_bos[h].gpu_va = (uint32_t)out[1];
        g_bos[h].size   = (uint32_t)out[2];
        g_bos[h].cpu_map = NULL;
        g_bos[h].map_refcnt = 0;
        g_bos[h].open_refcnt = 1;
        g_bos[h].cpu_dirty = 1;
        req->handle = h;
        req->size   = (uint32_t)out[2];
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_LIMA_GEM_INFO: {
        struct drm_lima_gem_info *req = (struct drm_lima_gem_info *)arg;
        uint32_t h = req->handle;
        if (h == 0 || h >= XNU_MAX_BOS || !g_bos[h].in_use) {
            pthread_mutex_unlock(&g_shim_lock);
            errno = ENOENT;
            return -1;
        }
        req->va     = g_bos[h].gpu_va;
        req->offset = ((uint64_t)h) << 12;
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_GEM_CLOSE: {
        struct drm_gem_close *req = (struct drm_gem_close *)arg;
        uint32_t h = req->handle;
        if (h > 0 && h < XNU_MAX_BOS && g_bos[h].in_use) {
            if (g_bos[h].open_refcnt > 1) {
                g_bos[h].open_refcnt--;
            } else {
                if (g_bos[h].cpu_map) {
                    IOConnectUnmapMemory(conn, h, mach_task_self_,
                                         (unsigned long)g_bos[h].cpu_map);
                    g_bos[h].cpu_map = NULL;
                }
                uint64_t in[1] = { h };
                IOConnectCallMethod(conn, MALI_SEL_FREE_BO,
                                    in, 1, NULL, 0, NULL, NULL, NULL, NULL);
                memset(&g_bos[h], 0, sizeof(g_bos[h]));
            }
        }
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_GEM_FLINK: {
        struct drm_gem_flink *req = (struct drm_gem_flink *)arg;
        uint32_t h = req->handle;
        if (h == 0 || h >= XNU_MAX_BOS || !g_bos[h].in_use) {
            pthread_mutex_unlock(&g_shim_lock);
            errno = ENOENT;
            return -1;
        }
        req->name = h;
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_GEM_OPEN: {
        struct drm_gem_open *req = (struct drm_gem_open *)arg;
        uint32_t h = req->name;
        if (h == 0 || h >= XNU_MAX_BOS || !g_bos[h].in_use) {
            pthread_mutex_unlock(&g_shim_lock);
            errno = ENOENT;
            return -1;
        }
        g_bos[h].open_refcnt++;
        req->handle = h;
        req->size   = g_bos[h].size;
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_LIMA_GEM_SUBMIT: {
        struct drm_lima_gem_submit *req = (struct drm_lima_gem_submit *)arg;
        const void *frame_ptr = (const void *)(uintptr_t)req->frame;
        uint32_t frame_sz = req->frame_size;
        uint32_t pipe = req->pipe;

        /* Build exact 896-bit BO cache-sync bitmask (14 u64s) + up to 4 packed postHandles
         * so kernel only flushes dirty/stream job BOs before GP/PP and only invalidates
         * written render-target BOs after PP. */
        uint64_t scalars[16] = { 0 };
        uint32_t post_handles[4] = { 0, 0, 0, 0 };
        unsigned post_cnt = 0;
        const struct drm_lima_gem_submit_bo *sbo =
            (const struct drm_lima_gem_submit_bo *)(uintptr_t)req->bos;
        uint32_t nr_bos = req->nr_bos;
        if (pipe == LIMA_PIPE_GP)
            ++g_submit_seq;
        uint32_t cur_seq = g_submit_seq;
        if (sbo && nr_bos > 0) {
            if (pipe == LIMA_PIPE_GP && g_last_gp_upload_h > 0 &&
                g_last_gp_upload_h < XNU_MAX_BOS && g_bos[g_last_gp_upload_h].in_use) {
                /* Ensure previous uploader BO is also clean before GP in case
                 * lima_pack_reload_plbu_cmd wrote reload_gl_pos just before rollover. */
                scalars[g_last_gp_upload_h >> 6] |= (1ULL << (g_last_gp_upload_h & 63));
                g_bos[g_last_gp_upload_h].last_flush_seq = cur_seq;
            }
            for (uint32_t i = 0; i < nr_bos; ++i) {
                uint32_t h = sbo[i].handle;
                if (h == 0 || h >= XNU_MAX_BOS || !g_bos[h].in_use) continue;
                int need_pre = g_bos[h].cpu_dirty;
                if (pipe == LIMA_PIPE_GP) {
                    if (!(sbo[i].flags & LIMA_SUBMIT_BO_WRITE)) {
                        g_bos[h].is_gp_bo = 1;
                        if (g_bos[h].size == 65536U || g_bos[h].size == 1048576U)
                            g_last_gp_upload_h = h;
                        need_pre = 1;
                    }
                } else {
                    /* PP: flush cpu_dirty textures (always set on cache-reuse & map-write!),
                     * small stream BOs (<=64 KiB), or GP streaming BOs not flushed in GP. */
                    if (g_bos[h].size <= 65536U)
                        need_pre = 1;
                    else if (g_bos[h].is_gp_bo && g_bos[h].last_flush_seq != cur_seq)
                        need_pre = 1;
                }
                if (need_pre) {
                    if (!(scalars[h >> 6] & (1ULL << (h & 63))))
                        g_stat_flush_bytes += g_bos[h].size;
                    scalars[h >> 6] |= (1ULL << (h & 63));
                    g_bos[h].cpu_dirty = 0;
                    g_bos[h].last_flush_seq = cur_seq;
                }
                if (pipe == LIMA_PIPE_PP && (sbo[i].flags & LIMA_SUBMIT_BO_WRITE)) {
                    if (post_cnt < 4)
                        post_handles[post_cnt++] = h;
                    g_stat_flush_bytes += g_bos[h].size;
                }
            }
        }
        scalars[14] = (uint64_t)post_handles[0] | ((uint64_t)post_handles[1] << 32);
        scalars[15] = (uint64_t)post_handles[2] | ((uint64_t)post_handles[3] << 32);
        pthread_mutex_unlock(&g_shim_lock);

        uint64_t out[2] = { 0 };
        uint32_t out_cnt = 2;
        int kr = -1;
        if (pipe == LIMA_PIPE_GP) {
            if (frame_sz < sizeof(struct drm_lima_gp_frame)) {
                errno = EINVAL;
                return -1;
            }
            kr = IOConnectCallMethod(conn, MALI_SEL_SUBMIT_GP,
                                     scalars, XNU_MASK_WORDS, frame_ptr, sizeof(struct drm_lima_gp_frame),
                                     out, &out_cnt, NULL, NULL);
        } else if (pipe == LIMA_PIPE_PP) {
            if (frame_sz < sizeof(struct drm_lima_m400_pp_frame)) {
                errno = EINVAL;
                return -1;
            }
            kr = IOConnectCallMethod(conn, MALI_SEL_SUBMIT_PP,
                                     scalars, 16, frame_ptr, sizeof(struct drm_lima_m400_pp_frame),
                                     out, &out_cnt, NULL, NULL);
        } else {
            errno = EINVAL;
            return -1;
        }
        if (kr != 0) {
            if (pipe == LIMA_PIPE_GP) g_gp_err_cnt++;
            else g_pp_err_cnt++;
            fprintf(stderr, "[xnu-drm] submit pipe=%u failed kr=0x%x irq=0x%llx us=%llu\n",
                    pipe, kr, (unsigned long long)out[0], (unsigned long long)out[1]);
            errno = EIO;
            return -1;
        }
        if (pipe == LIMA_PIPE_GP) { g_stat_gp_us += out[1]; g_stat_gp_cnt++; }
        else { g_stat_pp_us += out[1]; g_stat_pp_cnt++; }
        return 0;
    }

    case DRM_IOCTL_LIMA_GEM_WAIT: {
        /* Kernel SUBMIT_GP / SUBMIT_PP already execute synchronously and invalidate
         * written render targets via postMask; mark BO cpu_dirty when CPU will write. */
        struct drm_lima_gem_wait *req = (struct drm_lima_gem_wait *)arg;
        uint32_t h = req->handle;
        if (h > 0 && h < XNU_MAX_BOS && g_bos[h].in_use) {
            if (req->op & LIMA_GEM_WAIT_WRITE)
                g_bos[h].cpu_dirty = 1;
        }
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_LIMA_CTX_CREATE: {
        struct drm_lima_ctx_create *req = (struct drm_lima_ctx_create *)arg;
        req->id = g_next_ctx_id++;
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    case DRM_IOCTL_LIMA_CTX_FREE: {
        pthread_mutex_unlock(&g_shim_lock);
        return 0;
    }

    default:
        pthread_mutex_unlock(&g_shim_lock);
        errno = ENOTTY;
        return -1;
    }
}

drmVersionPtr drmGetVersion(int fd)
{
    (void)fd;
    drmVersionPtr v = (drmVersionPtr)calloc(1, sizeof(*v));
    if (!v) return NULL;
    /* Report 1.0 so Lima uses fixed 1 MiB GP tile heap (no growable heap IRQ required) */
    v->version_major = 1;
    v->version_minor = 0;
    v->version_patchlevel = 0;
    v->name = strdup("lima");
    v->name_len = 4;
    v->date = strdup("20261211");
    v->date_len = 8;
    v->desc = strdup("MT6580 Mali-400 MP2 XNU");
    v->desc_len = (int)strlen(v->desc);
    return v;
}

void drmFreeVersion(drmVersionPtr v)
{
    if (!v) return;
    free(v->name);
    free(v->date);
    free(v->desc);
    free(v);
}

int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
    (void)fd; (void)flags;
    if (!device) return -EINVAL;
    drmDevicePtr d = (drmDevicePtr)calloc(1, sizeof(*d));
    if (!d) return -ENOMEM;
    d->bustype = DRM_BUS_PLATFORM;
    d->deviceinfo.platform = (drmPlatformDeviceInfoPtr)calloc(1, sizeof(drmPlatformDeviceInfo));
    if (d->deviceinfo.platform) {
        d->deviceinfo.platform->compatible = (char **)calloc(2, sizeof(char *));
        if (d->deviceinfo.platform->compatible)
            d->deviceinfo.platform->compatible[0] = strdup("arm,mali-400");
    }
    *device = d;
    return 0;
}

void drmFreeDevice(drmDevicePtr *device)
{
    if (!device || !*device) return;
    drmDevicePtr d = *device;
    if (d->deviceinfo.platform) {
        if (d->deviceinfo.platform->compatible) {
            free(d->deviceinfo.platform->compatible[0]);
            free(d->deviceinfo.platform->compatible);
        }
        free(d->deviceinfo.platform);
    }
    free(d);
    *device = NULL;
}

int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
    (void)fd; (void)flags;
    if (!handle) return -EINVAL;
    pthread_mutex_lock(&g_shim_lock);
    for (uint32_t i = 1; i < XNU_MAX_SYNCOBJS; ++i) {
        if (!g_syncobjs[i]) {
            g_syncobjs[i] = 1;
            *handle = i;
            pthread_mutex_unlock(&g_shim_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);
    return -ENOMEM;
}

int drmSyncobjDestroy(int fd, uint32_t handle)
{
    (void)fd;
    pthread_mutex_lock(&g_shim_lock);
    if (handle > 0 && handle < XNU_MAX_SYNCOBJS)
        g_syncobjs[handle] = 0;
    pthread_mutex_unlock(&g_shim_lock);
    return 0;
}

int drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles,
                   int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
    (void)fd; (void)handles; (void)num_handles; (void)timeout_nsec; (void)flags;
    if (first_signaled) *first_signaled = 0;
    return 0;
}

int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
    (void)fd; (void)handle;
    if (sync_file_fd) *sync_file_fd = -1;
    return -ENOSYS;
}

int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
    (void)fd; (void)handle; (void)sync_file_fd;
    return 0;
}

int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
    (void)fd; (void)obj_fd;
    if (handle) *handle = 1;
    return 0;
}

int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
    (void)fd; (void)handle;
    if (obj_fd) *obj_fd = -1;
    return -ENOSYS;
}

int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
    (void)fd; (void)handle; (void)flags;
    if (prime_fd) *prime_fd = -1;
    return -ENOSYS;
}

int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
    (void)fd; (void)prime_fd; (void)handle;
    return -ENOSYS;
}

int drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
    (void)fd; (void)capability;
    if (value) *value = 0;
    return 0;
}

/* ---- Optional Mesa helper stubs (unused on ARMv7 OpenGL ES 1.1/2.0 Lima) ---- */

void *renderonly_create_gpu_import_for_resource(void *rsc, void *ro, void *out_handle)
{
    (void)rsc; (void)ro; (void)out_handle;
    return NULL;
}

void renderonly_scanout_destroy(void *scanout, void *ro)
{
    (void)scanout; (void)ro;
}

void *spirv_to_nir(const uint32_t *words, size_t word_count,
                   void *spec, unsigned num_spec,
                   int stage, const char *entry_point_name,
                   const void *options, const void *nir_options)
{
    (void)words; (void)word_count; (void)spec; (void)num_spec;
    (void)stage; (void)entry_point_name; (void)options; (void)nir_options;
    return NULL;
}

void util_streaming_load_memcpy(void *restrict dst, void *restrict src, size_t len)
{
    memcpy(dst, src, len);
}
