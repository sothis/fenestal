/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * fenestal.map against the headers, and against the shared object it made.
 *
 *     build/<group>/<tree>/<variant>/check-version-map
 *     build/<group>/<tree>/<variant>/check-version-map \
 *         --so libfenestal.so.1.0.0 [generated.map]
 *
 * The checkout is the one four levels above the program, or the one
 * `--root <dir>`, given first, names.
 *
 * The map's `global:` list must name every FNL_API function of the public
 * headers exactly once, in a node of the release that added it, and nothing
 * else. Before 1.0 the map is the one node and may hold the wildcard
 * `fnl_*`, which the major-0 rules allow (every minor may break the one
 * before); from 1.0 a wildcard is refused, since it would put every later
 * addition in the oldest node and a program built against 1.1 could then
 * load under 1.0. A release's tag closes its node, which CLOSED below holds
 * to the functions it was tagged with: an addition of the next minor's that
 * went into it would load under the release and end at the call.
 *
 * With --so, every `fnl_*` symbol the object exports must carry the node
 * the map puts it in, which is what proves the linker applied the script
 * (ELF only). A generated map given as a third argument is the tree's own,
 * and then the converse is checked too: every name it lists must be
 * exported. Run by the build after the shared object is made, and by
 * build.sh.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROOT_MAX 4096
static char root[ROOT_MAX];

static void root_of(const char *argv0)
{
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

static char *read_file(const char *rel)
{
	char path[ROOT_MAX + 600];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "check-version-map: cannot read %s\n", rel);
		exit(1);
	}
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p)
		exit(1);
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q)
				exit(1);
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

/* The block comments out, the shortest way to each close. */
static char *uncomment(const char *text)
{
	const size_t n   = strlen(text);
	char        *out = malloc(n + 1);
	size_t       at = 0, i = 0;
	if (!out)
		return NULL;
	while (i < n) {
		if (text[i] == '/' && i + 1 < n && text[i + 1] == '*') {
			const char *end = strstr(text + i + 2, "*/");
			i               = end ? (size_t)(end - text) + 2 : n;
		} else {
			out[at++] = text[i++];
		}
	}
	out[at] = '\0';
	return out;
}

static bool word_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		   (c >= '0' && c <= '9') || c == '_';
}

/* Every FNL_API function of the public headers, in order, as api_names()
 * reads them. */
static char names[1024][96];
static int  nnames;

/* The trailing `fnl_...` name before `end` (which points just past the
 * '('), or false. */
static bool api_name_before(const char *start, const char *end, char *out,
							size_t n)
{
	const char *e = end - 1; /* the '(' */
	while (e > start && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' ||
						 e[-1] == '\r'))
		e--;
	const char *w = e;
	while (w > start && word_char(w[-1]))
		w--;
	const size_t l = (size_t)(e - w);
	if (l < 5 || l >= n || strncmp(w, "fnl_", 4))
		return false;
	for (size_t i = 4; i < l; i++)
		if (!((w[i] >= 'a' && w[i] <= 'z') ||
			  (w[i] >= '0' && w[i] <= '9') || w[i] == '_'))
			return false;
	snprintf(out, n, "%.*s", (int)l, w);
	return true;
}

static void api_names(const char *text)
{
	const char *p = text;
	while ((p = strstr(p, "\nFNL_API")) != NULL) {
		const char *q = p + 8; /* past "\nFNL_API" */
		/* An optional FNL_DEPRECATED("...") after it. */
		if (!strncmp(q, " FNL_DEPRECATED(\"", 17)) {
			const char *r = q + 17;
			const char *close = strchr(r, '"');
			if (!close)
				break;
			q = close + 1;
			if (*q == ')')
				q++;
		}
		/* To the first '(' or ';': the proto ends where the regex's
		 * [^;(]* stops. */
		while (*q && *q != '(' && *q != ';')
			q++;
		if (*q == '(') {
			char name[96];
			if (api_name_before(p, q + 1, name, sizeof name) &&
				nnames < 1024)
				snprintf(names[nnames++], 96, "%s", name);
		}
		p = q > p ? q : p + 1;
	}
}

static int major_version(void)
{
	char *text = read_file("include/fenestal/fenestal.h");
	char *clean = uncomment(text);
	free(text);
	if (!clean)
		exit(1);
	const char *p = strstr(clean, "#define FNL_VERSION_MAJOR ");
	int         v = -1;
	if (p && sscanf(p + strlen("#define FNL_VERSION_MAJOR "), "%d", &v) != 1)
		v = -1;
	free(clean);
	if (v < 0) {
		fprintf(stderr, "check-version-map: fenestal.h has no "
						"FNL_VERSION_MAJOR\n");
		exit(1);
	}
	return v;
}

/* A node of the map: its name and the patterns of its global list. */
typedef struct {
	char name[96];
	char pats[512][96];
	int  n;
} Node;

/* The map's nodes in file order: `(\w+)\s*\{(.*?)\}\s*(?:\w+\s*)?;` with
 * the body's `global:` list tokenised. */
static int parse_nodes(const char *text, Node *nodes, int max)
{
	int         n = 0;
	const char *p = text;
	while (*p && n < max) {
		const char *brace = strchr(p, '{');
		if (!brace)
			break;
		/* The name: the word run just before the brace, spaces between. */
		const char *w = brace;
		while (w > p && (w[-1] == ' ' || w[-1] == '\t' || w[-1] == '\n' ||
						 w[-1] == '\r'))
			w--;
		const char *we = w;
		while (w > text && word_char(w[-1]))
			w--;
		if (w == we) {
			p = brace + 1;
			continue;
		}
		/* The closing brace that the tail accepts: spaces, an optional
		 * word, spaces, ';'. */
		const char *close = NULL;
		for (const char *c = brace + 1; *c; c++) {
			if (*c != '}')
				continue;
			const char *t = c + 1;
			while (*t == ' ' || *t == '\t' || *t == '\n' || *t == '\r')
				t++;
			if (word_char(*t)) {
				while (word_char(*t))
					t++;
				while (*t == ' ' || *t == '\t' || *t == '\n' ||
					   *t == '\r')
					t++;
			}
			if (*t == ';') {
				close = c;
				break;
			}
		}
		if (!close) {
			p = brace + 1;
			continue;
		}
		Node *nd = &nodes[n];
		nd->n    = 0;
		snprintf(nd->name, sizeof nd->name, "%.*s", (int)(we - w), w);
		/* global: up to the first local: or the body's end. */
		const char *body = brace + 1;
		size_t      bl   = (size_t)(close - body);
		char       *b    = malloc(bl + 1);
		snprintf(b, bl + 1, "%.*s", (int)bl, body);
		const char *g  = strstr(b, "global:");
		const char *lo = g ? strstr(g + 7, "local:") : NULL;
		if (g) {
			const char *gs  = g + 7;
			const char *ge  = lo ? lo : b + strlen(b);
			const char *tok = gs;
			while (tok < ge && nd->n < 512) {
				if (word_char(*tok) || *tok == '*') {
					const char *ts = tok;
					while (tok < ge && (word_char(*tok) || *tok == '*'))
						tok++;
					snprintf(nd->pats[nd->n++], 96, "%.*s",
							 (int)(tok - ts), ts);
				} else {
					tok++;
				}
			}
		}
		free(b);
		n++;
		p = close + 1;
	}
	return n;
}

/* Every global name a map file lists, absolute path, `*` patterns out. */
static void global_names(const char *path, char (*out)[96], int *nout,
						 int max)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "check-version-map: cannot read %s\n", path);
		exit(1);
	}
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p)
		exit(1);
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q)
				exit(1);
			p = q;
		}
		const size_t got = fread(p + n, 1, 4096, f);
		n += got;
		if (got < 4096)
			break;
	}
	fclose(f);
	p[n]      = '\0';
	char *cl  = uncomment(p);
	free(p);
	Node nodes[64];
	const int nn = parse_nodes(cl ? cl : "", nodes, 64);
	free(cl);
	*nout = 0;
	for (int i = 0; i < nn; i++)
		for (int k = 0; k < nodes[i].n; k++)
			if (!strchr(nodes[i].pats[k], '*') && *nout < max) {
				bool dup = false;
				for (int m = 0; m < *nout; m++)
					if (!strcmp(out[m], nodes[i].pats[k]))
						dup = true;
				if (!dup)
					snprintf(out[(*nout)++], 96, "%s",
							 nodes[i].pats[k]);
			}
}

/* Which node owns a name, in insertion order. */
typedef struct {
	char name[96];
	int  node; /* index into nodes */
} Owner;
static Owner owners[1024];
static int   nowners;

static int owner_of(const char *name)
{
	for (int i = 0; i < nowners; i++)
		if (!strcmp(owners[i].name, name))
			return i;
	return -1;
}

static char problems[512][256];
static int  nproblems;

static void problem(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

__attribute__((format(printf, 1, 2)))
static void problem(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (nproblems < 512)
		vsnprintf(problems[nproblems], sizeof problems[0], fmt, ap);
	va_end(ap);
	nproblems++;
}

static bool has_name(const char (*set)[96], int n, const char *name)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(set[i], name))
			return true;
	return false;
}

/* The nodes a tag has closed, by how many functions each has and the FNV-1a
 * hash of their names in order, a newline after each. A row is added with the
 * release that closes the node; this program says an open one's figures. */
static const struct {
	const char *node;
	int         n;
	uint32_t    hash;
} CLOSED[] = {
	{ "FENESTAL_1_0", 146, 0x60e6ca74u },
	{ "FENESTAL_1_1", 17, 0x82d58d1eu },
	{ "FENESTAL_1_2", 63, 0x1b0049a0u },
};

static int name_order(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static uint32_t node_hash(const Node *node)
{
	const char *names_of[512];
	for (int i = 0; i < node->n; i++)
		names_of[i] = node->pats[i];
	qsort(names_of, (size_t)node->n, sizeof names_of[0], name_order);
	uint32_t h = 0x811c9dc5u;
	for (int i = 0; i < node->n; i++) {
		for (const char *p = names_of[i]; *p; p++)
			h = (h ^ (unsigned char)*p) * 0x01000193u;
		h = (h ^ '\n') * 0x01000193u;
	}
	return h;
}

/* Each node a tag has closed as it was tagged, and none but the newest
 * without a row: what follows a node is the release after it. */
static void check_closed(const Node *nodes, int nn)
{
	for (int i = 0; i < nn; i++) {
		const uint32_t h   = node_hash(&nodes[i]);
		bool           row = false;
		for (size_t k = 0; k < sizeof CLOSED / sizeof CLOSED[0]; k++) {
			if (strcmp(CLOSED[k].node, nodes[i].name))
				continue;
			row = true;
			if (CLOSED[k].n != nodes[i].n || CLOSED[k].hash != h)
				problem("node %s was closed by its release's tag with %d "
						"functions (0x%08x) and lists %d (0x%08x): an "
						"addition goes in the newest node",
						nodes[i].name, CLOSED[k].n, (unsigned)CLOSED[k].hash,
						nodes[i].n, (unsigned)h);
		}
		if (!row && i + 1 < nn)
			problem("node %s is followed by %s and has no row in CLOSED: "
					"{ \"%s\", %d, 0x%08xu }",
					nodes[i].name, nodes[i + 1].name, nodes[i].name,
					nodes[i].n, (unsigned)h);
	}
	for (size_t k = 0; k < sizeof CLOSED / sizeof CLOSED[0]; k++) {
		bool there = false;
		for (int i = 0; i < nn; i++)
			there = there || !strcmp(CLOSED[k].node, nodes[i].name);
		if (!there)
			problem("fenestal.map has no node %s, which a release has",
					CLOSED[k].node);
	}
}

/* readelf's dyn-syms, the check the map is proved against. */
static int check_so(const char *path, const Node *nodes, int nn,
					int wildcard, char (*expected)[96], int nexpected,
					bool has_expected)
{
	/* Which readelf there is asked first: popen() succeeds with none, the shell
	 * being what it starts. */
	static const char *const READELF[] = { "readelf", "llvm-readelf",
										   "llvm-readelf-21" };
	const char *tool = NULL;
	char        cmd[4200];
	for (size_t i = 0; i < sizeof READELF / sizeof READELF[0] && !tool; i++) {
		snprintf(cmd, sizeof cmd, "command -v %s >/dev/null 2>&1", READELF[i]);
		if (system(cmd) == 0)
			tool = READELF[i];
	}
	FILE *f = NULL;
	if (tool) {
		snprintf(cmd, sizeof cmd, "%s --dyn-syms --wide '%.1000s' "
								  "2>/dev/null", tool, path);
		f = popen(cmd, "r");
	}
	if (!f) {
		fprintf(stderr, "check-version-map: no readelf\n");
		exit(1);
	}
	char   line[1024];
	int    seen = 0;
	char   exported[1024][96];
	int    nexported = 0;
	while (fgets(line, sizeof line, f)) {
		char *tok[16];
		int   nt = 0;
		char *p  = line;
		while (*p && nt < 16) {
			while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
				p++;
			if (!*p)
				break;
			tok[nt++] = p;
			while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
				   *p != '\r')
				p++;
			if (*p)
				*p++ = '\0';
		}
		if (nt < 8 || !strcmp(tok[6], "UND") || strncmp(tok[7], "fnl_", 4))
			continue;
		/* name@@node, name@node, or the bare name. */
		char name[96], node[96] = "";
		{
			char *at = strstr(tok[7], "@@");
			if (!at)
				at = strchr(tok[7], '@');
			if (at) {
				snprintf(name, sizeof name, "%.*s",
						 (int)(at - tok[7] < 95 ? at - tok[7] : 95),
						 tok[7]);
				at += *at == '@' && at[1] == '@' ? 2 : 1;
				snprintf(node, sizeof node, "%s", at);
			} else {
				snprintf(name, sizeof name, "%.95s", tok[7]);
			}
		}
		if (nexported < 1024 && !has_name(exported, nexported, name))
			snprintf(exported[nexported++], 96, "%s", name);
		const int o = owner_of(name);
		if (o < 0 && wildcard < 0) {
			problem("%s is exported and not in the map", name);
			continue;
		}
		const char *want = o >= 0 ? nodes[owners[o].node].name
								  : nodes[wildcard].name;
		if (strcmp(node, want))
			problem("%s carries %s, the map says %s", name,
					node[0] ? node : "no version", want);
		seen++;
	}
	pclose(f);
	if (!seen)
		problem("%s exports no fnl_* symbol", path);
	if (has_expected) {
		/* sorted(expected - exported) */
		for (int i = 1; i < nexpected; i++)
			for (int j = i; j > 0 && strcmp(expected[j - 1],
										   expected[j]) > 0;
				 j--) {
				char t[96];
				memcpy(t, expected[j - 1], 96);
				memcpy(expected[j - 1], expected[j], 96);
				memcpy(expected[j], t, 96);
			}
		for (int i = 0; i < nexpected; i++)
			if (!has_name(exported, nexported, expected[i]))
				problem("%s is in the generated map and not exported by "
						"%s", expected[i], path);
	}
	(void)nn;
	return seen;
}

static void usage(void)
{
	fprintf(stderr,
			"fenestal.map against the headers, and against the shared "
			"object it made.\n"
			"\n"
			"    check-version-map\n"
			"    check-version-map --so <shared object> [<generated map>]\n"
			"    (--root <checkout> before either)\n");
	exit(1);
}

int main(int argc, char **argv)
{
	root_of(argc > 0 ? argv[0] : "check-version-map");
	/* --root names the checkout: the build passes it, since in a consumer's
	 * build the program is not four levels under the tree's top. */
	if (argc >= 3 && !strcmp(argv[1], "--root")) {
		snprintf(root, sizeof root, "%s", argv[2]);
		argv += 2;
		argc -= 2;
	}
	const char *so        = NULL;
	const char *generated = NULL;
	if (argc == 3 && !strcmp(argv[1], "--so"))
		so = argv[2];
	else if (argc == 4 && !strcmp(argv[1], "--so")) {
		so        = argv[2];
		generated = argv[3];
	} else if (argc != 1) {
		usage();
	}

	/* api_names() over the four headers, each with a newline before it. */
	const char *headers[] = { "fenestal.h", "fnl_vulkan.h", "fnl_metal.h",
							  "fnl_d3d12.h" };
	for (size_t h = 0; h < 4; h++) {
		char rel[400];
		snprintf(rel, sizeof rel, "include/fenestal/%s", headers[h]);
		char *text = read_file(rel);
		size_t tl  = strlen(text);
		char  *both = malloc(tl + 2);
		if (!both)
			exit(1);
		both[0] = '\n';
		memcpy(both + 1, text, tl + 1);
		free(text);
		char *clean = uncomment(both);
		free(both);
		if (!clean)
			exit(1);
		api_names(clean);
		free(clean);
	}
	const int major = major_version();

	/* fenestal.map. */
	char *map_text = read_file("fenestal.map");
	char *map      = uncomment(map_text);
	free(map_text);
	if (!map)
		exit(1);
	Node nodes[64];
	const int nn = parse_nodes(map, nodes, 64);
	free(map);
	int wildcard = -1;
	for (int i = 0; i < nn; i++) {
		for (int k = 0; k < nodes[i].n; k++) {
			if (strchr(nodes[i].pats[k], '*')) {
				wildcard = i;
				if (major >= 1)
					problem("node %s has the wildcard %s; from 1.0 every "
							"function is named", nodes[i].name,
							nodes[i].pats[k]);
			} else {
				const int o = owner_of(nodes[i].pats[k]);
				if (o >= 0)
					problem("%s is in both %s and %s", nodes[i].pats[k],
							nodes[owners[o].node].name, nodes[i].name);
				else if (nowners < 1024) {
					snprintf(owners[nowners].name, 96, "%s",
							 nodes[i].pats[k]);
					owners[nowners].node = i;
					nowners++;
				}
			}
		}
	}
	if (major >= 1)
		check_closed(nodes, nn);
	if (wildcard < 0) {
		for (int i = 0; i < nnames; i++)
			if (owner_of(names[i]) < 0)
				problem("fenestal.map does not export %s", names[i]);
		for (int i = 0; i < nowners; i++)
			if (!has_name(names, nnames, owners[i].name))
				problem("fenestal.map exports %s, which no header "
						"declares", owners[i].name);
	}

	int seen = 0;
	if (so && !nproblems) {
		char expected[1024][96];
		int  nexpected = 0;
		if (generated) {
			global_names(generated, expected, &nexpected, 1024);
			if (!nexpected)
				generated = NULL; /* an empty map: no converse */
		}
		seen = check_so(so, nodes, nn, wildcard, expected, nexpected,
						generated != NULL);
	}
	for (int i = 0; i < nproblems && i < 512; i++)
		fprintf(stderr, "check-version-map: %s\n", problems[i]);
	if (nproblems > 512)
		fprintf(stderr, "check-version-map: and %d more\n", nproblems - 512);
	if (nproblems)
		return 1;
	if (so)
		printf("version map agrees with %s: %d exports versioned.\n", so,
			   seen);
	else if (wildcard >= 0)
		printf("version map agrees with the headers: %d nodes, wildcard "
			   "before 1.0.\n", nn);
	else
		printf("version map agrees with the headers: %d nodes, %d "
			   "functions named; the newest is %s, %d functions "
			   "(0x%08x).\n",
			   nn, nowners, nodes[nn - 1].name, nodes[nn - 1].n,
			   (unsigned)node_hash(&nodes[nn - 1]));
	return 0;
}
