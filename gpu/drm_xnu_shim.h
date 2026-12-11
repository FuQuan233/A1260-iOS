#ifndef A1260_DRM_XNU_SHIM_H
#define A1260_DRM_XNU_SHIM_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Open (or return cached) virtual DRM fd backed by MT6580MaliAccelerator IOUserClient.
 * If svc != 0, opens that IOService directly; otherwise matches "MT6580MaliAccelerator".
 * Returns virtual fd (>= 0x1000) on success, or -1 on failure. */
int xnu_drm_open(unsigned int svc);
void xnu_drm_close(int fd);

/* Map / unmap a Mali BO handle into userspace via IOConnectMapMemory */
void *xnu_drm_bo_map(int fd, uint32_t handle, uint32_t size);
void  xnu_drm_bo_unmap(int fd, uint32_t handle, void *ptr, uint32_t size);

/* Zero-copy IOSurface helpers via MT6580MaliUserClient selectors 6 & 7 */
int xnu_drm_map_iosurface(int fd, uint32_t surface_id,
                          uint32_t *out_handle, uint32_t *out_gpu_va,
                          uint32_t *out_w, uint32_t *out_h,
                          uint32_t *out_row_bytes, uint32_t *out_size);
int xnu_drm_present_iosurface(int fd, uint32_t surface_id);

/* Query cached hardware info */
void xnu_drm_get_hw_info(int fd, uint32_t *num_pp, uint32_t *gp_ver, uint32_t *pp_ver);

#ifdef __cplusplus
}
#endif

#endif /* A1260_DRM_XNU_SHIM_H */
