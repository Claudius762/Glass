/* SPDX-License-Identifier: MIT */
/*
 * Desk View lens dewarp + overhead perspective homography.
 *
 * The T8142 (M5) ISP omits hardware BesProc Tile GDC and clamps asymmetric
 * BES[1] vertical crops, so AppleIsp delivers the full uncropped 3040x2880
 * IMX958 ultra-wide sensor frame scaled into the capture buffer.  This pass
 * projects a flat horizontal desk plane in front of the laptop through the
 * IMX958 aspheric ultra-wide radial model r(theta) = f * (theta + k1*theta^3)
 * into a precomputed 12.4 fixed-point bilinear lookup table for NV12 luma,
 * NV12 chroma, and RGB32 (BGRA) frames.
 *
 * Orientation matches macOS Desk View (180-degree overhead rotation):
 *   - Top of output (v = 0):    closest to the laptop base (bottom of sensor)
 *   - Bottom of output (v = H): further forward toward the user
 *   - Left of output (u = 0):   user's left (right side of raw sensor)
 *   - Right of output (u = W):  user's right (left side of raw sensor)
 * So documents and drawings placed upright in front of the user appear upright
 * and unmirrored to the viewer.
 */
#include "desk-view.h"

#include <math.h>
#include <stdlib.h>

#define DESK_VIEW_MIN_DIM  32u
#define DESK_VIEW_MAX_DIM  4096u
#define DESK_VIEW_MAX_STR  (64u * 1024u * 1024u)
#define DESK_VIEW_OOB      0xffffu

/* IMX958 active sensor geometry (3040x2880) and fitted aspheric wide lens. */
#define DESK_SENSOR_W     3040.0
#define DESK_SENSOR_H     2880.0
#define DESK_CENTER_X     1520.0
#define DESK_CENTER_Y     1440.0
#define DESK_FOCAL_PX     980.0
#define DESK_RADIAL_K1    0.24
#define DESK_RADIUS_LIMIT 1605.0

/* Overhead desk plane in units of camera height H above the desk surface. */
#define DESK_TILT_UP_DEG  15.0
#define DESK_Z_NEAR       0.90
#define DESK_Z_FAR        2.50

#define DESK_PI           3.14159265358979323846

struct desk_view {
	uint32_t width;
	uint32_t height;
	uint16_t *y_lut;  /* 2 entries per luma/RGB32 pixel: [x_q4, y_q4] */
	uint16_t *uv_lut; /* 2 entries per chroma sample: [cx_q4, cy_q4] */
	uint16_t *zoom_x; /* scratch per-column 12.4 coordinates for RGB32 zoom */
};

static bool project_to_sensor(double u_norm, double v_norm, double aspect,
			      double cos_a, double sin_a,
			      double *out_sx, double *out_sy)
{
	const double z_span = DESK_Z_FAR - DESK_Z_NEAR;
	const double x_span = z_span * aspect;
	const double xw = (0.5 - u_norm) * x_span;
	const double zw = DESK_Z_NEAR + v_norm * z_span;
	const double yw = -1.0;

	/* World vector -> camera frame (+Zc optical axis, +Xc right, +Yc down). */
	const double xc = xw;
	const double yc = -yw * cos_a + zw * sin_a;
	const double zc = zw * cos_a + yw * sin_a;

	if (zc <= 1e-6)
		return false;

	const double r_xy = hypot(xc, yc);
	const double theta = atan2(r_xy, zc);
	const double r_s = DESK_FOCAL_PX * (theta + DESK_RADIAL_K1 * theta * theta * theta);

	if (!isfinite(r_s) || r_s > DESK_RADIUS_LIMIT)
		return false;

	const double scale = r_xy > 1e-9 ? r_s / r_xy : 0.0;
	const double sx = DESK_CENTER_X + xc * scale;
	const double sy = DESK_CENTER_Y + yc * scale;

	if (sx < 0.0 || sx > DESK_SENSOR_W - 1.0 || sy < 0.0 || sy > DESK_SENSOR_H - 1.0)
		return false;

	*out_sx = sx;
	*out_sy = sy;
	return true;
}

/* Convert floating sample coordinate to 12.4 fixed-point with guaranteed
 * (q4 >> 4) + 1 < dim so 2x2 bilinear taps never read past the plane edge. */
static uint16_t encode_q4(double coord, uint32_t dim)
{
	const uint32_t max_q4 = (dim - 2u) * 16u + 15u;
	long q;

	if (!(coord > 0.0))
		return 0u;
	q = lround(coord * 16.0);
	if (q < 0)
		return 0u;
	if ((uint32_t)q > max_q4)
		return (uint16_t)max_q4;
	return (uint16_t)q;
}

static bool plane_ranges_overlap(const uint8_t *a_row0, ptrdiff_t a_stride,
				 size_t a_row_bytes, uint32_t a_rows,
				 const uint8_t *b_row0, ptrdiff_t b_stride,
				 size_t b_row_bytes, uint32_t b_rows)
{
	const uintptr_t a_base = (uintptr_t)a_row0;
	const uintptr_t b_base = (uintptr_t)b_row0;
	uintptr_t a_lo, a_hi, b_lo, b_hi;

	if (a_stride >= 0) {
		const size_t span = (size_t)(a_rows - 1u) * (size_t)a_stride;
		if (a_base > UINTPTR_MAX - span - a_row_bytes)
			return true;
		a_lo = a_base;
		a_hi = a_base + span + a_row_bytes;
	} else {
		const size_t span = (size_t)(a_rows - 1u) * (size_t)(-a_stride);
		if (a_base < span || a_base > UINTPTR_MAX - a_row_bytes)
			return true;
		a_lo = a_base - span;
		a_hi = a_base + a_row_bytes;
	}
	if (b_stride >= 0) {
		const size_t span = (size_t)(b_rows - 1u) * (size_t)b_stride;
		if (b_base > UINTPTR_MAX - span - b_row_bytes)
			return true;
		b_lo = b_base;
		b_hi = b_base + span + b_row_bytes;
	} else {
		const size_t span = (size_t)(b_rows - 1u) * (size_t)(-b_stride);
		if (b_base < span || b_base > UINTPTR_MAX - b_row_bytes)
			return true;
		b_lo = b_base - span;
		b_hi = b_base + b_row_bytes;
	}
	return a_lo < b_hi && b_lo < a_hi;
}

struct desk_view *desk_view_create(uint32_t width, uint32_t height)
{
	struct desk_view *dv;
	const uint32_t cw = width / 2u;
	const uint32_t ch = height / 2u;
	const double aspect = (double)width / (double)height;
	const double alpha = DESK_TILT_UP_DEG * (DESK_PI / 180.0);
	const double cos_a = cos(alpha);
	const double sin_a = sin(alpha);
	const double sx_to_y = (double)width / DESK_SENSOR_W;
	const double sy_to_y = (double)height / DESK_SENSOR_H;
	const double sx_to_uv = (double)cw / DESK_SENSOR_W;
	const double sy_to_uv = (double)ch / DESK_SENSOR_H;

	if (width < DESK_VIEW_MIN_DIM || height < DESK_VIEW_MIN_DIM ||
	    width > DESK_VIEW_MAX_DIM || height > DESK_VIEW_MAX_DIM ||
	    ((width | height) & 1u) != 0u)
		return NULL;

	dv = calloc(1, sizeof(*dv));
	if (!dv)
		return NULL;
	dv->width = width;
	dv->height = height;
	dv->y_lut = malloc((size_t)width * (size_t)height * 2u * sizeof(uint16_t));
	dv->uv_lut = malloc((size_t)cw * (size_t)ch * 2u * sizeof(uint16_t));
	dv->zoom_x = malloc((size_t)width * sizeof(uint16_t));
	if (!dv->y_lut || !dv->uv_lut || !dv->zoom_x) {
		desk_view_destroy(dv);
		return NULL;
	}

	for (uint32_t v = 0; v < height; v++) {
		const double v_norm = ((double)v + 0.5) / (double)height;
		uint16_t *row = dv->y_lut + (size_t)v * (size_t)width * 2u;

		for (uint32_t u = 0; u < width; u++) {
			const double u_norm = ((double)u + 0.5) / (double)width;
			double sx = 0.0, sy = 0.0;

			if (project_to_sensor(u_norm, v_norm, aspect, cos_a, sin_a, &sx, &sy)) {
				row[u * 2u] = encode_q4(sx * sx_to_y - 0.5, width);
				row[u * 2u + 1u] = encode_q4(sy * sy_to_y - 0.5, height);
			} else {
				row[u * 2u] = DESK_VIEW_OOB;
				row[u * 2u + 1u] = DESK_VIEW_OOB;
			}
		}
	}

	for (uint32_t v = 0; v < ch; v++) {
		const double v_norm = ((double)v + 0.5) / (double)ch;
		uint16_t *row = dv->uv_lut + (size_t)v * (size_t)cw * 2u;

		for (uint32_t u = 0; u < cw; u++) {
			const double u_norm = ((double)u + 0.5) / (double)cw;
			double sx = 0.0, sy = 0.0;

			if (project_to_sensor(u_norm, v_norm, aspect, cos_a, sin_a, &sx, &sy)) {
				row[u * 2u] = encode_q4(sx * sx_to_uv - 0.5, cw);
				row[u * 2u + 1u] = encode_q4(sy * sy_to_uv - 0.5, ch);
			} else {
				row[u * 2u] = DESK_VIEW_OOB;
				row[u * 2u + 1u] = DESK_VIEW_OOB;
			}
		}
	}

	return dv;
}

void desk_view_destroy(struct desk_view *dv)
{
	if (!dv)
		return;
	free(dv->y_lut);
	free(dv->uv_lut);
	free(dv->zoom_x);
	free(dv);
}

bool desk_view_sample_pos(const struct desk_view *dv, uint32_t out_x, uint32_t out_y,
			  float *in_x, float *in_y)
{
	if (!dv || out_x >= dv->width || out_y >= dv->height)
		return false;
	const size_t idx = ((size_t)out_y * (size_t)dv->width + (size_t)out_x) * 2u;
	const uint16_t xq = dv->y_lut[idx];
	const uint16_t yq = dv->y_lut[idx + 1u];

	if (xq == DESK_VIEW_OOB || yq == DESK_VIEW_OOB)
		return false;
	if (in_x)
		*in_x = (float)xq / 16.0f;
	if (in_y)
		*in_y = (float)yq / 16.0f;
	return true;
}

void desk_view_run(const struct desk_view *dv,
		   const uint8_t *src_y, uint32_t src_stride_y,
		   const uint8_t *src_uv, uint32_t src_stride_uv,
		   uint8_t *dst_y, uint32_t dst_stride_y,
		   uint8_t *dst_uv, uint32_t dst_stride_uv)
{
	if (!dv || !src_y || !src_uv || !dst_y || !dst_uv)
		return;
	const uint32_t w = dv->width;
	const uint32_t h = dv->height;
	const uint32_t cw = w / 2u;
	const uint32_t ch = h / 2u;

	if (src_stride_y < w || src_stride_uv < w || dst_stride_y < w || dst_stride_uv < w ||
	    src_stride_y > DESK_VIEW_MAX_STR || src_stride_uv > DESK_VIEW_MAX_STR ||
	    dst_stride_y > DESK_VIEW_MAX_STR || dst_stride_uv > DESK_VIEW_MAX_STR)
		return;
	if (plane_ranges_overlap(src_y, (ptrdiff_t)src_stride_y, w, h,
				 dst_y, (ptrdiff_t)dst_stride_y, w, h) ||
	    plane_ranges_overlap(src_uv, (ptrdiff_t)src_stride_uv, w, ch,
				 dst_uv, (ptrdiff_t)dst_stride_uv, w, ch) ||
	    plane_ranges_overlap(src_uv, (ptrdiff_t)src_stride_uv, w, ch,
				 dst_y, (ptrdiff_t)dst_stride_y, w, h) ||
	    plane_ranges_overlap(dst_y, (ptrdiff_t)dst_stride_y, w, h,
				 dst_uv, (ptrdiff_t)dst_stride_uv, w, ch))
		return;

	for (uint32_t v = 0; v < h; v++) {
		const uint16_t *lut = dv->y_lut + (size_t)v * (size_t)w * 2u;
		uint8_t *out = dst_y + (size_t)v * (size_t)dst_stride_y;

		for (uint32_t u = 0; u < w; u++) {
			const uint16_t xq = lut[u * 2u];
			const uint16_t yq = lut[u * 2u + 1u];

			if (xq == DESK_VIEW_OOB) {
				out[u] = 16u; /* Rec.709 limited-range black */
				continue;
			}
			const uint32_t x0 = (uint32_t)(xq >> 4);
			const uint32_t y0 = (uint32_t)(yq >> 4);
			const uint32_t fx = (uint32_t)(xq & 15u);
			const uint32_t fy = (uint32_t)(yq & 15u);
			const uint32_t ix = 16u - fx;
			const uint32_t iy = 16u - fy;
			const uint8_t *r0 = src_y + (size_t)y0 * (size_t)src_stride_y + x0;
			const uint8_t *r1 = r0 + (size_t)src_stride_y;
			const uint32_t sum = (uint32_t)r0[0] * (ix * iy) +
					     (uint32_t)r0[1] * (fx * iy) +
					     (uint32_t)r1[0] * (ix * fy) +
					     (uint32_t)r1[1] * (fx * fy);

			out[u] = (uint8_t)((sum + 128u) >> 8);
		}
	}

	for (uint32_t v = 0; v < ch; v++) {
		const uint16_t *lut = dv->uv_lut + (size_t)v * (size_t)cw * 2u;
		uint8_t *out = dst_uv + (size_t)v * (size_t)dst_stride_uv;

		for (uint32_t u = 0; u < cw; u++) {
			const uint16_t xq = lut[u * 2u];
			const uint16_t yq = lut[u * 2u + 1u];

			if (xq == DESK_VIEW_OOB) {
				out[u * 2u] = 128u;
				out[u * 2u + 1u] = 128u;
				continue;
			}
			const uint32_t x0 = (uint32_t)(xq >> 4);
			const uint32_t y0 = (uint32_t)(yq >> 4);
			const uint32_t fx = (uint32_t)(xq & 15u);
			const uint32_t fy = (uint32_t)(yq & 15u);
			const uint32_t w00 = (16u - fx) * (16u - fy);
			const uint32_t w10 = fx * (16u - fy);
			const uint32_t w01 = (16u - fx) * fy;
			const uint32_t w11 = fx * fy;
			const uint8_t *r0 = src_uv + (size_t)y0 * (size_t)src_stride_uv + (size_t)x0 * 2u;
			const uint8_t *r1 = r0 + (size_t)src_stride_uv;
			const uint32_t su = (uint32_t)r0[0] * w00 + (uint32_t)r0[2] * w10 +
					    (uint32_t)r1[0] * w01 + (uint32_t)r1[2] * w11;
			const uint32_t sv = (uint32_t)r0[1] * w00 + (uint32_t)r0[3] * w10 +
					    (uint32_t)r1[1] * w01 + (uint32_t)r1[3] * w11;

			out[u * 2u] = (uint8_t)((su + 128u) >> 8);
			out[u * 2u + 1u] = (uint8_t)((sv + 128u) >> 8);
		}
	}
}

static bool valid_rgb32_stride(ptrdiff_t stride, size_t row_bytes)
{
	const ptrdiff_t max_stride = (ptrdiff_t)DESK_VIEW_MAX_STR;
	return (stride >= (ptrdiff_t)row_bytes && stride <= max_stride) ||
	       (stride <= -(ptrdiff_t)row_bytes && stride >= -max_stride);
}

void desk_view_run_rgb32(const struct desk_view *dv,
			 const uint8_t *src_row0, ptrdiff_t src_stride,
			 uint8_t *dst_row0, ptrdiff_t dst_stride)
{
	if (!dv || !src_row0 || !dst_row0)
		return;
	const uint32_t w = dv->width;
	const uint32_t h = dv->height;
	const size_t row_bytes = (size_t)w * 4u;

	if (!valid_rgb32_stride(src_stride, row_bytes) ||
	    !valid_rgb32_stride(dst_stride, row_bytes))
		return;
	if (plane_ranges_overlap(src_row0, src_stride, row_bytes, h,
				 dst_row0, dst_stride, row_bytes, h))
		return;

	for (uint32_t v = 0; v < h; v++) {
		const uint16_t *lut = dv->y_lut + (size_t)v * (size_t)w * 2u;
		uint8_t *out = dst_row0 + (ptrdiff_t)v * dst_stride;

		for (uint32_t u = 0; u < w; u++) {
			const uint16_t xq = lut[u * 2u];
			const uint16_t yq = lut[u * 2u + 1u];
			uint8_t *px = out + (size_t)u * 4u;

			if (xq == DESK_VIEW_OOB) {
				px[0] = 0u;
				px[1] = 0u;
				px[2] = 0u;
				px[3] = 0xffu;
				continue;
			}
			const uint32_t x0 = (uint32_t)(xq >> 4);
			const uint32_t y0 = (uint32_t)(yq >> 4);
			const uint32_t fx = (uint32_t)(xq & 15u);
			const uint32_t fy = (uint32_t)(yq & 15u);
			const uint32_t w00 = (16u - fx) * (16u - fy);
			const uint32_t w10 = fx * (16u - fy);
			const uint32_t w01 = (16u - fx) * fy;
			const uint32_t w11 = fx * fy;
			const uint8_t *r0 = src_row0 + (ptrdiff_t)y0 * src_stride + (ptrdiff_t)x0 * 4;
			const uint8_t *r1 = r0 + src_stride;

			px[0] = (uint8_t)(((uint32_t)r0[0] * w00 + (uint32_t)r0[4] * w10 +
					   (uint32_t)r1[0] * w01 + (uint32_t)r1[4] * w11 + 128u) >> 8);
			px[1] = (uint8_t)(((uint32_t)r0[1] * w00 + (uint32_t)r0[5] * w10 +
					   (uint32_t)r1[1] * w01 + (uint32_t)r1[5] * w11 + 128u) >> 8);
			px[2] = (uint8_t)(((uint32_t)r0[2] * w00 + (uint32_t)r0[6] * w10 +
					   (uint32_t)r1[2] * w01 + (uint32_t)r1[6] * w11 + 128u) >> 8);
			px[3] = 0xffu;
		}
	}
}

static float clampf_dv(float v, float lo, float hi)
{
	return !(v > lo) ? lo : v > hi ? hi : v;
}

void desk_view_zoom_rgb32(struct desk_view *dv,
			  const uint8_t *src_row0, ptrdiff_t src_stride,
			  uint8_t *dst_row0, ptrdiff_t dst_stride,
			  float win_x, float win_y, float win_size)
{
	if (!dv || !src_row0 || !dst_row0)
		return;
	const uint32_t w = dv->width;
	const uint32_t h = dv->height;
	const size_t row_bytes = (size_t)w * 4u;

	if (!valid_rgb32_stride(src_stride, row_bytes) ||
	    !valid_rgb32_stride(dst_stride, row_bytes))
		return;
	if (plane_ranges_overlap(src_row0, src_stride, row_bytes, h,
				 dst_row0, dst_stride, row_bytes, h))
		return;

	const float sz = clampf_dv(win_size, 1.0f / 3.0f, 1.0f);
	const double ox = (double)clampf_dv(win_x, 0.0f, 1.0f - sz) * (double)w;
	const double oy = (double)clampf_dv(win_y, 0.0f, 1.0f - sz) * (double)h;
	const double scale = (double)sz;

	for (uint32_t u = 0; u < w; u++)
		dv->zoom_x[u] = encode_q4(ox + ((double)u + 0.5) * scale - 0.5, w);

	for (uint32_t v = 0; v < h; v++) {
		const uint16_t yq = encode_q4(oy + ((double)v + 0.5) * scale - 0.5, h);
		const uint32_t y0 = (uint32_t)(yq >> 4);
		const uint32_t fy = (uint32_t)(yq & 15u);
		const uint32_t iy = 16u - fy;
		const uint8_t *sr0 = src_row0 + (ptrdiff_t)y0 * src_stride;
		const uint8_t *sr1 = sr0 + src_stride;
		uint8_t *out = dst_row0 + (ptrdiff_t)v * dst_stride;

		for (uint32_t u = 0; u < w; u++) {
			const uint16_t xq = dv->zoom_x[u];
			const uint32_t x0 = (uint32_t)(xq >> 4);
			const uint32_t fx = (uint32_t)(xq & 15u);
			const uint32_t w00 = (16u - fx) * iy;
			const uint32_t w10 = fx * iy;
			const uint32_t w01 = (16u - fx) * fy;
			const uint32_t w11 = fx * fy;
			const uint8_t *p0 = sr0 + (size_t)x0 * 4u;
			const uint8_t *p1 = sr1 + (size_t)x0 * 4u;
			uint8_t *px = out + (size_t)u * 4u;

			px[0] = (uint8_t)(((uint32_t)p0[0] * w00 + (uint32_t)p0[4] * w10 +
					   (uint32_t)p1[0] * w01 + (uint32_t)p1[4] * w11 + 128u) >> 8);
			px[1] = (uint8_t)(((uint32_t)p0[1] * w00 + (uint32_t)p0[5] * w10 +
					   (uint32_t)p1[1] * w01 + (uint32_t)p1[5] * w11 + 128u) >> 8);
			px[2] = (uint8_t)(((uint32_t)p0[2] * w00 + (uint32_t)p0[6] * w10 +
					   (uint32_t)p1[2] * w01 + (uint32_t)p1[6] * w11 + 128u) >> 8);
			px[3] = 0xffu;
		}
	}
}
