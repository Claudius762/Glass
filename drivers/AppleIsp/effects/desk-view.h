/* SPDX-License-Identifier: MIT */
/*
 * Desk View: lens dewarp + top-down overhead perspective homography for the
 * Apple ultra-wide Center Stage sensor (Sony IMX958, 3040x2880 full active
 * frame).  Pure C11, no Windows calls.
 */
#ifndef AURORA_DESK_VIEW_H
#define AURORA_DESK_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct desk_view;

/* Even sizes, 32 to 4096.  NULL on bad size or allocation failure. */
struct desk_view *desk_view_create(uint32_t width, uint32_t height);
void desk_view_destroy(struct desk_view *);

/*
 * Remap one NV12 picture from full-sensor Desk View coordinates into an
 * overhead, right-side-up desk perspective.  src and dst buffers must not
 * overlap.
 */
void desk_view_run(const struct desk_view *dv,
		   const uint8_t *src_y, uint32_t src_stride_y,
		   const uint8_t *src_uv, uint32_t src_stride_uv,
		   uint8_t *dst_y, uint32_t dst_stride_y,
		   uint8_t *dst_uv, uint32_t dst_stride_uv);

/*
 * Remap one 32-bit BGRA (MFVideoFormat_RGB32) picture into the same overhead
 * desk perspective.  Signed byte strides support both top-down (>0) and
 * bottom-up (<0) scanline layouts.  src and dst buffers must not overlap.
 */
void desk_view_run_rgb32(const struct desk_view *dv,
			 const uint8_t *src_row0, ptrdiff_t src_stride,
			 uint8_t *dst_row0, ptrdiff_t dst_stride);

/*
 * Crop and bilinearly scale one 32-bit BGRA picture to a normalized window
 * [win_x, win_x + win_size] x [win_y, win_y + win_size].  src and dst must not
 * overlap.
 */
void desk_view_zoom_rgb32(struct desk_view *dv,
			  const uint8_t *src_row0, ptrdiff_t src_stride,
			  uint8_t *dst_row0, ptrdiff_t dst_stride,
			  float win_x, float win_y, float win_size);

/* Query projected source pixel for (out_x, out_y).  false if out of bounds. */
bool desk_view_sample_pos(const struct desk_view *dv, uint32_t out_x, uint32_t out_y,
			  float *in_x, float *in_y);

#ifdef __cplusplus
}
#endif
#endif
