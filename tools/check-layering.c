/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Does the src/ split actually hold?
 *
 * The claimed shape: core/ knows no backend and no renderer, backend/<b>/
 * knows exactly one windowing system -- or, for kms, the kernel's display
 * and input interfaces -- and no graphics API, and renderer/<r>/ knows
 * exactly one graphics API and no windowing system. Anything crossing those
 * lines goes through the two vtables -- FnlBackendVtbl in backend.h,
 * FnlRendererVtbl in renderer.h.
 *
 * Neither the compiler nor the linker objects when it does not hold: a
 * build with one backend configured links fine with core/ reaching straight
 * into it. So this counts the references and prints a table.
 *
 * Comments are stripped first, since the tree's prose names the APIs it
 * forbids. An include is looked at apart and by its path, being how one layer
 * reaches into another that no name of an API's shows: a header below a
 * backend's or a renderer's directory is that directory's alone, bar a
 * renderer's bridges, the surface_* files. Objective-C is read as C is: its
 * comments are C's, and its #imports are includes of another spelling.
 *
 * Two prefixes are ambiguous and are not silently resolved: VK_ is Vulkan's
 * constants and also Win32's virtual keys, and WM_ is Win32's window
 * messages and also the ICCCM atoms every X11 client interns by name. So
 * the APIs are matched on what nothing else spells, and the two prefixes
 * are counted into columns of their own that are reported and never fail
 * the check.
 *
 *     build/<group>/<tree>/<variant>/check-layering
 *
 * Exit status is 1 when a forbidden reference survives, so it can gate a
 * commit.
 */
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROOT_MAX 4096
static char root[ROOT_MAX];

/* The tree's top: this program lives four directories under it,
 * build/<group>/<tree>/<variant>/. */
static void root_of(const char *argv0)
{
	/* PATH_MAX: glibc's fortify refuses a smaller buffer for realpath. */
	char self[4096];
	if (!realpath(argv0, self))
		snprintf(self, sizeof self, "%s", argv0);
	char *slash = strrchr(self, '/');
	for (int k = 0; k < 5 && slash; k++) {
		*slash = '\0';
		slash  = strrchr(self, '/');
	}
	snprintf(root, sizeof root, "%s", self);
}

/* The file at `path` read whole, or NULL. */
static char *read_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p) {
		fclose(f);
		return NULL;
	}
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q) {
				free(p);
				fclose(f);
				return NULL;
			}
			p = q;
		}
		const size_t got = fread(p + n, 1, 4096, f);
		n += got;
		if (got < 4096)
			break;
	}
	fclose(f);
	p[n] = '\0';
	return p;
}

/* An include of a header that is another layer's own, by the file that has
 * it. */
typedef struct {
	char dir[256];
	char file[256];
	char path[256];
} Crossing;
static Crossing crossings[256];
static int      ncross;

/* One #include line's path against the layers. A state header is what
 * completes App's opaque pointers, and what is read through one is spelled
 * like anything of core's, so the names below never show it. src/backend's
 * own files are the backends' together, and the pads' evdev reader's. */
static void include_seen(const char *dir, const char *file, const char *line,
						 size_t len)
{
	const char *q = memchr(line, '"', len);
	const char *e =
		q ? memchr(q + 1, '"', len - (size_t)(q + 1 - line)) : NULL;
	if (!e)
		return;
	char path[256], owner[256];
	snprintf(path, sizeof path, "src/%.*s", (int)(e - q - 1), q + 1);
	const bool backend = !strncmp(path, "src/backend/", 12);
	if (!backend && strncmp(path, "src/renderer/", 13) != 0)
		return;
	snprintf(owner, sizeof owner, "%s", path);
	*strrchr(owner, '/') = '\0';
	if (!strcmp(owner, dir))
		return;
	if (!strcmp(owner, "src/backend") &&
		(!strncmp(dir, "src/backend/", 12) || !strcmp(dir, "src/pad")))
		return;
	if (backend && !strncmp(dir, "src/renderer/", 13) &&
		!strncmp(file, "surface_", 8))
		return;
	if (ncross < (int)(sizeof crossings / sizeof crossings[0])) {
		snprintf(crossings[ncross].dir, sizeof crossings[0].dir, "%s", dir);
		snprintf(crossings[ncross].file, sizeof crossings[0].file, "%s",
				 file);
		snprintf(crossings[ncross].path, sizeof crossings[0].path, "%s",
				 path);
	}
	ncross++;
}

/* Comments out, string and character literals kept whole, the #include and
 * #import lines removed once include_seen() has read them. A literal is
 * copied as it is because several say what a shader file is called and the
 * slash-star a pair of them makes would open a comment. */
static char *strip(const char *text, const char *dir, const char *file)
{
	const size_t n   = strlen(text);
	char        *out = malloc(n + 1);
	size_t       at  = 0, i = 0;
	if (!out)
		return NULL;
	while (i < n) {
		const char c = text[i];
		if (c == '/' && i + 1 < n && text[i + 1] == '*') {
			const char *end = strstr(text + i + 2, "*/");
			i               = end ? (size_t)(end - text) + 2 : n;
		} else if (c == '"' || c == '\'') {
			out[at++] = c;
			i++;
			while (i < n) {
				out[at++] = text[i];
				if (text[i] == '\\' && i + 1 < n) {
					out[at++] = text[i + 1];
					i += 2;
					continue;
				}
				i++;
				if (text[i - 1] == c)
					break;
			}
		} else {
			out[at++] = c;
			i++;
		}
	}
	out[at] = '\0';
	/* The include and import lines, one per line, anywhere in the text. */
	size_t w = 0, r = 0;
	while (r < at) {
		size_t start = r;
		while (r < at && out[r] != '\n')
			r++;
		const size_t len = r - start;
		/* ^[ \t]*#[ \t]*(include|import) */
		size_t k = start;
		while (k < start + len && (out[k] == ' ' || out[k] == '\t'))
			k++;
		bool directive = false;
		if (k < start + len && out[k] == '#') {
			k++;
			while (k < start + len && (out[k] == ' ' || out[k] == '\t'))
				k++;
			if ((k + 7 <= start + len &&
				 !strncmp(out + k, "include", 7)) ||
				(k + 6 <= start + len && !strncmp(out + k, "import", 6)))
				directive = true;
		}
		if (directive)
			include_seen(dir, file, out + start, len);
		if (!directive && len) {
			memmove(out + w, out + start, len);
			w += len;
		}
		if (r < at) {
			if (!directive) {
				out[w++] = '\n';
			}
			r++;
		}
	}
	out[w] = '\0';
	return out;
}

/* `id` begins with `prefix` and has more of the word after it. */
static bool more(const char *id, const char *prefix)
{
	const size_t l = strlen(prefix);
	return !strncmp(id, prefix, l) && id[l] &&
		   ((id[l] >= 'a' && id[l] <= 'z') ||
			(id[l] >= 'A' && id[l] <= 'Z') ||
			(id[l] >= '0' && id[l] <= '9') || id[l] == '_');
}

static bool prefixed(const char *id, const char *prefix)
{
	return !strncmp(id, prefix, strlen(prefix)) &&
		   id[strlen(prefix)] &&
		   ((id[strlen(prefix)] >= 'a' && id[strlen(prefix)] <= 'z') ||
			(id[strlen(prefix)] >= 'A' && id[strlen(prefix)] <= 'Z') ||
			(id[strlen(prefix)] >= '0' && id[strlen(prefix)] <= '9') ||
			id[strlen(prefix)] == '_');
}

static bool one_of(const char *id, const char *const *list, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(id, list[i]))
			return true;
	return false;
}

static bool match_wayland(const char *id)
{
	return more(id, "wl_") || more(id, "xdg_") || more(id, "wp_") ||
		   more(id, "zwp_") || more(id, "zxdg_");
}

static bool match_x11(const char *id)
{
	/* xcb_\w+ or XCB_[A-Z]\w* */
	if (more(id, "xcb_"))
		return true;
	if (!strncmp(id, "XCB_", 4) && id[4] >= 'A' && id[4] <= 'Z')
		return true;
	return false;
}

static const char *const WIN32_EXACT[] = {
	"HWND",     "HINSTANCE",  "LRESULT",          "WPARAM",    "LPARAM",
	"MSG",      "ShowWindow", "SetWindowPos",     "SetCapture", "ReleaseCapture",
	"GetClientRect", "SetCursor", "BeginPaint",    "EndPaint",
	"SetForegroundWindow", "GetDpiForWindow", "GetWindowRect",
};
static const char *const WIN32_PREFIX[] = {
	"WNDCLASS",     "WS_",             "CreateWindowEx",  "DefWindowProc",
	"GetMessage",   "DispatchMessage", "MapVirtualKey",   "LoadCursor",
	"RegisterClassEx", "AdjustWindowRect", "PostMessage", "SendMessage",
	"SetWindowLongPtr", "GetWindowLongPtr",
};

static bool match_win32(const char *id)
{
	if (one_of(id, WIN32_EXACT, sizeof WIN32_EXACT / sizeof WIN32_EXACT[0]))
		return true;
	if (more(id, "WS_"))
		return true;
	for (size_t i = 0;
		 i < sizeof WIN32_PREFIX / sizeof WIN32_PREFIX[0]; i++)
		if (!strncmp(id, WIN32_PREFIX[i], strlen(WIN32_PREFIX[i])))
			return true;
	return false;
}

static bool match_vulkan(const char *id)
{
	/* Vk[A-Z]\w* or vk[A-Z]\w* */
	if (id[0] == 'V' && id[1] == 'k' && id[2] >= 'A' && id[2] <= 'Z')
		return true;
	if (id[0] == 'v' && id[1] == 'k' && id[2] >= 'A' && id[2] <= 'Z')
		return true;
	return false;
}

static bool match_d3d12(const char *id)
{
	return prefixed(id, "ID3D12") || prefixed(id, "IDXGI") ||
		   !strncmp(id, "D3D12", 5) || more(id, "DXGI_") || more(id, "D3D_") ||
		   !strncmp(id, "CreateDXGIFactory", 17);
}

static bool match_kms(const char *id)
{
	if (more(id, "drm_"))
		return true;
	if (!strncmp(id, "DRM_", 4) && id[4] >= 'A' && id[4] <= 'Z')
		return true;
	return !strncmp(id, "EVIOC", 5) || !strcmp(id, "input_event");
}

static const char *const COCOA[] = {
	"NSWindow", "NSView",      "NSEvent",   "NSApp",      "NSApplication",
	"NSApp",    "NSScreen",    "NSCursor",  "NSPasteboard", "NSMenu",
	"NSTrackingArea", "NSTextInput", "NSColor", "NSWorkspace",
	"NSResponder",
};
static const char *const COCOA_PREFIX[] = {
	"CGEvent", "CGWarp", "CGAssociate",
};

static bool match_cocoa(const char *id)
{
	for (size_t i = 0; i < sizeof COCOA / sizeof COCOA[0]; i++)
		if (!strncmp(id, COCOA[i], strlen(COCOA[i])))
			return true;
	for (size_t i = 0; i < sizeof COCOA_PREFIX / sizeof COCOA_PREFIX[0]; i++)
		if (!strncmp(id, COCOA_PREFIX[i], strlen(COCOA_PREFIX[i])))
			return true;
	return false;
}

static bool match_metal(const char *id)
{
	return prefixed(id, "MTL") || prefixed(id, "CAMetal");
}

static bool match_vk_amb(const char *id)
{
	return !strncmp(id, "VK_", 3) && id[3] >= 'A' && id[3] <= 'Z';
}

static bool match_wm_amb(const char *id)
{
	return !strncmp(id, "WM_", 3) && id[3] >= 'A' && id[3] <= 'Z';
}

typedef struct {
	const char *name;
	bool (*match)(const char *);
} Api;

static const Api APIS[] = {
	{ "wayland", match_wayland }, { "x11", match_x11 },
	{ "win32", match_win32 },     { "vulkan", match_vulkan },
	{ "d3d12", match_d3d12 },     { "kms", match_kms },
	{ "cocoa", match_cocoa },     { "metal", match_metal },
};
static const Api AMBIGUOUS[] = {
	{ "VK_?", match_vk_amb },
	{ "WM_?", match_wm_amb },
};

typedef struct {
	const char *dir;
	int         allowed; /* index into APIS, or -1 for none */
} Layer;

static const Layer ALLOWED[] = {
	{ "src/core", -1 },
	/* The audio streams: the system's sound service, which is no window
	 * server and no graphics API. */
	{ "src/audio", -1 },
	/* The gamepads and joysticks: the kernel's input interface on Linux and
	 * FreeBSD, which the kms column counts, and no window server. */
	{ "src/pad", 5 },
	{ "src/backend", -1 },
	{ "src/backend/wayland", 0 },
	{ "src/backend/x11", 1 },
	{ "src/backend/win32", 2 },
	{ "src/backend/kms", 5 },
	{ "src/backend/cocoa", 6 },
	{ "src/renderer/vulkan", 3 },
	{ "src/renderer/d3d12", 4 },
	{ "src/renderer/metal", 7 },
};
#define NLAYER ((int)(sizeof ALLOWED / sizeof ALLOWED[0]))
#define NAPI   ((int)(sizeof APIS / sizeof APIS[0]))
#define NAMB   ((int)(sizeof AMBIGUOUS / sizeof AMBIGUOUS[0]))

/* The one (directory, api) excused, by file: cocoa.m names the CAMetalLayer
 * and nothing else of Metal's, which is the window's own view. */
static bool excused(const char *dir, int api, const char *file)
{
	return !strcmp(dir, "src/backend/cocoa") && api == 7 &&
		   !strcmp(file, "cocoa.m");
}

typedef struct {
	char dir[256];
	char file[256];
	int  api;
	int  n;
} Failure;
static Failure failures[512];
static int     nfail;
static char    unmapped[64][256];
static int     nunmapped;
static int     counts[NLAYER][NAPI + NAMB];

/* Count the identifiers of `text` into `row`, the failures of `dir` and
 * `file` beside them. */
static void count_into(int row, const char *dir, const char *file,
					   const char *text)
{
	int file_counts[NAPI] = { 0 };
	(void)dir;
	(void)file;
	const char *p = text;
	while (*p) {
		if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
			*p == '_') {
			const char *start = p;
			while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
				   (*p >= '0' && *p <= '9') || *p == '_')
				p++;
			const size_t l = (size_t)(p - start);
			char         id[256];
			snprintf(id, sizeof id, "%.*s",
					 (int)(l < sizeof id - 1 ? l : sizeof id - 1), start);
			for (int a = 0; a < NAMB; a++)
				if (AMBIGUOUS[a].match(id))
					counts[row][NAPI + a]++;
			for (int a = 0; a < NAPI; a++) {
				if (!APIS[a].match(id))
					continue;
				counts[row][a]++;
				file_counts[a]++;
			}
			(void)l;
		} else {
			p++;
		}
	}
	/* One line a file and api. */
	for (int a = 0; a < NAPI; a++) {
		if (!file_counts[a] || a == ALLOWED[row].allowed ||
			excused(dir, a, file) || nfail >= 512)
			continue;
		snprintf(failures[nfail].dir, sizeof failures[0].dir, "%s", dir);
		snprintf(failures[nfail].file, sizeof failures[0].file, "%s",
				 file);
		failures[nfail].api = a;
		failures[nfail].n   = file_counts[a];
		nfail++;
	}
}

static int by_name(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static int nread; /* source files read */

/* The walk, top-down, each directory's subdirectories sorted: os.walk with
 * dirs.sort(). */
static void walk(const char *rel)
{
	char path[ROOT_MAX + 300];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	DIR *d = opendir(path);
	if (!d)
		return;
	char *names[256];
	int   n = 0;
	char *dirs[64];
	int   nd = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char child[ROOT_MAX + 600];
		struct stat st;
		snprintf(child, sizeof child, "%s/%s", path, e->d_name);
		if (stat(child, &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (nd < 64)
				dirs[nd++] = strdup(e->d_name);
		} else if (S_ISREG(st.st_mode)) {
			const size_t l = strlen(e->d_name);
			const bool src = (l > 2 && !strcmp(e->d_name + l - 2, ".c")) ||
							 (l > 2 && !strcmp(e->d_name + l - 2, ".h")) ||
							 (l > 2 && !strcmp(e->d_name + l - 2, ".m"));
			if (src && n < 256)
				names[n++] = strdup(e->d_name);
		}
	}
	closedir(d);
	if (n) {
		qsort(names, (size_t)n, sizeof names[0], by_name);
		int owner = -1;
		for (int i = 0; i < NLAYER; i++)
			if (!strcmp(ALLOWED[i].dir, rel))
				owner = i;
		if (owner < 0) {
			if (nunmapped < 64)
				snprintf(unmapped[nunmapped++], 256, "%s", rel);
		} else {
			for (int i = 0; i < n; i++) {
				char file[ROOT_MAX + 600];
				snprintf(file, sizeof file, "%s/%s", path, names[i]);
				char *text = read_file(file);
				if (text) {
					nread++;
					char *clean = strip(text, rel, names[i]);
					free(text);
					if (clean) {
						count_into(owner, ALLOWED[owner].dir, names[i],
								   clean);
						free(clean);
					}
				}
				free(names[i]);
			}
		}
	}
	qsort(dirs, (size_t)nd, sizeof dirs[0], by_name);
	for (int i = 0; i < nd; i++) {
		char sub[512];
		snprintf(sub, sizeof sub, "%s/%s", rel, dirs[i]);
		walk(sub);
		free(dirs[i]);
	}
}

int main(int argc, char **argv)
{
	root_of(argc > 0 ? argv[0] : "check-layering");
	walk("src");

	printf("%-24s", "directory");
	for (int a = 0; a < NAPI; a++)
		printf("%9s", APIS[a].name);
	for (int a = 0; a < NAMB; a++)
		printf("%9s", AMBIGUOUS[a].name);
	printf("\n");
	for (int i = 0; i < 24 + 9 * (NAPI + NAMB); i++)
		putchar('-');
	printf("\n");
	for (int r = 0; r < NLAYER; r++) {
		printf("%-24s", ALLOWED[r].dir);
		for (int a = 0; a < NAPI + NAMB; a++)
			printf("%9d", counts[r][a]);
		printf("\n");
	}
	printf("\n");
	/* A tree that was not found is not a tree that holds: the root is
	 * reckoned from where the tool is, and nothing read is nothing
	 * checked. */
	if (!nread) {
		fprintf(stderr, "check-layering: no source read under %s/src\n",
				root);
		return 1;
	}
	if (!nfail && !nunmapped && !ncross) {
		printf("layering holds: no directory names an API it should not, or "
			   "includes a header that is another's own.\n");
		return 0;
	}
	printf("LAYERING VIOLATIONS\n");
	for (int i = 0; i < nunmapped; i++)
		printf("  %s: no ALLOWED entry names this directory; give it one "
			   "in tools/check-layering.c\n", unmapped[i]);
	for (int i = 0; i < nfail; i++)
		printf("  %s/%s: %d %s reference%s\n", failures[i].dir,
			   failures[i].file, failures[i].n, APIS[failures[i].api].name,
			   failures[i].n > 1 ? "s" : "");
	for (int i = 0;
		 i < ncross && i < (int)(sizeof crossings / sizeof crossings[0]); i++)
		printf("  %s/%s: includes %s, which is another layer's own\n",
			   crossings[i].dir, crossings[i].file, crossings[i].path);
	return 1;
}
