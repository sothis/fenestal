/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * KMS's atomic commits (kms_atomic.h). Raw DRM ioctls, as the rest of the
 * backend: libdrm would be an entry on a consumer's link line. The CRTCs and
 * their primary planes are read once at open, with each plane's FB_ID,
 * CRTC_ID and the rest of its placement by name -- the kernel gives no id for
 * them any other way -- and every commit then names the CRTC (ACTIVE,
 * MODE_ID and its colour tables), the connector (CRTC_ID) and the plane
 * (CRTC_ID, FB_ID, SRC_* and CRTC_*), one transaction for all of them.
 *
 * A mode travels as a property blob (DRM_IOCTL_MODE_CREATEPROPBLOB), freed
 * once its commit is issued: the kernel has copied it by then, and nothing
 * here keeps one.
 *
 * The primary plane is found by its type property -- drm_plane_type, which
 * the UAPI header names only in prose -- and one a CRTC may show, by its
 * possible_crtcs bit for that CRTC's place in the card's list. The
 * connector's properties are read at each set or unbind, not kept: those are
 * a mode change and a move, never a frame.
 */

#include "core/app.h"

#include "backend/kms/kms_atomic.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>

/* drm_plane_type.OVERLAY is 0; a plane's `type` property is this enum. */
#define AT_PLANE_PRIMARY 1u
#define AT_PLANE_CURSOR  2u

/* The CRTCs and planes of one card read at once, and the properties of one
 * object. A card with more CRTCs than this has the rest unset here, and its
 * modes go by the legacy calls. */
#define AT_MAX_CRTCS  16
#define AT_MAX_PLANES 32
#define AT_MAX_PROPS  64
/* Connectors an unbind names: KMS_MAX_OUTPUTS (kms_state.h), and this layer
 * names no state type. */
#define AT_MAX_CONNS  32

/* What a CRTC does to the colours it scans out, set to none with every mode:
 * the kernel keeps them over a change of master and its own console's set
 * leaves them, so a desktop's night light or profile, on another VT, would
 * tint every frame here. Mesa's display path takes the same three off a
 * CRTC it sets. */
#define AT_COLOUR 3
static const char *const COLOUR_PROPS[AT_COLOUR] = {
	"GAMMA_LUT", "DEGAMMA_LUT", "CTM",
};

/* One CRTC, the primary plane that drives it and the cursor plane over it. */
typedef struct {
	uint32_t crtc_id, plane_id;
	uint32_t active;   /* the CRTC's ACTIVE */
	uint32_t mode_id;  /* the CRTC's MODE_ID */
	uint32_t colour[AT_COLOUR]; /* COLOUR_PROPS, 0 for one it has not */
	uint32_t p_crtc_id, p_fb_id;
	uint32_t p_src_x, p_src_y, p_src_w, p_src_h;
	uint32_t p_crtc_x, p_crtc_y, p_crtc_w, p_crtc_h;
	/* The cursor plane and its placement properties; 0 where the CRTC has
	 * none, and the legacy cursor ioctl is then kept. */
	uint32_t cursor_plane;
	uint32_t c_crtc_id, c_fb_id;
	uint32_t c_src_x, c_src_y, c_src_w, c_src_h;
	uint32_t c_crtc_x, c_crtc_y, c_crtc_w, c_crtc_h;
} AtCrtc;

struct KmsAtomic {
	int      fd;
	AtCrtc   crtcs[AT_MAX_CRTCS];
	int      count;
	/* One non-blocking commit at a time: two windows' render threads share
	 * the card, and a mode set on one output colliding with a flip on
	 * another is EBUSY on both (the kernel's modeset locks). The table above
	 * is read only after enable(), so this guards the commits alone. A
	 * blocking commit is made without it (at_commit()): the kernel has it
	 * wait for each commit before it rather than refuse, and holds the
	 * objects it touches until it is done, which a flip of another window's
	 * on any of them waits for in the kernel. Held across one -- the sets
	 * that put the console back or switch a CRTC off, a full mode set each,
	 * and the display path's cursor until its vblank -- it held every
	 * other window's flip behind it, on an output the commit did not touch
	 * as well. Seen on black (2026-12-06, two windows on DP-1 and HDMI-A-1,
	 * the first's cursor shape changed every 4 ms): the second showed 597
	 * of 600 refreshes with this lock, 599 with one the flips and cursor
	 * commits shared, and 599 with the shape left alone. */
	FnlMutex lock;
};

static int at_ioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do
		r = ioctl(fd, req, arg);
	while (r < 0 && (errno == EINTR || errno == EAGAIN));
	return r;
}

/* The properties of `obj`/`kind` named in `names`, into `ids` (0 for one it
 * has not) and, where `values` is given, their current values: one list of
 * the object's properties and one look at each, whatever the count asked
 * for. Not a lookup a name: each lists the properties again and walks them
 * to its name, 889 ioctls for elitebook's card against these 182. */
static void at_props(int fd, uint32_t obj, uint32_t kind,
					 const char *const *names, int n, uint32_t *ids,
					 uint64_t *values)
{
	for (int k = 0; k < n; k++)
		ids[k] = 0;
	uint32_t pids[AT_MAX_PROPS];
	uint64_t vals[AT_MAX_PROPS];
	struct drm_mode_obj_get_properties gp = {
		.props_ptr       = kms_ptr(pids),
		.prop_values_ptr = kms_ptr(vals),
		.count_props     = AT_MAX_PROPS,
		.obj_id          = obj,
		.obj_type        = kind,
	};
	if (at_ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) < 0)
		return;
	const uint32_t count =
		gp.count_props < AT_MAX_PROPS ? gp.count_props : AT_MAX_PROPS;
	int left = n;
	for (uint32_t i = 0; i < count && left > 0; i++) {
		struct drm_mode_get_property prop = { .prop_id = pids[i] };
		if (at_ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &prop) < 0)
			continue;
		for (int k = 0; k < n; k++)
			if (!ids[k] && strcmp(prop.name, names[k]) == 0) {
				ids[k] = pids[i];
				if (values)
					values[k] = vals[i];
				left--;
				break;
			}
	}
}

/* One property of `obj`/`kind` by name, and its current value, 0 for none. */
static uint32_t at_prop(int fd, uint32_t obj, uint32_t kind, const char *name,
						uint64_t *value)
{
	uint32_t id = 0;
	at_props(fd, obj, kind, &name, 1, &id, value);
	return id;
}

/* A plane's type: 0 overlay, 1 primary, 2 cursor, -1 where it has none. */
static int at_plane_type(int fd, uint32_t plane)
{
	uint64_t t = 0;
	if (!at_prop(fd, plane, DRM_MODE_OBJECT_PLANE, "type", &t))
		return -1;
	return (int)t;
}

/* A plane's placement, the ten properties a commit names for it, in the
 * order AtCrtc keeps them; false where it lacks any. */
static const char *const PLANE_PROPS[10] = {
	"CRTC_ID", "FB_ID",  "SRC_X",  "SRC_Y",  "SRC_W",
	"SRC_H",   "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H",
};

static bool at_plane_props(int fd, uint32_t plane, uint32_t out[10])
{
	at_props(fd, plane, DRM_MODE_OBJECT_PLANE, PLANE_PROPS, 10, out, NULL);
	for (int k = 0; k < 10; k++)
		if (!out[k])
			return false;
	return true;
}

/* The card's CRTC ids into `crtcs`, its plane ids into `planes`, each
 * returned count; -1 where the kernel would not give them. Asked twice, the
 * second time with room, and clamped to what one read holds. */
static int at_resources(int fd, uint32_t crtcs[AT_MAX_CRTCS],
						uint32_t planes[AT_MAX_PLANES], int *ncrtc,
						int *nplane)
{
	struct drm_mode_card_res res;
	struct drm_mode_get_plane_res pres;
	memset(&res, 0, sizeof res);
	memset(&pres, 0, sizeof pres);
	if (at_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0 ||
		at_ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pres) < 0)
		return -1;
	uint32_t nc = res.count_crtcs, np = pres.count_planes;
	if (nc > AT_MAX_CRTCS)
		nc = AT_MAX_CRTCS;
	if (np > AT_MAX_PLANES)
		np = AT_MAX_PLANES;
	memset(&res, 0, sizeof res);
	res.count_crtcs = nc;
	res.crtc_id_ptr = kms_ptr(crtcs);
	memset(&pres, 0, sizeof pres);
	pres.count_planes = np;
	pres.plane_id_ptr = kms_ptr(planes);
	if (at_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0 ||
		at_ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pres) < 0)
		return -1;
	*ncrtc  = (int)(res.count_crtcs < nc ? res.count_crtcs : nc);
	*nplane = (int)(pres.count_planes < np ? pres.count_planes : np);
	return 0;
}

/* Fill one AtCrtc from its CRTC, or false where it has no primary plane or
 * no property a commit needs. A primary plane is one a CRTC may show
 * (possible_crtcs' bit for its index) and that no CRTC already read has
 * taken: a driver whose primaries are all possible on every pipe would
 * otherwise give two CRTCs one plane, and the two windows' flips would fight
 * over it (EBUSY). A plane already bound to the CRTC is the driver's own
 * choice and preferred. `types` is each plane's type, read once for the
 * card (at_plane_type()). */
static bool at_crtc_read(int fd, AtCrtc *c, const uint32_t *planes,
						 const int *types, int nplane, int crtc_index,
						 const struct KmsAtomic *at)
{
	uint32_t bound = 0, any = 0;
	for (int i = 0; i < nplane && !bound; i++) {
		if (types[i] != (int)AT_PLANE_PRIMARY)
			continue;
		bool taken = false;
		for (int j = 0; j < at->count && !taken; j++)
			taken = at->crtcs[j].plane_id == planes[i];
		if (taken)
			continue;
		struct drm_mode_get_plane gp = { .plane_id = planes[i] };
		if (at_ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &gp) < 0)
			continue;
		if (!(gp.possible_crtcs & (1u << crtc_index)))
			continue;
		/* A plane another CRTC is lighting is not this one's to take: the
		 * CRTCs are read in the card's own order, and an off one ahead of
		 * the console-lit one would otherwise claim its plane. */
		if (gp.crtc_id != 0 && gp.crtc_id != c->crtc_id)
			continue;
		if (gp.crtc_id == c->crtc_id)
			bound = planes[i];
		else if (!any)
			any = planes[i];
	}
	c->plane_id = bound ? bound : any;
	if (!c->plane_id)
		return false;
	static const char *const CRTC_PROPS[2] = { "ACTIVE", "MODE_ID" };
	uint32_t cp[2], pp[10];
	at_props(fd, c->crtc_id, DRM_MODE_OBJECT_CRTC, CRTC_PROPS, 2, cp, NULL);
	at_props(fd, c->crtc_id, DRM_MODE_OBJECT_CRTC, COLOUR_PROPS, AT_COLOUR,
			 c->colour, NULL);
	c->active  = cp[0];
	c->mode_id = cp[1];
	if (!c->active || !c->mode_id || !at_plane_props(fd, c->plane_id, pp))
		return false;
	c->p_crtc_id = pp[0];
	c->p_fb_id   = pp[1];
	c->p_src_x   = pp[2];
	c->p_src_y   = pp[3];
	c->p_src_w   = pp[4];
	c->p_src_h   = pp[5];
	c->p_crtc_x  = pp[6];
	c->p_crtc_y  = pp[7];
	c->p_crtc_w  = pp[8];
	c->p_crtc_h  = pp[9];

	/* And the cursor plane over it, where the driver has one: a cursor plane
	 * a CRTC may show and that no other has taken. Missing it leaves the
	 * legacy cursor ioctl to this window. */
	uint32_t cib = 0, cia = 0;
	for (int i = 0; i < nplane; i++) {
		if (types[i] != (int)AT_PLANE_CURSOR)
			continue;
		bool taken = planes[i] == c->plane_id;
		for (int j = 0; j < at->count && !taken; j++)
			taken = at->crtcs[j].plane_id == planes[i] ||
					at->crtcs[j].cursor_plane == planes[i];
		if (taken)
			continue;
		struct drm_mode_get_plane gp = { .plane_id = planes[i] };
		if (at_ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &gp) < 0)
			continue;
		if (!(gp.possible_crtcs & (1u << crtc_index)))
			continue;
		/* Bound elsewhere: the cursor plane another CRTC shows is not this
		 * one's to take, as for the primary above. */
		if (gp.crtc_id != 0 && gp.crtc_id != c->crtc_id)
			continue;
		if (gp.crtc_id == c->crtc_id) {
			cib = planes[i];
			break;
		}
		if (!cia)
			cia = planes[i];
	}
	c->cursor_plane = cib ? cib : cia;
	/* Every property the commit names, or none: one missing is named as
	 * property 0 and the commit refused (EINVAL) -- for good, after the
	 * three refusals that take the window to the legacy ioctl. */
	if (c->cursor_plane && at_plane_props(fd, c->cursor_plane, pp)) {
		c->c_crtc_id = pp[0];
		c->c_fb_id   = pp[1];
		c->c_src_x   = pp[2];
		c->c_src_y   = pp[3];
		c->c_src_w   = pp[4];
		c->c_src_h   = pp[5];
		c->c_crtc_x  = pp[6];
		c->c_crtc_y  = pp[7];
		c->c_crtc_w  = pp[8];
		c->c_crtc_h  = pp[9];
	} else {
		c->cursor_plane = 0;
	}
	return true;
}

struct KmsAtomic *kms_atomic_enable(int fd)
{
	struct drm_set_client_cap cap = {
		.capability = DRM_CLIENT_CAP_ATOMIC,
		.value      = 1,
	};
	if (at_ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap) < 0)
		return NULL;
	uint32_t crtcs[AT_MAX_CRTCS], planes[AT_MAX_PLANES];
	int ncrtc = 0, nplane = 0;
	if (at_resources(fd, crtcs, planes, &ncrtc, &nplane) < 0)
		return NULL;
	struct KmsAtomic *at = calloc(1, sizeof *at);
	if (!at)
		return NULL;
	at->fd = fd;
	fnl_mutex_init(&at->lock);
	int types[AT_MAX_PLANES];
	for (int i = 0; i < nplane; i++)
		types[i] = at_plane_type(fd, planes[i]);
	for (int i = 0; i < ncrtc; i++) {
		AtCrtc c = { .crtc_id = crtcs[i] };
		if (at_crtc_read(fd, &c, planes, types, nplane, i, at))
			at->crtcs[at->count++] = c;
	}
	if (!at->count) {
		fnl_mutex_destroy(&at->lock);
		free(at);
		return NULL;
	}
	return at;
}

void kms_atomic_disable(struct KmsAtomic *at)
{
	if (!at)
		return;
	fnl_mutex_destroy(&at->lock);
	free(at);
}

static AtCrtc *at_crtc(struct KmsAtomic *at, uint32_t crtc)
{
	for (int i = 0; i < at->count; i++)
		if (at->crtcs[i].crtc_id == crtc)
			return &at->crtcs[i];
	return NULL;
}

/* One commit, `nobj` objects each with its properties, values in the same
 * order across the two arrays. */
static bool at_commit(struct KmsAtomic *at, uint32_t flags, uint64_t stamp,
					  const uint32_t *objs, const uint32_t *counts,
					  const uint32_t *props, const uint64_t *values,
					  int nobj)
{
	struct drm_mode_atomic a = {
		.flags           = flags,
		.count_objs      = (uint32_t)nobj,
		.objs_ptr        = kms_ptr((void *)objs),
		.count_props_ptr = kms_ptr((void *)counts),
		.props_ptr       = kms_ptr((void *)props),
		.prop_values_ptr = kms_ptr((void *)values),
		.user_data       = stamp,
	};
	if (!(flags & DRM_MODE_ATOMIC_NONBLOCK))
		return at_ioctl(at->fd, DRM_IOCTL_MODE_ATOMIC, &a) == 0;
	fnl_mutex_lock(&at->lock);
	const bool ok = at_ioctl(at->fd, DRM_IOCTL_MODE_ATOMIC, &a) == 0;
	fnl_mutex_unlock(&at->lock);
	return ok;
}

/* The commit's flags for `how`, and its second try: a commit still pending
 * on the CRTC refuses one that will not wait for it (EBUSY), and the call
 * then waits after all -- unless it asked for an event, whose caller waits
 * for that and takes EBUSY as the frame's, not the set's. */
static bool at_commit_how(struct KmsAtomic *at, unsigned how, uint64_t stamp,
						  const uint32_t *objs, const uint32_t *counts,
						  const uint32_t *props, const uint64_t *values,
						  int nobj)
{
	if (how & KMS_COMMIT_EVENT)
		return at_commit(at,
						 DRM_MODE_ATOMIC_ALLOW_MODESET |
							 DRM_MODE_ATOMIC_NONBLOCK |
							 DRM_MODE_PAGE_FLIP_EVENT,
						 stamp, objs, counts, props, values, nobj);
	const bool wait = (how & KMS_COMMIT_WAIT) != 0;
	const uint32_t flags =
		DRM_MODE_ATOMIC_ALLOW_MODESET | (wait ? 0 : DRM_MODE_ATOMIC_NONBLOCK);
	if (at_commit(at, flags, 0, objs, counts, props, values, nobj))
		return true;
	return !wait && errno == EBUSY &&
		   at_commit(at, DRM_MODE_ATOMIC_ALLOW_MODESET, 0, objs, counts, props,
					 values, nobj);
}

/* The CRTC's cursor plane emptied, as one more object of a commit being
 * built: its id, its property count and the two properties, NULL ids'
 * values. False where the CRTC has none. */
static bool at_cursor_off(const AtCrtc *c, uint32_t *objs, uint32_t *counts,
						  uint32_t *props, uint64_t *vals, int *nobj, int *np)
{
	if (!c->cursor_plane)
		return false;
	objs[*nobj]   = c->cursor_plane;
	counts[*nobj] = 2;
	(*nobj)++;
	props[*np]   = c->c_crtc_id;
	vals[(*np)++] = 0;
	props[*np]   = c->c_fb_id;
	vals[(*np)++] = 0;
	return true;
}

/* The connector carries the CRTC it shows; the plane carries the frame. */
bool kms_atomic_set(struct KmsAtomic *at, uint32_t connector, uint32_t crtc,
					const struct drm_mode_modeinfo *mode, uint32_t fb,
					unsigned how)
{
	return kms_atomic_set_src(at, connector, crtc, mode, fb,
							  mode ? mode->hdisplay : 0,
							  mode ? mode->vdisplay : 0, how, 0);
}

bool kms_atomic_set_src(struct KmsAtomic *at, uint32_t connector,
						uint32_t crtc, const struct drm_mode_modeinfo *mode,
						uint32_t fb, int src_w, int src_h, unsigned how,
						uint64_t stamp)
{
	const KmsSetPart part = {
		.connector = connector, .crtc = crtc, .fb = fb, .mode = mode,
		.src_w = src_w, .src_h = src_h,
	};
	return kms_atomic_set_many(at, &part, 1, how, stamp);
}

void kms_colour_clear(int fd, uint32_t crtc)
{
	uint32_t ids[AT_COLOUR];
	uint64_t now[AT_COLOUR] = { 0 };
	at_props(fd, crtc, DRM_MODE_OBJECT_CRTC, COLOUR_PROPS, AT_COLOUR, ids,
			 now);
	for (int k = 0; k < AT_COLOUR; k++) {
		struct drm_mode_obj_set_property none = {
			.prop_id  = ids[k],
			.obj_id   = crtc,
			.obj_type = DRM_MODE_OBJECT_CRTC,
		};
		if (ids[k] && now[k])
			(void)at_ioctl(fd, DRM_IOCTL_MODE_OBJ_SETPROPERTY, &none);
	}
}

/* Each part's objects: its CRTC, its connector and its primary plane, and
 * its cursor plane where KMS_COMMIT_NO_CURSOR asks. */
#define AT_SET_OBJS  4
#define AT_SET_PROPS (16 + AT_COLOUR + KMS_SET_CONN_PROPS)

bool kms_atomic_set_many(struct KmsAtomic *at, const KmsSetPart *parts, int n,
						 unsigned how, uint64_t stamp)
{
	if (n <= 0 || n > KMS_SET_PARTS_MAX) {
		errno = 0;
		return false;
	}
	uint32_t objs[KMS_SET_PARTS_MAX * AT_SET_OBJS];
	uint32_t counts[KMS_SET_PARTS_MAX * AT_SET_OBJS];
	uint32_t props[KMS_SET_PARTS_MAX * AT_SET_PROPS];
	uint64_t vals[KMS_SET_PARTS_MAX * AT_SET_PROPS];
	uint32_t blobs[KMS_SET_PARTS_MAX] = { 0 };
	int nobj = 0, np = 0, made = 0;
	bool ok = true;
	for (int i = 0; i < n && ok; i++) {
		const KmsSetPart *s = &parts[i];
		AtCrtc *c = at_crtc(at, s->crtc);
		/* The connector's CRTC_ID, and its link's state put back to GOOD (0)
		 * where the driver has one: a link that failed its training (i915's
		 * DisplayPort) is BAD until a set says GOOD, which is the full mode
		 * set that trains it again; already GOOD it changes nothing. One walk
		 * for both. */
		static const char *const CONN_PROPS[2] = { "CRTC_ID", "link-status" };
		uint32_t cp[2];
		uint64_t cv[2];
		at_props(at->fd, s->connector, DRM_MODE_OBJECT_CONNECTOR, CONN_PROPS,
				 2, cp, cv);
		const uint32_t conn_crtc = cp[0], link = cp[1];
		if (!c || !conn_crtc || !s->fb || !s->mode || s->src_w <= 0 ||
			s->src_h <= 0 || s->conn_n < 0 || s->conn_n > KMS_SET_CONN_PROPS) {
			/* The table's answer, not the kernel's: errno 0 tells the
			 * caller the atomic path never ran, so a stale value is not
			 * taken for the ioctl's. */
			errno = 0;
			ok    = false;
			break;
		}
		struct drm_mode_create_blob blob = {
			.data   = kms_ptr((void *)s->mode),
			.length = (uint32_t)sizeof *s->mode,
		};
		if (at_ioctl(at->fd, DRM_IOCTL_MODE_CREATEPROPBLOB, &blob) < 0) {
			ok = false;
			break;
		}
		blobs[made++] = blob.blob_id;
		/* The CRTC takes its place in the mode; the plane its source in
		 * 16.16 fixed point and its destination in pixels, both at the
		 * origin. */
		const uint64_t w  = (uint64_t)s->mode->hdisplay;
		const uint64_t h  = (uint64_t)s->mode->vdisplay;
		const uint64_t sw = (uint64_t)s->src_w, sh = (uint64_t)s->src_h;
		uint32_t colour = 0;
		for (int q = 0; q < AT_COLOUR; q++)
			colour += c->colour[q] != 0;
		const uint32_t o[3] = { s->crtc, s->connector, c->plane_id };
		const uint32_t k[3] = {
			2 + colour, (link ? 2u : 1u) + (uint32_t)s->conn_n, 10
		};
		const uint32_t pr[13] = {
			c->active, c->mode_id,
			conn_crtc,
			c->p_crtc_id, c->p_fb_id,
			c->p_src_x, c->p_src_y, c->p_src_w, c->p_src_h,
			c->p_crtc_x, c->p_crtc_y, c->p_crtc_w, c->p_crtc_h,
		};
		const uint64_t va[13] = {
			1, blob.blob_id,
			s->crtc,
			s->crtc, s->fb,
			0, 0, sw << 16, sh << 16,
			0, 0, w, h,
		};
		for (int j = 0; j < 3; j++, nobj++) {
			objs[nobj]   = o[j];
			counts[nobj] = k[j];
		}
		for (int j = 0; j < 13; j++, np++) {
			props[np] = pr[j];
			vals[np]  = va[j];
			/* The CRTC's others, in its place after its MODE_ID. */
			for (int q = 0; j == 1 && q < AT_COLOUR; q++)
				if (c->colour[q]) {
					props[++np] = c->colour[q];
					vals[np]    = 0;
				}
			/* The connector's others, in its place after its CRTC_ID. */
			if (j == 2 && link) {
				props[++np] = link;
				vals[np]    = 0;
			}
			for (int q = 0; j == 2 && q < s->conn_n; q++) {
				props[++np] = s->conn_props[q];
				vals[np]    = s->conn_vals[q];
			}
		}
		if (how & KMS_COMMIT_NO_CURSOR)
			(void)at_cursor_off(c, objs, counts, props, vals, &nobj, &np);
	}
	/* No TEST_ONLY first: a commit the driver refuses applies nothing, so
	 * the refusal already comes before the screen changes, and the check is
	 * the cost -- 13 ms of amdgpu's bandwidth validation on elitebook, which
	 * asking it first pays twice. */
	if (ok)
		ok = at_commit_how(at, how, stamp, objs, counts, props, vals, nobj);
	const int err = errno;
	for (int i = 0; i < made; i++) {
		struct drm_mode_destroy_blob db = { .blob_id = blobs[i] };
		at_ioctl(at->fd, DRM_IOCTL_MODE_DESTROYPROPBLOB, &db);
	}
	errno = err;
	return ok;
}

bool kms_atomic_flip(struct KmsAtomic *at, uint32_t crtc, uint32_t fb,
					 uint64_t stamp)
{
	AtCrtc *c = at_crtc(at, crtc);
	if (!c || !fb) {
		errno = 0; /* the table has no answer; the legacy fallback's is kept */
		return false;
	}
	const uint32_t objs[1]   = { c->plane_id };
	const uint32_t counts[1] = { 2 };
	const uint32_t props[2]  = { c->p_crtc_id, c->p_fb_id };
	const uint64_t vals[2]   = { crtc, fb };
	/* Every flip is non-blocking. A blocking one would keep the render thread
	 * in the ioctl until the plane is programmed -- up to a refresh under
	 * vsync -- and the CRTC's other commits, the cursor's on the pump thread
	 * included, behind it in the kernel. The caller waits for the completion
	 * event itself (flip_wait()), and a flip still pending on the CRTC is
	 * EBUSY, which the caller takes as a frame dropped under vsync and as one
	 * to hold again without (hold_again()). */
	const uint32_t flags = DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_ATOMIC_NONBLOCK;
	return at_commit(at, flags, stamp, objs, counts, props, vals, 1);
}

bool kms_atomic_unbind(struct KmsAtomic *at, uint32_t crtc,
					   const uint32_t *connectors, int nconn)
{
	AtCrtc *c = at_crtc(at, crtc);
	if (!c || nconn < 0 || nconn > AT_MAX_CONNS) {
		errno = 0; /* the table's answer, as kms_atomic_set_many()'s */
		return false;
	}
	/* The CRTC off with its mode cleared -- the kernel refuses a CRTC
	 * switched off while its old MODE_ID is still named (EINVAL, amdgpu
	 * 7.0, 2026-11-26) -- its primary and cursor planes emptied and
	 * unbound, and every connector still on it unbound, a connector
	 * without the CRTC_ID property left out. A CRTC's enable must match
	 * whether it has any connector (drm_atomic_helper_check_modeset), so
	 * one left bound refuses the commit, and a CRTC here can have more
	 * than one: Mesa's WSI leaves a connector bound as the window takes
	 * another's mode. A plane left on a CRTC the commit switches off is
	 * refused for the same reason, and the cursor's hide runs on the pump
	 * thread, which may not have got there first. */
	/* Six properties at most before the connectors -- the CRTC's two, the
	 * primary plane's two, the cursor plane's two -- and one a connector. */
	uint32_t objs[3 + AT_MAX_CONNS], counts[3 + AT_MAX_CONNS];
	uint32_t props[6 + AT_MAX_CONNS];
	uint64_t vals[6 + AT_MAX_CONNS] = { 0 };
	int n = 0, p = 0;
	objs[n]    = crtc;
	counts[n]  = 2;
	props[p++] = c->active;
	props[p++] = c->mode_id;
	n++;
	objs[n]    = c->plane_id;
	counts[n]  = 2;
	props[p++] = c->p_crtc_id;
	props[p++] = c->p_fb_id;
	n++;
	if (c->cursor_plane && c->c_crtc_id && c->c_fb_id) {
		objs[n]    = c->cursor_plane;
		counts[n]  = 2;
		props[p++] = c->c_crtc_id;
		props[p++] = c->c_fb_id;
		n++;
	}
	for (int i = 0; i < nconn; i++) {
		uint64_t cv;
		const uint32_t conn_crtc = at_prop(
			at->fd, connectors[i], DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", &cv);
		if (!conn_crtc)
			continue; /* a connector without the property is left out */
		objs[n]    = connectors[i];
		counts[n]  = 1;
		props[p++] = conn_crtc;
		n++;
	}
	return at_commit(at, DRM_MODE_ATOMIC_ALLOW_MODESET, 0, objs, counts, props,
					 vals, n);
}

bool kms_atomic_crtc_off(struct KmsAtomic *at, uint32_t crtc, unsigned how)
{
	AtCrtc *c = at_crtc(at, crtc);
	if (!c) {
		errno = 0;
		return false;
	}
	uint32_t objs[3]   = { crtc, c->plane_id };
	uint32_t counts[3] = { 1, 2 };
	uint32_t props[5]  = { c->active, c->p_crtc_id, c->p_fb_id };
	uint64_t vals[5]   = { 0, 0, 0 };
	int nobj = 2, np = 3;
	if (how & KMS_COMMIT_NO_CURSOR)
		(void)at_cursor_off(c, objs, counts, props, vals, &nobj, &np);
	/* No event: a CRTC switched off has no vblank to send one at. */
	return at_commit_how(at, how & ~(unsigned)KMS_COMMIT_EVENT, 0, objs, counts,
						 props, vals, nobj);
}

uint32_t kms_atomic_primary(struct KmsAtomic *at, uint32_t crtc)
{
	const AtCrtc *c = at_crtc(at, crtc);
	return c ? c->plane_id : 0;
}

bool kms_atomic_cursor_at(struct KmsAtomic *at, uint32_t crtc)
{
	AtCrtc *c = at_crtc(at, crtc);
	return c && c->cursor_plane;
}

bool kms_atomic_cursor_set(struct KmsAtomic *at, uint32_t crtc, uint32_t fb,
						   int x, int y, uint32_t w, uint32_t h, bool wait)
{
	AtCrtc *c = at_crtc(at, crtc);
	if (!c || !c->cursor_plane || !fb)
		return false;
	const uint32_t objs[1]   = { c->cursor_plane };
	const uint32_t counts[1] = { 10 };
	const uint32_t props[10] = {
		c->c_crtc_id, c->c_fb_id, c->c_src_x, c->c_src_y, c->c_src_w,
		c->c_src_h, c->c_crtc_x, c->c_crtc_y, c->c_crtc_w, c->c_crtc_h,
	};
	const uint64_t vals[10] = {
		crtc, fb, 0, 0, (uint64_t)w << 16, (uint64_t)h << 16,
		(uint64_t)(int64_t)x, (uint64_t)(int64_t)y, w, h,
	};
	/* A cursor move is not vsync-locked: on the copy path it must not wait the
	 * vblank, or a motion keeps the pump thread in the ioctl for up to a
	 * frame, which is the lag the cursor had; NONBLOCK returns once the kernel
	 * has taken the commit, as an async flip does. On the display path it is
	 * instead made synchronous (`wait`), so no commit of ours is left pending
	 * on the CRTC for Mesa's page flip to be refused on
	 * (kms_atomic_cursor_set()'s header says what that costs). */
	return at_commit(at, wait ? 0 : DRM_MODE_ATOMIC_NONBLOCK, 0, objs, counts,
					 props, vals, 1);
}

bool kms_atomic_cursor_off(struct KmsAtomic *at, uint32_t crtc, bool wait)
{
	AtCrtc *c = at_crtc(at, crtc);
	if (!c || !c->cursor_plane)
		return false;
	const uint32_t objs[1]   = { c->cursor_plane };
	const uint32_t counts[1] = { 2 };
	const uint32_t props[2]  = { c->c_crtc_id, c->c_fb_id };
	const uint64_t vals[2]   = { 0, 0 };
	/* And the hide, for the same two reasons. */
	return at_commit(at, wait ? 0 : DRM_MODE_ATOMIC_NONBLOCK, 0, objs, counts,
					 props, vals, 1);
}
