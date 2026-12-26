/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 */

#version 450
/*
 * The scene onto the window, temporally: this frame's image resolved against
 * the frames before it (DESIGN *Antialiasing*).
 *
 * The caller offsets its projection by FnlFrame::jitter_x every frame (see
 * fenestal.h), so each frame's texel is the scene at a different point inside
 * the pixel. That texel is taken as it is -- fetched, never filtered back to
 * the pixel's centre: undoing the jitter by a bilinear read would hand every
 * frame the same picture, blurred by the read, and leave the accumulation
 * nothing to gather. Mixed over the jitter's eight offsets, the samples are
 * the pixel's area supersampled, which is the antialiased picture and no
 * softer than one. Where there is no history to mix it into it is the other
 * way round: the sample alone is one point of the pixel, another one every
 * frame, and what is shown there is the read at the centre.
 *
 * The history is the last frame this pass wrote and is mixed in at
 * pc.jitter.z. Where the scene moved, pc.texel.zw says how far and the
 * history is read where the picture used to be, by a Catmull-Rom filter:
 * a bilinear read there would blur the history once a frame, and the blur
 * would add up over every frame the history lives. With no motion the read
 * lands on texel centres and is a fetch. The history is then *clipped* toward
 * the neighbourhood this frame has at the pixel -- the 3x3 box's mean and
 * spread in YCoCg, inside its min and max -- which drops what the vector got
 * wrong rather than smearing it; a bare min/max box is the loosest bound
 * there is, and on noisy content holds nearly anything. Only the history's
 * lookup is reprojected, not the picture: this is temporal antialiasing at
 * the scene's grid, and a scene smaller than its area is stretched after it.
 *
 * Both images are the surface's format and _SRGB with it, so the hardware
 * decodes on fetch and filter and re-encodes on write: the mix is in linear
 * light, as every resolve here is (DESIGN *Colour*).
 *
 * The depth the pass compares against goes out beside the colour, into a
 * half-float image of its own (u_depth_history next frame): in the colour
 * image's alpha it would be 8 bits outside HDR, and a reverse-Z scene's
 * depths are all near nought, where 8 bits step by more than the test's
 * threshold and drop nearly every history sample. Half float steps by
 * some 1/2000 of a depth down to 6e-5, and by less than a third of the
 * threshold at the 1e-5 the test floors at.
 *
 * The vertex stage is shaders/fullscreen.vert, and the viewport places the
 * triangle over the rectangle the scene lands on.
 */

layout(set = 0, binding = 0) uniform sampler2D u_scene;
layout(set = 0, binding = 1) uniform sampler2D u_history;
layout(set = 0, binding = 2) uniform sampler2D u_depth;
layout(set = 0, binding = 3) uniform sampler2D u_depth_history;

layout(push_constant) uniform Push {
	vec4 jitter;  /* xy: this frame's offset in the scene image's pixels, for
				   * the read at the pixel's centre; z: history weight; w:
				   * the depth test's threshold, 0 for none */
	vec4 texel;   /* xy: 1 / the scene's extent, zw: the scene's motion in px */
} pc;

layout(location = 0) in  vec2 v_uv;
layout(location = 0) out vec4 out_color;
layout(location = 1) out float out_depth;

/* How far the history may sit from the neighbourhood's mean, in standard
 * deviations, before it is clipped: 1 is Salvi's figure and flickers on edges
 * that a jitter crosses, much past 1.5 lets ghosts through. */
const float CLIP_GAMMA = 1.25;

/* How far from the picture at the pixel's centre a history of something else
 * may still be, in the neighbourhood's own spread. At nought an outline that
 * stands still shivers by what the centre's read makes of each offset; at a
 * quarter one that moves trails (DESIGN has the figures). */
const float CROSSED_HOLD = 0.1;

vec3 to_ycocg(vec3 c)
{
	return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
				0.5 * c.r - 0.5 * c.b,
				-0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

vec3 from_ycocg(vec3 c)
{
	return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

/* The point on the segment from the box's centre to h where it leaves the
 * box, or h inside it. Toward the centre, not per channel: a clamp per
 * channel moves a colour off its hue, which shows as a tint on the edges of
 * moving things. A history that is not a number, or is infinite -- a float
 * target holds what an HDR scene wrote -- is the centre, tested per
 * channel since max() may drop a NaN: passed as inside, it would be kept
 * frame after frame. */
vec3 clip_box(vec3 lo, vec3 hi, vec3 h)
{
	const vec3 c = 0.5 * (hi + lo);
	if (any(isnan(h)) || any(isinf(h)))
		return c;
	const vec3 e = 0.5 * (hi - lo) + 1e-5;
	const vec3 v = h - c;
	const vec3 a = abs(v / e);
	const float m = max(a.x, max(a.y, a.z));
	return m > 1.0 ? c + v / m : h;
}

/* The history at uv by a Catmull-Rom cubic, in nine bilinear fetches: the
 * middle two weights of an axis are never negative, so their two texels are
 * one fetch placed between them (shaders/blit.frag says it at length). */
vec3 history_cubic(vec2 uv, vec2 t)
{
	const vec2 pos = uv / t - 0.5;
	const vec2 f   = fract(pos);
	const vec2 b   = pos - f;

	const vec2 f2  = f * f, f3 = f2 * f;
	const vec2 w0  = -0.5 * f3 + f2 - 0.5 * f;
	const vec2 w1  = 1.5 * f3 - 2.5 * f2 + 1.0;
	const vec2 w2  = -1.5 * f3 + 2.0 * f2 + 0.5 * f;
	const vec2 w3  = 0.5 * f3 - 0.5 * f2;

	const vec2 w12 = w1 + w2;
	const vec2 p0  = (b - 0.5) * t;
	const vec2 p3  = (b + 2.5) * t;
	const vec2 p1  = (b + 0.5 + w2 / w12) * t;

	vec3 c = w0.y * (w0.x * textureLod(u_history, vec2(p0.x, p0.y), 0.0).rgb +
					 w12.x * textureLod(u_history, vec2(p1.x, p0.y), 0.0).rgb +
					 w3.x * textureLod(u_history, vec2(p3.x, p0.y), 0.0).rgb);
	c += w12.y * (w0.x * textureLod(u_history, vec2(p0.x, p1.y), 0.0).rgb +
				  w12.x * textureLod(u_history, vec2(p1.x, p1.y), 0.0).rgb +
				  w3.x * textureLod(u_history, vec2(p3.x, p1.y), 0.0).rgb);
	c += w3.y * (w0.x * textureLod(u_history, vec2(p0.x, p3.y), 0.0).rgb +
				 w12.x * textureLod(u_history, vec2(p1.x, p3.y), 0.0).rgb +
				 w3.x * textureLod(u_history, vec2(p3.x, p3.y), 0.0).rgb);
	/* The negative lobes can overshoot below nought at a hard edge; the clip
	 * bounds it above, and light is never negative. */
	return max(c, vec3(0.0));
}

/* Whether the frame before saw something else at this pixel, by depth: its
 * own further from this frame's than the threshold, relative to it.
 * |1/h - 1/c| > k / c is |c - h| > k * h for positive c and h: the test in
 * eye depth with the two reciprocals gone.
 *
 * And further than the surface here goes in a pixel. The two samples lie up
 * to seven eighths of one apart, by the jitter, and a floor seen along it
 * changes its depth by more than the threshold in that: read as something
 * else, its last rows would never gather. A plane's depth is linear on the
 * screen, so its step to the next pixel is its slope; the smaller of the two
 * on each axis, since the larger is the outline's where there is one. */
bool crossed(ivec2 px, ivec2 size, vec2 huv, float dep)
{
	const float c = max(dep, 1e-5);
	const float h = max(textureLod(u_depth_history, huv, 0.0).r, 1e-5);
	const float d = abs(c - h) - pc.jitter.w * h;
	if (pc.jitter.w <= 0.0 || d <= 0.0)
		return false;
	const ivec2 a = max(px - 1, ivec2(0)), b = min(px + 1, size - 1);
	const vec2 lo = vec2(texelFetch(u_depth, ivec2(a.x, px.y), 0).r,
						 texelFetch(u_depth, ivec2(px.x, a.y), 0).r);
	const vec2 hi = vec2(texelFetch(u_depth, ivec2(b.x, px.y), 0).r,
						 texelFetch(u_depth, ivec2(px.x, b.y), 0).r);
	const vec2 slope = min(abs(lo - dep), abs(hi - dep));
	return d > slope.x + slope.y;
}

void main()
{
	const vec2 t = pc.texel.xy;
	/* The scene's extent from the push and not textureSize: the pixel is
	 * where v_uv says it is on the scene, whatever the image holding it. */
	const ivec2 size = ivec2(round(1.0 / t));
	const ivec2 px   = clamp(ivec2(v_uv / t), ivec2(0), size - 1);

	/* This frame's sample for the pixel, and the eight round it for the box
	 * the history is clipped into -- a statement about this frame at the
	 * pixel, not about where the history was read. */
	const vec3 now = texelFetch(u_scene, px, 0).rgb;
	const vec3 cy  = to_ycocg(now);
	vec3 lo = cy, hi = cy, m1 = cy, m2 = cy * cy;
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			if (x == 0 && y == 0)
				continue;
			const ivec2 q = clamp(px + ivec2(x, y), ivec2(0), size - 1);
			const vec3  s = to_ycocg(texelFetch(u_scene, q, 0).rgb);
			lo = min(lo, s);
			hi = max(hi, s);
			m1 += s;
			m2 += s * s;
		}
	}
	m1 /= 9.0;
	const vec3 sigma = sqrt(max(m2 / 9.0 - m1 * m1, vec3(0.0)));
	lo = max(lo, m1 - CLIP_GAMMA * sigma);
	hi = min(hi, m1 + CLIP_GAMMA * sigma);

	/* Where the picture now at v_uv was in the frame before: the scene's
	 * motion undone. Off the image, the history holds nothing of it. */
	const bool  moved = pc.texel.z != 0.0 || pc.texel.w != 0.0;
	const vec2  huv   = v_uv - pc.texel.zw * t;
	const bool  off   = any(lessThan(huv, vec2(0.0))) ||
						any(greaterThan(huv, vec2(1.0)));

	/* The depth at this pixel, which the resolve carries out for the next
	 * frame to compare with, read at the pixel the colour is. */
	const float dep = texelFetch(u_depth, px, 0).r;

	/* At weight nought the history holds nothing worth having -- a slot's
	 * image before it is first written, or the frame after a rest -- and is
	 * not read at all, rather than mixed in where a value from unwritten
	 * memory would decide the result. Nothing gathers this frame's sample
	 * then, and the picture at the pixel's centre stands for both. */
	vec3 cur = now, hist = now;
	if (pc.jitter.z > 0.0 && !off) {
		const vec3 prev = moved ? history_cubic(huv, t)
								: texelFetch(u_history, px, 0).rgb;
		vec3 h = clip_box(lo, hi, to_ycocg(prev));
		/* An outline crossed the pixel, or the jitter crossed a still
		 * outline: on one frame's word the two are the same. Mixed whole,
		 * the history of the first is a trail behind it. Dropped for the
		 * sample as it was drawn, a pixel of the second is always one
		 * side's colour, and blinks between the two while nothing moves.
		 * So the read at the centre leads, which is steady under the
		 * jitter, and the history goes no further from it than a part of
		 * the neighbourhood's spread. */
		if (crossed(px, size, huv, dep)) {
			cur = textureLod(u_scene, v_uv + pc.jitter.xy * t, 0.0).rgb;
			const vec3 c = to_ycocg(cur), r = CROSSED_HOLD * (hi - lo);
			h = clip_box(c - r, c + r, h);
		}
		hist = from_ycocg(h);
	} else {
		cur = hist = textureLod(u_scene, v_uv + pc.jitter.xy * t, 0.0).rgb;
	}

	/* Opaque: the fetch writes alpha 1 whatever it reads. */
	out_color = vec4(mix(cur, hist, pc.jitter.z), 1.0);
	out_depth = dep;
}
