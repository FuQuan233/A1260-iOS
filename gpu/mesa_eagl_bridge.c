/*
 * mesa_eagl_bridge.c — Bridges iOS 6.1.3 OpenGLES.framework / GLEngine
 * GLIFunctionDispatch directly into Mesa 23.3.6 Gallium Lima (ARM Mali-400 MP2).
 */

#include "mesa_eagl_bridge.h"
#include "drm_xnu_shim.h"
#include "gli_dispatch_offsets.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>

#include "util/u_memory.h"
#include "util/u_inlines.h"
#include "pipe/p_screen.h"
#include "pipe/p_context.h"
#include "pipe/p_state.h"
#include "frontend/api.h"
#include "state_tracker/st_context.h"
#include "main/context.h"
#include "main/fbobject.h"
#include "glapi/glapi.h"
#include "glapitable.h"
#include "lima_drm_public.h"

/* iOS 6.1.3 IOSurface.framework C API */
extern uint32_t IOSurfaceGetID(void *surface);
extern size_t   IOSurfaceGetWidth(void *surface);
extern size_t   IOSurfaceGetHeight(void *surface);
extern size_t   IOSurfaceGetBytesPerRow(void *surface);
extern uint32_t IOSurfaceGetPixelFormat(void *surface);
extern int      IOSurfaceLock(void *surface, uint32_t options, uint32_t *seed);
extern int      IOSurfaceUnlock(void *surface, uint32_t options, uint32_t *seed);
extern void    *IOSurfaceGetBaseAddress(void *surface);

#define MAX_IOSURFACE_RBOS 32
#define MAX_FBO_BINDINGS   64

struct MaliRboSurface {
    int      in_use;
    GLuint   rbo_id;
    void    *gfx_tex;
    uint32_t surface_id;
    void    *surface_ref;
    uint32_t width;
    uint32_t height;
    uint32_t row_bytes;
    uint32_t pixel_format;
    uint32_t inverted;
};

struct MaliFboColorMap {
    int    in_use;
    GLuint fbo_id;
    GLuint color_rbo;
};

struct MaliMesaContext {
    struct MaliMesaContext *next;
    void    *gli_ctx;
    void   **front_dispatch;
    void   **back_dispatch;
    struct st_context *st;
    uint8_t  api; /* 1 = ES 1.1, 2 = ES 2.0 */

    /* Original GLEngine dispatch functions preserved for renderbuffer/texture bookkeeping */
    int orig_saved;
    void (*orig_GenRenderbuffers)(void *gli, GLsizei n, GLuint *ids);
    void (*orig_DeleteRenderbuffers)(void *gli, GLsizei n, const GLuint *ids);
    void (*orig_BindRenderbuffer)(void *gli, GLenum target, GLuint rb);
    void (*orig_GenTextures)(void *gli, GLsizei n, GLuint *ids);
    void (*orig_DeleteTextures)(void *gli, GLsizei n, const GLuint *ids);
    void (*orig_BindTexture)(void *gli, GLenum target, GLuint tex);

    GLuint bound_rbo;
    GLuint bound_tex2d;
    GLuint bound_fbo;

    struct MaliRboSurface  rbo_surfaces[MAX_IOSURFACE_RBOS];
    struct MaliFboColorMap fbo_colors[MAX_FBO_BINDINGS];
    char ext_cache[2048];
};

static pthread_mutex_t g_bridge_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_drm_fd = -1;
static struct pipe_frontend_screen *g_fscreen = NULL;
static struct MaliMesaContext *g_ctx_list = NULL;

static pthread_once_t g_tls_once = PTHREAD_ONCE_INIT;
static pthread_key_t  g_tls_ctx_key;

static void tls_key_init(void)
{
    pthread_key_create(&g_tls_ctx_key, NULL);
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

/* ---- Include all 293 auto-generated Mesa dispatch thunks ---- */
#include "gli_mesa_thunks_gen.c"

/* ---- Custom thunks for GLEngine bookkeeping, shared slot 591, & IOSurface ---- */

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
    if (m && ids && n > 0) {
        for (GLsizei i = 0; i < n; ++i) {
            for (int j = 0; j < MAX_IOSURFACE_RBOS; ++j) {
                if (m->rbo_surfaces[j].in_use && m->rbo_surfaces[j].rbo_id == ids[i])
                    memset(&m->rbo_surfaces[j], 0, sizeof(m->rbo_surfaces[j]));
            }
        }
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
    if (m && m->bound_rbo) {
        for (int j = 0; j < MAX_IOSURFACE_RBOS; ++j) {
            if (m->rbo_surfaces[j].in_use && m->rbo_surfaces[j].rbo_id == m->bound_rbo)
                memset(&m->rbo_surfaces[j], 0, sizeof(m->rbo_surfaces[j]));
        }
    }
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
        if (target == GL_TEXTURE_2D)
            m->bound_tex2d = tex;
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
    if (m && (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER))
        m->bound_fbo = fb;
    if (tbl && tbl->BindFramebuffer)
        tbl->BindFramebuffer(target, fb);
}

static void custom_glFramebufferRenderbuffer(void *gli_ctx, GLenum target, GLenum attachment,
                                             GLenum renderbuffertarget, GLuint renderbuffer)
{
    struct MaliMesaContext *m = find_ctx_by_gli(gli_ctx);
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (m && attachment == GL_COLOR_ATTACHMENT0 && m->bound_fbo) {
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
            m->fbo_colors[slot].in_use = 1;
            m->fbo_colors[slot].fbo_id = m->bound_fbo;
            m->fbo_colors[slot].color_rbo = renderbuffer;
        }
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
    if (name == GL_VENDOR)
        return (const GLubyte *)"ARM";
    if (name == GL_RENDERER)
        return (const GLubyte *)"ARM Mali-400 MP2";
    if (name == GL_EXTENSIONS && m && tbl && tbl->GetString) {
        const char *base = (const char *)tbl->GetString(GL_EXTENSIONS);
        if (!base) base = "";
        if (!m->ext_cache[0]) {
            snprintf(m->ext_cache, sizeof(m->ext_cache),
                     "%s GL_EXT_texture_format_BGRA8888 GL_APPLE_framebuffer_multisample "
                     "GL_APPLE_sync GL_APPLE_texture_max_level GL_EXT_discard_framebuffer "
                     "GL_OES_vertex_array_object GL_OES_rgb8_rgba8",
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
static void apple_glSetFence(void *gli_ctx, GLuint fence) { (void)gli_ctx;(void)fence; }
static GLboolean apple_glIsFence(void *gli_ctx, GLuint fence) { (void)gli_ctx; return fence != 0 ? GL_TRUE : GL_FALSE; }
static GLboolean apple_glTestFence(void *gli_ctx, GLuint fence) { (void)gli_ctx;(void)fence; return GL_TRUE; }
static void apple_glFinishFence(void *gli_ctx, GLuint fence)
{
    (void)fence;
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (tbl && tbl->Finish) tbl->Finish();
}
static GLboolean apple_glTestObject(void *gli_ctx, GLenum obj, GLuint name) { (void)gli_ctx;(void)obj;(void)name; return GL_TRUE; }
static void apple_glFinishObject(void *gli_ctx, GLenum obj, GLint name)
{
    (void)obj;(void)name;
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (tbl && tbl->Finish) tbl->Finish();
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
    struct _glapi_table *tbl = mali_prepare_dispatch(gli_ctx);
    if (tbl && tbl->Flush) tbl->Flush();
}
static void apple_glCopyTextureLevels(void *gli_ctx, GLuint dst, GLuint src, GLint base, GLsizei count)
{
    (void)gli_ctx;(void)dst;(void)src;(void)base;(void)count;
}

static void apply_dispatch_table(struct MaliMesaContext *m, void **disp)
{
    if (!m || !disp) return;

    /* Save GLEngine's original renderbuffer/texture dispatch entries ONCE before overwriting */
    if (!m->orig_saved && disp[GLI_SLOT_glBindRenderbuffer] &&
        disp[GLI_SLOT_glBindRenderbuffer] != (void *)custom_glBindRenderbuffer) {
        m->orig_GenRenderbuffers    = disp[GLI_SLOT_glGenRenderbuffers];
        m->orig_DeleteRenderbuffers = disp[GLI_SLOT_glDeleteRenderbuffers];
        m->orig_BindRenderbuffer    = disp[GLI_SLOT_glBindRenderbuffer];
        m->orig_GenTextures         = disp[GLI_SLOT_glGenTextures];
        m->orig_DeleteTextures      = disp[GLI_SLOT_glDeleteTextures];
        m->orig_BindTexture         = disp[GLI_SLOT_glBindTexture];
        m->orig_saved = 1;
    }

    mali_install_generated_thunks(disp);

    disp[GLI_SLOT_glBindTexture]           = (void *)custom_glBindTexture;
    disp[GLI_SLOT_glDeleteTextures]        = (void *)custom_glDeleteTextures;
    disp[GLI_SLOT_glGenTextures]           = (void *)custom_glGenTextures;
    disp[GLI_SLOT_glGetString]             = (void *)custom_glGetString;
    disp[GLI_SLOT_glDeleteProgram]         = (void *)custom_glDeleteProgramOrShader;
    disp[GLI_SLOT_glBindRenderbuffer]      = (void *)custom_glBindRenderbuffer;
    disp[GLI_SLOT_glDeleteRenderbuffers]   = (void *)custom_glDeleteRenderbuffers;
    disp[GLI_SLOT_glGenRenderbuffers]      = (void *)custom_glGenRenderbuffers;
    disp[GLI_SLOT_glRenderbufferStorage]   = (void *)custom_glRenderbufferStorage;
    disp[GLI_SLOT_glBindFramebuffer]       = (void *)custom_glBindFramebuffer;
    disp[GLI_SLOT_glFramebufferRenderbuffer] = (void *)custom_glFramebufferRenderbuffer;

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

    m->gli_ctx        = gli_ctx;
    m->front_dispatch = (void **)front_disp;
    m->back_dispatch  = (void **)back_disp;
    m->api            = (api == 1) ? 1 : 2;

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
    attribs.visual.color_format = PIPE_FORMAT_R8G8B8A8_UNORM;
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

/* ---- IOSurface Renderbuffer & Texture Binding (called from gldLoadTexture / gldFlushContext) ---- */

void mali_mesa_load_texture_iosurface(void *mesa_ctx_or_null, void *gfx_tex)
{
    if (!gfx_tex) return;
    uint32_t surface_id = *(uint32_t *)((uint8_t *)gfx_tex + 0x364);
    void    *surface_ref = *(void **)((uint8_t *)gfx_tex + 0x44c);
    if (!surface_id || !surface_ref)
        return;

    struct MaliMesaContext *m = (struct MaliMesaContext *)mesa_ctx_or_null;
    if (!m) {
        pthread_once(&g_tls_once, tls_key_init);
        m = (struct MaliMesaContext *)pthread_getspecific(g_tls_ctx_key);
    }
    if (!m || !m->st)
        return;

    uint32_t w = (uint32_t)IOSurfaceGetWidth(surface_ref);
    uint32_t h = (uint32_t)IOSurfaceGetHeight(surface_ref);
    uint32_t row = (uint32_t)IOSurfaceGetBytesPerRow(surface_ref);
    uint32_t pixfmt = IOSurfaceGetPixelFormat(surface_ref);
    if (w == 0 || h == 0)
        return;

    struct _glapi_table *tbl = mali_prepare_dispatch(m->gli_ctx);
    if (!tbl) return;

    /* Check if gfx_tex belongs to GLEngine's currently bound renderbuffer (*(gli + 0x81d0) + 0x18) */
    int is_rbo = 0;
    if (m->gli_ctx) {
        uint8_t *cur_rbo = *(uint8_t **)((uint8_t *)m->gli_ctx + 0x81d0);
        if (cur_rbo && (void *)(cur_rbo + 0x18) == gfx_tex)
            is_rbo = 1;
    }

    if (is_rbo && m->bound_rbo) {
        GLenum internalfmt = (pixfmt == 0x4c353635U /* 'L565' */) ? GL_RGB565 : GL_RGBA8;
        if (tbl->RenderbufferStorage)
            tbl->RenderbufferStorage(GL_RENDERBUFFER, internalfmt, (GLsizei)w, (GLsizei)h);

        int slot = -1;
        for (int i = 0; i < MAX_IOSURFACE_RBOS; ++i) {
            if (m->rbo_surfaces[i].in_use && m->rbo_surfaces[i].rbo_id == m->bound_rbo) {
                slot = i;
                break;
            }
            if (!m->rbo_surfaces[i].in_use && slot < 0)
                slot = i;
        }
        if (slot >= 0) {
            struct MaliRboSurface *rs = &m->rbo_surfaces[slot];
            rs->in_use       = 1;
            rs->rbo_id       = m->bound_rbo;
            rs->gfx_tex      = gfx_tex;
            rs->surface_id   = surface_id;
            rs->surface_ref  = surface_ref;
            rs->width        = w;
            rs->height       = h;
            rs->row_bytes    = row;
            rs->pixel_format = pixfmt;
            rs->inverted     = (*(uint32_t *)((uint8_t *)gfx_tex + 0x3ac) & 1U) ? 1U : 0U;
        }
    } else if (m->bound_tex2d) {
        /* texImageIOSurface: upload IOSurface pixels into Mesa's bound GL_TEXTURE_2D */
        if (IOSurfaceLock(surface_ref, 1 /* read-only */, NULL) == 0) {
            void *base = IOSurfaceGetBaseAddress(surface_ref);
            if (base && tbl->TexImage2D) {
                GLint prev_align = 4;
                if (tbl->GetIntegerv) tbl->GetIntegerv(GL_UNPACK_ALIGNMENT, &prev_align);
                if (tbl->PixelStorei) tbl->PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                if (pixfmt == 0x4c353635U) {
                    tbl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGB, (GLsizei)w, (GLsizei)h, 0,
                                    GL_RGB, GL_UNSIGNED_SHORT_5_6_5, base);
                } else {
                    tbl->TexImage2D(GL_TEXTURE_2D, 0, GL_BGRA_EXT, (GLsizei)w, (GLsizei)h, 0,
                                    GL_BGRA_EXT, GL_UNSIGNED_BYTE, base);
                }
                if (tbl->PixelStorei) tbl->PixelStorei(GL_UNPACK_ALIGNMENT, prev_align);
            }
            IOSurfaceUnlock(surface_ref, 1, NULL);
        }
    }
}

static void copy_rb_to_iosurface(struct MaliMesaContext *m, struct MaliRboSurface *rs)
{
    if (!m || !m->st || !m->st->ctx || !m->st->pipe || !rs || !rs->surface_ref)
        return;

    struct gl_renderbuffer *rb = _mesa_lookup_renderbuffer(m->st->ctx, rs->rbo_id);
    if (!rb || !rb->texture)
        return;

    uint32_t w = rb->Width < rs->width ? rb->Width : rs->width;
    uint32_t h = rb->Height < rs->height ? rb->Height : rs->height;
    if (w == 0 || h == 0) return;

    struct pipe_transfer *xfer = NULL;
    uint8_t *src = (uint8_t *)pipe_texture_map(m->st->pipe, rb->texture, 0, 0,
                                               PIPE_MAP_READ, 0, 0, w, h, &xfer);
    if (!src || !xfer)
        return;

    if (IOSurfaceLock(rs->surface_ref, 0, NULL) == 0) {
        uint8_t *dst = (uint8_t *)IOSurfaceGetBaseAddress(rs->surface_ref);
        if (dst) {
            int is_rgba = (rb->texture->format == PIPE_FORMAT_R8G8B8A8_UNORM ||
                           rb->texture->format == PIPE_FORMAT_R8G8B8X8_UNORM);
            int is_565  = (rs->pixel_format == 0x4c353635U);
            for (uint32_t y = 0; y < h; ++y) {
                uint32_t sy = rs->inverted ? (h - 1U - y) : y;
                const uint8_t *srow = src + (size_t)sy * xfer->stride;
                uint8_t *drow = dst + (size_t)y * rs->row_bytes;
                if (is_565) {
                    memcpy(drow, srow, (size_t)w * 2U);
                } else if (is_rgba) {
                    /* Swizzle RGBA8 -> iOS IOSurface BGRA8 */
                    for (uint32_t x = 0; x < w; ++x) {
                        uint8_t r = srow[x * 4 + 0];
                        uint8_t g = srow[x * 4 + 1];
                        uint8_t b = srow[x * 4 + 2];
                        uint8_t a = srow[x * 4 + 3];
                        drow[x * 4 + 0] = b;
                        drow[x * 4 + 1] = g;
                        drow[x * 4 + 2] = r;
                        drow[x * 4 + 3] = a;
                    }
                } else {
                    memcpy(drow, srow, (size_t)w * 4U);
                }
            }
        }
        IOSurfaceUnlock(rs->surface_ref, 0, NULL);
    }
    pipe_texture_unmap(m->st->pipe, xfer);
}

void mali_mesa_flush_context(void *mesa_ctx, int finish)
{
    struct MaliMesaContext *m = (struct MaliMesaContext *)mesa_ctx;
    if (!m || !m->st) return;

    struct _glapi_table *tbl = mali_prepare_dispatch(m->gli_ctx);
    if (tbl) {
        if (finish && tbl->Finish)
            tbl->Finish();
        else if (tbl->Flush)
            tbl->Flush();
    }

    /* Find the IOSurface renderbuffer being presented (prefer currently bound RBO,
     * else color attachment of currently bound FBO) */
    GLuint target_rbo = m->bound_rbo;
    struct MaliRboSurface *found = NULL;
    for (int i = 0; i < MAX_IOSURFACE_RBOS; ++i) {
        if (m->rbo_surfaces[i].in_use && m->rbo_surfaces[i].rbo_id == target_rbo) {
            found = &m->rbo_surfaces[i];
            break;
        }
    }
    if (!found && m->bound_fbo) {
        for (int f = 0; f < MAX_FBO_BINDINGS; ++f) {
            if (m->fbo_colors[f].in_use && m->fbo_colors[f].fbo_id == m->bound_fbo) {
                GLuint crb = m->fbo_colors[f].color_rbo;
                for (int i = 0; i < MAX_IOSURFACE_RBOS; ++i) {
                    if (m->rbo_surfaces[i].in_use && m->rbo_surfaces[i].rbo_id == crb) {
                        found = &m->rbo_surfaces[i];
                        break;
                    }
                }
                break;
            }
        }
    }
    if (found) {
        if (!finish && tbl && tbl->Finish)
            tbl->Finish();
        copy_rb_to_iosurface(m, found);
    }
}
