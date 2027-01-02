/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What a bare machine's display is scanning out, as a PPM on stdout, run
 * there as root by the stress round -- never on this desktop. With no
 * compositor there is nobody else to ask for a picture, so this asks the
 * kernel: the CRTC driving the connector `--output` names
 * (eDP-1, HDMI-A-1: the kernel's names, as the KMS backend logs them), or
 * else the first active CRTC with a framebuffer on it, on whichever card has
 * one, that framebuffer mapped and read out of its layout (linear, or
 * Intel's X or Y tiling, which the display path's own images have), and the
 * cursor plane on that CRTC blended over it where the plane is. Root because
 * DRM_IOCTL_MODE_GETFB hands another client's buffer to CAP_SYS_ADMIN alone.
 *
 * The ioctls by hand, with the structs as <drm/drm_mode.h> lays them: the
 * machine has no libdrm, and this is built for it and staged. A framebuffer
 * the CPU may not map -- amdgpu's in VRAM, RADV's scanout images -- is
 * exported and imported into Mesa's EGL, opened by dlopen, and read back by
 * the GPU.
 */
#include <errno.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <glob.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* <drm/drm_mode.h>, the fields this reads and no more. */
struct modeinfo {
	uint32_t clock;
	uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
	uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
	uint32_t vrefresh, flags, type;
	char     name[32];
};

struct card_res {
	uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
	uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
	uint32_t min_width, max_width, min_height, max_height;
};

struct get_connector {
	uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
	uint32_t count_modes, count_props, count_encoders;
	uint32_t encoder_id, connector_id, connector_type, connector_type_id;
	uint32_t connection, mm_width, mm_height, subpixel, pad;
};

struct get_encoder {
	uint32_t encoder_id, encoder_type, crtc_id, possible_crtcs,
		possible_clones;
};

struct get_crtc {
	uint64_t         set_connectors_ptr;
	uint32_t         count_connectors, crtc_id;
	uint32_t         fb_id, x, y, gamma_size, mode_valid;
	struct modeinfo mode;
};

struct fb_cmd {
	uint32_t fb_id, width, height, pitch, bpp, depth, handle;
};

struct fb_cmd2 {
	uint32_t fb_id, width, height, pixel_format, flags;
	uint32_t handles[4], pitches[4], offsets[4];
	uint64_t modifier[4];
};

struct map_dumb {
	uint32_t handle, pad;
	uint64_t offset;
};

struct gem_close {
	uint32_t handle, pad;
};

struct set_client_cap {
	uint64_t capability, value;
};

struct plane_res {
	uint64_t plane_id_ptr;
	uint32_t count_planes;
};

struct get_plane {
	uint32_t plane_id, crtc_id, fb_id, possible_crtcs, gamma_size,
		count_format_types;
	uint64_t format_type_ptr;
};

struct obj_props {
	uint64_t props_ptr, prop_values_ptr;
	uint32_t count_props, obj_id, obj_type;
};

struct get_property {
	uint64_t values_ptr, enum_blob_ptr;
	uint32_t prop_id, flags;
	char     name[32];
	uint32_t count_values, count_enum_blobs;
};

_Static_assert(sizeof(struct modeinfo) == 68, "modeinfo");
_Static_assert(sizeof(struct card_res) == 64, "card_res");
_Static_assert(sizeof(struct get_connector) == 80, "connector");
_Static_assert(sizeof(struct get_encoder) == 20, "encoder");
_Static_assert(sizeof(struct get_crtc) == 104, "crtc");
_Static_assert(sizeof(struct fb_cmd) == 28, "fb_cmd");
_Static_assert(sizeof(struct fb_cmd2) == 104, "fb_cmd2");
_Static_assert(sizeof(struct map_dumb) == 16, "map_dumb");
_Static_assert(sizeof(struct set_client_cap) == 16, "set_client_cap");
_Static_assert(sizeof(struct plane_res) == 16, "plane_res");
_Static_assert(sizeof(struct get_plane) == 32, "get_plane");
_Static_assert(sizeof(struct obj_props) == 32, "obj_props");
_Static_assert(sizeof(struct get_property) == 64, "get_property");

#define DRM_IOCTL_MODE_GETRESOURCES _IOWR('d', 0xA0, struct card_res)
#define DRM_IOCTL_MODE_GETCRTC _IOWR('d', 0xA1, struct get_crtc)
#define DRM_IOCTL_MODE_GETENCODER _IOWR('d', 0xA6, struct get_encoder)
#define DRM_IOCTL_MODE_GETCONNECTOR _IOWR('d', 0xA7, struct get_connector)
#define DRM_IOCTL_MODE_GETFB _IOWR('d', 0xAD, struct fb_cmd)
#define DRM_IOCTL_MODE_GETFB2 _IOWR('d', 0xCE, struct fb_cmd2)
#define DRM_IOCTL_MODE_MAP_DUMB _IOWR('d', 0xB3, struct map_dumb)
#define DRM_IOCTL_GEM_CLOSE _IOW('d', 0x09, struct gem_close)
#define DRM_IOCTL_SET_CLIENT_CAP _IOW('d', 0x0D, struct set_client_cap)
#define DRM_IOCTL_MODE_GETPLANERESOURCES _IOWR('d', 0xB5, struct plane_res)
#define DRM_IOCTL_MODE_GETPLANE _IOWR('d', 0xB6, struct get_plane)
#define DRM_IOCTL_MODE_OBJ_GETPROPERTIES _IOWR('d', 0xB9, struct obj_props)
#define DRM_IOCTL_MODE_GETPROPERTY _IOWR('d', 0xAA, struct get_property)

/* DRM_MODE_FB_MODIFIERS, in a framebuffer's flags. */
#define FB_MODIFIERS 2
/* I915_FORMAT_MOD_X_TILED and Y_TILED: what anv gives its scanout images. */
#define MOD_LINEAR 0ULL
#define MOD_INTEL_X ((1ULL << 56) | 1)
#define MOD_INTEL_Y ((1ULL << 56) | 2)
/* DRM_FORMAT_RGB565, 'RG16': the 16-bit framebuffer a console such as the
 * Pi's vc4 leaves up once the program that set a mode has gone. */
#define FORMAT_RGB565 0x36314752u
/* 'XR24', 'AR24' and 'XR30', the last the KMS backend's own for PQ. */
#define FORMAT_XRGB8888 0x34325258u
#define FORMAT_ARGB8888 0x34325241u
#define FORMAT_XRGB2101010 0x30335258u
/* DRM_CLIENT_CAP_ATOMIC and the plane and CRTC object types. */
#define CAP_ATOMIC 3
#define OBJECT_CRTC 0xCCCCCCCCu
#define OBJECT_PLANE 0xEEEEEEEEu
#define PLANE_TYPE_CURSOR 2
#define MAX_CRTCS 16
#define MAX_CONNECTORS 32
#define MAX_PLANES 64
#define MAX_PROPS 64

static const char *const CONNECTOR_TYPES[] = {
	"Unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "Composite", "SVIDEO",
	"LVDS",    "Component", "DIN", "DP", "HDMI-A", "HDMI-B", "TV", "eDP",
	"Virtual", "DSI", "DPI", "Writeback", "SPI", "USB",
};

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do
		r = ioctl(fd, req, arg);
	while (r < 0 && errno == EINTR);
	return r;
}

static int crtcs(int fd, uint32_t *out, int max)
{
	uint32_t     ids[MAX_CRTCS];
	struct card_res res = { 0 };
	memset(ids, 0, sizeof ids);
	res.crtc_id_ptr = (uint64_t)(uintptr_t)ids;
	res.count_crtcs = MAX_CRTCS;
	res.min_width   = 1; /* not read; kept in the struct's shape */
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0)
		return -1;
	int n = (int)res.count_crtcs;
	if (n > max)
		n = max;
	if (n > MAX_CRTCS)
		n = MAX_CRTCS;
	memcpy(out, ids, (size_t)n * sizeof out[0]);
	return n;
}

static int connectors(int fd, uint32_t *out, int max)
{
	uint32_t     ids[MAX_CONNECTORS];
	struct card_res res = { 0 };
	memset(ids, 0, sizeof ids);
	res.connector_id_ptr = (uint64_t)(uintptr_t)ids;
	res.count_connectors = MAX_CONNECTORS;
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0)
		return -1;
	int n = (int)res.count_connectors;
	if (n > max)
		n = max;
	if (n > MAX_CONNECTORS)
		n = MAX_CONNECTORS;
	memcpy(out, ids, (size_t)n * sizeof out[0]);
	return n;
}

/* A render-only node -- the Pi's v3d, beside the vc4 that drives its HDMI --
 * refuses GETRESOURCES with EOPNOTSUPP, and is passed over. */
static bool modesetting(int fd)
{
	uint32_t out[MAX_CRTCS];
	if (crtcs(fd, out, MAX_CRTCS) >= 0)
		return true;
	return errno != EOPNOTSUPP;
}

/* The CRTC driving the connector of that name on this card: 0 when the card
 * has it and nothing drives it, -1 when the card has no connector of that
 * name. Asked for one mode, into a scratch buffer: with no modes the kernel
 * probes the connector, which can send the program under test a hotplug. */
static int connector_crtc(int fd, const char *name)
{
	uint32_t ids[MAX_CONNECTORS];
	const int n = connectors(fd, ids, MAX_CONNECTORS);
	for (int i = 0; i < n; i++) {
		struct modeinfo scratch;
		memset(&scratch, 0, sizeof scratch);
		struct get_connector c = { 0 };
		c.modes_ptr    = (uint64_t)(uintptr_t)&scratch;
		c.count_modes  = 1;
		c.connector_id = ids[i];
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
			continue;
		char got[48];
		if (c.connector_type < sizeof CONNECTOR_TYPES / sizeof *CONNECTOR_TYPES)
			snprintf(got, sizeof got, "%s-%u",
					 CONNECTOR_TYPES[c.connector_type],
					 c.connector_type_id);
		else
			snprintf(got, sizeof got, "Unknown-%u", c.connector_type_id);
		if (strcmp(got, name) != 0)
			continue;
		if (!c.encoder_id)
			return 0;
		struct get_encoder e = { 0 };
		e.encoder_id         = c.encoder_id;
		if (xioctl(fd, DRM_IOCTL_MODE_GETENCODER, &e) < 0)
			return 0;
		return (int)e.crtc_id;
	}
	return -1;
}

/* (width, height, pitch, handle, offset) of plane 0. GETFB2 first: the old
 * GETFB refuses a framebuffer made with modifiers and planes. */
typedef struct {
	uint32_t w, h, pitch, handle, start;
	uint32_t format;
	uint64_t modifier;
	bool     has2;
} FbInfo;

static bool fb_info(int fd, uint32_t fb_id, FbInfo *fb)
{
	memset(fb, 0, sizeof *fb);
	struct fb_cmd2 c2 = { 0 };
	c2.fb_id          = fb_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETFB2, &c2) == 0) {
		fb->w        = c2.width;
		fb->h        = c2.height;
		fb->handle   = c2.handles[0];
		fb->pitch    = c2.pitches[0];
		fb->start    = c2.offsets[0];
		fb->format   = c2.pixel_format;
		fb->modifier = (c2.flags & FB_MODIFIERS) ? c2.modifier[0]
												 : MOD_LINEAR;
		fb->has2     = true;
		return true;
	}
	struct fb_cmd c = { 0 };
	c.fb_id         = fb_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETFB, &c) < 0)
		return false;
	fb->w      = c.width;
	fb->h      = c.height;
	fb->pitch  = c.pitch;
	fb->handle = c.handle;
	return true;
}

static int pixel_bytes(int fd, uint32_t fb_id)
{
	FbInfo fb;
	if (!fb_info(fd, fb_id, &fb))
		return 4;
	if (fb.has2)
		return fb.format == FORMAT_RGB565 ? 2 : 4;
	/* GETFB's bpp, by the old call. */
	struct fb_cmd c = { 0 };
	c.fb_id         = fb_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETFB, &c) < 0)
		return 4;
	return (int)(c.bpp / 8 ? c.bpp / 8 : 1);
}

static int props_of(int fd, uint32_t obj, uint32_t kind, char names[][32],
					int64_t vals[], int max)
{
	uint32_t       ids[MAX_PROPS];
	uint64_t       values[MAX_PROPS];
	struct obj_props p = { 0 };
	memset(ids, 0, sizeof ids);
	memset(values, 0, sizeof values);
	p.props_ptr       = (uint64_t)(uintptr_t)ids;
	p.prop_values_ptr = (uint64_t)(uintptr_t)values;
	p.count_props     = MAX_PROPS;
	p.obj_id          = obj;
	p.obj_type        = kind;
	if (xioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &p) < 0)
		return -1;
	int n = (int)p.count_props;
	if (n > max)
		n = max;
	if (n > MAX_PROPS)
		n = MAX_PROPS;
	for (int i = 0; i < n; i++) {
		struct get_property g = { 0 };
		g.prop_id             = ids[i];
		if (xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &g) < 0) {
			names[i][0] = '\0';
			vals[i]     = 0;
			continue;
		}
		snprintf(names[i], 32, "%s", g.name);
		vals[i] = (int64_t)values[i];
	}
	return n;
}

/* The CRTC's atomic ACTIVE, which DPMS off clears and the legacy GETCRTC
 * does not show; true where the kernel will not say. */
static bool crtc_active(int fd, uint32_t crtc)
{
	struct set_client_cap cap = { CAP_ATOMIC, 1 };
	if (xioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap) < 0)
		return true;
	char    names[MAX_PROPS][32];
	int64_t vals[MAX_PROPS];
	const int n = props_of(fd, crtc, OBJECT_CRTC, names, vals, MAX_PROPS);
	if (n < 0)
		return true;
	for (int i = 0; i < n; i++)
		if (!strcmp(names[i], "ACTIVE"))
			return vals[i] != 0;
	return true;
}

/* A framebuffer's pixels mapped: malloc'd, its whole tile rows, so the last
 * tile row runs past the height and is mapped with it; NULL where the CPU
 * may not map it, which is the GPU read-back's. `*of`, where asked for, is
 * the geometry the copy was made by: the program may put another buffer
 * under the same id by a second look. */
static unsigned char *mapped(int fd, uint32_t fb_id, int tile_rows,
							 size_t *len, FbInfo *of)
{
	FbInfo fb;
	if (!fb_info(fd, fb_id, &fb) || !fb.handle) {
		return NULL;
	}
	if (of)
		*of = fb;
	if (fb.start)
		return NULL;
	struct map_dumb md = { .handle = fb.handle };
	const int      r   = xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md);
	struct gem_close gc = { .handle = fb.handle };
	if (r < 0) {
		return NULL;
	}
	const unsigned tall =
		(fb.h + (unsigned)tile_rows - 1) / (unsigned)tile_rows *
		(unsigned)tile_rows;
	const size_t bytes = (size_t)fb.pitch * (size_t)tall;
	void        *m = mmap(NULL, bytes, PROT_READ, MAP_SHARED, fd,
						  (off_t)md.offset);
	/* Closed after the mapping and not before: i915's fake offset is the
	 * object's, and the mmap of it is what the handle is kept for. */
	xioctl(fd, DRM_IOCTL_GEM_CLOSE, &gc);
	if (m == MAP_FAILED) {
		return NULL;
	}
	/* Copied out whole before it is decoded: decoding out of the mapping
	 * takes seconds, through which the program draws into this image again
	 * each time the swapchain comes round to it, and the picture would be
	 * rows of frames a cycle apart. */
	unsigned char *copy = malloc(bytes);
	if (copy)
		memcpy(copy, m, bytes);
	munmap(m, bytes);
	if (!copy)
		return NULL;
	*len = bytes;
	return copy;
}

/* ---- a framebuffer the CPU may not map, read back by the GPU ------------- */

/* The planes' descriptors are exported and imported into Mesa's EGL as they
 * are -- modifier and every plane -- drawn into an 8-bit framebuffer of its
 * own and read with glReadPixels: i915's display path and amdgpu's VRAM
 * images are no dumb buffers. Mesa's EGL alone, found at run time: the
 * NVIDIA vendor first in glvnd's order on a machine that has one would be
 * asked about an AMD or Intel buffer. */
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_NONE 0x3038
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_LINUX_DMA_BUF_EXT 0x3270
#define EGL_LINUX_DRM_FOURCC_EXT 0x3271
/* Plane n's descriptor, offset and pitch, and its modifier's two halves. */
static const int EGL_PLANE_ATTRS[4][5] = {
	{ 0x3272, 0x3273, 0x3274, 0x3443, 0x3444 },
	{ 0x3275, 0x3276, 0x3277, 0x3445, 0x3446 },
	{ 0x3278, 0x3279, 0x327A, 0x3447, 0x3448 },
	{ 0x3440, 0x3441, 0x3442, 0x3449, 0x344A },
};
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_NEAREST 0x2600
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RGBA8 0x8058
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_TRIANGLES 0x0004
#define MESA_EGL_VENDOR "/usr/share/glvnd/egl_vendor.d/50_mesa.json"

/* One triangle over the whole target, sampling the image texel for texel:
 * its uv is 0 at the target's row 0 and the texture's, which is the
 * buffer's first row. */
static const char COPY_VS[] =
	"#version 300 es\n"
	"out vec2 uv;\n"
	"void main() {\n"
	"    vec2 p = vec2(float((gl_VertexID << 1) & 2),\n"
	"                  float(gl_VertexID & 2));\n"
	"    uv = p;\n"
	"    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
	"}\n";
static const char COPY_FS[] =
	"#version 300 es\n"
	"precision highp float;\n"
	"uniform sampler2D image;\n"
	"in vec2 uv;\n"
	"out vec4 colour;\n"
	"void main() { colour = texture(image, uv); }\n";

typedef void *EglDisplay, *EglContext, *EglSurface, *EglImage;
typedef int   EglInt;
typedef unsigned EglEnum, Gluint, GlEnum, Glbitfield;
typedef int   Glint, Glsizei;

#define PRIME_HANDLE_TO_FD 0xC00C642D /* struct drm_prime_handle, 12 */
struct prime_handle {
	uint32_t handle, flags;
	int32_t  fd;
};

typedef struct {
	void *egl, *gles;
	EglDisplay (*get_platform_display)(EglEnum, void *, const void *);
	unsigned (*initialize)(EglDisplay, EglInt *, EglInt *);
	unsigned (*bind_api)(EglEnum);
	EglContext (*create_context)(EglDisplay, void *, void *, const EglInt *);
	unsigned (*make_current)(EglDisplay, EglSurface, EglSurface, EglContext);
	EglInt (*get_error)(void);
	void *(*get_proc_address)(const char *);
	EglImage (*create_image)(EglDisplay, EglContext, EglEnum, void *,
							 const EglInt *);
	unsigned (*destroy_image)(EglDisplay, EglImage);
	void (*image_target_texture)(GlEnum, EglImage);
	unsigned (*gl_gen_textures)(Glint, Gluint *);
	void (*gl_bind_texture)(GlEnum, Gluint);
	void (*gl_tex_parameteri)(GlEnum, GlEnum, Glint);
	void (*gl_gen_renderbuffers)(Glint, Gluint *);
	void (*gl_bind_renderbuffer)(GlEnum, Gluint);
	void (*gl_renderbuffer_storage)(GlEnum, GlEnum, Glsizei, Glsizei);
	void (*gl_gen_framebuffers)(Glint, Gluint *);
	void (*gl_bind_framebuffer)(GlEnum, Gluint);
	void (*gl_framebuffer_renderbuffer)(GlEnum, GlEnum, GlEnum, Gluint);
	GlEnum (*gl_check_framebuffer_status)(GlEnum);
	Gluint (*gl_create_shader)(GlEnum);
	void (*gl_shader_source)(Gluint, Glsizei, const char *const *,
							 const Glint *);
	void (*gl_compile_shader)(Gluint);
	void (*gl_get_shaderiv)(Gluint, GlEnum, Glint *);
	Gluint (*gl_create_program)(void);
	void (*gl_attach_shader)(Gluint, Gluint);
	void (*gl_link_program)(Gluint);
	void (*gl_get_programiv)(Gluint, GlEnum, Glint *);
	void (*gl_use_program)(Gluint);
	void (*gl_viewport)(Glint, Glint, Glsizei, Glsizei);
	void (*gl_draw_arrays)(GlEnum, Glint, Glsizei);
	void (*gl_read_pixels)(Glint, Glint, Glsizei, Glsizei, GlEnum, GlEnum,
						   void *);
	void (*gl_delete_textures)(Glint, const Gluint *);
	void (*gl_delete_framebuffers)(Glint, const Gluint *);
	void (*gl_delete_renderbuffers)(Glint, const Gluint *);
	void (*gl_delete_program)(Gluint);
} Egl;

static bool egl_open(Egl *e)
{
	memset(e, 0, sizeof *e);
	if (access(MESA_EGL_VENDOR, R_OK) == 0)
		setenv("__EGL_VENDOR_LIBRARY_FILENAMES", MESA_EGL_VENDOR, 1);
	e->egl  = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
	e->gles = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
	if (!e->egl || !e->gles) {
		fprintf(stderr, "kms-grab: no Mesa EGL to read the framebuffer "
						"back with (%s)\n",
				e->egl ? "libGLESv2.so.2" : "libEGL.so.1");
		return false;
	}
	e->get_platform_display =
		(EglDisplay(*)(EglEnum, void *, const void *))dlsym(e->egl,
			"eglGetPlatformDisplay");
	e->initialize = (unsigned(*)(EglDisplay, EglInt *, EglInt *))dlsym(
		e->egl, "eglInitialize");
	e->bind_api  = (unsigned(*)(EglEnum))dlsym(e->egl, "eglBindAPI");
	e->create_context =
		(EglContext(*)(EglDisplay, void *, void *, const EglInt *))dlsym(
			e->egl, "eglCreateContext");
	e->make_current =
		(unsigned(*)(EglDisplay, EglSurface, EglSurface,
					 EglContext))dlsym(e->egl, "eglMakeCurrent");
	e->get_error = (EglInt(*)(void))dlsym(e->egl, "eglGetError");
	e->get_proc_address = (void *(*)(const char *))dlsym(e->egl,
		"eglGetProcAddress");
	e->destroy_image = (unsigned(*)(EglDisplay, EglImage))dlsym(
		e->egl, "eglDestroyImageKHR");
	e->gl_gen_textures = (unsigned(*)(Glint, Gluint *))dlsym(
		e->gles, "glGenTextures");
	e->gl_bind_texture = (void(*)(GlEnum, Gluint))dlsym(e->gles,
		"glBindTexture");
	e->gl_tex_parameteri = (void(*)(GlEnum, GlEnum, Glint))dlsym(
		e->gles, "glTexParameteri");
	e->gl_gen_renderbuffers = (void(*)(Glint, Gluint *))dlsym(
		e->gles, "glGenRenderbuffers");
	e->gl_bind_renderbuffer = (void(*)(GlEnum, Gluint))dlsym(
		e->gles, "glBindRenderbuffer");
	e->gl_renderbuffer_storage =
		(void(*)(GlEnum, GlEnum, Glsizei, Glsizei))dlsym(
			e->gles, "glRenderbufferStorage");
	e->gl_gen_framebuffers = (void(*)(Glint, Gluint *))dlsym(
		e->gles, "glGenFramebuffers");
	e->gl_bind_framebuffer = (void(*)(GlEnum, Gluint))dlsym(
		e->gles, "glBindFramebuffer");
	e->gl_framebuffer_renderbuffer =
		(void(*)(GlEnum, GlEnum, GlEnum, Gluint))dlsym(
			e->gles, "glFramebufferRenderbuffer");
	e->gl_check_framebuffer_status = (GlEnum(*)(GlEnum))dlsym(
		e->gles, "glCheckFramebufferStatus");
	e->gl_create_shader =
		(Gluint(*)(GlEnum))dlsym(e->gles, "glCreateShader");
	e->gl_shader_source =
		(void(*)(Gluint, Glsizei, const char *const *,
				 const Glint *))dlsym(e->gles, "glShaderSource");
	e->gl_compile_shader =
		(void(*)(Gluint))dlsym(e->gles, "glCompileShader");
	e->gl_get_shaderiv = (void(*)(Gluint, GlEnum, Glint *))dlsym(
		e->gles, "glGetShaderiv");
	e->gl_create_program = (Gluint(*)(void))dlsym(e->gles,
		"glCreateProgram");
	e->gl_attach_shader = (void(*)(Gluint, Gluint))dlsym(
		e->gles, "glAttachShader");
	e->gl_link_program = (void(*)(Gluint))dlsym(e->gles, "glLinkProgram");
	e->gl_get_programiv = (void(*)(Gluint, GlEnum, Glint *))dlsym(
		e->gles, "glGetProgramiv");
	e->gl_use_program = (void(*)(Gluint))dlsym(e->gles, "glUseProgram");
	e->gl_viewport =
		(void(*)(Glint, Glint, Glsizei, Glsizei))dlsym(e->gles,
			"glViewport");
	e->gl_draw_arrays =
		(void(*)(GlEnum, Glint, Glsizei))dlsym(e->gles, "glDrawArrays");
	e->gl_read_pixels =
		(void(*)(Glint, Glint, Glsizei, Glsizei, GlEnum, GlEnum,
				 void *))dlsym(e->gles, "glReadPixels");
	e->gl_delete_textures = (void(*)(Glint, const Gluint *))dlsym(
		e->gles, "glDeleteTextures");
	e->gl_delete_framebuffers = (void(*)(Glint, const Gluint *))dlsym(
		e->gles, "glDeleteFramebuffers");
	e->gl_delete_renderbuffers = (void(*)(Glint, const Gluint *))dlsym(
		e->gles, "glDeleteRenderbuffers");
	e->gl_delete_program = (void(*)(Gluint))dlsym(e->gles,
		"glDeleteProgram");
	e->create_image =
		(EglImage(*)(EglDisplay, EglContext, EglEnum, void *,
					 const EglInt *))e->get_proc_address("eglCreateImageKHR");
	e->image_target_texture =
		(void (*)(GlEnum, EglImage))e->get_proc_address(
			"glEGLImageTargetTexture2DOES");
	return e->create_image && e->image_target_texture &&
		   e->get_platform_display && e->gl_read_pixels &&
		   e->gl_gen_textures && e->gl_bind_texture && e->gl_tex_parameteri &&
		   e->gl_gen_renderbuffers && e->gl_bind_renderbuffer &&
		   e->gl_renderbuffer_storage && e->gl_gen_framebuffers &&
		   e->gl_bind_framebuffer && e->gl_framebuffer_renderbuffer &&
		   e->gl_check_framebuffer_status && e->gl_create_shader &&
		   e->gl_shader_source && e->gl_compile_shader && e->gl_get_shaderiv &&
		   e->gl_create_program && e->gl_attach_shader && e->gl_link_program &&
		   e->gl_get_programiv && e->gl_use_program && e->gl_viewport &&
		   e->gl_draw_arrays;
}

static bool gpu_read(int fd, uint32_t fb_id, unsigned *out_w, unsigned *out_h,
					 unsigned char **out_pix)
{
	struct fb_cmd2 c2 = { 0 };
	c2.fb_id          = fb_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETFB2, &c2) < 0) {
		fprintf(stderr, "kms-grab: framebuffer %u: GETFB2 refused (%s)\n",
				fb_id, strerror(errno));
		return false;
	}
	const unsigned w     = c2.width, h = c2.height;
	unsigned       flags = c2.flags;
	if (!c2.handles[0]) {
		fprintf(stderr, "kms-grab: no handle for framebuffer %u; run this "
						"as root\n",
				fb_id);
		return false;
	}
	int fds[4] = { -1, -1, -1, -1 };
	for (int i = 0; i < 4 && c2.handles[i]; i++) {
		struct prime_handle ph = { c2.handles[i], O_CLOEXEC | O_RDWR, -1 };
		if (xioctl(fd, PRIME_HANDLE_TO_FD, &ph) < 0) {
			fprintf(stderr, "kms-grab: framebuffer %u: its plane %d cannot "
							"be exported (%s)\n",
					fb_id, i, strerror(errno));
			for (int k = 0; k < i; k++)
				close(fds[k]);
			return false;
		}
		fds[i] = ph.fd;
	}
	for (int i = 0; i < 4 && c2.handles[i]; i++) {
		struct gem_close gc = { .handle = c2.handles[i] };
		xioctl(fd, DRM_IOCTL_GEM_CLOSE, &gc);
	}
	Egl e;
	bool ok = egl_open(&e);
	EglDisplay dpy = NULL;
	EglContext ctx = NULL;
	EglImage   img = NULL;
	Gluint     tex = 0, rb = 0, fbo = 0;
	unsigned char *rgba = NULL;
	if (ok) {
		dpy = e.get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, NULL,
									 NULL);
		ok  = dpy && e.initialize(dpy, NULL, NULL);
		if (!ok)
			fprintf(stderr, "kms-grab: Mesa's surfaceless EGL display would "
							"not open (error %#x)\n",
					e.get_error());
	}
	if (ok) {
		e.bind_api(EGL_OPENGL_ES_API);
		/* GLES 3: a framebuffer over a 10-bit image is complete there and
		 * not in 2. */
		EglInt attrs[3] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
		ctx = e.create_context(dpy, NULL, NULL, attrs);
		ok  = ctx && e.make_current(dpy, NULL, NULL, ctx);
		if (!ok)
			fprintf(stderr, "kms-grab: no GLES 3 context on Mesa's "
							"surfaceless display (error %#x)\n",
					e.get_error());
	}
	if (ok) {
		EglInt attrs[64];
		int    n = 0;
		attrs[n++] = EGL_WIDTH;
		attrs[n++] = (EglInt)w;
		attrs[n++] = EGL_HEIGHT;
		attrs[n++] = (EglInt)h;
		attrs[n++] = EGL_LINUX_DRM_FOURCC_EXT;
		attrs[n++] = (EglInt)c2.pixel_format;
		for (int k = 0; k < 4 && fds[k] >= 0; k++) {
			const int *a = EGL_PLANE_ATTRS[k];
			attrs[n++]   = a[0];
			attrs[n++]   = fds[k];
			attrs[n++]   = a[1];
			attrs[n++]   = (EglInt)c2.offsets[k];
			attrs[n++]   = a[2];
			attrs[n++]   = (EglInt)c2.pitches[k];
			if (flags & FB_MODIFIERS) {
				attrs[n++] = a[3];
				attrs[n++] = (EglInt)(c2.modifier[k] & 0xFFFFFFFF);
				attrs[n++] = a[4];
				attrs[n++] = (EglInt)(c2.modifier[k] >> 32);
			}
		}
		attrs[n] = EGL_NONE;
		img = e.create_image(dpy, NULL, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
		if (!img) {
			fprintf(stderr, "kms-grab: Mesa's EGL would not import "
							"framebuffer %u (format %#x, modifier %#llx, error "
							"%#x)\n",
					fb_id, c2.pixel_format,
					(unsigned long long)c2.modifier[0], e.get_error());
			ok = false;
		}
	}
	for (int k = 0; k < 4; k++)
		if (fds[k] >= 0)
			close(fds[k]);
	if (ok) {
		e.gl_gen_textures(1, &tex);
		e.gl_bind_texture(GL_TEXTURE_2D, tex);
		e.image_target_texture(GL_TEXTURE_2D, img);
		e.gl_tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		e.gl_tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		e.gl_gen_renderbuffers(1, &rb);
		e.gl_bind_renderbuffer(GL_RENDERBUFFER, rb);
		e.gl_renderbuffer_storage(GL_RENDERBUFFER, GL_RGBA8, (Glsizei)w,
								  (Glsizei)h);
		e.gl_gen_framebuffers(1, &fbo);
		e.gl_bind_framebuffer(GL_FRAMEBUFFER, fbo);
		e.gl_framebuffer_renderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
									  GL_RENDERBUFFER, rb);
		ok = e.gl_check_framebuffer_status(GL_FRAMEBUFFER) ==
			 GL_FRAMEBUFFER_COMPLETE;
		if (!ok)
			fprintf(stderr, "kms-grab: no %ux%u framebuffer to draw the "
							"image into\n",
					w, h);
	}
	if (ok) {
		const char *src[2] = { COPY_VS, COPY_FS };
		const GlEnum kind[2] = { GL_VERTEX_SHADER, GL_FRAGMENT_SHADER };
		Gluint     prog       = e.gl_create_program();
		for (int k = 0; k < 2; k++) {
			const Gluint sh = e.gl_create_shader(kind[k]);
			e.gl_shader_source(sh, 1, &src[k], NULL);
			e.gl_compile_shader(sh);
			Glint good = 0;
			e.gl_get_shaderiv(sh, GL_COMPILE_STATUS, &good);
			if (!good) {
				fprintf(stderr, "kms-grab: the copy shader would not "
								"compile\n");
				ok = false;
				break;
			}
			e.gl_attach_shader(prog, sh);
		}
		if (ok) {
			e.gl_link_program(prog);
			Glint good = 0;
			e.gl_get_programiv(prog, GL_LINK_STATUS, &good);
			ok = good != 0;
			if (!ok)
				fprintf(stderr, "kms-grab: the copy shader would not "
								"link\n");
		}
		if (ok) {
			rgba = malloc((size_t)w * h * 4);
			ok   = rgba != NULL;
		}
		if (ok) {
			e.gl_use_program(prog);
			e.gl_viewport(0, 0, (Glsizei)w, (Glsizei)h);
			e.gl_draw_arrays(GL_TRIANGLES, 0, 3);
			e.gl_read_pixels(0, 0, (Glsizei)w, (Glsizei)h, GL_RGBA,
							 GL_UNSIGNED_BYTE, rgba);
		}
		if (e.gl_delete_program)
			e.gl_delete_program(prog);
	}
	if (e.gl_delete_framebuffers)
		e.gl_delete_framebuffers(1, &fbo);
	if (e.gl_delete_renderbuffers)
		e.gl_delete_renderbuffers(1, &rb);
	if (e.gl_delete_textures)
		e.gl_delete_textures(1, &tex);
	if (img && e.destroy_image)
		e.destroy_image(dpy, img);
	if (ctx)
		e.make_current(dpy, NULL, NULL, NULL);
	if (!ok && rgba) {
		free(rgba);
		rgba = NULL;
	}
	if (rgba) {
		/* RGBA back into B, G, R, X, as the rows of a mapped dumb buffer
		 * are read. */
		for (size_t i = 0; i < (size_t)w * h; i++) {
			const unsigned char r = rgba[i * 4], g = rgba[i * 4 + 1],
								b = rgba[i * 4 + 2];
			rgba[i * 4]     = b;
			rgba[i * 4 + 1] = g;
			rgba[i * 4 + 2] = r;
			rgba[i * 4 + 3] = 0;
		}
		*out_w   = w;
		*out_h   = h;
		*out_pix = rgba;
	}
	return rgba != NULL;
}

/* ---- the cursor plane ---------------------------------------------------- */

typedef struct {
	int            x, y;
	uint32_t       w, h, pitch;
	unsigned char *pix;
} Cursor;

/* The cursor plane on `crtc` -- its place, size, pitch and pixels -- or
 * false when it shows nothing. The KMS backend sets it by an atomic commit,
 * or by the legacy DRM_IOCTL_MODE_CURSOR, which the kernel turns into a
 * framebuffer on the same plane; that is what is read here, ARGB8888. */
static bool cursor_of(int fd, uint32_t crtc, Cursor *cur)
{
	struct set_client_cap cap = { CAP_ATOMIC, 1 };
	if (xioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap) < 0)
		return false;
	uint32_t          ids[MAX_PLANES];
	struct plane_res  pr = { 0 };
	memset(ids, 0, sizeof ids);
	pr.plane_id_ptr = (uint64_t)(uintptr_t)ids;
	pr.count_planes = MAX_PLANES;
	if (xioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) < 0)
		return false;
	int n = (int)pr.count_planes;
	if (n > MAX_PLANES)
		n = MAX_PLANES;
	for (int i = 0; i < n; i++) {
		struct get_plane g = { 0 };
		g.plane_id         = ids[i];
		if (xioctl(fd, DRM_IOCTL_MODE_GETPLANE, &g) < 0)
			continue;
		if (g.crtc_id != crtc || !g.fb_id)
			continue;
		char    names[MAX_PROPS][32];
		int64_t vals[MAX_PROPS];
		const int np =
			props_of(fd, ids[i], OBJECT_PLANE, names, vals, MAX_PROPS);
		int64_t type = -1, cx = 0, cy = 0;
		for (int k = 0; k < np; k++) {
			if (!strcmp(names[k], "type"))
				type = vals[k];
			else if (!strcmp(names[k], "CRTC_X"))
				cx = vals[k];
			else if (!strcmp(names[k], "CRTC_Y"))
				cy = vals[k];
		}
		if (type != PLANE_TYPE_CURSOR)
			continue;
		/* One not ours to map is left out of the picture, which is still
		 * the screen's, and so is one of another format than blend()
		 * reads: a display engine may take two bytes a pixel there. */
		size_t         len = 0;
		FbInfo         fb;
		unsigned char *pix = mapped(fd, g.fb_id, 1, &len, &fb);
		if (!pix)
			continue;
		if (!fb.has2 || fb.format != FORMAT_ARGB8888 ||
			(size_t)fb.w * 4 > fb.pitch || (size_t)fb.pitch * fb.h > len) {
			free(pix);
			continue;
		}
		cur->x     = (int)cx;
		cur->y     = (int)cy;
		cur->w     = fb.w;
		cur->h     = fb.h;
		cur->pitch = fb.pitch;
		cur->pix   = pix;
		return true;
	}
	return false;
}

/* One channel of the cursor over the picture's: premultiplied, which is what
 * the kernel takes a cursor plane's pixels for. */
static unsigned char over(unsigned src, unsigned a, unsigned under)
{
	const unsigned v = src + under * (255 - a) / 255;
	return (unsigned char)(v > 255 ? 255 : v);
}

/* The cursor's ARGB8888 over the picture's RGB rows, by its alpha: the
 * plane's place may be off any edge, as at the hotspot's corner. */
static void blend(unsigned char *rgb, int w, int h, const Cursor *cur)
{
	for (uint32_t j = 0; j < cur->h; j++) {
		const long y = (long)cur->y + (long)j;
		if (y < 0 || y >= h)
			continue;
		const unsigned char *row =
			cur->pix + (size_t)j * (size_t)cur->pitch;
		for (uint32_t i = 0; i < cur->w; i++) {
			const long x = (long)cur->x + (long)i;
			const unsigned char *q = row + (size_t)i * 4;
			const unsigned      a  = q[3];
			if (!a || x < 0 || x >= w)
				continue;
			unsigned char *o = rgb + ((size_t)y * (size_t)w + (size_t)x) * 3;
			o[0] = over(q[2], a, o[0]);
			o[1] = over(q[1], a, o[1]);
			o[2] = over(q[0], a, o[2]);
		}
	}
}

/* ---- the picture --------------------------------------------------------- */

/* One scanline of the framebuffer, w * px bytes, into `row` out of its
 * layout: linear, or Intel's X or Y tiling. A tile is 4 KiB: X's is 512
 * bytes by 8 rows, row after row; Y's is 128 bytes by 32 rows, as eight
 * columns of 16 bytes, each column top to bottom. Tiles run left to right,
 * pitch / tile width of them a row. */
static bool row_of(const unsigned char *snap, size_t len, unsigned y,
				   unsigned w, unsigned pitch, uint64_t mod, unsigned px,
				   unsigned char *row)
{
	const size_t want = (size_t)w * px;
	if (mod == MOD_LINEAR) {
		const size_t off = (size_t)y * pitch;
		if (off + want > len)
			return false;
		memcpy(row, snap + off, want);
		return true;
	}
	if (px != 4)
		return false;
	if (mod == MOD_INTEL_X) {
		const unsigned across = pitch / 512;
		const size_t   base =
			(size_t)(y / 8) * across * 4096 + (size_t)(y % 8) * 512;
		size_t at = 0;
		for (unsigned t = 0; t < across; t++) {
			const size_t o = base + (size_t)t * 4096;
			if (o + 512 > len)
				return false;
			memcpy(row + at, snap + o, 512);
			at += 512;
		}
		/* The last tile's tail is past the width; the caller's want is
		 * what is read. */
		return across * 512 >= want;
	}
	if (mod == MOD_INTEL_Y) {
		const unsigned across = pitch / 128;
		const size_t   base =
			(size_t)(y / 32) * across * 4096 + (size_t)(y % 32) * 16;
		size_t at = 0;
		for (unsigned t = 0; t < across; t++)
			for (unsigned c = 0; c < 8; c++) {
				const size_t o = base + (size_t)t * 4096 + (size_t)c * 512;
				if (o + 16 > len)
					return false;
				memcpy(row + at, snap + o, 16);
				at += 16;
			}
		return across * 128 >= want;
	}
	return false;
}

static bool grab(int fd, const char *card, const uint32_t *among, int n)
{
	for (int k = 0; k < n; k++) {
		const uint32_t  crtc = among[k];
		struct get_crtc c    = { .crtc_id = crtc };
		if (xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) < 0)
			continue;
		if (!c.fb_id || !c.mode_valid || !crtc_active(fd, crtc))
			continue;
		FbInfo fb;
		if (!fb_info(fd, c.fb_id, &fb))
			continue;
		const int tile = fb.modifier == MOD_INTEL_X ? 8
						 : fb.modifier == MOD_INTEL_Y ? 32
													   : 1;
		size_t         len = 0;
		/* Two layouts of four bytes are read here, and any other is the
		 * GPU's to convert; the old call names none, and is 8-bit. */
		const bool     ten = fb.has2 && fb.format == FORMAT_XRGB2101010;
		const bool     known = !fb.has2 || ten || fb.format == FORMAT_RGB565 ||
							   fb.format == FORMAT_XRGB8888 ||
							   fb.format == FORMAT_ARGB8888;
		unsigned char *snap =
			known ? mapped(fd, c.fb_id, tile, &len, NULL) : NULL;
		unsigned       px   = (unsigned)pixel_bytes(fd, c.fb_id);
		uint64_t       mod  = fb.modifier;
		unsigned       pitch = fb.pitch, w = fb.w, h = fb.h;
		bool           gpu = false;
		if (!snap) {
			/* Not the CPU's to map -- i915's display path, amdgpu's VRAM
			 * -- and read back by the GPU instead. */
			unsigned char *pixels = NULL;
			if (!gpu_read(fd, c.fb_id, &w, &h, &pixels))
				continue;
			snap  = pixels;
			len   = (size_t)w * h * 4;
			px    = 4;
			pitch = w * 4;
			mod   = MOD_LINEAR;
			gpu   = true;
		}
		/* The pitch's worth, where that is more than the width's: the
		 * tiled paths copy whole tiles into it, and the last tile's tail
		 * lies past the width at any mode whose row is not a whole number
		 * of them. */
		const size_t row_bytes =
			(size_t)pitch > (size_t)w * 4 ? (size_t)pitch : (size_t)w * 4;
		unsigned char *row = malloc(row_bytes + 16);
		unsigned char *rgb = malloc((size_t)w * (size_t)h * 3);
		if (!row || !rgb) {
			free(row);
			free(rgb);
			free(snap);
			continue;
		}
		bool ok = true;
		for (unsigned y = 0; y < h && ok; y++) {
			if (!row_of(snap, len, y, w, pitch, mod, px, row)) {
				ok = false;
				break;
			}
			unsigned char *o = rgb + (size_t)y * (size_t)w * 3;
			if (px == 2) {
				for (unsigned x = 0; x < w; x++) {
					const unsigned v = (unsigned)row[2 * x] |
									   ((unsigned)row[2 * x + 1] << 8);
					o[3 * x]     = (unsigned char)(((v >> 11) & 31) * 255 / 31);
					o[3 * x + 1] = (unsigned char)(((v >> 5) & 63) * 255 / 63);
					o[3 * x + 2] = (unsigned char)((v & 31) * 255 / 31);
				}
			} else if (ten && !gpu) {
				/* The top eight of each ten bits, red the highest. */
				for (unsigned x = 0; x < w; x++) {
					const uint32_t v = (uint32_t)row[4 * x] |
									   (uint32_t)row[4 * x + 1] << 8 |
									   (uint32_t)row[4 * x + 2] << 16 |
									   (uint32_t)row[4 * x + 3] << 24;
					o[3 * x]     = (unsigned char)(v >> 22);
					o[3 * x + 1] = (unsigned char)(v >> 12);
					o[3 * x + 2] = (unsigned char)(v >> 2);
				}
			} else {
				/* XRGB8888 is B, G, R, X in memory; a PPM is R, G, B. */
				for (unsigned x = 0; x < w; x++) {
					o[3 * x]     = row[4 * x + 2];
					o[3 * x + 1] = row[4 * x + 1];
					o[3 * x + 2] = row[4 * x];
				}
			}
		}
		if (!ok) {
			fprintf(stderr, "kms-grab: framebuffer %u, modifier %#llx, is a "
							"layout this cannot read\n",
					c.fb_id, (unsigned long long)mod);
			free(row);
			free(rgb);
			free(snap);
			continue;
		}
		/* The pointer as it was with that frame, not seconds later. */
		Cursor cur = { 0 };
		const bool have_cur = cursor_of(fd, crtc, &cur);
		if (have_cur)
			blend(rgb, (int)w, (int)h, &cur);
		printf("P6\n%u %u\n255\n", w, h);
		fwrite(rgb, 1, (size_t)w * (size_t)h * 3, stdout);
		fflush(stdout);
		fprintf(stderr,
				"kms-grab: %s, crtc %u, framebuffer %u, %ux%u, modifier "
				"%#llx, %s; %s\n",
				card, crtc, c.fb_id, w, h, (unsigned long long)mod,
				gpu ? "read back by the GPU" : "mapped",
				have_cur ? "cursor drawn" : "no cursor");
		if (have_cur)
			free(cur.pix);
		free(row);
		free(rgb);
		free(snap);
		return true;
	}
	return false;
}

int main(int argc, char **argv)
{
	const char *output = NULL;
	const char *cards[16];
	int         ncards = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--output") && i + 1 < argc)
			output = argv[++i];
		else if (ncards < 16)
			cards[ncards++] = argv[i];
	}
	if (!ncards) {
		glob_t g;
		if (glob("/dev/dri/card[0-9]*", 0, NULL, &g) == 0)
			for (size_t i = 0; i < g.gl_pathc && ncards < 16; i++) {
				const char *card = strdup(g.gl_pathv[i]);
				if (card)
					cards[ncards++] = card;
			}
		globfree(&g);
	}
	/* Two cards can each have a connector of that name, and the one that
	 * shows something can be the later: why the others did not, for when
	 * none does. */
	char why[256] = "";
	for (int i = 0; i < ncards; i++) {
		const int fd = open(cards[i], O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		bool done = false;
		if (modesetting(fd)) {
			if (!output) {
				uint32_t among[MAX_CRTCS];
				const int n = crtcs(fd, among, MAX_CRTCS);
				if (n > 0)
					done = grab(fd, cards[i], among, n);
			} else {
				const int crtc = connector_crtc(fd, output);
				if (crtc > 0) {
					const uint32_t one = (uint32_t)crtc;
					done = grab(fd, cards[i], &one, 1);
					if (!done)
						snprintf(why, sizeof why,
								 "%s on %s shows nothing: its CRTC %d is off "
								 "or has no framebuffer",
								 output, cards[i], crtc);
				} else if (crtc == 0) {
					snprintf(why, sizeof why,
							 "%s on %s is driven by no CRTC", output, cards[i]);
				}
			}
		}
		close(fd);
		if (done)
			return 0;
	}
	if (output)
		fprintf(stderr, "kms-grab: %s\n",
				*why ? why : "no card has that connector");
	else
		fprintf(stderr, "kms-grab: no CRTC is scanning anything out\n");
	return 1;
}
