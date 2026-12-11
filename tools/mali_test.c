/*
 * A1260 Mali-400 MP2 Userspace Hardware Verification Tool (iOS 6.1.3 ARMv7)
 *
 * Tests MT6580MaliAccelerator IOUserClient directly from iOS 6.1.3 userspace:
 *   1. IOServiceOpen("MT6580MaliAccelerator") + GET_INFO
 *   2. ALLOC_BO + IOConnectMapMemory (zero-copy CPU/GPU shared DRAM)
 *   3. Dual-core PP0+PP1 480x800 full-screen hardware clear (verifies 384,000 px)
 *   4. Real GP (PLBU) + Dual-core PP0+PP1 hardware-rasterized textured triangle
 *      using real Mali-400 PPIR fragment shader + 2D texture unit!
 */

#include <stdint.h>
#include <stddef.h>

/* Minimal declarations (linked against iOS 6.1.3 libSystem.B, IOKit, CoreFoundation) */
extern int printf(const char *fmt, ...);
extern void *memset(void *p, int c, size_t n);
extern void *memcpy(void *d, const void *s, size_t n);
extern int strcmp(const char *a, const char *b);
extern unsigned int mach_task_self_;
extern unsigned int kIOMasterPortDefault;
extern void *IOServiceMatching(const char *name);
extern unsigned int IOServiceGetMatchingService(unsigned int mp, void *matching);
extern int IOServiceOpen(unsigned int svc, unsigned int task, unsigned int type, unsigned int *conn);
extern int IOServiceClose(unsigned int conn);
extern int IOObjectRelease(unsigned int obj);
extern int IOConnectCallMethod(unsigned int conn, unsigned int sel,
    const uint64_t *in, uint32_t inCnt,
    const void *inStruct, size_t inStructCnt,
    uint64_t *out, uint32_t *outCnt,
    void *outStruct, size_t *outStructCnt);
extern int IOConnectMapMemory(unsigned int conn, uint32_t memType, unsigned int intoTask,
    unsigned long *atAddr, unsigned long *ofSize, uint32_t options);

/* Also optional IOSurface preview onto the live display (surface id=1) if --present passed */
extern void *IOSurfaceLookup(uint32_t id);
extern void *IOSurfaceGetBaseAddress(void *s);
extern size_t IOSurfaceGetWidth(void *s);
extern size_t IOSurfaceGetHeight(void *s);
extern size_t IOSurfaceGetBytesPerRow(void *s);
extern int IOSurfaceLock(void *s, uint32_t opts, uint32_t *seed);
extern int IOSurfaceUnlock(void *s, uint32_t opts, uint32_t *seed);
extern void CFRelease(void *cf);

struct a1260_mali_gp_frame {
    uint32_t frame[6];
};

struct a1260_mali_pp_frame {
    uint32_t frame[23];
    uint32_t num_pp;
    uint32_t wb[3 * 12];
    uint32_t plbu_array_address[4];
    uint32_t fragment_stack_address[4];
};

struct MaliBo {
    uint32_t handle;
    uint32_t gpu_va;
    uint32_t size;
    uint8_t *cpu;
};

static inline uint32_t fui(float f)
{
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

static int mali_alloc_bo(unsigned int conn, uint32_t size, struct MaliBo *bo)
{
    uint64_t in[1] = { size };
    uint64_t out[3] = { 0, 0, 0 };
    uint32_t outCnt = 3;
    int kr = IOConnectCallMethod(conn, 1, in, 1, NULL, 0, out, &outCnt, NULL, NULL);
    if (kr != 0) {
        printf("ALLOC_BO(%u) failed: kr=0x%x\n", (unsigned)size, (unsigned)kr);
        return -1;
    }
    bo->handle = (uint32_t)out[0];
    bo->gpu_va = (uint32_t)out[1];
    bo->size   = (uint32_t)out[2];

    unsigned long addr = 0, mapSize = 0;
    kr = IOConnectMapMemory(conn, bo->handle, mach_task_self_, &addr, &mapSize, 1 /* kIOMapAnywhere */);
    if (kr != 0 || !addr) {
        printf("IOConnectMapMemory(handle=%u) failed: kr=0x%x\n", (unsigned)bo->handle, (unsigned)kr);
        return -1;
    }
    bo->cpu = (uint8_t *)addr;
    return 0;
}

static void mali_free_bo(unsigned int conn, struct MaliBo *bo)
{
    if (!bo->handle) return;
    uint64_t in[1] = { bo->handle };
    IOConnectCallMethod(conn, 2, in, 1, NULL, 0, NULL, NULL, NULL, NULL);
    bo->handle = 0;
    bo->cpu = NULL;
}

static void mali_sync_bo(unsigned int conn, struct MaliBo *bo, uint32_t op)
{
    uint64_t in[2] = { bo->handle, op };
    IOConnectCallMethod(conn, 5, in, 2, NULL, 0, NULL, NULL, NULL, NULL);
}

/* Pre-assembled Mali-400 PPIR fragment shaders (from Mesa Lima) */
static const uint32_t kPpClearProgram[8] = {
    0x00020425U, 0x0000000cU, 0x01e007cfU, 0xb0000000U,
    0x000005f5U, 0x00000000U, 0x00000000U, 0x00000000U,
};

/* load.v $1 0.xy, texld 0, mov.v0 $0 ^tex_sampler, sync, stop */
static const uint32_t kPpTexProgram[8] = {
    0x000005e6U, 0xf1003c20U, 0x00000000U, 0x39001000U,
    0x00000e4eU, 0x000007cfU, 0x00000000U, 0x00000000U,
};

/* Pack a 64-byte Mali-400 Texture Descriptor (Linear RGBA8888 / BGRA8888, unnorm coords) */
static void pack_tex_desc(uint32_t *d, uint32_t texVa, uint32_t w, uint32_t h, uint32_t strideBytes)
{
    memset(d, 0, 64);
    /* Word 0: format=0x16 (RGBA_8888), swap_rb=1 (bit 7 for BGRA), stride (bits 30:16) */
    d[0] = 0x16U | (1U << 7) | ((strideBytes & 0x7fffU) << 16);
    /* Word 1: unnorm_coords=1 (bit 7), sampler_dim=1 (2D, bits 11:10) */
    d[1] = (1U << 7) | (1U << 10);
    /* Word 2: has_stride=1 (bit 8), min/mag nearest (bits 11,12), clamp_to_edge (1<<13,1<<16,1<<19), width[9:0] in bits 31:22 */
    d[2] = (1U << 8) | (1U << 11) | (1U << 12) | (1U << 13) | (1U << 16) | (1U << 19) | ((w & 0x3ffU) << 22);
    /* Word 3: width[12:10] in bits 2:0, height[12:0] in bits 15:3, depth=1 in bits 28:16 */
    d[3] = ((w >> 10) & 0x7U) | ((h & 0x1fffU) << 3) | (1U << 16);
    /* Word 6: layout=0 (Linear, bits 14:13), mip0[1:0] = (texVa >> 6) << 30 */
    uint32_t mip0 = texVa >> 6;
    d[6] = (mip0 << 30);
    /* Word 7: mip0[25:2] = mip0 >> 2 */
    d[7] = (mip0 >> 2);
}

/* Pack a 64-byte Mali-400 Render State Word for textured triangle (matches lima_blit.c + common.xml) */
static void pack_tex_rsw(uint32_t *rsw, uint32_t shaderVa, uint32_t firstLen,
                         uint32_t texArrayVa, uint32_t varyingVa)
{
    memset(rsw, 0, 64);
    /* Word 2: blend Add/Add (2 | 2<<3), src=One(11<<6), dst=Zero(3<<11), srcA=One(11<<16), dstA=Zero(3<<20), color_mask=0xf<<28 */
    rsw[2] = 2U | (2U << 3) | (11U << 6) | (3U << 11) | (11U << 16) | (3U << 20) | (0xfU << 28);
    /* Word 3: depth_compare_func = Always (7 << 1) */
    rsw[3] = (7U << 1);
    /* Word 4: viewport_near = 0, viewport_far = 0xffff (1.0) */
    rsw[4] = (0xffffU << 16);
    /* Word 5, 6: stencil front/back compare = Always (7) */
    rsw[5] = 7U;
    rsw[6] = 7U;
    /* Word 8: alpha_test_func = Always (7), draw_mode = Triangles (2 << 10), sample_mask = 0xf << 12 */
    rsw[8] = 7U | (2U << 10) | (0xfU << 12);
    /* Word 9: fs_first_instr_length (bits 4:0) | shader_address (bits 31:5, aligned 32) */
    rsw[9] = (firstLen & 0x1fU) | (shaderVa & ~0x1fU);
    /* Word 10: varying_type_0 = Vec2 FP32 (1) */
    rsw[10] = 1U;
    /* Word 12: textures_address (bits 31:4, aligned 16) */
    rsw[12] = texArrayVa & ~0xfU;
    /* Word 13: varying_stride = (8 >> 3) = 1, has_samplers = 1<<5, sampler_count = 1<<14 */
    rsw[13] = 1U | (1U << 5) | (1U << 14);
    /* Word 15: varyings_address (bits 31:4, aligned 16) */
    rsw[15] = varyingVa & ~0xfU;
}

int main(int argc, char **argv)
{
    int doPresent = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--present") == 0)
            doPresent = 1;
    }

    printf("=== A1260 ARM Mali-400 MP2 Userspace Hardware Test ===\n");

    unsigned int svc = IOServiceGetMatchingService(kIOMasterPortDefault,
                                                   IOServiceMatching("MT6580MaliAccelerator"));
    if (!svc) {
        printf("ERROR: MT6580MaliAccelerator service not found in IORegistry!\n");
        return 1;
    }
    unsigned int conn = 0;
    int kr = IOServiceOpen(svc, mach_task_self_, 0, &conn);
    IOObjectRelease(svc);
    if (kr != 0 || !conn) {
        printf("ERROR: IOServiceOpen failed: kr=0x%x\n", (unsigned)kr);
        return 2;
    }

    uint64_t info[6] = { 0 };
    uint32_t infoCnt = 6;
    kr = IOConnectCallMethod(conn, 0, NULL, 0, NULL, 0, info, &infoCnt, NULL, NULL);
    if (kr != 0) {
        printf("ERROR: GET_INFO failed: kr=0x%x\n", (unsigned)kr);
        IOServiceClose(conn);
        return 3;
    }
    printf("GET_INFO: gpu_id=%llu num_pp=%llu GP=0x%08llx PP=0x%08llx L2=0x%08llx selftest=%llu\n",
           info[0], info[1], info[2], info[3], info[4], info[5]);

    const uint32_t W = 480, H = 800;
    const uint32_t tiled_w = W / 16; /* 30 */
    const uint32_t tiled_h = H / 16; /* 50 */
    const uint32_t shift_w = 1, shift_h = 1, shift_min = 1;
    const uint32_t block_w = 15, block_h = 25; /* 15*25 = 375 <= 512 */
    const uint32_t plb_blk_size = 512;

    struct MaliBo cmdBo = {0}, fbBo = {0}, plbBo = {0}, heapBo = {0}, texBo = {0};
    if (mali_alloc_bo(conn, 64 * 1024, &cmdBo) != 0 ||
        mali_alloc_bo(conn, W * H * 4, &fbBo) != 0 ||
        mali_alloc_bo(conn, 512 * plb_blk_size, &plbBo) != 0 ||
        mali_alloc_bo(conn, 256 * 1024, &heapBo) != 0 ||
        mali_alloc_bo(conn, 64 * 64 * 4, &texBo) != 0) {
        printf("ERROR: BO allocation failed\n");
        IOServiceClose(conn);
        return 4;
    }
    printf("BOs mapped: cmd=0x%08x fb=0x%08x plb=0x%08x heap=0x%08x tex=0x%08x\n",
           cmdBo.gpu_va, fbBo.gpu_va, plbBo.gpu_va, heapBo.gpu_va, texBo.gpu_va);

    /* Layout inside cmdBo (64 KiB):
     *  +0x0000: clear PP program (32B)
     *  +0x0040: tex PP program (32B)
     *  +0x0080: frame RSW (64B)
     *  +0x00c0: empty PLB (64B: 0xf0000000 at word 0!)
     *  +0x0100: tri RSW (64B)
     *  +0x0140: tri gl_pos (64B: 3 * vec4 float)
     *  +0x0180: tri varying (64B: 3 * vec2 float)
     *  +0x01c0: tex descriptor (64B)
     *  +0x0200: tex array (64B: 1 uint32 pointer)
     *  +0x0240: indices (64B: {0, 1, 2})
     *  +0x0400: plb_gp_stream (2 KiB: 512 uint32 pointers)
     *  +0x1000: GP PLBU command stream (4 KiB)
     *  +0x2000: PP0 tile stream (16 KiB)
     *  +0x6000: PP1 tile stream (16 KiB)
     */
    memset(cmdBo.cpu, 0, cmdBo.size);
    memcpy(cmdBo.cpu + 0x0000, kPpClearProgram, sizeof(kPpClearProgram));
    memcpy(cmdBo.cpu + 0x0040, kPpTexProgram, sizeof(kPpTexProgram));

    uint32_t *frameRsw = (uint32_t *)(cmdBo.cpu + 0x0080);
    frameRsw[8]  = 0x0000f008U;
    frameRsw[9]  = cmdBo.gpu_va + 0x0000U;
    frameRsw[13] = 0x00000100U;

    /* Empty PLB: 0xf0000000 (RET) MUST be word 0! */
    uint32_t *emptyPlb = (uint32_t *)(cmdBo.cpu + 0x00c0);
    emptyPlb[0] = 0xf0000000U;
    emptyPlb[1] = 0x00000000U;

    /* Fill 64x64 vibrant RGB checkerboard + gradient texture (BGRA8888) */
    uint32_t *texPx = (uint32_t *)texBo.cpu;
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            int chk = ((x >> 3) ^ (y >> 3)) & 1;
            uint32_t r = chk ? 0xffU : (x * 4U);
            uint32_t g = chk ? 0x33U : (y * 4U);
            uint32_t b = chk ? 0x11U : 0xeeU;
            texPx[y * 64 + x] = 0xff000000U | (r << 16) | (g << 8) | b;
        }
    }

    /* ---- TEST 1: Dual-Core PP0+PP1 480x800 Full-Screen Hardware Clear ---- */
    uint32_t *fbPx = (uint32_t *)fbBo.cpu;
    for (uint32_t i = 0; i < W * H; ++i)
        fbPx[i] = 0xdeadbeefU;

    uint32_t *pp0 = (uint32_t *)(cmdBo.cpu + 0x2000);
    uint32_t *pp1 = (uint32_t *)(cmdBo.cpu + 0x6000);
    uint32_t s0 = 0, s1 = 0, idx = 0;
    uint32_t emptyPlbVa = cmdBo.gpu_va + 0x00c0U;
    for (uint32_t ty = 0; ty < tiled_h; ++ty) {
        for (uint32_t tx = 0; tx < tiled_w; ++tx) {
            uint32_t *dst = (idx & 1) ? pp1 : pp0;
            uint32_t *si  = (idx & 1) ? &s1 : &s0;
            dst[(*si)++] = 0U;
            dst[(*si)++] = 0xb8000000U | tx | (ty << 8);
            dst[(*si)++] = 0xe0000002U | ((emptyPlbVa >> 3) & ~0xe0000003U);
            dst[(*si)++] = 0xb0000000U;
            ++idx;
        }
    }
    pp0[s0++] = 0U; pp0[s0++] = 0xbc000000U; pp0[s0++] = 0U; pp0[s0++] = 0U;
    pp1[s1++] = 0U; pp1[s1++] = 0xbc000000U; pp1[s1++] = 0U; pp1[s1++] = 0U;

    struct a1260_mali_pp_frame ppf;
    memset(&ppf, 0, sizeof(ppf));
    ppf.frame[1]  = cmdBo.gpu_va + 0x0080U; /* frame RSW */
    ppf.frame[3]  = 0x02U;                  /* Early Z */
    ppf.frame[4]  = 0x00ffffffU;
    ppf.frame[6]  = 0xff442211U;            /* Clear RGBA -> BGRA 0xff112244 */
    ppf.frame[7]  = 0xff442211U;
    ppf.frame[8]  = 0xff442211U;
    ppf.frame[9]  = 0xff442211U;
    ppf.frame[10] = W - 1;
    ppf.frame[11] = H - 1;
    ppf.frame[16] = 1U;
    ppf.frame[17] = H * 2U - 1U;
    ppf.frame[18] = 0x77U;
    ppf.frame[19] = 1U;
    ppf.frame[20] = shift_w | (shift_h << 16) | (shift_min << 28);
    ppf.frame[21] = 0x0e0cU;
    ppf.frame[22] = 0x8888U;
    ppf.num_pp = 2;
    ppf.plbu_array_address[0] = cmdBo.gpu_va + 0x2000U;
    ppf.plbu_array_address[1] = cmdBo.gpu_va + 0x6000U;
    ppf.wb[0] = 0x02U;           /* Color writeback */
    ppf.wb[1] = fbBo.gpu_va;
    ppf.wb[2] = 0x03U;           /* B8G8R8A8 */
    ppf.wb[4] = 0U;              /* Linear */
    ppf.wb[5] = (W * 4U) / 8U;   /* Pitch / 8 */

    uint64_t ppOut[2] = { 0, 0 };
    uint32_t ppOutCnt = 2;
    kr = IOConnectCallMethod(conn, 4, NULL, 0, &ppf, sizeof(ppf), ppOut, &ppOutCnt, NULL, NULL);
    uint32_t clearMatch = 0;
    for (uint32_t i = 0; i < W * H; ++i)
        if (fbPx[i] == 0xff112244U) ++clearMatch;
    printf("[TEST 1] Dual-PP 480x800 Clear: kr=0x%x irq=0x%llx time=%llu us px0=0x%08x matched=%u/%u\n",
           (unsigned)kr, ppOut[0], ppOut[1], fbPx[0], clearMatch, W * H);

    /* ---- TEST 2: Real GP PLBU + Dual-PP Textured Triangle ---- */
    pack_tex_desc((uint32_t *)(cmdBo.cpu + 0x01c0), texBo.gpu_va, 64, 64, 64 * 4);
    *(uint32_t *)(cmdBo.cpu + 0x0200) = cmdBo.gpu_va + 0x01c0U; /* tex array[0] */
    pack_tex_rsw((uint32_t *)(cmdBo.cpu + 0x0100),
                 cmdBo.gpu_va + 0x0040U, kPpTexProgram[0] & 0x1fU,
                 cmdBo.gpu_va + 0x0200U, cmdBo.gpu_va + 0x0180U);

    /* Big triangle covering the middle of 480x800 screen */
    float triPos[12] = {
        240.0f,  80.0f, 0.5f, 1.0f,
         40.0f, 720.0f, 0.5f, 1.0f,
        440.0f, 720.0f, 0.5f, 1.0f,
    };
    float triUv[8] = {
        32.0f,  0.0f,
         0.0f, 64.0f,
        64.0f, 64.0f,
         0.0f,  0.0f,
    };
    memcpy(cmdBo.cpu + 0x0140, triPos, sizeof(triPos));
    memcpy(cmdBo.cpu + 0x0180, triUv, sizeof(triUv));
    cmdBo.cpu[0x0240] = 0;
    cmdBo.cpu[0x0241] = 1;
    cmdBo.cpu[0x0242] = 2;

    /* Fill GP PLB pointer array (512 blocks) */
    uint32_t *plbPtrs = (uint32_t *)(cmdBo.cpu + 0x0400);
    for (uint32_t j = 0; j < 512; ++j)
        plbPtrs[j] = plbBo.gpu_va + j * plb_blk_size;
    memset(plbBo.cpu, 0, plbBo.size);

    /* Build GP PLBU command stream */
    uint32_t *plbu = (uint32_t *)(cmdBo.cpu + 0x1000);
    uint32_t pi = 0;
    #define EMIT_PLBU(v1, v2) do { plbu[pi++] = (v1); plbu[pi++] = (v2); } while (0)
    EMIT_PLBU(0x00000200U, 0x1000010bU); /* UNKNOWN2 */
    EMIT_PLBU((shift_min << 28) | (shift_h << 16) | shift_w, 0x1000010cU); /* BLOCK_STEP */
    EMIT_PLBU(((tiled_w - 1) << 24) | ((tiled_h - 1) << 8), 0x10000109U); /* TILED_DIMENSIONS */
    EMIT_PLBU(block_w & 0xffU, 0x30000000U); /* BLOCK_STRIDE */
    EMIT_PLBU(cmdBo.gpu_va + 0x0400U, 0x28000000U | (block_w * block_h - 1) | 1U); /* ARRAY_ADDRESS */
    EMIT_PLBU(0U, 0x10000107U);            /* VIEWPORT_LEFT = 0 */
    EMIT_PLBU(fui((float)W), 0x10000108U); /* VIEWPORT_RIGHT = 480 */
    EMIT_PLBU(0U, 0x10000105U);            /* VIEWPORT_BOTTOM = 0 */
    EMIT_PLBU(fui((float)H), 0x10000106U); /* VIEWPORT_TOP = 800 */
    EMIT_PLBU(cmdBo.gpu_va + 0x0100U, 0x80000000U | ((cmdBo.gpu_va + 0x0140U) >> 4)); /* RSW + VERTEX_ARRAY */
    EMIT_PLBU(0x00000200U, 0x1000010bU);   /* UNKNOWN2 (no cull, 1-byte indices) */
    EMIT_PLBU(0x00000000U, 0x1000010aU);   /* UNKNOWN1 */
    EMIT_PLBU(cmdBo.gpu_va + 0x0240U, 0x10000101U); /* INDICES */
    EMIT_PLBU(cmdBo.gpu_va + 0x0140U, 0x10000100U); /* INDEXED_DEST */
    /* DRAW_ELEMENTS: mode=4 (TRIANGLES), start=0, count=3 */
    EMIT_PLBU((3U << 24) | 0U, 0x00200000U | (4U << 16) | 0U);
    EMIT_PLBU(0x00000000U, 0x50000000U);   /* END */
    #undef EMIT_PLBU

    struct a1260_mali_gp_frame gpf;
    memset(&gpf, 0, sizeof(gpf));
    gpf.frame[0] = 0; /* no VS needed (pre-transformed screen-space vertices) */
    gpf.frame[1] = 0;
    gpf.frame[2] = cmdBo.gpu_va + 0x1000U;
    gpf.frame[3] = cmdBo.gpu_va + 0x1000U + pi * 4U;
    gpf.frame[4] = heapBo.gpu_va;
    gpf.frame[5] = heapBo.gpu_va + heapBo.size;

    uint64_t gpOut[2] = { 0, 0 };
    uint32_t gpOutCnt = 2;
    kr = IOConnectCallMethod(conn, 3, NULL, 0, &gpf, sizeof(gpf), gpOut, &gpOutCnt, NULL, NULL);
    printf("[TEST 2a] GP PLBU Binning: kr=0x%x irq=0x%llx time=%llu us\n",
           (unsigned)kr, gpOut[0], gpOut[1]);

    /* Now build PP0+PP1 tile streams pointing at GP-generated PLB blocks! */
    s0 = 0; s1 = 0; idx = 0;
    for (uint32_t ty = 0; ty < tiled_h; ++ty) {
        for (uint32_t tx = 0; tx < tiled_w; ++tx) {
            uint32_t blk = (ty >> shift_h) * block_w + (tx >> shift_w);
            uint32_t blkVa = plbBo.gpu_va + blk * plb_blk_size;
            uint32_t *dst = (idx & 1) ? pp1 : pp0;
            uint32_t *si  = (idx & 1) ? &s1 : &s0;
            dst[(*si)++] = 0U;
            dst[(*si)++] = 0xb8000000U | tx | (ty << 8);
            dst[(*si)++] = 0xe0000002U | ((blkVa >> 3) & ~0xe0000003U);
            dst[(*si)++] = 0xb0000000U;
            ++idx;
        }
    }
    pp0[s0++] = 0U; pp0[s0++] = 0xbc000000U; pp0[s0++] = 0U; pp0[s0++] = 0U;
    pp1[s1++] = 0U; pp1[s1++] = 0xbc000000U; pp1[s1++] = 0U; pp1[s1++] = 0U;

    ppOut[0] = ppOut[1] = 0;
    ppOutCnt = 2;
    kr = IOConnectCallMethod(conn, 4, NULL, 0, &ppf, sizeof(ppf), ppOut, &ppOutCnt, NULL, NULL);

    uint32_t bgCnt = 0, triCnt = 0;
    for (uint32_t i = 0; i < W * H; ++i) {
        if (fbPx[i] == 0xff112244U) ++bgCnt;
        else ++triCnt;
    }
    printf("[TEST 2b] Dual-PP Textured Triangle: kr=0x%x irq=0x%llx time=%llu us bg=%u tri=%u (center=0x%08x corner=0x%08x)\n",
           (unsigned)kr, ppOut[0], ppOut[1], bgCnt, triCnt,
           fbPx[450 * W + 240], fbPx[10 * W + 10]);

    /* Print compact 30x20 ASCII preview of the Mali-400 rendered framebuffer! */
    printf("Mali-400 MP2 480x800 HW Framebuffer Preview (30x20):\n");
    for (uint32_t py = 0; py < 20; ++py) {
        uint32_t y = py * (H / 20) + 10;
        char line[32];
        for (uint32_t px = 0; px < 30; ++px) {
            uint32_t x = px * (W / 30) + 8;
            uint32_t p = fbPx[y * W + x];
            if (p == 0xff112244U) line[px] = '.';
            else if (((p >> 16) & 0xffU) > 0xc0U) line[px] = '#';
            else line[px] = '+';
        }
        line[30] = '\0';
        printf("  |%s|\n", line);
    }

    if (doPresent && triCnt > 1000) {
        void *surf = IOSurfaceLookup(1);
        if (surf) {
            IOSurfaceLock(surf, 0, NULL);
            void *base = IOSurfaceGetBaseAddress(surf);
            if (base)
                memcpy(base, fbPx, W * H * 4);
            IOSurfaceUnlock(surf, 0, NULL);
            CFRelease(surf);
            printf("Copied Mali-400 triangle frame onto primary display IOSurface #1!\n");
        }
    }

    mali_free_bo(conn, &texBo);
    mali_free_bo(conn, &heapBo);
    mali_free_bo(conn, &plbBo);
    mali_free_bo(conn, &fbBo);
    mali_free_bo(conn, &cmdBo);
    IOServiceClose(conn);
    return (clearMatch == W * H && triCnt > 50000) ? 0 : 10;
}
