/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The console backend's display parser: a monitor's EDID and the modes it
 * offers, with no ioctl and so replayable from bytes. The input is both an
 * EDID (the first KMS_EDID_MAX bytes) and, after its first byte, the raw
 * fields of up to KMS_MAX_MODES connector modes, which the parser sorts and
 * probes; output_fit_probe()'s arithmetic runs on those hosts' bytes too.
 */

#include "core/app.h"

#include "backend/kms/kms_edid.h"
#include "fuzz.h"

static uint32_t take32(const uint8_t *d, size_t n, size_t *off)
{
	uint32_t v = 0;
	for (int k = 0; k < 4; k++) {
		const uint32_t b = *off < n ? d[(*off)++] : 0u;
		v |= b << (8 * k);
	}
	return v;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	if (size == 0)
		return 0;
	const size_t en = size > KMS_EDID_MAX ? KMS_EDID_MAX : size;
	unsigned     lum = 0;
	KmsLight     light;
	(void)kms_edid_hdr_ok(data, en, &lum, &light);
	KmsEdidScan scan;
	kms_edid_scan(data, en, &scan);

	if (size >= 3)
		(void)kms_cta_blocks_end(data);
	struct drm_mode_modeinfo modes[KMS_MAX_MODES];
	const int                 count =
		size > 1 ? 1 + (int)(data[0] % KMS_MAX_MODES) : 1;
	size_t off = 1;
	memset(modes, 0, sizeof modes);
	for (int i = 0; i < count; i++) {
		struct drm_mode_modeinfo *m = &modes[i];
		m->hdisplay    = (uint16_t)take32(data, size, &off);
		m->vdisplay    = (uint16_t)take32(data, size, &off);
		m->htotal      = (uint16_t)take32(data, size, &off);
		m->vtotal      = (uint16_t)take32(data, size, &off);
		m->clock       = take32(data, size, &off);
		m->vrefresh    = take32(data, size, &off);
		m->flags       = take32(data, size, &off);
		m->type        = take32(data, size, &off);
	}
	KmsOutput o;
	memset(&o, 0, sizeof o);
	if (kms_modes_read(&o, modes, (uint32_t)count)) {
		const uint32_t type =
			data[0] & 1u ? DRM_MODE_CONNECTOR_HDMIA
						  : DRM_MODE_CONNECTOR_DisplayPort;
		kms_output_fit_probe(&o, data, en, type, (data[0] & 2u) != 0);
	}
	return 0;
}
