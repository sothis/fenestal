/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 */

#version 450
/*
 * The pixel scene (fenestal.h *the pixel scene*): the program's picture,
 * placed in the scene's rectangle, filtered, black around it. Drawn by the
 * covering triangle of shaders/fullscreen.vert over the scene's viewport,
 * whose uv is the scene's own position, so a scene pixel is
 * floor(uv * scene_px) whatever the viewport's offset in the target.
 *
 * The picture comes from a buffer and not an image: a byte a pixel through
 * the palette, or four sRGB bytes, which no sampler decodes, and either way
 * a region of a slot's buffer the CPU writes with one copy. The palette is
 * linear light; for RGBA8 it is the sRGB decode of each byte value, in x.
 *
 * SHARP is each scene pixel the area-weighted mean, in linear light, of the
 * picture's pixels it covers -- exactly the nearest at a whole scale -- over
 * at most MAX_SPAN of them a side. core/pixels.c makes the same picture on
 * the CPU for a target filled by a copy, and its arithmetic is this file's:
 * change one, change both.
 *
 * Binding 1, not 0: Metal's push constants take buffer 0, and the MSL
 * translation gives this buffer its binding's number (CMakeLists.txt,
 * FNL_MSL_FLAGS). The push block is core/pixels.h's PixPush.
 */

#define MAX_SPAN 16
#define FILTER_SHARP   0u
#define FILTER_NEAREST 1u
#define FILTER_LINEAR  2u

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(std430, set = 0, binding = 1) readonly buffer Picture {
	vec4 palette[256];
	uint data[];
} pic;

layout(push_constant) uniform Push {
	vec2 scene_px;   /* the scene's size in pixels */
	vec2 pic_origin; /* the picture's top left, in scene pixels */
	vec2 pic_size;   /* its size, in scene pixels */
	vec2 src_size;   /* its own size, in its pixels */
	float sdr_scale; /* the target's SDR white */
	uint encode;     /* 1: the target stores values as given */
	uint format;     /* 0 INDEXED8, 1 RGBA8 */
	uint filter_mode;
} pc;

vec3 texel(ivec2 p)
{
	ivec2 s = clamp(p, ivec2(0), ivec2(pc.src_size) - 1);
	uint i = uint(s.y) * uint(pc.src_size.x) + uint(s.x);
	if (pc.format == 0u) {
		uint index = (pic.data[i >> 2u] >> ((i & 3u) * 8u)) & 0xffu;
		return pic.palette[index].rgb;
	}
	uint v = pic.data[i];
	return vec3(pic.palette[v & 0xffu].x, pic.palette[(v >> 8u) & 0xffu].x,
				pic.palette[(v >> 16u) & 0xffu].x);
}

vec3 srgb_encode(vec3 c)
{
	vec3 lo = c * 12.92;
	vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
	return mix(hi, lo, lessThanEqual(c, vec3(0.0031308)));
}

void main()
{
	vec2 rel = floor(v_uv * pc.scene_px) - pc.pic_origin;
	vec3 sum = vec3(0.0);
	if (all(greaterThanEqual(rel, vec2(0.0))) &&
		all(lessThan(rel, pc.pic_size))) {
		vec2 scale = pc.src_size / pc.pic_size;
		if (pc.filter_mode == FILTER_NEAREST) {
			sum = texel(ivec2((rel + 0.5) * scale));
		} else if (pc.filter_mode == FILTER_LINEAR) {
			vec2 q = (rel + 0.5) * scale - 0.5;
			vec2 f = fract(q);
			ivec2 i = ivec2(floor(q));
			/* At an edge the tap outside is the edge's own, as clamped. */
			vec3 top = mix(texel(i), texel(i + ivec2(1, 0)), f.x);
			vec3 bot = mix(texel(i + ivec2(0, 1)), texel(i + ivec2(1, 1)), f.x);
			sum = mix(top, bot, f.y);
		} else {
			vec2 a = rel * scale;
			vec2 b = a + scale;
			ivec2 first = ivec2(floor(a));
			ivec2 last = min(ivec2(ceil(b)) - 1, first + (MAX_SPAN - 1));
			last = min(last, ivec2(pc.src_size) - 1);
			/* Over the overlaps' sum rather than the area: the same where
			 * every texel is taken, and still a mean where MAX_SPAN cut the
			 * span short. */
			float total = 0.0;
			for (int y = first.y; y <= last.y; y++) {
				float wy = min(b.y, float(y + 1)) - max(a.y, float(y));
				for (int x = first.x; x <= last.x; x++) {
					float wx = min(b.x, float(x + 1)) - max(a.x, float(x));
					sum += texel(ivec2(x, y)) * (wx * wy);
					total += wx * wy;
				}
			}
			sum /= max(total, 1e-20);
		}
	}
	vec3 c = pc.encode != 0u ? srgb_encode(clamp(sum, 0.0, 1.0))
							 : sum * pc.sdr_scale;
	o_color = vec4(c, 1.0);
}
