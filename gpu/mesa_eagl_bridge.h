#ifndef A1260_MESA_EAGL_BRIDGE_H
#define A1260_MESA_EAGL_BRIDGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int   mali_mesa_init(unsigned int iokit_service);
void  mali_mesa_terminate(void);

void *mali_mesa_create_context(void *gli_ctx, void *front_disp, void *back_disp,
                               void *shared_mesa_ctx, uint8_t api);
void  mali_mesa_destroy_context(void *mesa_ctx);
void  mali_mesa_install_dispatch(void *mesa_ctx, void **disp_override);

/* Called from gldLoadTexture / gldFlushContext / gldFinishContext / gldFlushObject */
void  mali_mesa_load_texture_iosurface(void *mesa_ctx_or_null, void *gfx_tex);
void  mali_mesa_flush_context(void *mesa_ctx, int finish, const char *reason);
void  mali_mesa_flush_object(void *mesa_ctx, void *gfx_tex, uint32_t obj_type,
                             int finish, const char *reason);
void  mali_mesa_trace(const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* A1260_MESA_EAGL_BRIDGE_H */
