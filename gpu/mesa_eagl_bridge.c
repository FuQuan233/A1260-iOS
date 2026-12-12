/*
 * mesa_eagl_bridge.c — Bridges iOS 6.1.3 OpenGLES.framework / GLEngine
 * GLIFunctionDispatch directly into Mesa 23.3.6 Gallium Lima (ARM Mali-400 MP2),
 * including full IOSurface renderbuffer + GL_TEXTURE_2D render target support
 * for QuartzCore / backboardd / SpringBoard hardware compositing.
 */

#include "mesa_eagl_bridge.h"
#include "drm_xnu_shim.h"
#include "gli_dispatch_offsets.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/time.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include "util/u_memory.h"
#include "util/u_inlines.h"
#include "pipe/p_screen.h"
#include "pipe/p_context.h"
#include "pipe/p_state.h"
#include "frontend/api.h"
#include "state_tracker/st_context.h"
#include "main/context.h"
#include "main/fbobject.h"
#include "main/texobj.h"
#include "glapi/glapi.h"
#include "glapitable.h"
#include "lima_drm_public.h"
#include "drm-uapi/drm.h"
#include "drm-uapi/lima_drm.h"
#include "frontend/winsys_handle.h"
#include "pan_tiling.h"
struct lima_context;
#include "lima_screen.h"
#include "lima_resource.h"
#include "lima_bo.h"
extern int drmIoctl(int fd, unsigned long request, void *arg);

/* iOS 6.1.3 IOSurface.framework C API */
extern uint32_t IOSurfaceGetID(void *surface);
extern size_t   IOSurfaceGetWidth(void *surface);
extern size_t   IOSurfaceGetHeight(void *surface);
extern size_t   IOSurfaceGetBytesPerRow(void *surface);
extern uint32_t IOSurfaceGetPixelFormat(void *surface);
extern uint32_t IOSurfaceGetSeed(void *surface);
extern int      IOSurfaceLock(void *surface, uint32_t options, uint32_t *seed);
extern int      IOSurfaceUnlock(void *surface, uint32_t options, uint32_t *seed);
extern void    *IOSurfaceGetBaseAddress(void *surface);

#ifndef GL_UNSIGNED_INT_8_8_8_8_REV
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#endif
#ifndef GL_PACK_ROW_BYTES_APPLE
#define GL_PACK_ROW_BYTES_APPLE 0x8A15
#endif
#ifndef GL_UNPACK_ROW_BYTES_APPLE
#define GL_UNPACK_ROW_BYTES_APPLE 0x8A16
#endif
#ifndef GL_UNPACK_CLIENT_STORAGE_APPLE
#define GL_UNPACK_CLIENT_STORAGE_APPLE 0x85B2
#endif
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef GL_HALF_FLOAT_OES
#define GL_HALF_FLOAT_OES 0x8D61
#endif
#ifndef GL_RED_EXT
#define GL_RED_EXT 0x1903
#endif
#ifndef GL_RG_EXT
#define GL_RG_EXT 0x8227
#endif

#define MAX_IOSURFACE_OBJS 512
#define MAX_FBO_BINDINGS   128
#define IOSURF_TEX_BMAP_BITS 2048

struct MaliIOSurfaceObj {
    int      in_use;
    int      is_rbo;      /* 1 = GL_RENDERBUFFER, 0 = GL_TEXTURE_2D */
    GLuint   gl_id;
    void    *gfx_tex;
    uint32_t surface_id;
    void    *surface_ref;
    uint32_t width;
    uint32_t height;
    uint32_t row_bytes;
    uint32_t pixel_format;
    uint32_t flags;
    uint32_t last_seed;   /* IOSurfaceGetSeed at last upload/download */
    int      dirty;       /* 1 if rendered into since last IOSurface sync */
    int      zero_copy;   /* 1 if Mali BO directly maps the IOSurface PA */
    uint32_t ext_bo_handle;
};

struct MaliFboColorMap {
    int    in_use;
    GLuint fbo_id;
    int    is_rbo;        /* 1 = renderbuffer, 0 = texture2D */
    GLuint color_id;
};

struct MaliMesaContext {
    struct MaliMesaContext *next;
    void    *gli_ctx;
    void   **front_dispatch;
    void   **back_dispatch;
    struct st_context *st;
    uint8_t  api; /* 1 = ES 1.1, 2 = ES 2.0 */

    GLuint bound_rbo;
    GLuint bound_tex2d;
    GLuint active_tex_unit;
    GLuint unit_tex2d[8];
    GLuint bound_fbo;
    GLint  scissor_box[4];

    GLint  unpack_row_bytes;   /* GL_UNPACK_ROW_BYTES_APPLE (0x8A16) */
    GLint  pack_row_bytes;     /* GL_PACK_ROW_BYTES_APPLE (0x8A15) */
    GLint  unpack_row_length;  /* GL_UNPACK_ROW_LENGTH (0x0CF2) */
    GLint  unpack_alignment;   /* GL_UNPACK_ALIGNMENT (default 4) */

    struct MaliFboColorMap fbo_colors[MAX_FBO_BINDINGS];
    char ext_cache[2048];
};

static pthread_mutex_t g_bridge_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_drm_fd = -1;
static struct pipe_frontend_screen *g_fscreen = NULL;
static struct MaliMesaContext *g_ctx_list = NULL;
static struct MaliIOSurfaceObj g_iosurf_objs[MAX_IOSURFACE_OBJS];
static uint32_t g_iosurf_tex_bitmap[IOSURF_TEX_BMAP_BITS / 32];
static int g_trace_checked = 0;
static int g_trace_enabled = 0;
static int g_fps_checked = 0;
static int g_fps_enabled = 0;

static inline int mali_fps_on(void)
{
    if (!g_fps_checked) {
        g_fps_enabled = (access("/tmp/mali_fps", 0) == 0) ? 1 : 0;
        g_fps_checked = 1;
    }
    return g_fps_enabled;
}

static inline double mali_now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000.0 + tv.tv_usec * 0.001;
}

static uint32_t g_prof_draws = 0;
static uint32_t g_prof_frames = 0;
static double   g_prof_draw_ms = 0.0;
static double   g_prof_finish_ms = 0.0;
static double   g_prof_detile_ms = 0.0;
static double   g_prof_seed_ms = 0.0;
static double   g_prof_tex_ms = 0.0;
static double   g_prof_fbo_ms = 0.0;
static double   g_prof_fbo_t0 = 0.0;
static double   g_prof_window_t0 = 0.0;

static pthread_once_t g_tls_once = PTHREAD_ONCE_INIT;
static pthread_key_t  g_tls_ctx_key;

static void tls_key_init(void)
{
    pthread_key_create(&g_tls_ctx_key, NULL);
}

static int g_diag_lines = 0;

static inline int mali_trace_on(void)
{
    return g_trace_enabled;
}

static void mali_trace_poll(void)
{
    int on = (access("/tmp/mali_trace", 0) == 0) ? 1 : 0;
    if (on && !g_trace_enabled)
        g_diag_lines = 0;
    g_trace_enabled = on;
}

void mali_mesa_trace(const char *fmt, ...)
{
    static int trace_lines = 0;
    if (!mali_trace_on() || trace_lines >= 60) return;
    trace_lines++;
    fprintf(stderr, "[mali#%d] ", trace_lines);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

static int bridge_st_get_param(struct pipe_frontend_screen *fscreen,
                               enum st_manager_param param)
{
    (void)fscreen; (void)param;
    return 0;
}

int mali_mesa_init(unsigned int iokit_service)
{
    pthread_once(&g_tls_once, tls_key_init);
    pthread_mutex_lock(&g_bridge_lock);
    if (g_fscreen) {
        pthread_mutex_unlock(&g_bridge_lock);
        return 0;
    }
    g_drm_fd = xnu_drm_open(iokit_service);
    if (g_drm_fd < 0) {
        pthread_mutex_unlock(&g_bridge_lock);
        return -1;
    }
    struct pipe_screen *pscreen = lima_drm_screen_create(g_drm_fd);
    if (!pscreen) {
        xnu_drm_close(g_drm_fd);
        g_drm_fd = -1;
        pthread_mutex_unlock(&g_bridge_lock);
        return -1;
    }
    g_fscreen = CALLOC_STRUCT(pipe_frontend_screen);
    if (!g_fscreen) {
        pscreen->destroy(pscreen);
        xnu_drm_close(g_drm_fd);
        g_drm_fd = -1;
        pthread_mutex_unlock(&g_bridge_lock);
        return -1;
    }
    g_fscreen->screen = pscreen;
    g_fscreen->get_param = bridge_st_get_param;
    pthread_mutex_unlock(&g_bridge_lock);
    return 0;
}

void mali_mesa_terminate(void)
{
    pthread_mutex_lock(&g_bridge_lock);
    if (g_fscreen) {
        if (g_fscreen->screen)
            g_fscreen->screen->destroy(g_fscreen->screen);
        FREE(g_fscreen);
        g_fscreen = NULL;
    }
    if (g_drm_fd >= 0) {
        xnu_drm_close(g_drm_fd);
        g_drm_fd = -1;
    }
    memset(g_iosurf_objs, 0, sizeof(g_iosurf_objs));
    memset(g_iosurf_tex_bitmap, 0, sizeof(g_iosurf_tex_bitmap));
    pthread_mutex_unlock(&g_bridge_lock);
}

static struct MaliMesaContext *find_ctx_by_gli(void *gli_ctx)
{
    if (!gli_ctx) return NULL;
    pthread_once(&g_tls_once, tls_key_init);
    struct MaliMesaContext *cur = (struct MaliMesaContext *)pthread_getspecific(g_tls_ctx_key);
    if (cur && cur->gli_ctx == gli_ctx)
        return cur;

    pthread_mutex_lock(&g_bridge_lock);
    for (struct MaliMesaContext *c = g_ctx_list; c; c = c->next) {
        if (c->gli_ctx == gli_ctx) {
            pthread_mutex_unlock(&g_bridge_lock);
            return c;
        }
    }
    pthread_mutex_unlock(&g_bridge_lock);
    return NULL;
}

static struct _glapi_table *mali_prepare_dispatch(void *gli_ctx)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    if (!m || !m->st)
        return _glapi_get_dispatch();

    struct MaliMesaContext *cur = (struct MaliMesaContext *)pthread_getspecific(g_tls_ctx_key);
    if (cur != m || _glapi_get_context() != m->st->ctx) {
        st_api_make_current(m->st, NULL, NULL);
        pthread_setspecific(g_tls_ctx_key, m);
    }
    return _glapi_get_dispatch();
}

static void iosurf_remove_id(int is_rbo, GLuint gl_id)
{
    if (!gl_id) return;
    pthread_mutex_lock(&g_bridge_lock);
    for (int i = 0; i < MAX_IOSURFACE_OBJS; ++i) {
        if (g_iosurf_objs[i].in_use &&
            g_iosurf_objs[i].is_rbo == is_rbo &&
            g_iosurf_objs[i].gl_id == gl_id) {
            memset(&g_iosurf_objs[i], 0, sizeof(g_iosurf_objs[i]));
        }
    }
    if (!is_rbo && gl_id < IOSURF_TEX_BMAP_BITS)
        g_iosurf_tex_bitmap[gl_id >> 5] &= ~(1U << (gl_id & 31));
    pthread_mutex_unlock(&g_bridge_lock);
}

static void iosurf_refresh_if_seed_changed(struct MaliMesaContext *m, GLuint tex_id);

static void iosurf_mark_bound_fbo_dirty(struct MaliMesaContext *m)
{
    if (!m || !m->st || !m->st->ctx) return;
    struct gl_framebuffer *fb = m->st->ctx->DrawBuffer;
    if (!fb || fb->Name == 0) return;

    int is_rbo = -1;
    GLuint color_id = 0;
    const struct gl_renderbuffer_attachment *att = &fb->Attachment[BUFFER_COLOR0];
    if (att->Type == GL_TEXTURE && att->Texture) {
        is_rbo = 0;
        color_id = att->Texture->Name;
    } else if (att->Type == GL_RENDERBUFFER && att->Renderbuffer) {
        is_rbo = 1;
        color_id = att->Renderbuffer->Name;
    }
    if (color_id == 0) return;

    pthread_mutex_lock(&g_bridge_lock);
    for (int i = 0; i < MAX_IOSURFACE_OBJS; ++i) {
        if (g_iosurf_objs[i].in_use &&
            g_iosurf_objs[i].is_rbo == is_rbo &&
            g_iosurf_objs[i].gl_id == color_id) {
            g_iosurf_objs[i].dirty = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_bridge_lock);
}

static void sync_dirty_iosurfaces(struct MaliMesaContext *m, struct _glapi_table *tbl,
                                  int force_all, void *target_gfx_tex, const char *reason);

/* ---- Include all generated Mesa dispatch thunks ---- */
#include "gli_mesa_thunks_gen.c"

/* ---- Custom thunks for GLEngine bookkeeping, Apple formats, & IOSurface ---- */

static void mali_diag_log(const char *fmt, ...);

static void custom_glClear(void *gli_ctx, GLbitfield mask)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (mali_trace_on()) {
        GLint sc = 0;
        if (tbl && tbl->GetIntegerv) tbl->GetIntegerv(GL_SCISSOR_TEST, &sc);
        mali_diag_log("glClear mask=0x%x fbo=%u sc=%d box=%d,%d,%d,%d",
                      mask, m ? m->bound_fbo : 0, sc,
                      m ? m->scissor_box[0] : 0, m ? m->scissor_box[1] : 0,
                      m ? m->scissor_box[2] : 0, m ? m->scissor_box[3] : 0);
    }
    if (tbl && tbl->Clear) tbl->Clear(mask);
    if (mask & GL_COLOR_BUFFER_BIT)
        iosurf_mark_bound_fbo_dirty(m);
}

static void custom_glScissor(void *gli_ctx, GLint x, GLint y, GLsizei w, GLsizei h)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (m) {
        m->scissor_box[0] = x; m->scissor_box[1] = y;
        m->scissor_box[2] = w; m->scissor_box[3] = h;
    }
    if (mali_trace_on())
        mali_diag_log("glScissor(%d,%d,%d,%d) fbo=%u", x, y, w, h, m ? m->bound_fbo : 0);
    if (tbl && tbl->Scissor) tbl->Scissor(x, y, w, h);
}

static void custom_glActiveTexture(void *gli_ctx, GLenum texture)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (m && texture >= GL_TEXTURE0 && texture < GL_TEXTURE0 + 8) {
        m->active_tex_unit = (GLuint)(texture - GL_TEXTURE0);
        m->bound_tex2d = m->unit_tex2d[m->active_tex_unit];
    }
    if (tbl && tbl->ActiveTexture) tbl->ActiveTexture(texture);
}

static inline void refresh_bound_iosurf_textures(struct MaliMesaContext *m)
{
    if (!m) return;
    for (int u = 0; u < 8; ++u) {
        GLuint t = m->unit_tex2d[u];
        if (t && t < IOSURF_TEX_BMAP_BITS &&
            (g_iosurf_tex_bitmap[t >> 5] & (1U << (t & 31))))
            iosurf_refresh_if_seed_changed(m, t);
    }
}

static void custom_glDrawArrays(void *gli_ctx, GLenum mode, GLint first, GLsizei count)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_mesa_trace("glDrawArrays(mode=%u first=%d cnt=%d) fbo=%u", mode, first, count, m ? m->bound_fbo : 0);
    refresh_bound_iosurf_textures(m);
    if (tbl && tbl->DrawArrays) tbl->DrawArrays(mode, first, count);
    iosurf_mark_bound_fbo_dirty(m);
}

static void mali_diag_log(const char *fmt, ...)
{
    if (!mali_trace_on() || g_diag_lines >= 120) return;
    g_diag_lines++;
    FILE *fp = fopen("/var/mobile/Library/Caches/mali_diag.log", "a");
    if (!fp) fp = stderr;
    fprintf(fp, "[p%d #%d] ", (int)getpid(), g_diag_lines);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fprintf(fp, "\n");
    if (fp != stderr) fclose(fp);
}

static void custom_glShaderSource(void *gli_ctx, GLuint shader, GLsizei count,
                                  const GLchar *const *string, const GLint *length)
{
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (tbl && tbl->ShaderSource)
        tbl->ShaderSource(shader, count, string, length);
}

static void custom_glCompileShader(void *gli_ctx, GLuint shader)
{
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (!tbl || !tbl->CompileShader) return;
    tbl->CompileShader(shader);
    GLint ok = 1;
    if (tbl->GetShaderiv) tbl->GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0}, src[1024] = {0};
        if (tbl->GetShaderInfoLog) tbl->GetShaderInfoLog(shader, sizeof(log) - 1, NULL, log);
        if (tbl->GetShaderSource) tbl->GetShaderSource(shader, sizeof(src) - 1, NULL, src);
        mali_diag_log("COMPILE FAIL shader=%u log=[%s] src=[%.400s]", shader, log, src);
    }
}

static void custom_glLinkProgram(void *gli_ctx, GLuint program)
{
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (!tbl || !tbl->LinkProgram) return;
    tbl->LinkProgram(program);
    GLint ok = 1;
    if (tbl->GetProgramiv) tbl->GetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        if (tbl->GetProgramInfoLog) tbl->GetProgramInfoLog(program, sizeof(log) - 1, NULL, log);
        mali_diag_log("LINK FAIL prog=%u log=[%s]", program, log);
    }
}

static void custom_glDrawElements(void *gli_ctx, GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    int log_this = (mali_trace_on() && g_diag_lines < 120);
    if (log_this && tbl && tbl->GetIntegerv) {
        GLint prog = 0, fbo = 0, blend = 0, scis = 0;
        tbl->GetIntegerv(GL_CURRENT_PROGRAM, &prog);
        tbl->GetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
        tbl->GetIntegerv(GL_BLEND, &blend);
        tbl->GetIntegerv(GL_SCISSOR_TEST, &scis);
        mali_diag_log("DrawElem cnt=%d fbo=%d prog=%d t0=%u t1=%u bl=%d sc=%d(%d,%d,%d,%d)",
                      count, fbo, prog, m ? m->unit_tex2d[0] : 0, m ? m->unit_tex2d[1] : 0,
                      blend, scis, m ? m->scissor_box[0] : 0, m ? m->scissor_box[1] : 0,
                      m ? m->scissor_box[2] : 0, m ? m->scissor_box[3] : 0);
    }
    refresh_bound_iosurf_textures(m);
    double td0 = mali_fps_on() ? mali_now_ms() : 0.0;
    if (tbl && tbl->DrawElements) tbl->DrawElements(mode, count, type, indices);
    if (mali_fps_on()) {
        g_prof_draws++;
        g_prof_draw_ms += (mali_now_ms() - td0);
    }
    iosurf_mark_bound_fbo_dirty(m);
}

static void custom_glFinish(void *gli_ctx)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_mesa_trace("glFinish() fbo=%u", m ? m->bound_fbo : 0);
    if (tbl && tbl->Finish) tbl->Finish();
    sync_dirty_iosurfaces(m, tbl, 0, NULL, "glFinish");
}

static void custom_glFlush(void *gli_ctx)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_diag_log("glFlush fbo=%u", m ? m->bound_fbo : 0);
    if (tbl && tbl->Flush) tbl->Flush();
    sync_dirty_iosurfaces(m, tbl, 0, NULL, "glFlush");
}

static size_t gl_bytes_per_pixel(GLenum format, GLenum type)
{
    size_t comps = 0;
    switch (format) {
    case GL_ALPHA:
    case GL_LUMINANCE:
    case GL_RED_EXT:
        comps = 1;
        break;
    case GL_LUMINANCE_ALPHA:
    case GL_RG_EXT:
        comps = 2;
        break;
    case GL_RGB:
        comps = 3;
        break;
    case GL_RGBA:
    case GL_BGRA_EXT:
        comps = 4;
        break;
    default:
        return 0;
    }
    switch (type) {
    case GL_UNSIGNED_BYTE:
    case GL_BYTE:
        return comps;
    case GL_UNSIGNED_SHORT_5_6_5:
    case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_5_5_5_1:
        return 2;
    case GL_UNSIGNED_SHORT:
    case GL_SHORT:
    case GL_HALF_FLOAT_OES:
        return comps * 2;
    case GL_UNSIGNED_INT_8_8_8_8_REV:
        return 4;
    case GL_FLOAT:
    case GL_UNSIGNED_INT:
    case GL_INT:
        return comps * 4;
    default:
        return 0;
    }
}

static void custom_glPixelStorei(void *gli_ctx, GLenum pname, GLint param)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (pname == GL_UNPACK_ROW_BYTES_APPLE) {
        static int rb_log = 0;
        if (rb_log < 8 && param > 0) {
            mali_diag_log("PixelStorei UNPACK_ROW_BYTES_APPLE=%d", param);
            rb_log++;
        }
        if (m) m->unpack_row_bytes = (param > 0) ? param : 0;
        return;
    }
    if (pname == GL_PACK_ROW_BYTES_APPLE) {
        if (m) m->pack_row_bytes = (param > 0) ? param : 0;
        return;
    }
    if (pname == GL_UNPACK_CLIENT_STORAGE_APPLE) {
        return;
    }
    if (m) {
        if (pname == GL_UNPACK_ROW_LENGTH) {
            m->unpack_row_bytes = 0;
            m->unpack_row_length = (param > 0) ? param : 0;
        } else if (pname == GL_UNPACK_ALIGNMENT) {
            m->unpack_alignment = (param > 0) ? param : 4;
        }
    }
    if (tbl && tbl->PixelStorei)
        tbl->PixelStorei(pname, param);
}

static void custom_glTexImage2D(void *gli_ctx, GLenum target, GLint level, GLint internalformat,
                                GLsizei width, GLsizei height, GLint border,
                                GLenum format, GLenum type, const GLvoid *pixels)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_mesa_trace("glTexImage2D(tgt=0x%x int=0x%x %dx%d fmt=0x%x type=0x%x pix=%p)",
                    target, internalformat, width, height, format, type, pixels);
    if (m && target == GL_TEXTURE_2D && m->bound_tex2d && level == 0)
        iosurf_remove_id(0, m->bound_tex2d);

    /* Normalize Apple GL_APPLE_texture_format_BGRA8888 / UNSIGNED_INT_8_8_8_8_REV
     * to Khronos GL_EXT_texture_format_BGRA8888 accepted by Mesa ES 2.0 */
    if (format == GL_BGRA_EXT) {
        if (internalformat == GL_RGBA || internalformat == GL_RGBA8)
            internalformat = GL_BGRA_EXT;
        if (type == GL_UNSIGNED_INT_8_8_8_8_REV)
            type = GL_UNSIGNED_BYTE;
    } else if (type == GL_UNSIGNED_INT_8_8_8_8_REV) {
        type = GL_UNSIGNED_BYTE;
    }

    if (!tbl || !tbl->TexImage2D) return;

    double tex_t0 = mali_fps_on() ? mali_now_ms() : 0.0;
    if (m && m->unpack_row_bytes > 0 && pixels && width > 0 && height > 0) {
        size_t bpp = gl_bytes_per_pixel(format, type);
        size_t rb = (size_t)m->unpack_row_bytes;
        size_t tight_row = (size_t)width * bpp;
        if (bpp > 0 && rb >= tight_row) {
            if ((rb % bpp) == 0 && tbl->PixelStorei) {
                tbl->PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(rb / bpp));
                tbl->TexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
                tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, m->unpack_row_length);
                tbl->PixelStorei(GL_UNPACK_ALIGNMENT, m->unpack_alignment ? m->unpack_alignment : 4);
                if (mali_fps_on()) g_prof_tex_ms += (mali_now_ms() - tex_t0);
                return;
            }
            uint8_t *packed = (uint8_t *)malloc(tight_row * (size_t)height);
            if (packed) {
                const uint8_t *src = (const uint8_t *)pixels;
                for (GLsizei y = 0; y < height; ++y)
                    memcpy(packed + (size_t)y * tight_row, src + (size_t)y * rb, tight_row);
                if (tbl->PixelStorei) {
                    tbl->PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                }
                tbl->TexImage2D(target, level, internalformat, width, height, border, format, type, packed);
                if (tbl->PixelStorei) {
                    tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, m->unpack_row_length);
                    tbl->PixelStorei(GL_UNPACK_ALIGNMENT, m->unpack_alignment ? m->unpack_alignment : 4);
                }
                free(packed);
                if (mali_fps_on()) g_prof_tex_ms += (mali_now_ms() - tex_t0);
                return;
            }
        }
    }

    tbl->TexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
    if (mali_fps_on()) g_prof_tex_ms += (mali_now_ms() - tex_t0);
}

static void custom_glTexSubImage2D(void *gli_ctx, GLenum target, GLint level,
                                   GLint xoffset, GLint yoffset, GLsizei width, GLsizei height,
                                   GLenum format, GLenum type, const GLvoid *pixels)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (type == GL_UNSIGNED_INT_8_8_8_8_REV)
        type = GL_UNSIGNED_BYTE;
    if (!tbl || !tbl->TexSubImage2D) return;

    if (m && m->unpack_row_bytes > 0 && pixels && width > 0 && height > 0) {
        size_t bpp = gl_bytes_per_pixel(format, type);
        size_t rb = (size_t)m->unpack_row_bytes;
        size_t tight_row = (size_t)width * bpp;
        if (bpp > 0 && rb >= tight_row) {
            if ((rb % bpp) == 0 && tbl->PixelStorei) {
                tbl->PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(rb / bpp));
                tbl->TexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
                tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, m->unpack_row_length);
                tbl->PixelStorei(GL_UNPACK_ALIGNMENT, m->unpack_alignment ? m->unpack_alignment : 4);
                return;
            }
            uint8_t *packed = (uint8_t *)malloc(tight_row * (size_t)height);
            if (packed) {
                const uint8_t *src = (const uint8_t *)pixels;
                for (GLsizei y = 0; y < height; ++y)
                    memcpy(packed + (size_t)y * tight_row, src + (size_t)y * rb, tight_row);
                if (tbl->PixelStorei) {
                    tbl->PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                }
                tbl->TexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, packed);
                if (tbl->PixelStorei) {
                    tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, m->unpack_row_length);
                    tbl->PixelStorei(GL_UNPACK_ALIGNMENT, m->unpack_alignment ? m->unpack_alignment : 4);
                }
                free(packed);
                return;
            }
        }
    }

    tbl->TexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
}

static void custom_glGenRenderbuffers(void *gli_ctx, GLsizei n, GLuint *ids)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    typedef void (*fn_t)(void *, GLsizei, GLuint *);
    fn_t orig = (m && m->back_dispatch) ? (fn_t)m->back_dispatch[GLI_SLOT_glGenRenderbuffers] : NULL;
    if (orig && (void *)orig != (void *)custom_glGenRenderbuffers) {
        orig(gli_ctx, n, ids);
    } else if (tbl && tbl->GenRenderbuffers) {
        tbl->GenRenderbuffers(n, ids);
    }
}

static void custom_glDeleteRenderbuffers(void *gli_ctx, GLsizei n, const GLuint *ids)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (ids && n > 0) {
        for (GLsizei i = 0; i < n; ++i)
            iosurf_remove_id(1, ids[i]);
    }
    if (tbl && tbl->DeleteRenderbuffers)
        tbl->DeleteRenderbuffers(n, ids);
    typedef void (*fn_t)(void *, GLsizei, const GLuint *);
    fn_t orig = (m && m->back_dispatch) ? (fn_t)m->back_dispatch[GLI_SLOT_glDeleteRenderbuffers] : NULL;
    if (orig && (void *)orig != (void *)custom_glDeleteRenderbuffers)
        orig(gli_ctx, n, ids);
}

static void custom_glBindRenderbuffer(void *gli_ctx, GLenum target, GLuint rb)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (m) {
        m->bound_rbo = rb;
        typedef void (*fn_t)(void *, GLenum, GLuint);
        fn_t orig = m->back_dispatch ? (fn_t)m->back_dispatch[GLI_SLOT_glBindRenderbuffer] : NULL;
        if (orig && (void *)orig != (void *)custom_glBindRenderbuffer)
            orig(gli_ctx, target, rb);
    }
    if (tbl && tbl->BindRenderbuffer)
        tbl->BindRenderbuffer(target, rb);
}

static void custom_glRenderbufferStorage(void *gli_ctx, GLenum target, GLenum internalformat,
                                         GLsizei width, GLsizei height)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (m && m->bound_rbo)
        iosurf_remove_id(1, m->bound_rbo);
    if (tbl && tbl->RenderbufferStorage)
        tbl->RenderbufferStorage(target, internalformat, width, height);
}

static void custom_glGenTextures(void *gli_ctx, GLsizei n, GLuint *ids)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    typedef void (*fn_t)(void *, GLsizei, GLuint *);
    fn_t orig = (m && m->back_dispatch) ? (fn_t)m->back_dispatch[GLI_SLOT_glGenTextures] : NULL;
    if (orig && (void *)orig != (void *)custom_glGenTextures) {
        orig(gli_ctx, n, ids);
    } else if (tbl && tbl->GenTextures) {
        tbl->GenTextures(n, ids);
    }
}

static void custom_glDeleteTextures(void *gli_ctx, GLsizei n, const GLuint *ids)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (ids && n > 0) {
        for (GLsizei i = 0; i < n; ++i)
            iosurf_remove_id(0, ids[i]);
    }
    if (tbl && tbl->DeleteTextures)
        tbl->DeleteTextures(n, ids);
    typedef void (*fn_t)(void *, GLsizei, const GLuint *);
    fn_t orig = (m && m->back_dispatch) ? (fn_t)m->back_dispatch[GLI_SLOT_glDeleteTextures] : NULL;
    if (orig && (void *)orig != (void *)custom_glDeleteTextures)
        orig(gli_ctx, n, ids);
}

static void custom_glBindTexture(void *gli_ctx, GLenum target, GLuint tex)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (m) {
        if (target == GL_TEXTURE_2D) {
            m->bound_tex2d = tex;
            if (m->active_tex_unit < 8)
                m->unit_tex2d[m->active_tex_unit] = tex;
        }
        typedef void (*fn_t)(void *, GLenum, GLuint);
        fn_t orig = m->back_dispatch ? (fn_t)m->back_dispatch[GLI_SLOT_glBindTexture] : NULL;
        if (orig && (void *)orig != (void *)custom_glBindTexture)
            orig(gli_ctx, target, tex);
    }
    if (tbl && tbl->BindTexture)
        tbl->BindTexture(target, tex);
}

static void custom_glBindFramebuffer(void *gli_ctx, GLenum target, GLuint fb)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (m && (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER)) {
        if (m->bound_fbo != fb) {
            if (fb == 0) mali_trace_poll();
            if (mali_fps_on() && m->bound_fbo == 0 && fb != 0)
                g_prof_fbo_t0 = mali_now_ms();
            mali_diag_log("BindFBO %u -> %u", m->bound_fbo, fb);
            sync_dirty_iosurfaces(m, tbl, 0, NULL, "BindFBO");
            if (mali_fps_on() && fb == 0 && g_prof_fbo_t0 > 0.0) {
                g_prof_fbo_ms += (mali_now_ms() - g_prof_fbo_t0);
                g_prof_fbo_t0 = 0.0;
            }
        }
        m->bound_fbo = fb;
    }
    if (tbl && tbl->BindFramebuffer)
        tbl->BindFramebuffer(target, fb);
}

static void fbo_record_color_attach(struct MaliMesaContext *m, int is_rbo, GLuint color_id)
{
    if (!m || !m->bound_fbo) return;
    int slot = -1;
    for (int i = 0; i < MAX_FBO_BINDINGS; ++i) {
        if (m->fbo_colors[i].in_use && m->fbo_colors[i].fbo_id == m->bound_fbo) {
            slot = i;
            break;
        }
        if (!m->fbo_colors[i].in_use && slot < 0)
            slot = i;
    }
    if (slot >= 0) {
        m->fbo_colors[slot].in_use   = (color_id != 0);
        m->fbo_colors[slot].fbo_id   = m->bound_fbo;
        m->fbo_colors[slot].is_rbo   = is_rbo;
        m->fbo_colors[slot].color_id = color_id;
    }
}

static void custom_glFramebufferTexture2D(void *gli_ctx, GLenum target, GLenum attachment,
                                          GLenum textarget, GLuint texture, GLint level)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_mesa_trace("glFramebufferTexture2D(att=0x%x tex=%u) fbo=%u", attachment, texture, m ? m->bound_fbo : 0);
    if (attachment == GL_COLOR_ATTACHMENT0) {
        sync_dirty_iosurfaces(m, tbl, 0, NULL, "FBOTex2D");
        fbo_record_color_attach(m, 0, texture);
    }
    if (tbl && tbl->FramebufferTexture2D)
        tbl->FramebufferTexture2D(target, attachment, textarget, texture, level);
}

static void custom_glFramebufferRenderbuffer(void *gli_ctx, GLenum target, GLenum attachment,
                                             GLenum renderbuffertarget, GLuint renderbuffer)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_mesa_trace("glFramebufferRenderbuffer(att=0x%x rbo=%u) fbo=%u", attachment, renderbuffer, m ? m->bound_fbo : 0);
    if (attachment == GL_COLOR_ATTACHMENT0) {
        sync_dirty_iosurfaces(m, tbl, 0, NULL, "FBORbo");
        fbo_record_color_attach(m, 1, renderbuffer);
    }
    if (tbl && tbl->FramebufferRenderbuffer)
        tbl->FramebufferRenderbuffer(target, attachment, renderbuffertarget, renderbuffer);
}

/* Apple OpenGLES.framework shares slot 591 for BOTH glDeleteProgram and glDeleteShader! */
static void custom_glDeleteProgramOrShader(void *gli_ctx, GLuint obj)
{
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (!tbl || obj == 0) return;
    if (tbl->IsProgram && tbl->IsProgram(obj)) {
        if (tbl->DeleteProgram) tbl->DeleteProgram(obj);
    } else if (tbl->IsShader && tbl->IsShader(obj)) {
        if (tbl->DeleteShader) tbl->DeleteShader(obj);
    }
}

static const GLubyte *custom_glGetString(void *gli_ctx, GLenum name)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_mesa_trace("glGetString(0x%x)", name);
    if (name == GL_VENDOR)
        return (const GLubyte *)"ARM";
    if (name == GL_RENDERER)
        return (const GLubyte *)"ARM Mali-400 MP2";
    if (name == 0x8a1eU) /* Apple private string query */
        return (const GLubyte *)"";
    if (name == GL_EXTENSIONS && m && tbl && tbl->GetString) {
        const char *base = (const char *)tbl->GetString(GL_EXTENSIONS);
        if (!base) base = "";
        if (!m->ext_cache[0]) {
            snprintf(m->ext_cache, sizeof(m->ext_cache),
                     "%s GL_EXT_texture_format_BGRA8888 GL_APPLE_texture_format_BGRA8888 "
                     "GL_APPLE_row_bytes GL_EXT_unpack_subimage "
                     "GL_APPLE_framebuffer_multisample GL_APPLE_sync GL_APPLE_texture_max_level "
                     "GL_EXT_discard_framebuffer GL_OES_vertex_array_object GL_OES_rgb8_rgba8",
                     base);
        }
        return (const GLubyte *)m->ext_cache;
    }
    return (tbl && tbl->GetString) ? tbl->GetString(name) : (const GLubyte *)"";
}

/* ---- Apple / EXT convenience slots (18 remaining slots) ---- */

static void apple_glGenFences(void *gli_ctx, GLsizei n, GLuint *fences)
{
    (void)gli_ctx;
    static GLuint next_fence = 1;
    if (!fences || n <= 0) return;
    for (GLsizei i = 0; i < n; ++i) fences[i] = next_fence++;
}
static void apple_glDeleteFences(void *gli_ctx, GLsizei n, const GLuint *fences) { (void)gli_ctx;(void)n;(void)fences; }
static void apple_glSetFence(void *gli_ctx, GLuint fence)
{
    (void)fence;
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (tbl && tbl->Flush) tbl->Flush();
    sync_dirty_iosurfaces(m, tbl, 0, NULL, "glSetFence");
}

static void custom_glDiscardFramebufferEXT(void *gli_ctx, GLenum target,
                                           GLsizei numAttachments, const GLenum *attachments)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    mali_diag_log("DiscardFB fbo=%u n=%d att0=0x%x", m ? m->bound_fbo : 0, (int)numAttachments,
                  (attachments && numAttachments > 0) ? attachments[0] : 0);
    /* Preserve GL_COLOR_ATTACHMENT0 tiles so partial dirty-rect redraws never flash black!
     * Only discard depth/stencil attachments. */
    if (!tbl || !tbl->DiscardFramebufferEXT || !attachments || numAttachments <= 0)
        return;
    GLenum filtered[8];
    GLsizei n = 0;
    for (GLsizei i = 0; i < numAttachments && n < 8; ++i) {
        if (attachments[i] == GL_COLOR_ATTACHMENT0 || attachments[i] == GL_COLOR_EXT)
            continue;
        filtered[n++] = attachments[i];
    }
    if (n > 0)
        tbl->DiscardFramebufferEXT(target, n, filtered);
}

static GLsync custom_glFenceSyncAPPLE(void *gli_ctx, GLenum condition, GLbitfield flags)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    GLsync s = (tbl && tbl->FenceSync) ? tbl->FenceSync(condition, flags) : (GLsync)0;
    sync_dirty_iosurfaces(m, tbl, 0, NULL, "FenceSync");
    return s;
}

static GLenum custom_glClientWaitSyncAPPLE(void *gli_ctx, GLsync sync, GLbitfield flags, GLuint64 timeout)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    GLenum r = (tbl && tbl->ClientWaitSync) ? tbl->ClientWaitSync(sync, flags, timeout) : GL_ALREADY_SIGNALED;
    sync_dirty_iosurfaces(m, tbl, 0, NULL, "ClientWaitSync");
    return r;
}

static void custom_glWaitSyncAPPLE(void *gli_ctx, GLsync sync, GLbitfield flags, GLuint64 timeout)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (tbl && tbl->WaitSync) tbl->WaitSync(sync, flags, timeout);
    sync_dirty_iosurfaces(m, tbl, 0, NULL, "WaitSync");
}
static GLboolean apple_glIsFence(void *gli_ctx, GLuint fence) { (void)gli_ctx; return fence != 0 ? GL_TRUE : GL_FALSE; }
static GLboolean apple_glTestFence(void *gli_ctx, GLuint fence) { (void)gli_ctx;(void)fence; return GL_TRUE; }
static void apple_glFinishFence(void *gli_ctx, GLuint fence)
{
    (void)fence;
    custom_glFinish(gli_ctx);
}
static GLboolean apple_glTestObject(void *gli_ctx, GLenum obj, GLuint name) { (void)gli_ctx;(void)obj;(void)name; return GL_TRUE; }
static void apple_glFinishObject(void *gli_ctx, GLenum obj, GLint name)
{
    (void)obj;(void)name;
    custom_glFinish(gli_ctx);
}
static void ext_glInsertEventMarker(void *gli_ctx, GLsizei len, const GLchar *marker) { (void)gli_ctx;(void)len;(void)marker; }
static void ext_glPushGroupMarker(void *gli_ctx, GLsizei len, const GLchar *marker) { (void)gli_ctx;(void)len;(void)marker; }
static void ext_glPopGroupMarker(void *gli_ctx) { (void)gli_ctx; }
static void oes_glCurrentPaletteMatrix(void *gli_ctx, GLuint idx) { (void)gli_ctx;(void)idx; }
static void oes_glLoadPaletteFromModelViewMatrix(void *gli_ctx) { (void)gli_ctx; }
static void oes_glMatrixIndexPointer(void *gli_ctx, GLint s, GLenum t, GLsizei st, const void *p) { (void)gli_ctx;(void)s;(void)t;(void)st;(void)p; }
static void oes_glWeightPointer(void *gli_ctx, GLint s, GLenum t, GLsizei st, const void *p) { (void)gli_ctx;(void)s;(void)t;(void)st;(void)p; }
static void apple_glGetFramebufferParameteri(void *gli_ctx, GLenum target, GLenum pname, GLint *params)
{
    (void)gli_ctx;(void)target;(void)pname;
    if (params) *params = 0;
}
static void apple_glResolveMultisampleFramebuffer(void *gli_ctx)
{
    custom_glFlush(gli_ctx);
}
static void apple_glCopyTextureLevels(void *gli_ctx, GLuint dst, GLuint src, GLint base, GLsizei count)
{
    (void)gli_ctx;(void)dst;(void)src;(void)base;(void)count;
}

static void apply_dispatch_table(struct MaliMesaContext *m, void **disp)
{
    if (!m || !disp) return;

    mali_install_generated_thunks(disp);

    disp[GLI_SLOT_glBindTexture]           = (void *)custom_glBindTexture;
    disp[GLI_SLOT_glClear]                 = (void *)custom_glClear;
    disp[GLI_SLOT_glDeleteTextures]        = (void *)custom_glDeleteTextures;
    disp[GLI_SLOT_glDrawArrays]            = (void *)custom_glDrawArrays;
    disp[GLI_SLOT_glDrawElements]          = (void *)custom_glDrawElements;
    disp[GLI_SLOT_glFinish]                = (void *)custom_glFinish;
    disp[GLI_SLOT_glFlush]                 = (void *)custom_glFlush;
    disp[GLI_SLOT_glGenTextures]           = (void *)custom_glGenTextures;
    disp[GLI_SLOT_glGetString]             = (void *)custom_glGetString;
    disp[GLI_SLOT_glPixelStorei]           = (void *)custom_glPixelStorei;
    disp[GLI_SLOT_glScissor]               = (void *)custom_glScissor;
    disp[GLI_SLOT_glActiveTexture]         = (void *)custom_glActiveTexture;
    disp[GLI_SLOT_glTexImage2D]            = (void *)custom_glTexImage2D;
    disp[GLI_SLOT_glTexSubImage2D]         = (void *)custom_glTexSubImage2D;
    disp[GLI_SLOT_glDeleteProgram]         = (void *)custom_glDeleteProgramOrShader;
    disp[GLI_SLOT_glShaderSource]          = (void *)custom_glShaderSource;
    disp[GLI_SLOT_glCompileShader]         = (void *)custom_glCompileShader;
    disp[GLI_SLOT_glLinkProgram]           = (void *)custom_glLinkProgram;
    disp[GLI_SLOT_glBindRenderbuffer]      = (void *)custom_glBindRenderbuffer;
    disp[GLI_SLOT_glDeleteRenderbuffers]   = (void *)custom_glDeleteRenderbuffers;
    disp[GLI_SLOT_glGenRenderbuffers]      = (void *)custom_glGenRenderbuffers;
    disp[GLI_SLOT_glRenderbufferStorage]   = (void *)custom_glRenderbufferStorage;
    disp[GLI_SLOT_glBindFramebuffer]       = (void *)custom_glBindFramebuffer;
    disp[GLI_SLOT_glFramebufferTexture2D]  = (void *)custom_glFramebufferTexture2D;
    disp[GLI_SLOT_glFramebufferRenderbuffer] = (void *)custom_glFramebufferRenderbuffer;
    disp[GLI_SLOT_glDiscardFramebufferEXT] = (void *)custom_glDiscardFramebufferEXT;
    disp[GLI_SLOT_glFenceSyncAPPLE]        = (void *)custom_glFenceSyncAPPLE;
    disp[GLI_SLOT_glClientWaitSyncAPPLE]   = (void *)custom_glClientWaitSyncAPPLE;
    disp[GLI_SLOT_glWaitSyncAPPLE]         = (void *)custom_glWaitSyncAPPLE;

    disp[GLI_SLOT_glGenFencesAPPLE]        = (void *)apple_glGenFences;
    disp[GLI_SLOT_glDeleteFencesAPPLE]     = (void *)apple_glDeleteFences;
    disp[GLI_SLOT_glSetFenceAPPLE]         = (void *)apple_glSetFence;
    disp[GLI_SLOT_glIsFenceAPPLE]          = (void *)apple_glIsFence;
    disp[GLI_SLOT_glTestFenceAPPLE]        = (void *)apple_glTestFence;
    disp[GLI_SLOT_glFinishFenceAPPLE]      = (void *)apple_glFinishFence;
    disp[GLI_SLOT_glTestObjectAPPLE]       = (void *)apple_glTestObject;
    disp[GLI_SLOT_glFinishObjectAPPLE]     = (void *)apple_glFinishObject;
    disp[GLI_SLOT_glInsertEventMarkerEXT]  = (void *)ext_glInsertEventMarker;
    disp[GLI_SLOT_glPushGroupMarkerEXT]    = (void *)ext_glPushGroupMarker;
    disp[GLI_SLOT_glPopGroupMarkerEXT]     = (void *)ext_glPopGroupMarker;
    disp[GLI_SLOT_glCurrentPaletteMatrixOES]           = (void *)oes_glCurrentPaletteMatrix;
    disp[GLI_SLOT_glLoadPaletteFromModelViewMatrixOES] = (void *)oes_glLoadPaletteFromModelViewMatrix;
    disp[GLI_SLOT_glMatrixIndexPointerOES] = (void *)oes_glMatrixIndexPointer;
    disp[GLI_SLOT_glWeightPointerOES]      = (void *)oes_glWeightPointer;
    disp[GLI_SLOT_glGetFramebufferParameteriAPPLE]     = (void *)apple_glGetFramebufferParameteri;
    disp[GLI_SLOT_glResolveMultisampleFramebufferAPPLE]= (void *)apple_glResolveMultisampleFramebuffer;
    disp[GLI_SLOT_glCopyTextureLevelsAPPLE]            = (void *)apple_glCopyTextureLevels;
}

/* ---- Context Lifecycle ---- */

void *mali_mesa_create_context(void *gli_ctx, void *front_disp, void *back_disp,
                               void *shared_mesa_ctx, uint8_t api)
{
    if (!g_fscreen && mali_mesa_init(0) != 0)
        return NULL;

    struct MaliMesaContext *m = (struct MaliMesaContext *)calloc(1, sizeof(*m));
    if (!m) return NULL;

    m->gli_ctx          = gli_ctx;
    m->front_dispatch   = (void **)front_disp;
    m->back_dispatch    = (void **)back_disp;
    m->api              = (api == 1) ? 1 : 2;
    m->unpack_alignment = 4;

    struct st_context_attribs attribs;
    memset(&attribs, 0, sizeof(attribs));
    if (m->api == 1) {
        attribs.profile = API_OPENGLES;
        attribs.major   = 1;
        attribs.minor   = 1;
    } else {
        attribs.profile = API_OPENGLES2;
        attribs.major   = 2;
        attribs.minor   = 0;
    }
    attribs.visual.buffer_mask = ST_ATTACHMENT_FRONT_LEFT_MASK;
    attribs.visual.color_format = PIPE_FORMAT_B8G8R8A8_UNORM;
    attribs.visual.depth_stencil_format = PIPE_FORMAT_NONE;

    struct MaliMesaContext *shared = (struct MaliMesaContext *)shared_mesa_ctx;
    enum st_context_error st_err = 0;
    m->st = st_api_create_context(g_fscreen, &attribs, &st_err,
                                  shared ? shared->st : NULL);
    if (!m->st) {
        fprintf(stderr, "[mali-mesa] st_api_create_context(api=%u) failed err=%d\n",
                m->api, st_err);
        free(m);
        return NULL;
    }

    pthread_mutex_lock(&g_bridge_lock);
    m->next = g_ctx_list;
    g_ctx_list = m;
    pthread_mutex_unlock(&g_bridge_lock);

    /* Install ALL Mesa thunks into front_dispatch RIGHT NOW before GLEngine::sub_3250c14c runs!
     * Per disassembly of sub_3250c14c: when front_dispatch[slot] != NULL, GLEngine preserves
     * front_dispatch[slot] untouched and automatically deposits its own original handlers into
     * back_dispatch[slot] (which our renderbuffer/texture wrappers call!). */
    if (m->front_dispatch)
        apply_dispatch_table(m, m->front_dispatch);

    mali_mesa_trace("create_ctx api=%u gli=%p st=%p", m->api, gli_ctx, (void *)m->st);

    return m;
}

void mali_mesa_destroy_context(void *mesa_ctx)
{
    struct MaliMesaContext *m = (struct MaliMesaContext *)mesa_ctx;
    if (!m) return;

    pthread_once(&g_tls_once, tls_key_init);
    if (pthread_getspecific(g_tls_ctx_key) == m) {
        st_api_make_current(NULL, NULL, NULL);
        pthread_setspecific(g_tls_ctx_key, NULL);
    }

    pthread_mutex_lock(&g_bridge_lock);
    struct MaliMesaContext **pp = &g_ctx_list;
    while (*pp) {
        if (*pp == m) {
            *pp = m->next;
            break;
        }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&g_bridge_lock);

    if (m->st)
        st_destroy_context(m->st);
    free(m);
}

void mali_mesa_install_dispatch(void *mesa_ctx, void **disp_override)
{
    (void)disp_override; /* gldUpdateDispatch's disp is the 26-slot GLD table, NOT 914-slot GLI table! */
    struct MaliMesaContext *m = (struct MaliMesaContext *)mesa_ctx;
    if (!m) return;
    if (m->front_dispatch)
        apply_dispatch_table(m, m->front_dispatch);
}

/* ---- IOSurface Renderbuffer & GL_TEXTURE_2D Binding ---- */

static void upload_iosurface_to_pipe_res(struct pipe_context *pipe,
                                         struct pipe_resource *pt,
                                         void *surface_ref,
                                         uint32_t w, uint32_t h,
                                         uint32_t row_bytes, uint32_t pixfmt)
{
    if (!pipe || !pt || !surface_ref || w == 0 || h == 0) return;
    if (IOSurfaceLock(surface_ref, 1 /* read-only */, NULL) != 0) return;
    const uint8_t *src = (const uint8_t *)IOSurfaceGetBaseAddress(surface_ref);
    if (src) {
        int is_565 = (pixfmt == 0x4c353635U);
        int dst_is_rgba = (pt->format == PIPE_FORMAT_R8G8B8A8_UNORM ||
                           pt->format == PIPE_FORMAT_R8G8B8X8_UNORM);
        struct lima_resource *lres = lima_resource(pt);
        if (lres && !lres->tiled && lres->bo && !is_565 && !dst_is_rgba) {
            lima_bo_wait(lres->bo, LIMA_GEM_WAIT_WRITE, OS_TIMEOUT_INFINITE);
            void *bo_map = lima_bo_map(lres->bo);
            if (bo_map) {
                uint8_t *dst_lin = (uint8_t *)bo_map + lres->levels[0].offset;
                uint32_t dst_str = lres->levels[0].stride;
                if (row_bytes == dst_str) {
                    memcpy(dst_lin, src, (size_t)h * row_bytes);
                } else {
                    size_t copy_w = (size_t)w * 4U;
                    for (uint32_t y = 0; y < h; ++y)
                        memcpy(dst_lin + (size_t)y * dst_str, src + (size_t)y * row_bytes, copy_w);
                }
                IOSurfaceUnlock(surface_ref, 1, NULL);
                return;
            }
        }
        if (lres && lres->tiled && lres->bo && !is_565 && !dst_is_rgba) {
            /* Fast 1-pass direct tile from IOSurface straight into cached Mali BO
             * (zero malloc, zero staging copy, marks BO cpu_dirty via GEM_WAIT_WRITE). */
            lima_bo_wait(lres->bo, LIMA_GEM_WAIT_WRITE, OS_TIMEOUT_INFINITE);
            void *bo_map = lima_bo_map(lres->bo);
            if (bo_map) {
                unsigned row_stride = lres->levels[0].stride * 16U;
                panfrost_store_tiled_image((uint8_t *)bo_map + lres->levels[0].offset,
                                           src, 0, 0, w, h, row_stride, row_bytes,
                                           pt->format);
                IOSurfaceUnlock(surface_ref, 1, NULL);
                return;
            }
        }
        struct pipe_transfer *xfer = NULL;
        /* Use plain PIPE_MAP_WRITE (no DISCARD_WHOLE_RESOURCE) so Lima reuses the existing
         * BO in-place without kernel BO alloc/free/MMU-zap churn on live IOSurface updates! */
        uint8_t *dst = (uint8_t *)pipe_texture_map(pipe, pt, 0, 0,
                                                   PIPE_MAP_WRITE,
                                                   0, 0, w, h, &xfer);
        if (dst && xfer) {
            size_t bpp = is_565 ? 2U : 4U;
            if (!is_565 && !dst_is_rgba && row_bytes == xfer->stride) {
                memcpy(dst, src, (size_t)h * row_bytes);
            } else {
                for (uint32_t y = 0; y < h; ++y) {
                    const uint8_t *srow = src + (size_t)y * row_bytes;
                    uint8_t *drow = dst + (size_t)y * xfer->stride;
                    if (!is_565 && dst_is_rgba) {
                        for (uint32_t x = 0; x < w; ++x) {
                            drow[x * 4 + 0] = srow[x * 4 + 2];
                            drow[x * 4 + 1] = srow[x * 4 + 1];
                            drow[x * 4 + 2] = srow[x * 4 + 0];
                            drow[x * 4 + 3] = srow[x * 4 + 3];
                        }
                    } else {
                        memcpy(drow, srow, (size_t)w * bpp);
                    }
                }
            }
            pipe_texture_unmap(pipe, xfer);
        }
    }
    IOSurfaceUnlock(surface_ref, 1, NULL);
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
/* Bit-exact ARMv7 NEON sequential 16x16 Mali-400 U-order detiler for 32-bit BGRA. */
static void mali_detile_bgra32_neon(uint8_t *dst_base, const uint8_t *src_base,
                                    uint32_t w, uint32_t h,
                                    uint32_t dst_stride, uint32_t tile_row_stride)
{
    static const uint8_t b4_x[16] = { 0,4,4,0, 8,12,12,8, 8,12,12,8, 0,4,4,0 };
    static const uint8_t b4_y[16] = { 0,0,4,4, 0,0,4,4,   8,8,12,12, 8,8,12,12 };
    uint32_t tx_cnt = w >> 4;
    uint32_t ty_cnt = h >> 4;
    for (uint32_t ty = 0; ty < ty_cnt; ++ty) {
        const uint8_t *tile = src_base + (size_t)ty * tile_row_stride;
        uint8_t *dst_ty = dst_base + (size_t)(ty << 4) * dst_stride;
        for (uint32_t tx = 0; tx < tx_cnt; ++tx, tile += 1024) {
            __builtin_prefetch(tile + 1024, 0, 0);
            uint8_t *dst_tile = dst_ty + ((size_t)tx << 6);
            const uint32_t *t = (const uint32_t *)tile;
            for (int b = 0; b < 16; ++b, t += 16) {
                uint32x4_t q0 = vld1q_u32(t + 0);
                uint32x4_t q1 = vld1q_u32(t + 4);
                uint32x4_t q2 = vld1q_u32(t + 8);
                uint32x4_t q3 = vld1q_u32(t + 12);
                uint32x4_t r0 = vcombine_u32(vget_low_u32(q0), vget_low_u32(q1));
                uint32x4_t r1 = vcombine_u32(vrev64_u32(vget_high_u32(q0)),
                                             vrev64_u32(vget_high_u32(q1)));
                uint32x4_t r2 = vcombine_u32(vget_low_u32(q3), vget_low_u32(q2));
                uint32x4_t r3 = vcombine_u32(vrev64_u32(vget_high_u32(q3)),
                                             vrev64_u32(vget_high_u32(q2)));
                uint8_t *d = dst_tile + (size_t)b4_y[b] * dst_stride + ((size_t)b4_x[b] << 2);
                vst1q_u32((uint32_t *)d, r0);
                vst1q_u32((uint32_t *)(d + dst_stride), r1);
                vst1q_u32((uint32_t *)(d + dst_stride * 2U), r2);
                vst1q_u32((uint32_t *)(d + dst_stride * 3U), r3);
            }
        }
    }
}
#endif

/* Hardware Mali-400 MP2 bilinear downscale (640x1072 -> 480x800) directly into
 * MT6580 physical OVL0 ping-pong buffers (0xbf400000 / 0xbf600000 via special
 * surface IDs 0x7fff0000 / 0x7fff0001). Zero CPU pixel touch, zero CPU cache flush! */
static struct pipe_screen   *g_ovl_screen = NULL;
static struct pipe_resource *g_ovl_res[2] = { NULL, NULL };
static int                   g_ovl_ready  = 0; /* 0=uninit, 1=ok, -1=unavailable */
static uint32_t              g_ovl_pp_idx = 0;

static int is_backboardd_proc(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *pn = getprogname();
        cached = (pn && strcmp(pn, "backboardd") == 0) ? 1 : 0;
    }
    return cached;
}

static int mali_hw_blit_to_ovl(struct pipe_context *pipe,
                               struct pipe_resource *src_pt,
                               uint32_t orig_sid)
{
    if (!pipe || !pipe->blit || !pipe->screen || !src_pt || g_drm_fd < 0)
        return -1;
    struct pipe_screen *screen = pipe->screen;
    if (g_ovl_ready < 0)
        return -1;
    if (g_ovl_ready == 0 || g_ovl_screen != screen) {
        for (int i = 0; i < 2; ++i) {
            if (g_ovl_res[i]) {
                pipe_resource_reference(&g_ovl_res[i], NULL);
            }
        }
        g_ovl_screen = screen;
        int ok = 1;
        for (int i = 0; i < 2; ++i) {
            uint32_t ext_h = 0, ext_va = 0, ew = 0, eh = 0, erow = 0, esz = 0;
            if (xnu_drm_map_iosurface(g_drm_fd, 0x7fff0000U | (uint32_t)i,
                                      &ext_h, &ext_va, &ew, &eh, &erow, &esz) != 0 ||
                ext_h == 0 || ew != 480U || eh != 800U || erow != 2048U) {
                ok = 0;
                break;
            }
            struct pipe_resource tmpl;
            memset(&tmpl, 0, sizeof(tmpl));
            tmpl.target     = PIPE_TEXTURE_2D;
            tmpl.format     = PIPE_FORMAT_B8G8R8A8_UNORM;
            tmpl.width0     = 480;
            tmpl.height0    = 800;
            tmpl.depth0     = 1;
            tmpl.array_size = 1;
            tmpl.bind       = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
            struct pipe_resource *dst = screen->resource_create(screen, &tmpl);
            struct winsys_handle wh;
            memset(&wh, 0, sizeof(wh));
            wh.type   = WINSYS_HANDLE_TYPE_SHARED;
            wh.handle = ext_h;
            struct lima_bo *imp = dst ? lima_bo_import(lima_screen(screen), &wh) : NULL;
            struct drm_gem_close cl = { .handle = ext_h };
            drmIoctl(g_drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
            if (!dst || !imp) {
                if (dst) pipe_resource_reference(&dst, NULL);
                ok = 0;
                break;
            }
            struct lima_resource *lr = lima_resource(dst);
            if (lr->bo) lima_bo_unreference(lr->bo);
            lr->bo = imp;
            lr->tiled = false;
            lr->levels[0].stride = 2048U;
            lr->levels[0].offset = 0;
            g_ovl_res[i] = dst;
        }
        if (!ok) {
            for (int i = 0; i < 2; ++i) {
                if (g_ovl_res[i]) pipe_resource_reference(&g_ovl_res[i], NULL);
            }
            g_ovl_ready = -1;
            return -1;
        }
        g_ovl_ready = 1;
        mali_diag_log("hw_ovl_blit initialized: 640x1072 -> 480x800 Mali-400 bilinear ping-pong");
    }

    uint32_t next_idx = g_ovl_pp_idx ^ 1U;
    struct pipe_blit_info bi;
    memset(&bi, 0, sizeof(bi));
    bi.src.resource   = src_pt;
    bi.src.level      = 0;
    bi.src.format     = src_pt->format;
    bi.src.box.width  = (int)src_pt->width0;
    bi.src.box.height = (int)src_pt->height0;
    bi.src.box.depth  = 1;
    bi.dst.resource   = g_ovl_res[next_idx];
    bi.dst.level      = 0;
    bi.dst.format     = PIPE_FORMAT_B8G8R8A8_UNORM;
    bi.dst.box.width  = 480;
    bi.dst.box.height = 800;
    bi.dst.box.depth  = 1;
    bi.mask           = PIPE_MASK_RGBA;
    bi.filter         = PIPE_TEX_FILTER_LINEAR;

    pipe->blit(pipe, &bi);

    struct pipe_fence_handle *fence = NULL;
    pipe->flush(pipe, &fence, 0);
    if (fence) {
        screen->fence_finish(screen, NULL, fence, OS_TIMEOUT_INFINITE);
        screen->fence_reference(screen, &fence, NULL);
    }

    g_ovl_pp_idx = next_idx;
    if (xnu_drm_present_iosurface(g_drm_fd, 0x7f000000U | (next_idx << 20) | (orig_sid & 0xfffffU)) != 0)
        return -1;
    return 0;
}

static void download_pipe_res_to_iosurface(struct pipe_context *pipe,
                                           struct pipe_resource *pt,
                                           struct MaliIOSurfaceObj *obj)
{
    if (!pipe || !pt || !obj || !obj->surface_ref) return;
    uint32_t w = pt->width0 < obj->width ? pt->width0 : obj->width;
    uint32_t h = pt->height0 < obj->height ? pt->height0 : obj->height;
    if (w == 0 || h == 0) return;

    int is_565 = (obj->pixel_format == 0x4c353635U);
    int src_is_rgba = (pt->format == PIPE_FORMAT_R8G8B8A8_UNORM ||
                       pt->format == PIPE_FORMAT_R8G8B8X8_UNORM);
    int flip_y = (obj->flags & 1U) ? 1 : 0;

    /* Hardware Mali-400 bilinear downscale path for backboardd 640x1072 -> 480x800 OVL0 */
    if (is_backboardd_proc() && !is_565 && !src_is_rgba && !flip_y && w == 640U && h == 1072U) {
        if (mali_hw_blit_to_ovl(pipe, pt, obj->surface_id) == 0) {
            if (IOSurfaceLock(obj->surface_ref, 0, NULL) == 0)
                IOSurfaceUnlock(obj->surface_ref, 0, NULL);
            return;
        }
    }

    /* Zero-copy path: Mali PP already wrote linear BGRA8888 straight into IOSurface DRAM
     * and kernel postMask invalidated CPU cache; just bump IOSurface seed! */
    struct lima_resource *lres = lima_resource(pt);
    if (obj->zero_copy && lres && lres->bo && lres->bo->handle == obj->ext_bo_handle) {
        if (IOSurfaceLock(obj->surface_ref, 0, NULL) == 0)
            IOSurfaceUnlock(obj->surface_ref, 0, NULL);
        return;
    }

    /* Fastest copy path: linear Mali PP writeback -> single contiguous memcpy */
    if (lres && !lres->tiled && lres->bo && !is_565 && !src_is_rgba && !flip_y) {
        void *bo_map = lima_bo_map(lres->bo);
        if (bo_map && IOSurfaceLock(obj->surface_ref, 0, NULL) == 0) {
            uint8_t *dst = (uint8_t *)IOSurfaceGetBaseAddress(obj->surface_ref);
            if (dst) {
                const uint8_t *src_lin = (const uint8_t *)bo_map + lres->levels[0].offset;
                uint32_t src_str = lres->levels[0].stride;
                if (obj->row_bytes == src_str) {
                    memcpy(dst, src_lin, (size_t)h * obj->row_bytes);
                } else {
                    size_t copy_w = (size_t)w * 4U;
                    for (uint32_t y = 0; y < h; ++y)
                        memcpy(dst + (size_t)y * obj->row_bytes,
                               src_lin + (size_t)y * src_str, copy_w);
                }
            }
            IOSurfaceUnlock(obj->surface_ref, 0, NULL);
            return;
        }
    }

    /* Fast 1-pass direct detile from cached Mali BO straight into IOSurface! */
    if (lres && lres->tiled && lres->bo && !is_565 && !src_is_rgba && !flip_y) {
        void *bo_map = lima_bo_map(lres->bo);
        if (bo_map && IOSurfaceLock(obj->surface_ref, 0, NULL) == 0) {
            uint8_t *dst = (uint8_t *)IOSurfaceGetBaseAddress(obj->surface_ref);
            if (dst) {
                unsigned row_stride = lres->levels[0].stride * 16U;
                const uint8_t *src_tiled = (const uint8_t *)bo_map + lres->levels[0].offset;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
                if ((w & 15U) == 0 && (h & 15U) == 0) {
                    mali_detile_bgra32_neon(dst, src_tiled, w, h, obj->row_bytes, row_stride);
                } else
#endif
                {
                    panfrost_load_tiled_image(dst, src_tiled,
                                              0, 0, w, h, obj->row_bytes, row_stride, pt->format);
                }
            }
            IOSurfaceUnlock(obj->surface_ref, 0, NULL);
            return;
        }
    }

    struct pipe_transfer *xfer = NULL;
    const uint8_t *src = (const uint8_t *)pipe_texture_map(pipe, pt, 0, 0,
                                                           PIPE_MAP_READ, 0, 0, w, h, &xfer);
    if (!src || !xfer) return;

    if (IOSurfaceLock(obj->surface_ref, 0, NULL) == 0) {
        uint8_t *dst = (uint8_t *)IOSurfaceGetBaseAddress(obj->surface_ref);
        if (dst) {
            size_t bpp = is_565 ? 2U : 4U;
            if (!is_565 && !src_is_rgba && !flip_y && obj->row_bytes == xfer->stride) {
                memcpy(dst, src, (size_t)h * obj->row_bytes);
            } else {
                for (uint32_t y = 0; y < h; ++y) {
                    uint32_t sy = flip_y ? (h - 1U - y) : y;
                    const uint8_t *srow = src + (size_t)sy * xfer->stride;
                    uint8_t *drow = dst + (size_t)y * obj->row_bytes;
                    if (!is_565 && src_is_rgba) {
                        for (uint32_t x = 0; x < w; ++x) {
                            drow[x * 4 + 0] = srow[x * 4 + 2];
                            drow[x * 4 + 1] = srow[x * 4 + 1];
                            drow[x * 4 + 2] = srow[x * 4 + 0];
                            drow[x * 4 + 3] = srow[x * 4 + 3];
                        }
                    } else {
                        memcpy(drow, srow, (size_t)w * bpp);
                    }
                }
            }
        }
        IOSurfaceUnlock(obj->surface_ref, 0, NULL);
    }
    pipe_texture_unmap(pipe, xfer);
}

static void iosurf_refresh_if_seed_changed(struct MaliMesaContext *m, GLuint tex_id)
{
    if (!m || !m->st || !m->st->ctx || !m->st->pipe || !tex_id) return;
    /* Never overwrite the currently attached FBO color target */
    struct gl_framebuffer *fb = m->st->ctx->DrawBuffer;
    if (fb && fb->Name != 0) {
        const struct gl_renderbuffer_attachment *att = &fb->Attachment[BUFFER_COLOR0];
        if (att->Type == GL_TEXTURE && att->Texture && att->Texture->Name == tex_id)
            return;
    }

    struct MaliIOSurfaceObj copy;
    int slot = -1;
    uint32_t cur_seed = 0;

    pthread_mutex_lock(&g_bridge_lock);
    for (int i = 0; i < MAX_IOSURFACE_OBJS; ++i) {
        if (g_iosurf_objs[i].in_use && !g_iosurf_objs[i].is_rbo &&
            g_iosurf_objs[i].gl_id == tex_id && g_iosurf_objs[i].surface_ref) {
            cur_seed = IOSurfaceGetSeed(g_iosurf_objs[i].surface_ref);
            if (cur_seed != g_iosurf_objs[i].last_seed && !g_iosurf_objs[i].dirty) {
                copy = g_iosurf_objs[i];
                slot = i;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_bridge_lock);

    if (slot < 0) return;

    struct gl_texture_object *texObj = _mesa_lookup_texture(m->st->ctx, tex_id);
    struct pipe_resource *pt = NULL;
    if (texObj) {
        pt = texObj->pt;
        if (!pt && texObj->Image[0][0])
            pt = texObj->Image[0][0]->pt;
    }
    if (pt) {
        static int seed_log = 0;
        if (seed_log < 8) {
            mali_diag_log("seed_refresh tex=%u surf=%u %ux%u seed %u->%u",
                          tex_id, copy.surface_id, copy.width, copy.height,
                          copy.last_seed, cur_seed);
            seed_log++;
        }
        double ts0 = mali_fps_on() ? mali_now_ms() : 0.0;
        upload_iosurface_to_pipe_res(m->st->pipe, pt, copy.surface_ref,
                                     copy.width, copy.height, copy.row_bytes,
                                     copy.pixel_format);
        if (mali_fps_on()) g_prof_seed_ms += (mali_now_ms() - ts0);
        pthread_mutex_lock(&g_bridge_lock);
        if (g_iosurf_objs[slot].in_use && g_iosurf_objs[slot].gl_id == tex_id)
            g_iosurf_objs[slot].last_seed = cur_seed;
        pthread_mutex_unlock(&g_bridge_lock);
    }
}

void mali_mesa_load_texture_iosurface(void *mesa_ctx_or_null, void *gfx_tex)
{
    if (!gfx_tex) { mali_mesa_trace("load_tex gfx_tex=NULL"); return; }
    /* Verified from libGPUSupportMercury::_gpusGetKernelTextureIOSurface + GLEngine::_gliSetInteger(0x38e):
     *   gfx_tex == GLRTexture + 0x358
     *   gfx_tex + 0x0c == IOSurfaceID
     *   gfx_tex + 0xf4 == IOSurfaceRef
     *   gfx_tex + 0x54 == flags (invert/etc.) */
    uint32_t surface_id = *(uint32_t *)((uint8_t *)gfx_tex + 0x0c);
    void    *surface_ref = *(void **)((uint8_t *)gfx_tex + 0xf4);
    if (!surface_id && surface_ref)
        surface_id = IOSurfaceGetID(surface_ref);
    mali_mesa_trace("load_tex gfx=%p sid=%u sref=%p", gfx_tex, surface_id, surface_ref);
    if (!surface_id || !surface_ref)
        return;

    struct MaliMesaContext *m = (struct MaliMesaContext *)mesa_ctx_or_null;
    if (!m) {
        pthread_once(&g_tls_once, tls_key_init);
        m = (struct MaliMesaContext *)pthread_getspecific(g_tls_ctx_key);
    }
    if (!m) {
        pthread_mutex_lock(&g_bridge_lock);
        m = g_ctx_list;
        pthread_mutex_unlock(&g_bridge_lock);
    }
    if (!m || !m->st)
        return;

    uint32_t w = (uint32_t)IOSurfaceGetWidth(surface_ref);
    uint32_t h = (uint32_t)IOSurfaceGetHeight(surface_ref);
    uint32_t row = (uint32_t)IOSurfaceGetBytesPerRow(surface_ref);
    uint32_t pixfmt = IOSurfaceGetPixelFormat(surface_ref);
    uint32_t flags = *(uint32_t *)((uint8_t *)gfx_tex + 0x54);
    if (w == 0 || h == 0)
        return;

    struct _glapi_table *tbl = mali_prepare_dispatch(m->gli_ctx);
    if (!tbl) return;

    /* Check if gfx_tex belongs to GLEngine's currently bound renderbuffer (*(gli + 0x81d0) + 0x18 + 0x358) */
    int is_rbo = 0;
    if (m->gli_ctx) {
        uint8_t *cur_rbo = *(uint8_t **)((uint8_t *)m->gli_ctx + 0x81d0);
        if (cur_rbo && ((void *)(cur_rbo + 0x370) == gfx_tex || (void *)(cur_rbo + 0x18) == gfx_tex))
            is_rbo = 1;
    }

    GLint cur_bound_id = 0;
    if (tbl->GetIntegerv) {
        tbl->GetIntegerv(is_rbo ? GL_RENDERBUFFER_BINDING : GL_TEXTURE_BINDING_2D, &cur_bound_id);
    }
    GLuint gl_id = cur_bound_id > 0 ? (GLuint)cur_bound_id : (is_rbo ? m->bound_rbo : m->bound_tex2d);
    mali_mesa_trace("load_iosurface is_rbo=%d gl_id=%u surf=%u %ux%u row=%u fmt=0x%08x flags=0x%x",
                    is_rbo, gl_id, surface_id, w, h, row, pixfmt, flags);

    uint32_t cur_seed = IOSurfaceGetSeed(surface_ref);

    /* Fast path: if this GL texture is already bound to the SAME IOSurface with same geometry */
    if (!is_rbo && gl_id) {
        int existing_slot = -1;
        uint32_t prev_seed = 0;
        pthread_mutex_lock(&g_bridge_lock);
        for (int i = 0; i < MAX_IOSURFACE_OBJS; ++i) {
            if (g_iosurf_objs[i].in_use && !g_iosurf_objs[i].is_rbo &&
                g_iosurf_objs[i].gl_id == gl_id &&
                g_iosurf_objs[i].surface_id == surface_id &&
                g_iosurf_objs[i].width == w && g_iosurf_objs[i].height == h &&
                g_iosurf_objs[i].pixel_format == pixfmt) {
                existing_slot = i;
                prev_seed = g_iosurf_objs[i].last_seed;
                g_iosurf_objs[i].gfx_tex = gfx_tex;
                g_iosurf_objs[i].surface_ref = surface_ref;
                g_iosurf_objs[i].flags = flags;
                break;
            }
        }
        pthread_mutex_unlock(&g_bridge_lock);

        if (existing_slot >= 0 && m->st->ctx && m->st->pipe) {
            struct gl_texture_object *texObj = _mesa_lookup_texture(m->st->ctx, gl_id);
            struct pipe_resource *pt = texObj ? (texObj->pt ? texObj->pt :
                (texObj->Image[0][0] ? texObj->Image[0][0]->pt : NULL)) : NULL;
            if (pt) {
                if (cur_seed != prev_seed) {
                    int is_zc_existing = 0;
                    pthread_mutex_lock(&g_bridge_lock);
                    if (g_iosurf_objs[existing_slot].in_use && g_iosurf_objs[existing_slot].gl_id == gl_id)
                        is_zc_existing = g_iosurf_objs[existing_slot].zero_copy;
                    pthread_mutex_unlock(&g_bridge_lock);
                    if (is_zc_existing) {
                        struct lima_resource *lr = lima_resource(pt);
                        if (lr && lr->bo)
                            lima_bo_wait(lr->bo, LIMA_GEM_WAIT_WRITE, OS_TIMEOUT_INFINITE);
                    } else {
                        upload_iosurface_to_pipe_res(m->st->pipe, pt, surface_ref, w, h, row, pixfmt);
                    }
                    pthread_mutex_lock(&g_bridge_lock);
                    if (g_iosurf_objs[existing_slot].in_use && g_iosurf_objs[existing_slot].gl_id == gl_id)
                        g_iosurf_objs[existing_slot].last_seed = cur_seed;
                    pthread_mutex_unlock(&g_bridge_lock);
                }
                return;
            }
        }
    }

    int is_zc = 0;
    uint32_t zc_handle = 0;
    if (is_rbo && gl_id) {
        GLenum internalfmt = (pixfmt == 0x4c353635U /* 'L565' */) ? GL_RGB565 : GL_RGBA8;
        if (tbl->RenderbufferStorage)
            tbl->RenderbufferStorage(GL_RENDERBUFFER, internalfmt, (GLsizei)w, (GLsizei)h);
    } else if (!is_rbo && gl_id) {
        if (tbl->TexImage2D) {
            int is_565 = (pixfmt == 0x4c353635U);
            /* For native 480x800 BGRA8888 scanout IOSurfaces, map the IOSurface's own
             * physical pages directly into Mali MMU (true zero-copy PP -> IOSurface!).
             * For 640x1072 virtual Retina surfaces, render into a fast tiled Mali BO and
             * hardware-bilinear-blit directly into physical 480x800 OVL0 in mali_hw_blit_to_ovl(). */
            int is_scanout_sz = (w == 480 && h == 800 && (row == 1920U || row == 2048U));
            if (!is_565 && is_scanout_sz && m->st->ctx && m->st->pipe) {
                tbl->TexImage2D(GL_TEXTURE_2D, 0, GL_BGRA_EXT, (GLsizei)w, (GLsizei)h, 0,
                                GL_BGRA_EXT, GL_UNSIGNED_BYTE, NULL);
                struct gl_texture_object *texObj = _mesa_lookup_texture(m->st->ctx, gl_id);
                struct pipe_resource *pt1 = texObj ? texObj->pt : NULL;
                struct pipe_resource *pt2 = (texObj && texObj->Image[0][0]) ? texObj->Image[0][0]->pt : NULL;

                uint32_t ext_h = 0, ext_va = 0, ew = 0, eh = 0, erow = 0, esz = 0;
                if ((row & 7U) == 0 &&
                    xnu_drm_map_iosurface(g_drm_fd, surface_id, &ext_h, &ext_va, &ew, &eh, &erow, &esz) == 0 &&
                    ext_h != 0 && erow == row) {
                    struct winsys_handle wh;
                    memset(&wh, 0, sizeof(wh));
                    wh.type = WINSYS_HANDLE_TYPE_SHARED;
                    wh.handle = ext_h;
                    struct lima_bo *imp = lima_bo_import(lima_screen(m->st->pipe->screen), &wh);
                    struct drm_gem_close cl = { .handle = ext_h };
                    drmIoctl(g_drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
                    if (imp) {
                        if (pt1) {
                            struct lima_resource *r1 = lima_resource(pt1);
                            if (r1->bo) lima_bo_unreference(r1->bo);
                            r1->bo = imp;
                            r1->tiled = false;
                            r1->levels[0].stride = erow;
                            r1->levels[0].offset = 0;
                        }
                        if (pt2 && pt2 != pt1) {
                            struct lima_resource *r2 = lima_resource(pt2);
                            if (r2->bo) lima_bo_unreference(r2->bo);
                            if (pt1) lima_bo_reference(imp);
                            r2->bo = imp;
                            r2->tiled = false;
                            r2->levels[0].stride = erow;
                            r2->levels[0].offset = 0;
                        }
                        if (!pt1 && !pt2) {
                            lima_bo_unreference(imp);
                            imp = NULL;
                        }
                        if (imp) {
                            is_zc = 1;
                            zc_handle = ext_h;
                        }
                    }
                }
                if (!is_zc) {
                    if (pt1 && lima_resource(pt1)->levels[0].stride == 1920U)
                        lima_resource(pt1)->tiled = false;
                    if (pt2 && pt2 != pt1 && lima_resource(pt2)->levels[0].stride == 1920U)
                        lima_resource(pt2)->tiled = false;
                    struct pipe_resource *pt = pt1 ? pt1 : pt2;
                    if (pt)
                        upload_iosurface_to_pipe_res(m->st->pipe, pt, surface_ref, w, h, row, pixfmt);
                }
            } else {
                size_t bpp = is_565 ? 2U : 4U;
                size_t tight_row = (size_t)w * bpp;
                uint8_t *packed = NULL;
                const void *upload_ptr = NULL;
                int locked = 0;

                if (IOSurfaceLock(surface_ref, 1 /* read-only */, NULL) == 0) {
                    locked = 1;
                    const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddress(surface_ref);
                    if (base) {
                        if (row == tight_row) {
                            upload_ptr = base;
                        } else {
                            packed = (uint8_t *)malloc(tight_row * h);
                            if (packed) {
                                for (uint32_t y = 0; y < h; ++y)
                                    memcpy(packed + (size_t)y * tight_row,
                                           base + (size_t)y * row, tight_row);
                                upload_ptr = packed;
                            }
                        }
                    }
                }

                if (tbl->PixelStorei) {
                    tbl->PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                }
                if (is_565) {
                    tbl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGB, (GLsizei)w, (GLsizei)h, 0,
                                    GL_RGB, GL_UNSIGNED_SHORT_5_6_5, upload_ptr);
                } else {
                    tbl->TexImage2D(GL_TEXTURE_2D, 0, GL_BGRA_EXT, (GLsizei)w, (GLsizei)h, 0,
                                    GL_BGRA_EXT, GL_UNSIGNED_BYTE, upload_ptr);
                }
                if (tbl->PixelStorei) {
                    tbl->PixelStorei(GL_UNPACK_ROW_LENGTH, m->unpack_row_length);
                    tbl->PixelStorei(GL_UNPACK_ALIGNMENT, m->unpack_alignment ? m->unpack_alignment : 4);
                }

                if (packed) free(packed);
                if (locked) IOSurfaceUnlock(surface_ref, 1, NULL);
            }
        }
    }

    if (gl_id) {
        pthread_mutex_lock(&g_bridge_lock);
        int slot = -1;
        for (int i = 0; i < MAX_IOSURFACE_OBJS; ++i) {
            if (g_iosurf_objs[i].in_use &&
                g_iosurf_objs[i].is_rbo == is_rbo &&
                g_iosurf_objs[i].gl_id == gl_id) {
                slot = i;
                break;
            }
            if (!g_iosurf_objs[i].in_use && slot < 0)
                slot = i;
        }
        if (slot >= 0) {
            struct MaliIOSurfaceObj *o = &g_iosurf_objs[slot];
            o->in_use       = 1;
            o->is_rbo       = is_rbo;
            o->gl_id        = gl_id;
            o->gfx_tex      = gfx_tex;
            o->surface_id   = surface_id;
            o->surface_ref  = surface_ref;
            o->width        = w;
            o->height       = h;
            o->row_bytes    = row;
            o->pixel_format = pixfmt;
            o->flags        = flags;
            o->last_seed    = cur_seed;
            o->dirty        = 0;
            o->zero_copy    = is_zc;
            o->ext_bo_handle = zc_handle;
            if (!is_rbo && gl_id < IOSURF_TEX_BMAP_BITS)
                g_iosurf_tex_bitmap[gl_id >> 5] |= (1U << (gl_id & 31));
        }
        pthread_mutex_unlock(&g_bridge_lock);
    }
}

static void sync_dirty_iosurfaces(struct MaliMesaContext *m, struct _glapi_table *tbl,
                                  int force_all, void *target_gfx_tex, const char *reason)
{
    if (!m || !m->st || !m->st->ctx || !m->st->pipe) return;

    uint32_t target_sid = 0;
    if (target_gfx_tex)
        target_sid = *(uint32_t *)((uint8_t *)target_gfx_tex + 0x0c);

    struct MaliIOSurfaceObj snap[MAX_IOSURFACE_OBJS];
    int count = 0;

    pthread_mutex_lock(&g_bridge_lock);
    for (int i = 0; i < MAX_IOSURFACE_OBJS; ++i) {
        if (!g_iosurf_objs[i].in_use) continue;
        if (target_gfx_tex) {
            int match = (g_iosurf_objs[i].gfx_tex == target_gfx_tex) ||
                        (target_sid && g_iosurf_objs[i].surface_id == target_sid);
            if (!match) continue;
            if (g_iosurf_objs[i].dirty) {
                snap[count++] = g_iosurf_objs[i];
                g_iosurf_objs[i].dirty = 0;
            }
        } else if (g_iosurf_objs[i].dirty ||
                   (force_all && g_iosurf_objs[i].is_rbo && g_iosurf_objs[i].gl_id == m->bound_rbo)) {
            snap[count++] = g_iosurf_objs[i];
            g_iosurf_objs[i].dirty = 0;
        }
    }
    pthread_mutex_unlock(&g_bridge_lock);

    if (count == 0) return;

    /* Ensure all Mali-400 MP2 GP+PP work has completed before CPU readback.
     * Skip the redundant pre-blit Finish() when all dirty targets take the
     * GPU-to-GPU mali_hw_blit_to_ovl() path (which flushes & waits once). */
    int need_cpu_finish = 0;
    int bb = is_backboardd_proc();
    for (int i = 0; i < count; ++i) {
        int is_565 = (snap[i].pixel_format == 0x4c353635U);
        int flip_y = (snap[i].flags & 1U) ? 1 : 0;
        if (!(bb && !is_565 && !flip_y && snap[i].width == 640U && snap[i].height == 1072U && g_ovl_ready >= 0)) {
            need_cpu_finish = 1;
            break;
        }
    }
    int prof = mali_fps_on();
    double tf0 = prof ? mali_now_ms() : 0.0;
    if (need_cpu_finish && tbl && tbl->Finish)
        tbl->Finish();
    double tf1 = prof ? mali_now_ms() : 0.0;
    if (prof) g_prof_finish_ms += (tf1 - tf0);

    for (int i = 0; i < count; ++i) {
        struct pipe_resource *pt = NULL;
        if (snap[i].is_rbo) {
            struct gl_renderbuffer *rb = _mesa_lookup_renderbuffer(m->st->ctx, snap[i].gl_id);
            if (rb) pt = rb->texture;
        } else {
            struct gl_texture_object *texObj = _mesa_lookup_texture(m->st->ctx, snap[i].gl_id);
            if (texObj) {
                pt = texObj->pt;
                if (!pt && texObj->Image[0][0])
                    pt = texObj->Image[0][0]->pt;
            }
        }
        if (pt) {
            if (mali_trace_on()) {
                mali_diag_log("sync->iosurf(%s) is_rbo=%d gl_id=%u surf=%u %ux%u fmt=%d",
                              reason ? reason : "?",
                              snap[i].is_rbo, snap[i].gl_id, snap[i].surface_id,
                              snap[i].width, snap[i].height, (int)pt->format);
            }
            double td0 = prof ? mali_now_ms() : 0.0;
            download_pipe_res_to_iosurface(m->st->pipe, pt, &snap[i]);
            uint32_t new_seed = IOSurfaceGetSeed(snap[i].surface_ref);
            if (prof) {
                double td1 = mali_now_ms();
                g_prof_detile_ms += (td1 - td0);
                if (g_prof_frames == 0) g_prof_window_t0 = td1;
                g_prof_frames++;
                if (g_prof_frames >= 20) {
                    double win = td1 - g_prof_window_t0;
                    if (win < 1.0) win = 1.0;
                    uint32_t gpe = 0, ppe = 0;
                    uint64_t gp_us = 0, pp_us = 0, fl_bytes = 0;
                    uint32_t gp_cnt = 0, pp_cnt = 0;
                    xnu_drm_get_err_counts(&gpe, &ppe);
                    xnu_drm_take_stats(&gp_us, &pp_us, &gp_cnt, &pp_cnt, &fl_bytes);
                    double fbo_avg = g_prof_fbo_ms / 20.0;
                    double out_avg = (win / 20.0) - fbo_avg;
                    FILE *fp = fopen("/var/mobile/Library/Caches/mali_fps.log", "a");
                    if (fp) {
                        fprintf(fp, "[p%d] 20f in %.0fms (%.1f FPS) | fbo=%.2f out=%.2f | d=%.0f draw=%.2f fin=%.2f(gp=%.2f pp=%.2f n=%u/%u fl=%.0fk) cp=%.2f tex=%.2f | e=%u/%u s=%u\n",
                                (int)getpid(), win, 20000.0 / win,
                                fbo_avg, out_avg,
                                (double)g_prof_draws / 20.0,
                                g_prof_draw_ms / 20.0,
                                g_prof_finish_ms / 20.0,
                                (double)gp_us / 20000.0,
                                (double)pp_us / 20000.0,
                                gp_cnt, pp_cnt,
                                (double)fl_bytes / (20.0 * 1024.0),
                                g_prof_detile_ms / 20.0,
                                g_prof_tex_ms / 20.0,
                                gpe, ppe, snap[i].surface_id);
                        fclose(fp);
                    }
                    g_prof_frames = 0;
                    g_prof_draws = 0;
                    g_prof_draw_ms = 0.0;
                    g_prof_finish_ms = 0.0;
                    g_prof_detile_ms = 0.0;
                    g_prof_seed_ms = 0.0;
                    g_prof_tex_ms = 0.0;
                    g_prof_fbo_ms = 0.0;
                    g_prof_window_t0 = td1;
                }
            }
            pthread_mutex_lock(&g_bridge_lock);
            for (int j = 0; j < MAX_IOSURFACE_OBJS; ++j) {
                if (g_iosurf_objs[j].in_use &&
                    g_iosurf_objs[j].is_rbo == snap[i].is_rbo &&
                    g_iosurf_objs[j].gl_id == snap[i].gl_id) {
                    g_iosurf_objs[j].last_seed = new_seed;
                    break;
                }
            }
            pthread_mutex_unlock(&g_bridge_lock);
        }
    }
}

void mali_mesa_flush_object(void *mesa_ctx, void *gfx_tex, uint32_t obj_type,
                            int finish, const char *reason)
{
    (void)obj_type; (void)finish;
    struct MaliMesaContext *m = (struct MaliMesaContext *)mesa_ctx;
    if (!m) {
        pthread_once(&g_tls_once, tls_key_init);
        m = (struct MaliMesaContext *)pthread_getspecific(g_tls_ctx_key);
    }
    if (!m || !m->st) return;

    struct _glapi_table *tbl = mali_prepare_dispatch(m->gli_ctx);
    sync_dirty_iosurfaces(m, tbl, 0, gfx_tex, reason);
}

void mali_mesa_flush_context(void *mesa_ctx, int finish, const char *reason)
{
    struct MaliMesaContext *m = (struct MaliMesaContext *)mesa_ctx;
    if (!m) {
        pthread_once(&g_tls_once, tls_key_init);
        m = (struct MaliMesaContext *)pthread_getspecific(g_tls_ctx_key);
    }
    if (!m || !m->st) return;

    struct _glapi_table *tbl = mali_prepare_dispatch(m->gli_ctx);
    /* sync_dirty_iosurfaces calls tbl->Finish() ONLY when an IOSurface is actually dirty! */
    sync_dirty_iosurfaces(m, tbl, 1, NULL, reason);
    if (!finish && tbl && tbl->Flush)
        tbl->Flush();
}
