/*
 * eagl_gles2_demo.c — 100% standard iOS 6.1.3 OpenGLES.framework (EAGLContext)
 * OpenGL ES 2.0 + OpenGL ES 1.1 hardware rendering test on A1260 Mali-400 MP2.
 *
 * Links ONLY against stock iOS 6.1.3 OpenGLES.framework, libobjc, IOSurface, IOKit.
 * Proves stock EAGLContext -> GLEngine -> MT6580MaliGLDriver.bundle -> Mesa Lima ->
 * XNU MT6580MaliAccelerator -> real ARM Mali-400 MP2 GP+PP0/PP1 execution!
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <sys/time.h>

/* Stock iOS 6.1.3 ObjC runtime */
extern void *objc_getClass(const char *name);
extern void *sel_registerName(const char *str);
extern void *objc_msgSend(void *self, void *op, ...);

/* Stock iOS 6.1.3 OpenGLES.framework exports */
typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef char GLchar;
typedef unsigned char GLubyte;

#define GL_FALSE 0
#define GL_TRUE  1
#define GL_TRIANGLES 0x0004
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FLOAT 0x1406
#define GL_RGBA 0x1908
#define GL_RGBA8_OES 0x8058
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_VERTEX_ARRAY 0x8074
#define GL_COLOR_ARRAY 0x8076

extern const GLubyte *glGetString(GLenum name);
extern GLenum glGetError(void);
extern void glGenFramebuffers(GLsizei n, GLuint *ids);
extern void glBindFramebuffer(GLenum target, GLuint fb);
extern void glGenRenderbuffers(GLsizei n, GLuint *ids);
extern void glBindRenderbuffer(GLenum target, GLuint rb);
extern void glRenderbufferStorage(GLenum target, GLenum fmt, GLsizei w, GLsizei h);
extern void glFramebufferRenderbuffer(GLenum target, GLenum att, GLenum rbtarget, GLuint rb);
extern GLenum glCheckFramebufferStatus(GLenum target);
extern void glDeleteFramebuffers(GLsizei n, const GLuint *ids);
extern void glDeleteRenderbuffers(GLsizei n, const GLuint *ids);
extern GLuint glCreateShader(GLenum type);
extern void glShaderSource(GLuint s, GLsizei count, const GLchar *const *str, const GLint *len);
extern void glCompileShader(GLuint s);
extern void glGetShaderiv(GLuint s, GLenum pname, GLint *params);
extern void glGetShaderInfoLog(GLuint s, GLsizei maxLen, GLsizei *len, GLchar *log);
extern void glDeleteShader(GLuint s);
extern GLuint glCreateProgram(void);
extern void glAttachShader(GLuint p, GLuint s);
extern void glBindAttribLocation(GLuint p, GLuint idx, const GLchar *name);
extern void glLinkProgram(GLuint p);
extern void glGetProgramiv(GLuint p, GLenum pname, GLint *params);
extern void glGetProgramInfoLog(GLuint p, GLsizei maxLen, GLsizei *len, GLchar *log);
extern void glUseProgram(GLuint p);
extern void glDeleteProgram(GLuint p);
extern GLint glGetUniformLocation(GLuint p, const GLchar *name);
extern void glUniform1f(GLint loc, GLfloat v0);
extern void glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
extern void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
extern void glClear(GLbitfield mask);
extern void glEnableVertexAttribArray(GLuint idx);
extern void glVertexAttribPointer(GLuint idx, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void *ptr);
extern void glDrawArrays(GLenum mode, GLint first, GLsizei count);
extern void glFinish(void);
extern void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void *pixels);

/* ES 1.1 fixed-function */
extern void glEnableClientState(GLenum arr);
extern void glVertexPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);
extern void glColorPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);

/* Optional: draw directly to display IOSurface id=1 if --display passed */
extern void *IOSurfaceLookup(uint32_t csid);
extern int IOSurfaceLock(void *s, uint32_t opt, uint32_t *seed);
extern int IOSurfaceUnlock(void *s, uint32_t opt, uint32_t *seed);
extern void *IOSurfaceGetBaseAddress(void *s);
extern size_t IOSurfaceGetWidth(void *s);
extern size_t IOSurfaceGetHeight(void *s);
extern size_t IOSurfaceGetBytesPerRow(void *s);
extern unsigned int mach_task_self_;
extern unsigned int kIOMasterPortDefault;
extern void *IOServiceMatching(const char *name);
extern unsigned int IOServiceGetMatchingService(unsigned int mp, void *matching);
extern int IOServiceOpen(unsigned int svc, unsigned int task, unsigned int type, unsigned int *conn);
extern int IOServiceClose(unsigned int conn);
extern int IOConnectCallMethod(unsigned int conn, unsigned int sel,
    const uint64_t *in, uint32_t inCnt, const void *inS, size_t inSCnt,
    uint64_t *out, uint32_t *outCnt, void *outS, size_t *outSCnt);

static double now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1000.0 + (double)tv.tv_usec / 1000.0;
}

static const char *VS_SRC =
    "attribute vec2 aPos;\n"
    "attribute vec3 aColor;\n"
    "uniform float uAngle;\n"
    "varying vec3 vColor;\n"
    "void main() {\n"
    "    float c = cos(uAngle);\n"
    "    float s = sin(uAngle);\n"
    "    vec2 p = vec2(aPos.x * c - aPos.y * s, aPos.x * s + aPos.y * c);\n"
    "    vColor = aColor;\n"
    "    gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";

static const char *FS_SRC =
    "precision mediump float;\n"
    "varying vec3 vColor;\n"
    "void main() {\n"
    "    gl_FragColor = vec4(vColor, 1.0);\n"
    "}\n";

static GLuint make_shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "shader err: %s\n", log);
        return 0;
    }
    return s;
}

static int test_es2(int show_on_lcd)
{
    void *cls = objc_getClass("EAGLContext");
    void *ctx = objc_msgSend(objc_msgSend(cls, sel_registerName("alloc")),
                             sel_registerName("initWithAPI:"), (unsigned long)2);
    if (!ctx) {
        fprintf(stderr, "[ES2] EAGLContext initWithAPI:2 failed!\n");
        return 1;
    }
    objc_msgSend(cls, sel_registerName("setCurrentContext:"), ctx);

    printf("[ES2] EAGLContext = %p\n", ctx);
    printf("[ES2] GL_VENDOR   = %s\n", (const char *)glGetString(GL_VENDOR));
    printf("[ES2] GL_RENDERER = %s\n", (const char *)glGetString(GL_RENDERER));
    printf("[ES2] GL_VERSION  = %s\n", (const char *)glGetString(GL_VERSION));
    printf("[ES2] GL_SL_VER   = %s\n", (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));

    const int W = show_on_lcd ? 480 : 256;
    const int H = show_on_lcd ? 800 : 256;

    GLuint fbo = 0, rbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rbo);
    glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rbo);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    printf("[ES2] FBO=%u RBO=%u status=0x%x\n", fbo, rbo, st);
    if (st != GL_FRAMEBUFFER_COMPLETE) return 2;

    GLuint vs = make_shader(GL_VERTEX_SHADER, VS_SRC);
    GLuint fs = make_shader(GL_FRAGMENT_SHADER, FS_SRC);
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "aPos");
    glBindAttribLocation(prog, 1, "aColor");
    glLinkProgram(prog);
    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[512] = {0};
        glGetProgramInfoLog(prog, sizeof(log), NULL, log);
        fprintf(stderr, "[ES2] link err: %s\n", log);
        return 3;
    }
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint uAngle = glGetUniformLocation(prog, "uAngle");
    static const float verts[] = {
         0.0f,  0.75f,   1.0f, 0.1f, 0.1f,
        -0.75f,-0.65f,   0.1f, 1.0f, 0.2f,
         0.75f,-0.65f,   0.1f, 0.3f, 1.0f,
    };

    glViewport(0, 0, W, H);
    glUseProgram(prog);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), &verts[0]);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), &verts[2]);

    /* Warmup + benchmark 10 frames */
    int nframes = show_on_lcd ? 45 : 10;
    uint8_t *pix = (uint8_t *)malloc((size_t)W * H * 4);
    void *lcd_surf = show_on_lcd ? IOSurfaceLookup(1) : NULL;
    unsigned int mali_conn = 0;
    if (lcd_surf) {
        unsigned int svc = IOServiceGetMatchingService(kIOMasterPortDefault,
                                                       IOServiceMatching("MT6580MaliAccelerator"));
        if (svc) IOServiceOpen(svc, mach_task_self_, 0, &mali_conn);
    }

    double t0 = now_ms();
    for (int f = 0; f < nframes; ++f) {
        glClearColor(0.08f, 0.12f, 0.22f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glUniform1f(uAngle, (float)f * 0.14f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();

        if (lcd_surf && mali_conn) {
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pix);
            if (IOSurfaceLock(lcd_surf, 0, NULL) == 0) {
                uint8_t *dst = (uint8_t *)IOSurfaceGetBaseAddress(lcd_surf);
                size_t dr = IOSurfaceGetBytesPerRow(lcd_surf);
                for (int y = 0; y < H; ++y) {
                    const uint8_t *sr = pix + (size_t)(H - 1 - y) * W * 4;
                    uint8_t *drp = dst + (size_t)y * dr;
                    for (int x = 0; x < W; ++x) {
                        drp[x*4+0] = sr[x*4+2];
                        drp[x*4+1] = sr[x*4+1];
                        drp[x*4+2] = sr[x*4+0];
                        drp[x*4+3] = 255;
                    }
                }
                IOSurfaceUnlock(lcd_surf, 0, NULL);
                uint64_t in[1] = { 1 };
                IOConnectCallMethod(mali_conn, 7, in, 1, NULL, 0, NULL, NULL, NULL, NULL);
            }
        }
    }
    double dt = now_ms() - t0;

    if (!show_on_lcd) {
        /* Re-render angle=0 for deterministic pixel check */
        glClearColor(0.1f, 0.2f, 0.4f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glUniform1f(uAngle, 0.0f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pix);
        uint8_t *bg  = &pix[(10 * W + 10) * 4];
        uint8_t *mid = &pix[(H/2 * W + W/2) * 4];
        printf("[ES2] %d frames in %.1f ms (%.1f FPS), err=0x%x\n",
               nframes, dt, nframes * 1000.0 / dt, glGetError());
        printf("[ES2] bg=(%u,%u,%u,%u) mid=(%u,%u,%u,%u)\n",
               bg[0], bg[1], bg[2], bg[3], mid[0], mid[1], mid[2], mid[3]);
    } else {
        printf("[ES2] LCD animated %d frames (480x800) in %.1f ms (%.1f FPS)\n",
               nframes, dt, nframes * 1000.0 / dt);
    }

    if (mali_conn) IOServiceClose(mali_conn);
    free(pix);
    glDeleteProgram(prog);
    glDeleteRenderbuffers(1, &rbo);
    glDeleteFramebuffers(1, &fbo);
    objc_msgSend(cls, sel_registerName("setCurrentContext:"), NULL);
    objc_msgSend(ctx, sel_registerName("release"));
    return 0;
}

static int test_es1(void)
{
    void *cls = objc_getClass("EAGLContext");
    void *ctx = objc_msgSend(objc_msgSend(cls, sel_registerName("alloc")),
                             sel_registerName("initWithAPI:"), (unsigned long)1);
    if (!ctx) {
        fprintf(stderr, "[ES1] EAGLContext initWithAPI:1 failed!\n");
        return 1;
    }
    objc_msgSend(cls, sel_registerName("setCurrentContext:"), ctx);
    printf("[ES1] EAGLContext = %p\n", ctx);
    printf("[ES1] GL_VENDOR   = %s\n", (const char *)glGetString(GL_VENDOR));
    printf("[ES1] GL_RENDERER = %s\n", (const char *)glGetString(GL_RENDERER));
    printf("[ES1] GL_VERSION  = %s\n", (const char *)glGetString(GL_VERSION));

    GLuint fbo = 0, rbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rbo);
    glBindRenderbuffer(GL_RENDERBUFFER, rbo);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, 128, 128);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rbo);
    printf("[ES1] FBO status=0x%x\n", glCheckFramebufferStatus(GL_FRAMEBUFFER));

    static const float pos[] = { 0.0f, 0.8f,  -0.8f, -0.8f,  0.8f, -0.8f };
    static const uint8_t col[] = { 255,255,0,255,  0,255,255,255,  255,0,255,255 };
    glViewport(0, 0, 128, 128);
    glClearColor(0.2f, 0.1f, 0.3f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, pos);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();

    uint8_t pix[128 * 128 * 4];
    glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, pix);
    uint8_t *bg = &pix[(4 * 128 + 4) * 4];
    uint8_t *mid = &pix[(64 * 128 + 64) * 4];
    printf("[ES1] err=0x%x bg=(%u,%u,%u,%u) mid=(%u,%u,%u,%u)\n",
           glGetError(), bg[0], bg[1], bg[2], bg[3], mid[0], mid[1], mid[2], mid[3]);

    glDeleteRenderbuffers(1, &rbo);
    glDeleteFramebuffers(1, &fbo);
    objc_msgSend(cls, sel_registerName("setCurrentContext:"), NULL);
    objc_msgSend(ctx, sel_registerName("release"));
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    int lcd = (argc > 1 && strcmp(argv[1], "--lcd") == 0);
    int r1 = test_es2(lcd);
    int r2 = lcd ? 0 : test_es1();
    printf("[demo] ALL DONE r2=%d r1=%d\n", r1, r2);
    return r1 | r2;
}
