/*
 * MT6580MaliGLDriver.bundle — Native iOS 6.1.3 OpenGL ES 1.1 & 2.0 Hardware Driver
 * for ARM Mali-400 MP2 on A1260 (MT6580), powered by upstream Mesa 23.3.6 Gallium Lima.
 *
 * Loaded dynamically by stock iOS 6.1.3 OpenGLES.framework -> GLEngine.bundle ->
 * libGFXShared.dylib via kernel IOAcceleratorES (IOGLESBundleName = "MT6580MaliGLDriver").
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "drm_xnu_shim.h"
#include "mesa_eagl_bridge.h"

#define MALI_DRIVER_ID      0x00001200U /* (id & 0xffff00ff) == 0 required by libGFXShared */
#define MALI_RENDERER_ID    0x01021200U /* (id & 0xff0000) == 0x20000 required by GLEngine */
#define GLD_MAJOR_VERSION   4
#define GLD_MINOR_VERSION   0
#define GLD_BUILD_VERSION   0x42        /* 66 — exact iOS 6.1.3 libGFXShared check */

struct MaliDevice {
    uint32_t display_mask;
    uint32_t driver_id;
    uint32_t num_pp;
    uint32_t gp_ver;
    uint32_t pp_ver;
};

struct MaliPixelFormat {
    uint32_t words[16]; /* 13 words = 0x34 bytes expected by GLEngine */
};

struct MaliShareGroup {
    struct MaliDevice *dev;
    void *gfx_shared;
    void *first_mesa_ctx;
};

struct MaliContext {
    uint32_t magic;
    struct MaliDevice *dev;
    struct MaliShareGroup *shr;
    void *gli_ctx;
    void *front_dispatch;
    void *back_dispatch;
    void *state;
    void *cfg;
    void *mesa_ctx;
    uint8_t api;
};

struct MaliTextureObj {
    uint32_t magic;
    struct MaliShareGroup *shr;
    void *gfx_tex;
};

struct MaliDummyObj {
    uint32_t magic;
};

#define MALI_CTX_MAGIC 0x4d435458U
#define MALI_TEX_MAGIC 0x54455830U

static int g_mali_inited = 0;
static uint32_t g_num_pp = 2;
static uint32_t g_gp_ver = 0;
static uint32_t g_pp_ver = 0;

static void mali_noop(void) {}
static uint32_t mali_noop_zero(void) { return 0; }

/* ---- Core Library Lifecycle ---- */

void gldInitializeLibrary(unsigned int *services, uint8_t *fbindex, uint32_t mask,
                          void *propsFunc, void *surfFunc, uint32_t options)
{
    (void)fbindex; (void)mask; (void)propsFunc; (void)surfFunc; (void)options;
    if (g_mali_inited) return;
    unsigned int svc = (services && services[0]) ? services[0] : 0;
    if (mali_mesa_init(svc) == 0) {
        xnu_drm_get_hw_info(0, &g_num_pp, &g_gp_ver, &g_pp_ver);
    }
    g_mali_inited = 1;
}

void gldTerminateLibrary(void)
{
    if (!g_mali_inited) return;
    mali_mesa_terminate();
    g_mali_inited = 0;
}

uint32_t gldGetVersion(int32_t *major, int32_t *minor, int32_t *build, uint32_t *driverID)
{
    if (!g_mali_inited) return 0;
    if (major)    *major    = GLD_MAJOR_VERSION;
    if (minor)    *minor    = GLD_MINOR_VERSION;
    if (build)    *build    = GLD_BUILD_VERSION;
    if (driverID) *driverID = MALI_DRIVER_ID;
    return 1;
}

/* ---- Device & Renderer Info ---- */

uint32_t gldCreateDevice(void **dev_ret, uint32_t display_mask, void *config)
{
    (void)config;
    if (!dev_ret) return 0x2710U;
    struct MaliDevice *dev = (struct MaliDevice *)calloc(1, sizeof(*dev));
    if (!dev) return 0x271fU;
    dev->display_mask = display_mask ? display_mask : 1U;
    dev->driver_id = MALI_DRIVER_ID;
    dev->num_pp = g_num_pp ? g_num_pp : 2U;
    dev->gp_ver = g_gp_ver;
    dev->pp_ver = g_pp_ver;
    *dev_ret = dev;
    return 0;
}

uint32_t gldDestroyDevice(void *dev)
{
    if (dev) free(dev);
    return 0;
}

uint32_t gldPopulateRendererInfo(void *dev_ptr, uint32_t *info)
{
    struct MaliDevice *dev = (struct MaliDevice *)dev_ptr;
    if (!info) return 0x2710U;
    memset(info, 0, 0x84);
    info[0]  = 0;
    info[1]  = MALI_RENDERER_ID;
    info[2]  = 0xa59bU;      /* accelerated + double-buffer + backing store */
    info[3]  = 0x1dU;        /* RGBA8888 / RGB565 */
    info[4]  = 0x8400U;
    info[5]  = 0x08000000U;  /* OpenGL ES 2.0 capable */
    info[6]  = 0x1c01U;      /* depth 0 / 16 / 24 */
    info[7]  = 0x80U;        /* stencil 8 */
    info[8]  = dev ? dev->display_mask : 1U;
    info[18] = 128U;         /* 128 MiB video memory */
    info[20] = 128U;         /* 128 MiB texture memory */
    return 0;
}

const char *gldGetDeviceString(void *dev, uint32_t pname)
{
    (void)dev;
    switch (pname) {
    case 0x1F00U: /* GL_VENDOR */
        return "ARM";
    case 0x1F01U: /* GL_RENDERER */
        return "ARM Mali-400 MP2";
    case 0x1F02U: /* GL_VERSION */
    case 0x1F12U: /* ES2 version */
        return "OpenGL ES 2.0 Mesa 23.3.6 (Mali-400 MP2)";
    case 0x1F11U: /* ES1 version */
        return "OpenGL ES-CM 1.1 Mesa 23.3.6 (Mali-400 MP2)";
    case 0x1F03U: /* GL_EXTENSIONS */
        return "GL_OES_rgb8_rgba8 GL_OES_depth24 GL_OES_packed_depth_stencil "
               "GL_OES_texture_npot GL_OES_element_index_uint GL_OES_vertex_array_object "
               "GL_EXT_texture_format_BGRA8888 GL_APPLE_framebuffer_multisample "
               "GL_APPLE_texture_max_level GL_APPLE_sync GL_EXT_discard_framebuffer";
    case 0x8B8CU: /* GL_SHADING_LANGUAGE_VERSION */
    case 0x1F22U:
        return "OpenGL ES GLSL ES 1.00";
    default:
        return "";
    }
}

uint32_t gldChoosePixelFormat(void **fmt_ret, const int32_t *attribs)
{
    (void)attribs;
    if (!fmt_ret) return 0x2710U;
    struct MaliPixelFormat *fmt = (struct MaliPixelFormat *)calloc(1, sizeof(*fmt));
    if (!fmt) return 0x271fU;
    fmt->words[0]  = 0;
    fmt->words[1]  = MALI_RENDERER_ID;
    fmt->words[2]  = 0xa59bU;
    fmt->words[3]  = 0x1dU;
    fmt->words[4]  = 0;
    fmt->words[5]  = 0x1c01U;
    fmt->words[6]  = 0x80U;
    fmt->words[12] = 1U;
    *fmt_ret = fmt;
    return 0;
}

uint32_t gldDestroyPixelFormat(void *fmt)
{
    if (fmt) free(fmt);
    return 0;
}

/* ---- ShareGroup & Context ---- */

uint32_t gldCreateShareGroup(void *dev, void **shr_ret, void *gfx_shared)
{
    if (!shr_ret) return 0x2710U;
    struct MaliShareGroup *shr = (struct MaliShareGroup *)calloc(1, sizeof(*shr));
    if (!shr) return 0x271fU;
    shr->dev = (struct MaliDevice *)dev;
    shr->gfx_shared = gfx_shared;
    shr->first_mesa_ctx = NULL;
    *shr_ret = shr;
    return 0;
}

uint32_t gldDestroyShareGroup(void *shr)
{
    if (shr) free(shr);
    return 0;
}

uint32_t gldCreateContext(void *shr_ptr, void **ctx_ret, void *fmt,
                          void *cfg, void *state, void *disp)
{
    (void)fmt; (void)disp;
    if (!ctx_ret) return 0x2710U;
    struct MaliShareGroup *shr = (struct MaliShareGroup *)shr_ptr;
    struct MaliContext *ctx = (struct MaliContext *)calloc(1, sizeof(*ctx));
    if (!ctx) return 0x271fU;
    ctx->magic = MALI_CTX_MAGIC;
    ctx->shr   = shr;
    ctx->dev   = shr ? shr->dev : NULL;
    ctx->state = state;
    ctx->cfg   = cfg;
    ctx->api   = 2;
    if (state) {
        /* Verified from GLEngine::_gliCreateContextWithShared:
         *   state == gli_ctx + 0x810
         *   *(gli_ctx + 0x81dc) == front_dispatch
         *   *(gli_ctx + 0x81e0) == back_dispatch
         *   *(uint8_t *)(gli_ctx + 0x94bd) == API version (1=ES1, 2=ES2) */
        uint8_t *gli = (uint8_t *)state - 0x810;
        ctx->gli_ctx        = gli;
        ctx->front_dispatch = *(void **)(gli + 0x81dc);
        ctx->back_dispatch  = *(void **)(gli + 0x81e0);
        uint8_t api_byte    = *(uint8_t *)(gli + 0x94bd);
        ctx->api            = (api_byte == 1) ? 1 : 2;
    }
    if (cfg) {
        /* Exact GLDContextConfig fields verified from IMGSGX543GLDriver::sub_30173b98.
         * Required by GLEngine::sub_325b3c88 (texImageIOSurface: / renderbufferStorage:)
         * for max texture/renderbuffer size (4096) and NPOT/BGRA/FBO capability flags! */
        uint8_t *b = (uint8_t *)cfg;
        *(uint32_t *)(b + 0x00) = 0x20U;
        *(uint32_t *)(b + 0x08) = 4096U; /* max viewport width */
        *(uint32_t *)(b + 0x0c) = 4096U; /* max viewport height */
        *(uint8_t  *)(b + 0x18) = 4U;    /* max samples */
        *(uint8_t  *)(b + 0x19) = 1U;
        *(uint8_t  *)(b + 0x1a) = 1U;
        *(uint8_t  *)(b + 0x1c) = 0x51U;
        *(uint16_t *)(b + 0x1e) = 0x05c1U;
        *(uint8_t  *)(b + 0x2c) = 1U;
        *(uint8_t  *)(b + 0x2d) = 1U;
        *(uint8_t  *)(b + 0x2f) = 1U;
        *(uint8_t  *)(b + 0x34) = 8U;
        *(uint8_t  *)(b + 0x35) = 8U;
        *(uint8_t  *)(b + 0x36) = 8U;
        *(uint8_t  *)(b + 0x37) = 8U;
        *(uint32_t *)(b + 0x40) = 0x3f800000U; /* 1.0f */
        *(uint32_t *)(b + 0x44) = 0x43ff8000U; /* 511.0f */
        *(uint32_t *)(b + 0x4c) = 0x3f800000U; /* 1.0f */
        *(uint32_t *)(b + 0x50) = 0x41800000U; /* 16.0f */
        *(uint32_t *)(b + 0x54) = 0x3f800000U; /* 1.0f */
        *(uint8_t  *)(b + 0x58) = 1U;
        *(uint8_t  *)(b + 0x59) = 1U;
        *(uint8_t  *)(b + 0x5b) = 1U;
        *(uint8_t  *)(b + 0x5d) = 1U;
        *(uint8_t  *)(b + 0x5e) = 1U;
        *(uint8_t  *)(b + 0x61) = 1U;
        *(uint8_t  *)(b + 0x65) = 1U;
        *(uint8_t  *)(b + 0x69) = 1U;
        *(uint32_t *)(b + 0x74) = 3U;
        *(uint32_t *)(b + 0x78) = 0x80U;
        *(uint32_t *)(b + 0x7c) = 0x80U;
        *(uint32_t *)(b + 0x8c) = 0x40000000U; /* 2.0f */
        *(uint32_t *)(b + 0x90) = 0x40800000U; /* 4.0f */
        *(uint16_t *)(b + 0x94) = 8U;
        *(uint16_t *)(b + 0x96) = 8U;
        *(uint16_t *)(b + 0x9a) = 8U;
        *(uint16_t *)(b + 0x9c) = 4096U; /* max renderbuffer size */
        *(uint16_t *)(b + 0xa2) = 4096U; /* max cubemap size */
        *(uint16_t *)(b + 0xa4) = 4096U; /* max 2D texture size (checked by sub_325b3c88!) */
        *(uint8_t  *)(b + 0xa6) = 4U;
        *(uint8_t  *)(b + 0xaa) = 1U;
        *(uint16_t *)(b + 0x148) = 0x100U;
        *(uint32_t *)(b + 0x154) = 0x200U;
        *(uint32_t *)(b + 0x1bc) = 0x20U;
        *(uint16_t *)(b + 0x1cc) = 0x17U;
        *(uint16_t *)(b + 0x1ce) = 0x17U;
        *(uint16_t *)(b + 0x1d0) = 0x17U;
        *(uint16_t *)(b + 0x1d4) = 0x0fU;
        *(uint16_t *)(b + 0x1d6) = 0x7fU;
        *(uint8_t  *)(b + 0x1d8) = 8U;
        *(uint8_t  *)(b + 0x1d9) = 10U;
        *(uint8_t  *)(b + 0x1da) = 0x17U;
        *(uint32_t *)(b + 0x220) |= 0x00900010U;
        *(uint32_t *)(b + 0x224) |= 0x00044000U;
        *(uint32_t *)(b + 0x228) |= 0x0a00481eU;
        *(uint32_t *)(b + 0x22c) |= 0x00000088U;
        *(uint32_t *)(b + 0x230) |= 0x001f57ffU;
        *(uint32_t *)(b + 0x234)  = 0x0cb9fff0U;
        *(uint32_t *)(b + 0x238)  = 0x0cb9fc01U;
        *(uint32_t *)(b + 0x23c)  = 0x0cb9fc0eU;
    }

    ctx->mesa_ctx = mali_mesa_create_context(
        ctx->gli_ctx, ctx->front_dispatch, ctx->back_dispatch,
        shr ? shr->first_mesa_ctx : NULL, ctx->api);
    if (!ctx->mesa_ctx) {
        free(ctx);
        return 0x271fU;
    }
    if (shr && !shr->first_mesa_ctx)
        shr->first_mesa_ctx = ctx->mesa_ctx;

    *ctx_ret = ctx;
    return 0;
}

uint32_t gldReclaimContext(void *ctx) { (void)ctx; return 0; }

uint32_t gldDestroyContext(void *ctx_ptr)
{
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    if (!ctx) return 0;
    if (ctx->shr && ctx->shr->first_mesa_ctx == ctx->mesa_ctx)
        ctx->shr->first_mesa_ctx = NULL;
    if (ctx->mesa_ctx) {
        mali_mesa_destroy_context(ctx->mesa_ctx);
        ctx->mesa_ctx = NULL;
    }
    free(ctx);
    return 0;
}

uint32_t gldAttachDrawable(void *ctx, uint32_t type, void *drawable,
                           uint32_t options, void *surface_info)
{
    (void)ctx; (void)type; (void)drawable; (void)options; (void)surface_info;
    return 0;
}

void gldPopulateContextDispatch(void *ctx_ptr, void **disp)
{
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    if (disp) {
        /* Verified from IMGSGX543GLDriver::_gldPopulateContextDispatch: 26 slots */
        for (int i = 0; i < 26; ++i)
            disp[i] = (void *)mali_noop;
        disp[0x0e] = NULL;
        disp[0x0f] = NULL;
        disp[0x10] = NULL;
        disp[0x11] = NULL;
        disp[0x19] = (void *)mali_noop_zero;
    }
    if (ctx && ctx->mesa_ctx)
        mali_mesa_install_dispatch(ctx->mesa_ctx, NULL);
}

void gldUpdateDispatch(void *ctx_ptr, void *disp, void *state)
{
    (void)state;
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    if (ctx && ctx->mesa_ctx)
        mali_mesa_install_dispatch(ctx->mesa_ctx, (void **)disp);
}

uint32_t gldUpdateReadFramebuffer(void *ctx, void *fb) { (void)ctx; (void)fb; return 0; }
uint32_t gldUpdateDrawFramebuffer(void *ctx, void *fb) { (void)ctx; (void)fb; return 0; }
uint32_t gldGetError(void *ctx) { (void)ctx; return 0; }
uint32_t gldSetInteger(void *ctx, uint32_t pname, const int32_t *params) { (void)ctx; (void)pname; (void)params; return 0; }
uint32_t gldGetInteger(void *ctx, uint32_t pname, int32_t *params)
{
    (void)ctx; (void)pname;
    if (params) *params = 0;
    return 0;
}

/* ---- Framebuffer & Flush Operations ---- */

uint32_t gldClearFramebufferData(void *ctx, uint32_t mask, void *fb, void *clear_state)
{
    (void)ctx; (void)mask; (void)fb; (void)clear_state;
    return 0;
}

uint32_t gldBlitFramebufferData(void *ctx, void *src_fb, void *dst_fb,
                                int32_t sx0, int32_t sy0, int32_t sx1, int32_t sy1,
                                int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1,
                                uint32_t mask, uint32_t filter)
{
    (void)ctx;(void)src_fb;(void)dst_fb;
    (void)sx0;(void)sy0;(void)sx1;(void)sy1;
    (void)dx0;(void)dy0;(void)dx1;(void)dy1;
    (void)mask;(void)filter;
    return 0;
}

uint32_t gldReadFramebufferData(void *ctx, void *fb, int32_t x, int32_t y,
                                int32_t w, int32_t h, uint32_t fmt, uint32_t type, void *pixels)
{
    (void)ctx;(void)fb;(void)x;(void)y;(void)w;(void)h;(void)fmt;(void)type;(void)pixels;
    return 0;
}

uint32_t gldPresentFramebufferData(void *ctx_ptr, void *fb, uint32_t flags)
{
    (void)fb; (void)flags;
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    if (ctx && ctx->magic == MALI_CTX_MAGIC && ctx->mesa_ctx)
        mali_mesa_flush_context(ctx->mesa_ctx, 1, "gldPresentFB");
    return 0;
}

uint32_t gldFlushContext(void *ctx_ptr)
{
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    if (ctx && ctx->magic == MALI_CTX_MAGIC && ctx->mesa_ctx)
        mali_mesa_flush_context(ctx->mesa_ctx, 0, "gldFlushCtx");
    return 0;
}

uint32_t gldFinishContext(void *ctx_ptr)
{
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    if (ctx && ctx->magic == MALI_CTX_MAGIC && ctx->mesa_ctx)
        mali_mesa_flush_context(ctx->mesa_ctx, 1, "gldFinishCtx");
    return 0;
}

uint32_t gldWaitForContext(void *ctx_ptr) { return gldFinishContext(ctx_ptr); }
uint32_t gldTestObject(void *ctx, uint32_t type, uint32_t flags, void *obj)
{
    (void)ctx; (void)type; (void)flags; (void)obj;
    return 1;
}

static uint32_t mali_flush_gld_obj(void *ctx_ptr, uint32_t type, uint32_t flags,
                                   void *obj, const char *reason)
{
    (void)flags;
    if (!obj) return 0;
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    void *mesa_ctx = (ctx && ctx->magic == MALI_CTX_MAGIC) ? ctx->mesa_ctx : NULL;
    uint32_t magic = *(uint32_t *)obj;
    if (magic == MALI_TEX_MAGIC) {
        struct MaliTextureObj *t = (struct MaliTextureObj *)obj;
        if (t->gfx_tex)
            mali_mesa_flush_object(mesa_ctx, t->gfx_tex, type, 1, reason);
        return 0;
    }
    if (magic == 0x46424f30U /* FBO0 */) {
        mali_mesa_flush_object(mesa_ctx, NULL, type, 1, reason);
        return 0;
    }
    /* Buffers (BUF0), VAOs (VAO0), programs, etc. never require IOSurface readback */
    return 0;
}

uint32_t gldFlushObject(void *ctx_ptr, uint32_t type, uint32_t flags, void *obj)
{
    return mali_flush_gld_obj(ctx_ptr, type, flags, obj, "gldFlushObj");
}
uint32_t gldFinishObject(void *ctx_ptr, uint32_t type, uint32_t flags, void *obj)
{
    return mali_flush_gld_obj(ctx_ptr, type, flags, obj, "gldFinishObj");
}
uint32_t gldWaitForObject(void *ctx_ptr, uint32_t type, uint32_t flags, void *obj)
{
    return mali_flush_gld_obj(ctx_ptr, type, flags, obj, "gldWaitObj");
}

/* ---- Generic Object Factory Helpers ---- */

static uint32_t alloc_obj(void **out, uint32_t magic)
{
    if (!out) return 0x2710U;
    struct MaliDummyObj *o = (struct MaliDummyObj *)calloc(1, sizeof(*o));
    if (!o) return 0x271fU;
    o->magic = magic;
    *out = o;
    return 0;
}

static uint32_t free_obj(void *o)
{
    if (o) free(o);
    return 0;
}

/* ---- Textures (handles IOSurface backing from _gliSetInteger 0x38e!) ---- */

uint32_t gldCreateTexture(void *shr, void **tex_ret, void *gfx_tex)
{
    if (!tex_ret) return 0x2710U;
    struct MaliTextureObj *t = (struct MaliTextureObj *)calloc(1, sizeof(*t));
    if (!t) return 0x271fU;
    t->magic   = MALI_TEX_MAGIC;
    t->shr     = (struct MaliShareGroup *)shr;
    t->gfx_tex = gfx_tex;
    *tex_ret   = t;
    return 0;
}

uint32_t gldIsTextureResident(void *shr, void *tex) { (void)shr; (void)tex; return 1; }
uint32_t gldModifyTexture(void *shr, void *tex, uint32_t flags)
{
    (void)shr;
    struct MaliTextureObj *t = (struct MaliTextureObj *)tex;
    mali_mesa_trace("gldModifyTexture tex=%p flags=0x%x gfx=%p", tex, flags, t ? t->gfx_tex : NULL);
    return 0;
}
uint32_t gldGenerateTexMipmaps(void *ctx, void *tex) { (void)ctx; (void)tex; return 0; }

uint32_t gldLoadTexture(void *ctx_or_shr, void *tex_ptr)
{
    struct MaliTextureObj *t = (struct MaliTextureObj *)tex_ptr;
    mali_mesa_trace("gldLoadTexture ctx_or_shr=%p tex=%p magic=0x%x gfx=%p",
                    ctx_or_shr, tex_ptr, t ? t->magic : 0, t ? t->gfx_tex : NULL);
    if (t && t->magic == MALI_TEX_MAGIC && t->gfx_tex) {
        void *mesa_ctx = NULL;
        struct MaliContext *maybe_ctx = (struct MaliContext *)ctx_or_shr;
        if (maybe_ctx && maybe_ctx->magic == MALI_CTX_MAGIC)
            mesa_ctx = maybe_ctx->mesa_ctx;
        mali_mesa_load_texture_iosurface(mesa_ctx, t->gfx_tex);
    }
    return 1; /* Verified from libGPUSupportMercury::_gldLoadTexture: returns 1 on success */
}

uint32_t gldUnbindTexture(void *ctx, void *tex) { (void)ctx; (void)tex; return 0; }
uint32_t gldReclaimTexture(void *shr, void *tex) { (void)shr; (void)tex; return 0; }
uint32_t gldDestroyTexture(void *shr, void *tex) { (void)shr; return free_obj(tex); }
uint32_t gldCopyTexSubImage(void *ctx, void *tex, int32_t f, int32_t l, int32_t x, int32_t y, int32_t z, int32_t sx, int32_t sy, int32_t w, int32_t h) { (void)ctx;(void)tex;(void)f;(void)l;(void)x;(void)y;(void)z;(void)sx;(void)sy;(void)w;(void)h; return 0; }
uint32_t gldModifyTexSubImage(void *shr, void *tex, int32_t f, int32_t l, int32_t x, int32_t y, int32_t z, int32_t w, int32_t h, int32_t d, void *p) { (void)shr;(void)tex;(void)f;(void)l;(void)x;(void)y;(void)z;(void)w;(void)h;(void)d;(void)p; return 0; }
uint32_t gldGetTextureLevelInfo(void *ctx, void *tex, int32_t face, int32_t level, uint32_t pname, int32_t *params) { (void)ctx;(void)tex;(void)face;(void)level;(void)pname; if (params) *params = 0; return 0; }
uint32_t gldRestoreTextureData(void *shr, void *tex, int32_t face, int32_t level, uint32_t access) { (void)shr;(void)tex;(void)face;(void)level;(void)access; return 0; }
uint32_t gldCopyTextureData(void *ctx, void *src, void *dst, uint32_t flags) { (void)ctx;(void)src;(void)dst;(void)flags; return 0; }

/* ---- Buffers ---- */
uint32_t gldCreateBuffer(void *shr, void **buf_ret, void *gfx_buf) { (void)shr; (void)gfx_buf; return alloc_obj(buf_ret, 0x42554630U); }
uint32_t gldBufferSubData(void *ctx, void *buf, size_t off, size_t sz, const void *data) { (void)ctx;(void)buf;(void)off;(void)sz;(void)data; return 0; }
uint32_t gldCopyBufferSubData(void *ctx, void *src, void *dst, size_t soff, size_t doff, size_t sz) { (void)ctx;(void)src;(void)dst;(void)soff;(void)doff;(void)sz; return 0; }
uint32_t gldLoadBuffer(void *ctx, void *buf) { (void)ctx; (void)buf; return 0; }
uint32_t gldRestoreBufferData(void *shr, void *buf) { (void)shr; (void)buf; return 0; }
uint32_t gldUnbindBuffer(void *ctx, void *buf) { (void)ctx; (void)buf; return 0; }
uint32_t gldReclaimBuffer(void *shr, void *buf) { (void)shr; (void)buf; return 0; }
uint32_t gldDestroyBuffer(void *shr, void *buf) { (void)shr; return free_obj(buf); }

/* ---- Memory Plugin ---- */
uint32_t gldGetMemoryPlugin(void *ctx, void **mem_ret) { (void)ctx; return alloc_obj(mem_ret, 0x4d454d30U); }
uint32_t gldSetMemoryPlugin(void *ctx, void *mem) { (void)ctx; (void)mem; return 0; }
uint32_t gldTestMemoryPlugin(void *ctx, void *mem) { (void)ctx; (void)mem; return 0; }
uint32_t gldFlushMemoryPlugin(void *ctx, void *mem) { (void)ctx; (void)mem; return 0; }
uint32_t gldDestroyMemoryPlugin(void *ctx, void *mem) { (void)ctx; return free_obj(mem); }

/* ---- Framebuffers ---- */
uint32_t gldCreateFramebuffer(void *ctx, void **fb_ret, void *gfx_fb) { (void)ctx; (void)gfx_fb; return alloc_obj(fb_ret, 0x46424f30U); }
uint32_t gldLoadFramebuffer(void *ctx, void *fb) { (void)ctx; (void)fb; return 0; }
uint32_t gldUnbindFramebuffer(void *ctx, void *fb) { (void)ctx; (void)fb; return 0; }
uint32_t gldDiscardFramebuffer(void *ctx, void *fb, uint32_t mask) { (void)ctx; (void)fb; (void)mask; return 0; }
uint32_t gldReclaimFramebuffer(void *ctx, void *fb) { (void)ctx; (void)fb; return 0; }
uint32_t gldDestroyFramebuffer(void *ctx, void *fb) { (void)ctx; return free_obj(fb); }

/* ---- Programs & Shaders ---- */
uint32_t gldCreatePipelineProgram(void *shr, void **pp_ret, void *desc) { (void)shr; (void)desc; return alloc_obj(pp_ret, 0x50505230U); }
uint32_t gldGetPipelineProgramInfo(void *shr, void *pp, uint32_t pname, void *params) { (void)shr;(void)pp;(void)pname;(void)params; return 0; }
uint32_t gldModifyPipelineProgram(void *shr, void *pp, void *desc) { (void)shr; (void)pp; (void)desc; return 0; }
uint32_t gldUnbindPipelineProgram(void *ctx, void *pp) { (void)ctx; (void)pp; return 0; }
uint32_t gldDestroyPipelineProgram(void *shr, void *pp) { (void)shr; return free_obj(pp); }
uint32_t gldCreateProgram(void *shr, void **prog_ret, void *desc) { (void)shr; (void)desc; return alloc_obj(prog_ret, 0x50524730U); }
uint32_t gldDestroyProgram(void *shr, void *prog) { (void)shr; return free_obj(prog); }

/* ---- Vertex Arrays ---- */
uint32_t gldCreateVertexArray(void *ctx, void **va_ret, void *desc) { (void)ctx; (void)desc; return alloc_obj(va_ret, 0x56414f30U); }
uint32_t gldModifyVertexArray(void *ctx, void *va, uint32_t flags) { (void)ctx; (void)va; (void)flags; return 0; }
uint32_t gldFlushVertexArray(void *ctx, void *va) { (void)ctx; (void)va; return 0; }
uint32_t gldUnbindVertexArray(void *ctx, void *va) { (void)ctx; (void)va; return 0; }
uint32_t gldReclaimVertexArray(void *ctx, void *va) { (void)ctx; (void)va; return 0; }
uint32_t gldDestroyVertexArray(void *ctx, void *va) { (void)ctx; return free_obj(va); }

/* ---- Fences, Queries, Purgeability, Samplers ---- */
uint32_t gldCreateFence(void *shr, void **f_ret) { (void)shr; return alloc_obj(f_ret, 0x464e4330U); }
uint32_t gldSetFenceOnContext(void *ctx_ptr, void *f)
{
    (void)f;
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    mali_mesa_flush_context((ctx && ctx->magic == MALI_CTX_MAGIC) ? ctx->mesa_ctx : NULL, 1, "gldSetFenceCtx");
    return 0;
}
uint32_t gldSetFenceOnQueue(void *q, void *f) { (void)q; (void)f; mali_mesa_flush_context(NULL, 1, "gldSetFenceQ"); return 0; }
uint32_t gldClearFence(void *shr, void *f) { (void)shr; (void)f; return 0; }
uint32_t gldFlushFenceOnQueue(void *q, void *f) { (void)q; (void)f; mali_mesa_flush_context(NULL, 1, "gldFlushFenceQ"); return 0; }
uint32_t gldFinishFenceOnQueue(void *q, void *f) { (void)q; (void)f; mali_mesa_flush_context(NULL, 1, "gldFinishFenceQ"); return 0; }
uint32_t gldWaitForFenceOnContext(void *ctx_ptr, void *f)
{
    (void)f;
    struct MaliContext *ctx = (struct MaliContext *)ctx_ptr;
    mali_mesa_flush_context((ctx && ctx->magic == MALI_CTX_MAGIC) ? ctx->mesa_ctx : NULL, 1, "gldWaitFenceCtx");
    return 0;
}
uint32_t gldWaitForFenceOnQueue(void *q, void *f) { (void)q; (void)f; return 0; }
uint32_t gldGetFenceStatus(void *shr, void *f) { (void)shr; (void)f; return 1; }
uint32_t gldGetFenceProfilingInfo(void *shr, void *f, void *info) { (void)shr; (void)f; (void)info; return 0; }
uint32_t gldDestroyFence(void *shr, void *f) { (void)shr; return free_obj(f); }

uint32_t gldCreateQuery(void *ctx, void **q_ret, uint32_t target) { (void)ctx; (void)target; return alloc_obj(q_ret, 0x51525930U); }
uint32_t gldModifyQuery(void *ctx, void *q, uint32_t op) { (void)ctx; (void)q; (void)op; return 0; }
uint32_t gldGetQueryInfo(void *ctx, void *q, uint32_t pname, void *params) { (void)ctx; (void)q; (void)pname; (void)params; return 0; }
uint32_t gldDestroyQuery(void *ctx, void *q) { (void)ctx; return free_obj(q); }

uint32_t gldObjectPurgeable(void *shr, uint32_t type, void *obj, uint32_t opt) { (void)shr;(void)type;(void)obj;(void)opt; return 0; }
uint32_t gldObjectUnpurgeable(void *shr, uint32_t type, void *obj, uint32_t opt) { (void)shr;(void)type;(void)obj;(void)opt; return 0; }

uint32_t gldCreateSampler(void *shr, void **s_ret, void *desc) { (void)shr; (void)desc; return alloc_obj(s_ret, 0x534d5030U); }
uint32_t gldDestroySampler(void *shr, void *s) { (void)shr; return free_obj(s); }

/* ---- Device Partitions & OpenCL Compute Stubs (required by 0x7a dlsym loop) ---- */
uint32_t gldCreateDevicePartitionGroup(void *d, void **o) { (void)d; return alloc_obj(o, 0x434c3031U); }
uint32_t gldDestroyDevicePartitionGroup(void *o) { return free_obj(o); }
uint32_t gldCreateDevicePartition(void *d, void **o) { (void)d; return alloc_obj(o, 0x434c3032U); }
uint32_t gldDestroyDevicePartition(void *o) { return free_obj(o); }
uint32_t gldGetDevicePartitionInfo(void *d, uint32_t p, void *v) { (void)d;(void)p;(void)v; return 0; }
uint32_t gldCreateComputeContext(void *s, void **o) { (void)s; return alloc_obj(o, 0x434c3033U); }
uint32_t gldDestroyComputeContext(void *o) { return free_obj(o); }
uint32_t gldCreateQueue(void *c, void **o) { (void)c; return alloc_obj(o, 0x434c3034U); }
uint32_t gldDestroyQueue(void *o) { return free_obj(o); }
uint32_t gldFlushQueue(void *q) { (void)q; return 0; }
uint32_t gldFinishQueue(void *q) { (void)q; return 0; }
uint32_t gldCreateComputeModule(void *c, void **o) { (void)c; return alloc_obj(o, 0x434c3035U); }
uint32_t gldDestroyComputeModule(void *o) { return free_obj(o); }
uint32_t gldCompileComputeModule(void *m) { (void)m; return 0; }
uint32_t gldLinkComputeModules(void *m) { (void)m; return 0; }
uint32_t gldCreateComputeProgram(void *c, void **o) { (void)c; return alloc_obj(o, 0x434c3036U); }
uint32_t gldDestroyComputeProgram(void *o) { return free_obj(o); }
uint32_t gldLinkComputeProgram(void *p) { (void)p; return 0; }
uint32_t gldWriteComputeProgramBinary(void *p) { (void)p; return 0; }
uint32_t gldCreateKernel(void *p, void **o) { (void)p; return alloc_obj(o, 0x434c3037U); }
uint32_t gldDestroyKernel(void *o) { return free_obj(o); }
uint32_t gldExecuteKernel(void *q, void *k) { (void)q; (void)k; return 0; }
uint32_t gldExecuteNativeKernel(void *q, void *k) { (void)q; (void)k; return 0; }
uint32_t gldCopyBufferDataWithQueue(void *q) { (void)q; return 0; }
uint32_t gldCopyTextureDataWithQueue(void *q) { (void)q; return 0; }
uint32_t gldCopyBufferDataToTextureWithQueue(void *q) { (void)q; return 0; }
uint32_t gldCopyTextureDataToBufferWithQueue(void *q) { (void)q; return 0; }
