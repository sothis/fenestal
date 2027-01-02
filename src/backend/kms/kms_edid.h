/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What a monitor says of itself -- its EDID's blocks and the connector's
 * modes, read with no ioctl and so replayable by tools/fuzz/fuzz_edid.c --
 * and what a mode does on it beside being set (output_fit_probe()).
 */
#ifndef FNL_KMS_EDID_H
#define FNL_KMS_EDID_H

#include "core/app.h"
#include "backend/kms/kms_state.h"

/* The longest EDID read: 256 blocks, the most a base block's count and
 * HF-EEODB's can name, at 128 bytes. */
#define KMS_EDID_MAX (256u * 128u)

unsigned int kms_refresh_off(const struct drm_mode_modeinfo *m,
							 unsigned int want);
bool kms_mode_same(const struct drm_mode_modeinfo *x,
				   const struct drm_mode_modeinfo *y);
int  kms_cta_blocks_end(const unsigned char *x);
bool kms_edid_hdr_ok(const unsigned char *e, size_t n, unsigned *max_lum,
					 KmsLight *light);
typedef struct {
	bool     tv_overscan, it_underscan;
	unsigned vmin, vmax, hmin, hmax; /* Hz, kHz */
	uint32_t clock_khz;
} KmsEdidScan;
void kms_edid_scan(const unsigned char *e, size_t n, KmsEdidScan *s);
bool kms_modes_read(KmsOutput *o, const struct drm_mode_modeinfo *in,
					uint32_t n);
void kms_output_fit_probe(KmsOutput *o, const unsigned char *edid, size_t n,
						  uint32_t type, bool vrr);

#endif /* FNL_KMS_EDID_H */
