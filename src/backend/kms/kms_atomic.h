/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * KMS's atomic commits: the mode set, the page flip, an output unbound and a
 * CRTC switched off -- each one DRM_IOCTL_MODE_ATOMIC over the CRTC, the
 * connector and the primary plane together, in place of the legacy SETCRTC
 * and PAGE_FLIP (kms_atomic.c). A commit that names several objects is one
 * transaction, so a mode set and the connector that shows it land together
 * and a refusal leaves neither half applied. Opaque here: kms.c sees that it
 * worked, and no DRM type. DESIGN *KMS: no window server*.
 *
 * One call stays out of it deliberately. The display path darkens an output
 * it leaves by setting the connector's DPMS off, which keeps the connector
 * bound to its CRTC, since Mesa takes a bound connector's CRTC and the
 * primary plane it chose first (kms_output_off()). The atomic unbind lets
 * the connector go with the CRTC, so that one remains a property set.
 */

#ifndef FNL_KMS_ATOMIC_H
#define FNL_KMS_ATOMIC_H

#include <stdbool.h>
#include <stdint.h>

struct drm_mode_modeinfo;

/* A pointer as the ioctl structs' `__u64` field takes it. The kernel's
 * address is 64-bit whatever the machine's word is, so the conversion is to
 * `uint64_t` directly, in one place. DESIGN *Cross-compiling for ARM Linux* has
 * the warnings a host's headers made of a `uintptr_t` here.
 *
 * `void *` and not `const void *`, though every caller has a `const` array:
 * clang reads the qualifier through the call into the caller's object and
 * says an uninitialised one is read (kms.c's one-mode probes), where the
 * cast the kernel's `__u64` field wants is the one place the qualifier ends.
 * Here rather than in kms_state.h, which this layer names no type of. */
static inline uint64_t kms_ptr(void *p)
{
	return (uint64_t)p;
}

/* The card's atomic state: its CRTCs, each with the primary plane that drives
 * it and the properties a commit names, read once at open. NULL where the
 * driver takes no atomic, and the backend then makes the legacy calls it made
 * before. */
struct KmsAtomic;

/* Enable the atomic client capability on `fd` and read the card's CRTCs and
 * primary planes. NULL where the driver offers no atomic, or no CRTC has a
 * primary plane to set a mode through. */
struct KmsAtomic *kms_atomic_enable(int fd);
void              kms_atomic_disable(struct KmsAtomic *at);

/* How kms_atomic_set() and kms_atomic_crtc_off() commit.
 *
 * Without KMS_COMMIT_WAIT the call returns once the commit is queued, and
 * the screen changes at the vblank. The kernel's state is the new one at
 * once, so the framebuffers it replaces may be removed straight after: they
 * are kept until the vblank, and are on no plane as far as a removal is
 * concerned. It is for a commit nothing of this program's follows on the
 * CRTC -- the console given back at close -- and one still pending there
 * makes it wait after all.
 *
 * KMS_COMMIT_NO_CURSOR takes the CRTC's cursor plane off in the same
 * commit, where the CRTC has one (kms_atomic_cursor_at()): taken off by a
 * commit of its own just before, it left the CRTC busy until the vblank,
 * and the commit after it a vblank behind.
 *
 * KMS_COMMIT_EVENT queues the commit as without KMS_COMMIT_WAIT, asks for a
 * flip event carrying `stamp` when it completes, and never waits: a commit
 * still pending on the CRTC is EBUSY. It is the copy path's mode set, which
 * the caller waits out by its event with no lock of this file's held. One
 * waited out here held the lock -- and every other window's flips and
 * cursor commits behind it -- for as long as the kernel took, a DisplayPort
 * link trained included; one queued holds it for the kernel's check alone. */
enum {
	KMS_COMMIT_WAIT      = 1u << 0,
	KMS_COMMIT_NO_CURSOR = 1u << 1,
	KMS_COMMIT_EVENT     = 1u << 2,
};

/* `mode` on `crtc` and its primary plane, showing `fb`, `connector` bound to
 * the CRTC: one commit. The mode travels as a property blob of its own,
 * freed once the commit has issued. False where the kernel refused it, as a
 * legacy set would have. `how` is KMS_COMMIT_*. */
bool kms_atomic_set(struct KmsAtomic *at, uint32_t connector, uint32_t crtc,
					const struct drm_mode_modeinfo *mode, uint32_t fb,
					unsigned how);
/* The same, the plane reading `src_w` by `src_h` of `fb` from its origin and
 * scaling it to the mode's size: the copy path's squeeze (FnlAspect). A
 * driver whose plane will not scale by that much refuses the commit.
 * `stamp` is the event's user_data under KMS_COMMIT_EVENT. */
bool kms_atomic_set_src(struct KmsAtomic *at, uint32_t connector,
						uint32_t crtc, const struct drm_mode_modeinfo *mode,
						uint32_t fb, int src_w, int src_h, unsigned how,
						uint64_t stamp);
/* The most connector properties a part carries beside CRTC_ID and the
 * link's state: the colour statement's three (max bpc, Colorspace,
 * HDR_OUTPUT_METADATA). */
#define KMS_SET_CONN_PROPS 3
/* One CRTC's part of a mode set, as kms_atomic_set_src() takes it, and
 * connector properties set in the same commit (`conn_n` of them, by id):
 * set alone, each is a commit of its own, and a mode set where the driver
 * makes one of a change of colourimetry or metadata. */
typedef struct {
	uint32_t connector, crtc, fb;
	const struct drm_mode_modeinfo *mode;
	int src_w, src_h;
	uint32_t conn_props[KMS_SET_CONN_PROPS];
	uint64_t conn_vals[KMS_SET_CONN_PROPS];
	int      conn_n;
} KmsSetPart;
/* The most parts one commit takes: the windows a card's CRTCs could hold
 * at once, as this backend opens them. */
#define KMS_SET_PARTS_MAX 4
/* `n` parts, each as kms_atomic_set_src() sets its one, in one commit: the
 * kernel programs them together, where two commits made one after the
 * other each hold the other CRTC's flips behind it (amdgpu, DESIGN *Each
 * window sets its own mode*). Under KMS_COMMIT_EVENT each CRTC's
 * completion carries `stamp` and its own CRTC id. All or none. */
bool kms_atomic_set_many(struct KmsAtomic *at, const KmsSetPart *parts, int n,
						 unsigned how, uint64_t stamp);

/* The colour tables every set above takes off its CRTC, each by a set of its
 * own: for the legacy mode set, which names no property. */
void kms_colour_clear(int fd, uint32_t crtc);

/* `fb` onto the CRTC's active primary plane by a page flip, `stamp` the
 * event's user_data, at the vblank: nothing of this library tears (DESIGN
 * *Vsync off holds the newest frame*). The CRTC must already be lit
 * (kms_atomic_set()); this moves the plane alone. */
bool kms_atomic_flip(struct KmsAtomic *at, uint32_t crtc, uint32_t fb,
					 uint64_t stamp);

/* An output the window left, the copy path's: its CRTC switched off with its
 * mode cleared, its planes emptied and unbound, and every connector the
 * caller found still on the CRTC unbound -- one commit, what SETCRTC with no
 * framebuffer did. A CRTC's enable must match whether it has any connector
 * (`drm_atomic_helper_check_modeset`), and one switched off with its old
 * MODE_ID still named is refused too (EINVAL, amdgpu 7.0, 2026-11-26). */
bool kms_atomic_unbind(struct KmsAtomic *at, uint32_t crtc,
					   const uint32_t *connectors, int nconn);

/* A CRTC switched off with its primary plane emptied and its connectors left
 * as they are: the console's where it will not come back, and a CRTC the open
 * found lit but the window never reached. `how` as kms_atomic_set()'s. */
bool kms_atomic_crtc_off(struct KmsAtomic *at, uint32_t crtc, unsigned how);

/* The cursor plane over `crtc`: whether it has one, the glyph `fb` put on it
 * with its top-left at (x, y) in pixels, and it emptied. False where the CRTC
 * has no cursor plane, and the legacy DRM_IOCTL_MODE_CURSOR is then kept.
 *
 * `wait` makes the commit synchronous: it is programmed before the call
 * returns, so none is left pending on the CRTC. The display path needs that:
 * Mesa's display WSI flips on the same CRTC through a dup of this descriptor,
 * and a NONBLOCK commit of ours still in flight when Mesa's page flip is
 * issued stops the kernel taking that flip (a commit is already pending on
 * the CRTC), which Mesa reports as a lost surface and rebuilds. Our own cursor
 * commits were seen refused with EBUSY in those rounds, the same collision
 * from the other side. The copy path flips through this table under
 * at_commit's lock, so a pending commit there is nobody else's: a blocking
 * cursor commit would sit out a vblank behind the render thread's flip, which
 * is the lag f035cb9 took out. */
bool kms_atomic_cursor_at(struct KmsAtomic *at, uint32_t crtc);
/* The primary plane that drives `crtc`, or 0 where the table has none. */
uint32_t kms_atomic_primary(struct KmsAtomic *at, uint32_t crtc);
bool kms_atomic_cursor_set(struct KmsAtomic *at, uint32_t crtc, uint32_t fb,
						   int x, int y, uint32_t w, uint32_t h, bool wait);
bool kms_atomic_cursor_off(struct KmsAtomic *at, uint32_t crtc, bool wait);

#endif /* FNL_KMS_ATOMIC_H */
