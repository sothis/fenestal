/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Pictures as RGB, through ImageMagick's PPM. See shot.h for why the tool
 * runs it rather than links a decoder.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shot.h"

/* One whitespace-separated header word, a `#` comment skipped where it
 * stands. The delimiter after the word is consumed, which is what leaves the
 * first byte of a P6's pixels next. */
static bool word(FILE *f, char *out, size_t n)
{
	int c;
	do {
		c = fgetc(f);
		if (c == '#')
			while (c != EOF && c != '\n')
				c = fgetc(f);
	} while (c != EOF && isspace((unsigned char)c));
	if (c == EOF)
		return false;
	size_t i = 0;
	while (c != EOF && !isspace((unsigned char)c) && c != '#') {
		if (i + 1 < n)
			out[i++] = (char)c;
		c = fgetc(f);
	}
	out[i] = '\0';
	if (c == '#')
		ungetc(c, f); /* the next word() reads the comment away */
	return true;
}

/* A binary P6 read into `pic`: the header the two writers here emit, a line
 * each, and the bytes after it. */
static bool read_ppm(FILE *f, Pic *pic)
{
	char magic[8], ws[16], hs[16], max[16];
	if (!word(f, magic, sizeof magic) || strcmp(magic, "P6") != 0)
		return false;
	if (!word(f, ws, sizeof ws) || !word(f, hs, sizeof hs) ||
		!word(f, max, sizeof max))
		return false;
	const int w = atoi(ws), h = atoi(hs);
	if (w <= 0 || h <= 0 || atoi(max) != 255 || w > 32768 || h > 32768)
		return false;
	unsigned char *p = malloc((size_t)w * (size_t)h * 3);
	if (!p)
		return false;
	if (fread(p, 1, (size_t)w * (size_t)h * 3, f) !=
		(size_t)w * (size_t)h * 3) {
		free(p);
		return false;
	}
	pic->w = w;
	pic->h = h;
	pic->p = p;
	return true;
}

/* The decoder for a file by its first bytes, or NULL where it is none of the
 * pictures a round takes. ImageMagick is told it: left to look, it goes by
 * what the file holds, which for some is another machine's to choose, and
 * among what it knows are languages of drawing with an interpreter each. */
static const char *kind_of(const char *path)
{
	unsigned char head[8] = { 0 };
	FILE         *f       = fopen(path, "rb");
	if (!f)
		return NULL;
	const size_t n = fread(head, 1, sizeof head, f);
	fclose(f);
	if (n == sizeof head && !memcmp(head, "\x89PNG\r\n\x1a\n", sizeof head))
		return "png";
	if (n == sizeof head && !memcmp(head, "P6", 2))
		return "ppm";
	if (n == sizeof head && !memcmp(head, "BM", 2))
		return "bmp";
	return NULL;
}

bool pic_load(const char *path, Pic *pic)
{
	memset(pic, 0, sizeof *pic);
	const char *kind = kind_of(path);
	if (!kind)
		return false;
	/* ImageMagick 6's name and 7's: a machine has one of them, and the
	 * portal's pictures and a scanout's both come through the same reader. */
	static const char *const TOOL[] = { "convert", "magick" };
	for (size_t i = 0; i < sizeof TOOL / sizeof TOOL[0]; i++) {
		/* A path with a quote in it is not a path this tree makes; the
		 * single quotes are the shell's and the tool is the harness's. The
		 * buffer is the path's own length, so nothing here can truncate. */
		const size_t need = strlen(TOOL[i]) + strlen(path) + 48;
		char        *cmd  = malloc(need);
		if (!cmd)
			return false;
		snprintf(cmd, need, "%s '%s:%s' ppm:- 2>/dev/null", TOOL[i], kind,
				 path);
		FILE *f = popen(cmd, "r");
		free(cmd);
		if (!f)
			continue;
		const bool ok = read_ppm(f, pic);
		if (pclose(f) == 0 && ok)
			return true;
		free(pic->p);
		memset(pic, 0, sizeof *pic);
	}
	return false;
}

void pic_free(Pic *pic)
{
	if (!pic)
		return;
	free(pic->p);
	pic->p = NULL;
	pic->w = pic->h = 0;
}

double pic_white_share(const Pic *pic, int y)
{
	if (!pic || !pic->p || y < 0 || y >= pic->h || pic->w < 1)
		return -1.0;
	const unsigned char *row = pic->p + (size_t)y * (size_t)pic->w * 3;
	int                  white = 0;
	for (int x = 0; x < pic->w; x++) {
		const unsigned char *q = row + (size_t)x * 3;
		if (q[0] > 235 && q[1] > 235 && q[2] > 235)
			white++;
	}
	return (double)white / (double)pic->w;
}

double pic_black_pct(const Pic *pic, int top)
{
	if (!pic || !pic->p || pic->w < 8 || pic->h < top + 8)
		return 0.0;
	int black = 0, tot = 0;
	for (int k = 1; k <= 5; k++) {
		const int y = top + (pic->h - top) * k / 6;
		const unsigned char *row = pic->p + (size_t)y * (size_t)pic->w * 3;
		for (int x = 0; x < pic->w; x += 7) {
			const unsigned char *q = row + (size_t)x * 3;
			tot++;
			if (q[0] < 12 && q[1] < 12 && q[2] < 12)
				black++;
		}
	}
	return tot ? 100.0 * (double)black / (double)tot : -1.0;
}

bool pic_row(const Pic *pic, int x, int y, int w, unsigned char *out)
{
	if (!pic || !pic->p || y < 0 || y >= pic->h || x < 0 || w < 0 ||
		x + w > pic->w)
		return false;
	memcpy(out, pic->p + ((size_t)y * (size_t)pic->w + (size_t)x) * 3,
		   (size_t)w * 3);
	return true;
}
