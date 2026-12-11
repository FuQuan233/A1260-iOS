/*
 * mesa_lima_smoke.c — End-to-end hardware test of Mesa 23.3.6 Gallium Lima +
 * GLSL ES 1.00 -> NIR -> Mali-400 GPIR/PPIR on live A1260 (MT6580 Mali-400 MP2) XNU iOS 6.1.3.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "drm_xnu_shim.h"

#include "util/u_memory.h"
#include "util/u_inlines.h"
#include "pipe/p_screen.h"
#include "pipe/p_context.h"
#include "pipe/p_state.h"
#include "frontend/api.h"
#include "state_tracker/st_context.h"
#include "main/context.h"
#include "api_exec_decl.h"
#include "lima_drm_public.h"

static int smoke_st_get_param(struct pipe_frontend_screen *fscreen,
                              enum st_manager_param param)
{
    (void)fscreen; (void)param;
    return 0;
}

static const char *VS_SRC =
    "attribute vec2 aPos;\n"
    "attribute vec3 aColor;\n"
    "varying vec3 vColor;\n"
    "void main() {\n"
    "    vColor = aColor;\n"
    "    gl_Position = vec4(aPos, 0.0, 1.0);\n"
    "}\n";

static const char *FS_SRC =
    "precision mediump float;\n"
    "varying vec3 vColor;\n"
    "void main() {\n"
    "    gl_FragColor = vec4(vColor, 1.0);\n"
    "}\n";

static GLuint compile_shader(GLenum type, const char *src)
{
    GLuint s = _mesa_CreateShader(type);
    _mesa_ShaderSource(s, 1, &src, NULL);
    _mesa_CompileShader(s);
    GLint ok = 0;
    _mesa_GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {0};
        _mesa_GetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "shader compile failed (type=0x%x): %s\n", type, log);
        return 0;
    }
    return s;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    printf("[smoke] opening MT6580MaliAccelerator via XNU DRM shim...\n");
    int fd = xnu_drm_open(0);
    if (fd < 0) {
        fprintf(stderr, "[smoke] xnu_drm_open failed!\n");
        return 1;
    }

    printf("[smoke] creating lima pipe_screen...\n");
    struct pipe_screen *pscreen = lima_drm_screen_create(fd);
    if (!pscreen) {
        fprintf(stderr, "[smoke] lima_drm_screen_create failed!\n");
        return 2;
    }
    printf("[smoke] pipe_screen name='%s' vendor='%s'\n",
           pscreen->get_name(pscreen), pscreen->get_vendor(pscreen));

    struct pipe_frontend_screen *fscreen = CALLOC_STRUCT(pipe_frontend_screen);
    fscreen->screen = pscreen;
    fscreen->get_param = smoke_st_get_param;

    struct st_context_attribs attribs;
    memset(&attribs, 0, sizeof(attribs));
    attribs.profile = API_OPENGLES2;
    attribs.major = 2;
    attribs.minor = 0;
    attribs.visual.buffer_mask = ST_ATTACHMENT_FRONT_LEFT_MASK;
    attribs.visual.color_format = PIPE_FORMAT_R8G8B8A8_UNORM;
    attribs.visual.depth_stencil_format = PIPE_FORMAT_NONE;

    enum st_context_error st_err = 0;
    printf("[smoke] creating Mesa OpenGL ES 2.0 st_context...\n");
    struct st_context *st = st_api_create_context(fscreen, &attribs, &st_err, NULL);
    if (!st) {
        fprintf(stderr, "[smoke] st_api_create_context failed err=%d\n", st_err);
        return 3;
    }

    st_api_make_current(st, NULL, NULL);
    printf("[smoke] GL_VENDOR   = '%s'\n", (const char *)_mesa_GetString(GL_VENDOR));
    printf("[smoke] GL_RENDERER = '%s'\n", (const char *)_mesa_GetString(GL_RENDERER));
    printf("[smoke] GL_VERSION  = '%s'\n", (const char *)_mesa_GetString(GL_VERSION));
    printf("[smoke] GL_SHADING  = '%s'\n", (const char *)_mesa_GetString(GL_SHADING_LANGUAGE_VERSION));

    /* Create 256x256 RGBA8 FBO + Renderbuffer */
    const int W = 256, H = 256;
    GLuint fbo = 0, rbo = 0;
    _mesa_GenFramebuffers(1, &fbo);
    _mesa_BindFramebuffer(GL_FRAMEBUFFER, fbo);
    _mesa_GenRenderbuffers(1, &rbo);
    _mesa_BindRenderbuffer(GL_RENDERBUFFER, rbo);
    _mesa_RenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, W, H);
    _mesa_FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rbo);
    GLenum status = _mesa_CheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("[smoke] FBO status=0x%x (expected 0x%x)\n", status, GL_FRAMEBUFFER_COMPLETE);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        return 4;

    printf("[smoke] compiling GLSL ES 1.00 shaders -> NIR -> Mali-400 GPIR/PPIR...\n");
    GLuint vs = compile_shader(GL_VERTEX_SHADER, VS_SRC);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, FS_SRC);
    if (!vs || !fs) return 5;

    GLuint prog = _mesa_CreateProgram();
    _mesa_AttachShader(prog, vs);
    _mesa_AttachShader(prog, fs);
    _mesa_BindAttribLocation(prog, 0, "aPos");
    _mesa_BindAttribLocation(prog, 1, "aColor");
    _mesa_LinkProgram(prog);
    GLint linked = 0;
    _mesa_GetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {0};
        _mesa_GetProgramInfoLog(prog, sizeof(log), NULL, log);
        fprintf(stderr, "link failed: %s\n", log);
        return 6;
    }
    printf("[smoke] GLSL program linked OK (prog=%u)!\n", prog);

    static const float verts[] = {
        /* x, y,          r, g, b */
         0.0f,  0.8f,     1.0f, 0.0f, 0.0f,
        -0.8f, -0.8f,     0.0f, 1.0f, 0.0f,
         0.8f, -0.8f,     0.0f, 0.0f, 1.0f,
    };

    _mesa_Viewport(0, 0, W, H);
    _mesa_ClearColor(0.1f, 0.2f, 0.4f, 1.0f);
    _mesa_Clear(GL_COLOR_BUFFER_BIT);

    _mesa_UseProgram(prog);
    _mesa_EnableVertexAttribArray(0);
    _mesa_EnableVertexAttribArray(1);
    _mesa_VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), &verts[0]);
    _mesa_VertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), &verts[2]);

    printf("[smoke] submitting glDrawArrays(GL_TRIANGLES, 0, 3) to Mali-400 MP2...\n");
    _mesa_DrawArrays(GL_TRIANGLES, 0, 3);
    _mesa_Finish();
    printf("[smoke] glFinish returned, glGetError=0x%x\n", _mesa_GetError());

    uint8_t *pixels = (uint8_t *)calloc((size_t)W * H, 4);
    _mesa_ReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

    uint8_t *bg  = &pixels[(10 * W + 10) * 4];
    uint8_t *mid = &pixels[(H / 2 * W + W / 2) * 4];
    uint8_t *top = &pixels[((int)(H * 0.85f) * W + W / 2) * 4];
    uint8_t *bl  = &pixels[((int)(H * 0.15f) * W + (int)(W * 0.18f)) * 4];
    uint8_t *br  = &pixels[((int)(H * 0.15f) * W + (int)(W * 0.82f)) * 4];

    printf("[smoke] bg (10,10)   = RGBA(%u,%u,%u,%u) [expect ~26,51,102,255]\n", bg[0], bg[1], bg[2], bg[3]);
    printf("[smoke] mid(128,128) = RGBA(%u,%u,%u,%u) [expect blended RGB]\n", mid[0], mid[1], mid[2], mid[3]);
    printf("[smoke] top(128,217) = RGBA(%u,%u,%u,%u) [expect reddish]\n", top[0], top[1], top[2], top[3]);
    printf("[smoke] bl (46,38)   = RGBA(%u,%u,%u,%u) [expect greenish]\n", bl[0], bl[1], bl[2], bl[3]);
    printf("[smoke] br (209,38)  = RGBA(%u,%u,%u,%u) [expect bluish]\n", br[0], br[1], br[2], br[3]);

    free(pixels);
    st_api_make_current(NULL, NULL, NULL);
    st_destroy_context(st);
    pscreen->destroy(pscreen);
    FREE(fscreen);
    xnu_drm_close(fd);
    printf("[smoke] DONE!\n");
    return 0;
}
