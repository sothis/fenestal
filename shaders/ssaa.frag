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
 * Two neighbours an axis are one fetch between their centres, placed at the
 * ratio of their weights: the sampler's blend is then their weighted mean,
 * to its eight-bit fraction, for one fetch where there were four.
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

/* How much of texel `t` lies in [lo, hi) on one axis. */
float overlap(int t, float lo, float hi)
{
	return max(min(float(t + 1), hi) - max(float(t), lo), 0.0);
}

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

	/* A pair's second texel may be past the footprint, or past the image:
	 * its weight is then nought, and the fetch the first one's centre. */
	vec3  sum  = vec3(0.0);
	float wsum = 0.0;
	for (int y = 0; y < MAX_TAPS; y += 2) {
		const int ty = t0.y + y;
		if (ty >= t1.y)
			break;
		const float y1 = overlap(ty + 1, a.y, b.y);
		const float wy = overlap(ty, a.y, b.y) + y1;
		if (wy <= 0.0)
			continue;
		const float v = (float(ty) + 0.5 + y1 / wy) / float(src.y);
		for (int x = 0; x < MAX_TAPS; x += 2) {
			const int tx = t0.x + x;
			if (tx >= t1.x)
				break;
			const float x1 = overlap(tx + 1, a.x, b.x);
			const float wx = overlap(tx, a.x, b.x) + x1;
			if (wx <= 0.0)
				continue;
			const float u = (float(tx) + 0.5 + x1 / wx) / float(src.x);
			sum += textureLod(u_scene, vec2(u, v), 0.0).rgb * (wx * wy);
			wsum += wx * wy;
		}
	}
	out_color = vec4(sum / max(wsum, 1e-6), 1.0);
}
