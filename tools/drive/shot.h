/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A picture, read for the checks that ask what a window shows:
 * white_fraction() and content_black_pct() from environment.py, and the row
 * a still frame is told by. Every picture a round takes is a PNG -- the
 * port's, the Screenshot portal's, an agent's -- and the machine has
 * ImageMagick for the first two already (x11_driver.capture() runs `import`);
 * the PPM it is read through is what kms_grab.py writes of a scanout, so one
 * reader serves both.
 *
 * A subprocess and not a decoder: no zlib on a tool's link line, and the
 * same escape hatch the tree names for everything that would be a library.
 */
#ifndef FNL_DRIVE_SHOT_H
#define FNL_DRIVE_SHOT_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
	int            w, h;
	unsigned char *p; /* RGB, three bytes a pixel */
} Pic;

/* The picture at `path`, as RGB. False where ImageMagick is not there or the
 * file is not one it reads. */
bool pic_load(const char *path, Pic *pic);
void pic_free(Pic *pic);

/* The share of row `y` that is white, as white_fraction(): every channel
 * above 235, which no part of the scene is. -1 where the row is not there. */
double pic_white_share(const Pic *pic, int y);
/* How much of the window below `top` is black, per cent, as
 * content_black_pct(): five rows, every seventh pixel. -1 where no pixel was
 * in the picture. */
double pic_black_pct(const Pic *pic, int top);
/* `w` pixels of row `y` from `x`, into `out` (RGB); false off an edge. */
bool pic_row(const Pic *pic, int x, int y, int w, unsigned char *out);

#endif /* FNL_DRIVE_SHOT_H */
