/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 */

#version 450
/*
 * The supersampled scene onto its resolution: an area filter in linear light
 * (DESIGN *Supersampling*).
 *
 * Each destination pixel takes the exact overlap of every source texel with
 * its footprint, so at 150% and 200% the weights sum to one over the whole
 * footprint and no source texel is skipped -- the weighted average a plain
 * bilinear fetch of a larger image would not give. The sampler decodes an
 * _SRGB image to linear on every read, as every resolve here is in linear
 * light (DESIGN *Colour*).
 *
 * The source's extent comes from the image and the destination's from the
 * push block, so the factors each axis need not be whole numbers: percent is
 * linear, and rounding a size to an integer leaves the two axes differing by
 * less than a texel of factor, which the per-axis span absorbs.
 *
 * The vertex stage is shaders/fullscreen.vert; the viewport places the
 * triangle over the whole destination image.
 */

layout(set = 0, binding = 0) uniform sampler2D u_scene;

layout(push_constant) uniform Push {
	vec4 dst; /* xy: the destination's extent in pixels */
} pc;

layout(location = 0) in  vec2 v_uv;
layout(location = 0) out vec4 out_color;

/* The largest factor fnl_set_supersample() takes is 400%, so a destination
 * pixel spans at most five source texels an axis once rounding is counted;
 * the loop stops at the real edge. */
const int MAX_TAPS = 8;

void main()
{
	const ivec2 src = textureSize(u_scene, 0);
	const ivec2 dst = ivec2(round(pc.dst.xy));
	const ivec2 dp  = clamp(ivec2(floor(v_uv * vec2(dst))), ivec2(0),
							dst - 1);

	/* The footprint in source texel units: texel i covers [i, i + 1). */
	const vec2 sc = vec2(src) / vec2(dst);
	const vec2 a  = vec2(dp) * sc;
	const vec2 b  = vec2(dp + 1) * sc;
	const ivec2 t0 = ivec2(floor(a));
	const ivec2 t1 = ivec2(ceil(b));

	vec3  sum  = vec3(0.0);
	float wsum = 0.0;
	for (int y = 0; y < MAX_TAPS; y++) {
		const int ty = t0.y + y;
		if (ty >= t1.y)
			break;
		if (ty < 0 || ty >= src.y)
			continue;
		const float wy = min(float(ty + 1), b.y) - max(float(ty), a.y);
		if (wy <= 0.0)
			continue;
		for (int x = 0; x < MAX_TAPS; x++) {
			const int tx = t0.x + x;
			if (tx >= t1.x)
				break;
			if (tx < 0 || tx >= src.x)
				continue;
			const float wx =
				min(float(tx + 1), b.x) - max(float(tx), a.x);
			if (wx <= 0.0)
				continue;
			/* The texel's centre, where the linear sampler returns the
			 * texel itself, decoded to linear on an _SRGB view. */
			const vec2 uv = (vec2(tx, ty) + 0.5) / vec2(src);
			sum += textureLod(u_scene, uv, 0.0).rgb * (wx * wy);
			wsum += wx * wy;
		}
	}
	out_color = vec4(sum / max(wsum, 1e-6), 1.0);
}
