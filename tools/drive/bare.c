/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The bare machines' matrix for `round`: bare.h says what this is. POSIX's
 * ssh and scp are how a machine is reached; a Windows round drives its own
 * window, so this is empty there.
 */
#include "bare.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)

bool bare_dest(const char *name, char *dest, size_t n)
{
	snprintf(dest, n, "%s", name);
	return false;
}

bool bare_sh(const char *dest, const char *script, char **out, int *rc)
{
	(void)dest;
	(void)script;
	if (out)
		*out = NULL;
	if (rc)
		*rc = -1;
	return false;
}

bool bare_root_sh(const char *dest, const char *script, char **out, int *rc)
{
	(void)dest;
	(void)script;
	if (out)
		*out = NULL;
	if (rc)
		*rc = -1;
	return false;
}

void bare_console_keyboard(const char *dest, char layout[64],
						   char variant[64], char options[64])
{
	(void)dest;
	layout[0] = variant[0] = options[0] = '\0';
}

void bare_root(const char *dest, char *out, size_t n)
{
	snprintf(out, n, "root@%s", dest);
}

bool bare_home(const char *dest, char *out, size_t n)
{
	(void)dest;
	out[0] = '\0';
	return false;
}

bool bare_listed(const char *name)
{
	(void)name;
	return false;
}

bool bare_status(const char *name)
{
	(void)name;
	return false;
}

bool bare_stage(const char *name, const char *variant, char *there, size_t n)
{
	(void)name;
	(void)variant;
	(void)there;
	(void)n;
	return false;
}

bool bare_setup(const char *name)
{
	(void)name;
	return false;
}

bool bare_up(const char *name)
{
	(void)name;
	return false;
}

bool bare_down(const char *name)
{
	(void)name;
	return false;
}

bool bare_weston(const char *name)
{
	(void)name;
	return false;
}

bool bare_driver_move(const char *name, const char *driver)
{
	(void)name;
	(void)driver;
	return false;
}

#else

#include <sys/stat.h>
#include <unistd.h>

#include "mcp_client.h"
#include "platform.h"

/* What differs between the two distributions a machine may run: the
 * package names, how one asks whether a package is there and its version,
 * how one installs what is missing, the paths, and where --setup fetches
 * debug info (bare_driver.py's DISTROS, the part a status and a stage ask). */
typedef struct {
	const char *key;
	const char *has;
	const char *version;
	const char *versions[3]; /* xorg, weston, mesa */
	const char *packages;
	const char *install; /* the packages follow */
	const char *xorg;    /* the server's own path there */
	const char *debuginfod;
} Distro;

static const Distro DISTROS[] = {
	{ "debian",
	  "dpkg-query -W -f '${Status}' \"$1\" 2>/dev/null | grep -q 'ok installed'",
	  "dpkg-query -W -f '${Version}' \"$1\" 2>/dev/null",
	  { "xserver-xorg-core", "weston", "mesa-vulkan-drivers" },
	  "xserver-xorg-core xauth x11-xserver-utils libvulkan1 "
	  "mesa-vulkan-drivers vulkan-tools vulkan-validationlayers xclip weston "
	  "xkb-data python3",
	  "DEBIAN_FRONTEND=noninteractive apt-get install -y "
	  "--no-install-recommends",
	  "/usr/lib/xorg/Xorg",
	  "https://debuginfod.debian.net" },
	{ "arch",
	  "pacman -Q \"$1\" >/dev/null 2>&1",
	  "pacman -Q \"$1\" 2>/dev/null | cut -d' ' -f2",
	  { "xorg-server", "weston", "mesa" },
	  "xorg-server xorg-xauth xorg-xrandr xorg-setxkbmap xorg-xkbcomp "
	  "vulkan-icd-loader vulkan-swrast vulkan-tools vulkan-validation-layers "
	  "xclip weston xkeyboard-config python",
	  "pacman -Sy --needed --noconfirm",
	  "/usr/lib/Xorg",
	  "https://debuginfod.archlinux.org" },
};

/* The places a round's server and its helpers are, as bare_driver.py has
 * them. */
#define DISPLAY_NO 9
#define VT 7
#define WAYLAND_SOCKET "wayland-fenestal"
#define GPU_DRIVER_THERE "/usr/local/sbin/fenestal-gpu-driver"
#define GPU_DRIVER_SOCKET "/run/fenestal-gpu-driver.sock"
#define GPU_DRIVER_GROUP "fenestal-gpu"
#define DRIVE_DIR "fenestal-drive"
#define XORG_UNIT "fenestal-xorg"
#define WESTON_UNIT "fenestal-weston"
#define VT_SAVED "vt-saved"

/* The console's keyboard, XKB* names to values, as bare_driver.py reads it:
 * Debian's /etc/default/keyboard, else systemd's /etc/vconsole.conf, which
 * is Arch's. What weston.ini and Xorg's keymap are given. */
typedef struct {
	char model[64], layout[64], variant[64], options[64];
} Keyboard;
static void keyboard_read(const char *dest, Keyboard *kb);

/* A string quoted for a shell: single quotes around it, each of its own
 * turned into the `'\''` a single-quoted string takes. */
static void shq(char *out, size_t n, const char *s)
{
	size_t at = 0;
	if (at + 1 < n)
		out[at++] = '\'';
	for (; *s && at + 1 < n; s++) {
		if (*s == '\'') {
			if (at + 4 >= n)
				break;
			memcpy(out + at, "'\\''", 4);
			at += 4;
		} else {
			out[at++] = *s;
		}
	}
	if (at + 1 < n)
		out[at++] = '\'';
	out[at] = '\0';
}

/* A command run on the machine over ssh, its standard output into `out`
 * (grown), the exit status out. False where ssh could not be run. */
static bool ssh_capture(const char *dest, const char *script, Str *out,
						int *rc)
{
	char quoted[8192];
	shq(quoted, sizeof quoted, script);
	char cmd[9000];
	snprintf(cmd, sizeof cmd,
			 "ssh -o BatchMode=yes -o ConnectTimeout=5 %.500s %s", dest,
			 quoted);
	return sh_run(cmd, out, rc);
}

/* The same, a script read from a local file on standard input -- the GPU
 * driver's installer is one -- and a bound on the whole of it: an install is
 * minutes of the machine's own network, not its patience. */
static bool ssh_stream(const char *dest, const char *script, int timeout_s,
					   const char *stdin_path, Str *out, int *rc)
{
	char quoted[8192], tmo[32] = "", in[1100] = "";
	shq(quoted, sizeof quoted, script);
	if (timeout_s > 0)
		snprintf(tmo, sizeof tmo, "timeout %d ", timeout_s);
	if (stdin_path) {
		char q[1024];
		shq(q, sizeof q, stdin_path);
		snprintf(in, sizeof in, " < %s", q);
	}
	char cmd[9900];
	snprintf(cmd, sizeof cmd,
			 "%sssh -o BatchMode=yes -o ConnectTimeout=5 %.500s %s%s", tmo,
			 dest, quoted, in);
	return sh_run(cmd, out, rc);
}

bool bare_root_sh(const char *dest, const char *script, char **out, int *rc)
{
	char root[300];
	bare_root(dest, root, sizeof root);
	Str  o = { 0 };
	int  r = -1;
	const bool ran = ssh_capture(root, script, &o, &r);
	if (out)
		*out = o.p;
	else
		str_free(&o);
	if (rc)
		*rc = r;
	return ran;
}

/* DISTROS' entry for a machine: Arch and what is built on it, and Debian for
 * everything else, as distro_of() reads /etc/os-release. */
static const Distro *distro_of(const char *os_release)
{
	/* ID= and ID_LIKE=, every word of them. */
	char  ids[512] = "";
	for (const char *p = os_release; *p;) {
		const bool id_like = !strncmp(p, "ID_LIKE=", 8);
		if (id_like || !strncmp(p, "ID=", 3)) {
			const char *v = p + (id_like ? 8 : 3);
			size_t      len = 0;
			if (*v == '"') {
				v++;
				len = strcspn(v, "\"");
			} else {
				len = strcspn(v, "\n");
			}
			if (strlen(ids) + len + 2 < sizeof ids) {
				strncat(ids, v, len);
				strcat(ids, " ");
			}
		}
		const char *nl = strchr(p, '\n');
		p = nl ? nl + 1 : p + strlen(p);
	}
	if (strstr(ids, "arch"))
		return &DISTROS[1];
	return &DISTROS[0];
}

/* The package list for the machine, as DISTROS has it. */
static void packages_of(const Distro *d, char *out, size_t n)
{
	snprintf(out, n, "%s", d->packages);
}

/* ---- the host file ------------------------------------------------------ */

static void hosts_path(char *out, size_t n)
{
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	if (state && *state)
		snprintf(out, n, "%s/fenestal/bare-hosts", state);
	else if (home && *home)
		snprintf(out, n, "%s/.local/state/fenestal/bare-hosts", home);
	else
		snprintf(out, n, "bare-hosts");
}

/* The destination a name's entry writes, in `text`, or false. */
static bool filed_dest(const char *text, const char *name, char *dest,
					   size_t n)
{
	size_t nl = strlen(name);
	for (const char *p = text; *p;) {
		const char *e = strchr(p, '\n');
		const char *line_end = e ? e : p + strlen(p);
		/* The comment and the words up to the first. */
		const char *hash = memchr(p, '#', (size_t)(line_end - p));
		const char *word_end = hash ? hash : line_end;
		if ((size_t)(word_end - p) > nl && !strncmp(p, name, nl) &&
			(p[nl] == ' ' || p[nl] == '\t')) {
			const char *q = p + nl;
			while (q < word_end && (*q == ' ' || *q == '\t'))
				q++;
			const char *w = q;
			while (q < word_end && *q != ' ' && *q != '\t')
				q++;
			if (q == w)
				break;
			snprintf(dest, n, "%.*s", (int)(q - w), w);
			return true;
		}
		p = e ? e + 1 : line_end;
	}
	return false;
}

/* The file's text, whole, or "". */
static void read_text(const char *path, char *out, size_t n)
{
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	const size_t got = fread(out, 1, n - 1, f);
	out[got] = '\0';
	fclose(f);
}

bool bare_dest(const char *name, char *dest, size_t n)
{
	char file[512];
	hosts_path(file, sizeof file);
	char buf[8192];
	read_text(file, buf, sizeof buf);
	/* FNL_DRIVE_BARE names machines and destinations, comma between; a
	 * name without a destination takes the file's, and one the file does
	 * not have is its own. */
	const char *env = getenv("FNL_DRIVE_BARE");
	if (env && *env) {
		char tmp[8192];
		snprintf(tmp, sizeof tmp, "%s", env);
		for (char *p = tmp; *p;) {
			char *comma = strchr(p, ',');
			char *end   = comma ? comma : p + strlen(p);
			/* The entry's words: name, then maybe a destination (not a
			 * KEY=VALUE). */
			char *q = p;
			while (q < end && (*q == ' ' || *q == '\t'))
				q++;
			char *name_end = q;
			while (name_end < end && *name_end != ' ' && *name_end != '\t')
				name_end++;
			const size_t nl = (size_t)(name_end - q);
			if (nl == strlen(name) && !strncmp(q, name, nl)) {
				char *w = name_end;
				while (w < end && (*w == ' ' || *w == '\t'))
					w++;
				char *we = w;
				while (we < end && *we != ' ' && *we != '\t')
					we++;
				if (we > w && !memchr(w, '=', (size_t)(we - w))) {
					snprintf(dest, n, "%.*s", (int)(we - w), w);
					return true;
				}
				if (filed_dest(buf, name, dest, n))
					return true;
				snprintf(dest, n, "%s", name);
				return true;
			}
			p = comma ? comma + 1 : end;
		}
	}
	if (filed_dest(buf, name, dest, n))
		return true;
	snprintf(dest, n, "%s", name);
	return false;
}

bool bare_listed(const char *name)
{
	/* bare_dest()'s parsing and not a substring of the variable: an entry
	 * names the machine in its first word, and "n" or "json" is no machine
	 * because it is a letter of one. */
	char dest[256];
	return bare_dest(name, dest, sizeof dest);
}

/* ---- the status --------------------------------------------------------- */

/* bare_driver.py's FACTS, with ver(), the distro's version command as the
 * function's body, and the three packages it asks after. */
#define FACTS \
	"ver() { %s; }\n" \
	". /etc/os-release; echo \"$PRETTY_NAME, kernel $(uname -r)\"\n" \
	"lscpu | sed -n 's/^Model name: *//p'\n" \
	"lspci | sed -n 's/^.*\\(VGA\\|3D\\|Display\\)[^:]*: //p'\n" \
	"for d in /sys/bus/pci/devices/*; do\n" \
	"    case $(cat $d/class) in 0x03*) ;; *) continue;; esac\n" \
	"    drv=$(readlink $d/driver || echo none)\n" \
	"    echo \"${d##*/}: kernel driver ${drv##*/}\"\n" \
	"done\n" \
	"awk '/^NVRM version/ { for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+\\./) {\n" \
	"    print \"nvidia \" $i; exit } }' /proc/driver/nvidia/version 2>/dev/null\n" \
	"echo \"xorg $(ver %s), weston $(ver %s), mesa $(ver %s)\"\n" \
	"if command -v vulkaninfo >/dev/null; then\n" \
	"    vulkaninfo --summary 2>/dev/null |\n" \
	"        sed -n 's/^[[:space:]]*deviceName *= */vulkan: /p'\n" \
	"fi\n" \
	"t=$(cat /sys/class/thermal/thermal_zone*/temp 2>/dev/null | sort -n | tail" \
	" -1)\n" \
	"echo \"${t:+$((t / 1000)) C, }up since $(uptime -s)\"\n" \

/* bare_driver.py's STATUS, every check it makes of what a round needs. */
#define STATUS \
	"has() { %s; }\n" \
	"for p in %s; do\n" \
	"    has \"$p\" || echo \"missing package: $p\"\n" \
	"done\n" \
	"if test -S /tmp/.X11-unix/X%d; then\n" \
	"    echo \"X server on :%d: up\"\n" \
	"else\n" \
	"    echo \"X server on :%d: down -- --up starts it, and a round does\"\n" \
	"fi\n" \
	"if test -S \"/run/user/$(id -u)/%s\"; then\n" \
	"    echo \"weston on VT %d: up\"\n" \
	"else\n" \
	"    echo \"weston: down -- --weston starts it, and a Wayland round does\"\n" \
	"fi\n" \
	"if grep -qs 0x10de /sys/bus/pci/devices/*/vendor; then\n" \
	"    if ! test -x %s; then\n" \
	"        echo \"no %s, so the library's FNL_GPU_DRIVER moves\" \\\n" \
	"             \"nothing -- --setup\"\n" \
	"    elif ! test -S %s; then\n" \
	"        echo \"no %s, so the library's FNL_GPU_DRIVER moves\" \\\n" \
	"             \"through sudo, and a move cut off leaves no driver --" \
	" --setup\"\n" \
	"    elif ! id -nG | grep -qw %s; then\n" \
	"        echo \"not in group %s, so the library's FNL_GPU_DRIVER\" \\\n" \
	"             \"moves through sudo -- --setup, and a new login\"\n" \
	"    fi\n" \
	"fi\n" \
	"id -nG | grep -qw input ||\n" \
	"    echo \"not in group input, so the KMS backend reads no device --" \
	" --setup\"\n" \
	"test -e /dev/uinput ||\n" \
	"    echo \"no /dev/uinput, so a Wayland or KMS round has no hands --" \
	" --setup\"\n" \
	"command -v weston-screenshooter >/dev/null ||\n" \
	"    echo \"no weston-screenshooter, so a Wayland round takes no picture\"\n" \
	"if pgrep -x 'xfwm4|openbox|mutter|kwin_x11|i3|fluxbox|twm|xfce4-session' \\\n" \
	"        >/dev/null; then\n" \
	"    echo \"a window manager is running, which this machine is for having" \
	" none\"\n" \
	"fi\n" \

/* bare_driver.py's DEBUGINFO: a build id from each Vulkan driver, layer and
 * glvnd EGL vendor, and whether its debug info is where a checker looks. */
static const char *DEBUGINFO =
	"import glob, json, os, struct, sys, urllib.request\n"
	"mode, server = sys.argv[1], sys.argv[2]\n"
	"CLOSED = (\"libGLX_nvidia.\", \"libEGL_nvidia.\")\n"
	"DIRS = (\"/usr/lib\", \"/usr/lib/x86_64-linux-gnu\","
	" \"/usr/lib/aarch64-linux-gnu\")\n"
	"def build_id(path):\n"
	"    f = open(path, \"rb\"); d = f.read(); f.close()\n"
	"    i = d.find(b\"GNU\\0\")\n"
	"    while i >= 12:\n"
	"        namesz, descsz, typ = struct.unpack(\"<III\", d[i - 12:i])\n"
	"        if typ == 3 and namesz == 4:\n"
	"            return d[i + 4:i + 4 + descsz].hex()\n"
	"        i = d.find(b\"GNU\\0\", i + 1)\n"
	"    return None\n"
	"libs = set()\n"
	"for pattern, key in ((\"/usr/share/vulkan/icd.d/*.json\", \"ICD\"),\n"
	"                     (\"/usr/share/vulkan/explicit_layer.d/*.json\","
	" \"layer\"),\n"
	"                     (\"/usr/share/glvnd/egl_vendor.d/*.json\", \"ICD\")):\n"
	"    for manifest in glob.glob(pattern):\n"
	"        try: lib = json.load(open(manifest))[key][\"library_path\"]\n"
	"        except Exception: continue\n"
	"        for d in (\"\",) + DIRS:\n"
	"            p = os.path.join(d, lib) if d else lib\n"
	"            if os.path.isabs(p) and os.path.exists(p):\n"
	"                libs.add(os.path.realpath(p)); break\n"
	"for d in DIRS:\n"
	"    libs.update(os.path.realpath(p) for p in glob.glob(os.path.join(d,"
	" \"libgallium*.so\")))\n"
	"for lib in sorted(libs):\n"
	"    if os.path.basename(lib).startswith(CLOSED):\n"
	"        if mode == \"check\":\n"
	"            print(\"%s is closed: no debug info anywhere, so a checker"
	" names no frame in it\" % os.path.basename(lib))\n"
	"        continue\n"
	"    bid = build_id(lib)\n"
	"    if not bid: continue\n"
	"    dst = \"/usr/lib/debug/.build-id/%s/%s.debug\" % (bid[:2], bid[2:])\n"
	"    if os.path.exists(dst): continue\n"
	"    if mode == \"check\":\n"
	"        print(\"no debug info for %s, so a checker names no frame in it --"
	" --setup\" % os.path.basename(lib))\n"
	"        continue\n"
	"    try:\n"
	"        os.makedirs(os.path.dirname(dst), exist_ok=True)\n"
	"        url = \"%s/buildid/%s/debuginfo\" % (server, bid)\n"
	"        with urllib.request.urlopen(url, timeout=600) as r, \\\n"
	"                open(dst + \".part\", \"wb\") as f:\n"
	"            while True:\n"
	"                b = r.read(1 << 20)\n"
	"                if not b:\n"
	"                    break\n"
	"                f.write(b)\n"
	"        os.rename(dst + \".part\", dst)\n"
	"        print(\"debug info for %s\" % os.path.basename(lib))\n"
	"    except OSError as e:\n"
	"        print(\"no debug info for %s: %s\" % "
	"(os.path.basename(lib), e))\n";

/* Print `text` one indented line a line, skipping blank ones, as
 * bare_driver.py prints a script's answer. */
static void print_indented(const char *text)
{
	for (const char *p = text; *p;) {
		const char *e = strchr(p, '\n');
		const size_t len = e ? (size_t)(e - p) : strlen(p);
		if (len && !(len == 1 && p[0] == '\r'))
			printf("  %.*s\n", (int)len, p);
		p = e ? e + 1 : p + strlen(p);
	}
}

/* `text` with its trailing newlines taken off, into `out`. */
static const char *trimmed(const char *text, char *out, size_t n)
{
	size_t len = strlen(text);
	while (len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
		len--;
	if (len >= n)
		len = n - 1;
	memcpy(out, text, len);
	out[len] = '\0';
	return out;
}

/* The debug-info script above, piped to python3 on the machine: mode "check"
 * prints what a checker would lack, "fetch" downloads it by build id, as root
 * by --setup and as the account by --status. */
static void run_debuginfo(const char *dest, const char *server,
						  const char *mode, int timeout_s, bool indent)
{
	char tmp[] = "/tmp/fnl-debuginfo-XXXXXX";
	const int fd = mkstemp(tmp);
	if (fd < 0)
		return;
	FILE *f = fdopen(fd, "w");
	if (!f) {
		close(fd);
		remove(tmp);
		return;
	}
	fputs(DEBUGINFO, f);
	fclose(f);
	char tmo[32] = "";
	if (timeout_s > 0)
		snprintf(tmo, sizeof tmo, "timeout %d ", timeout_s);
	char cmd[1400];
	snprintf(cmd, sizeof cmd,
			 "%sssh -o BatchMode=yes -o ConnectTimeout=5 %.500s "
			 "'python3 - %s %.200s' < %s 2>/dev/null",
			 tmo, dest, mode, server, tmp);
	FILE *pr = popen(cmd, "r");
	if (pr) {
		char line[1024];
		while (fgets(line, sizeof line, pr)) {
			if (indent)
				print_indented(line);
			else
				fputs(line, stdout);
		}
		pclose(pr);
	}
	remove(tmp);
}

bool bare_status(const char *name)
{
	char dest[256];
	const bool listed = bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);

	Str os = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "cat /etc/os-release", &os, &rc) || rc != 0) {
		fprintf(stderr, "status: %s: cannot reach it\n", name);
		str_free(&os);
		return false;
	}
	const Distro *d = distro_of(os.p ? os.p : "");
	str_free(&os);

	/* FACTS. */
	{
		char script[4096];
		snprintf(script, sizeof script, FACTS, d->version, d->versions[0],
				 d->versions[1], d->versions[2]);
		Str out = { 0 };
		if (ssh_capture(dest, script, &out, &rc) && rc == 0)
			print_indented(out.p ? out.p : "");
		str_free(&out);
	}
	/* STATUS. */
	{
		char pkgs[1024], script[8192];
		packages_of(d, pkgs, sizeof pkgs);
		snprintf(script, sizeof script, STATUS, d->has, pkgs, DISPLAY_NO,
				 DISPLAY_NO, DISPLAY_NO, WAYLAND_SOCKET, VT, GPU_DRIVER_THERE,
				 GPU_DRIVER_THERE, GPU_DRIVER_SOCKET, GPU_DRIVER_SOCKET,
				 GPU_DRIVER_GROUP, GPU_DRIVER_GROUP);
		Str out = { 0 };
		if (ssh_capture(dest, script, &out, &rc) && rc == 0)
			print_indented(out.p ? out.p : "");
		str_free(&out);
	}
	run_debuginfo(dest, d->debuginfod, "check", 0, true);
	printf("  a round drives it without being told: %s\n",
		   (listed || bare_listed(name))
			   ? "yes"
			   : "no -- --setup writes it into the host file");
	return true;
}

/* ---- the servers -------------------------------------------------------- */

/* The account's DRIVE_DIR there: the server's cookie and weston's ini live
 * in it, as do the programs --stage sends. */
static bool there_of(const char *dest, char *there, size_t n)
{
	Str h  = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "echo $HOME", &h, &rc) || rc != 0) {
		str_free(&h);
		return false;
	}
	char home[400];
	trimmed(h.p ? h.p : "", home, sizeof home);
	str_free(&h);
	if (!home[0])
		return false;
	snprintf(there, n, "%s/%s", home, DRIVE_DIR);
	return true;
}

/* The same machine as root: the destination with its user swapped, as
 * bare_driver.py's as_root() has it. */
static void root_of(const char *dest, char *root, size_t n)
{
	const char *at = strrchr(dest, '@');
	snprintf(root, n, "root@%s", at ? at + 1 : dest);
}

void bare_root(const char *dest, char *out, size_t n)
{
	root_of(dest, out, n);
}

bool bare_home(const char *dest, char *out, size_t n)
{
	Str h  = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "echo $HOME", &h, &rc) || rc != 0) {
		str_free(&h);
		return false;
	}
	const char *p = h.p ? h.p : "";
	size_t      l = strlen(p);
	while (l && (p[l - 1] == '\n' || p[l - 1] == '\r'))
		l--;
	snprintf(out, n, "%.*s", (int)l, p);
	str_free(&h);
	return l > 0;
}

bool bare_sh(const char *dest, const char *script, char **out, int *rc)
{
	Str s = { 0 };
	if (out)
		*out = NULL;
	if (!ssh_capture(dest, script, &s, rc)) {
		str_free(&s);
		return false;
	}
	if (out)
		*out = s.p ? strdup(s.p) : strdup("");
	str_free(&s);
	return true;
}

/* 32 hex from /dev/urandom, the cookie a new server is given. */
static bool cookie_new(char out[33])
{
	unsigned char b[16];
	FILE         *f = fopen("/dev/urandom", "rb");
	if (!f)
		return false;
	const size_t got = fread(b, 1, sizeof b, f);
	fclose(f);
	if (got != sizeof b)
		return false;
	for (int i = 0; i < 16; i++)
		snprintf(out + i * 2, 3, "%02x", b[i]);
	return true;
}

/* The cookie in `there`/xauth, made where the file has none: what the
 * server reads at its start and a program through XAUTHORITY. */
static bool x_cookie(const char *dest, const char *there)
{
	char q[700], script[2400];
	shq(q, sizeof q, there);
	snprintf(script, sizeof script,
			 "mkdir -p %s && umask 077 && touch %s/xauth && "
			 "xauth -f %s/xauth list",
			 q, q, q);
	Str  out = { 0 };
	int  rc  = -1;
	bool made = false;
	if (ssh_capture(dest, script, &out, &rc) && rc == 0 && out.p &&
		strstr(out.p, "MIT-MAGIC-COOKIE-1"))
		made = true;
	str_free(&out);
	if (made)
		return true;
	char cookie[33];
	if (!cookie_new(cookie))
		return false;
	snprintf(script, sizeof script,
			 "xauth -f %s/xauth add :%d MIT-MAGIC-COOKIE-1 %s", q,
			 DISPLAY_NO, cookie);
	out = (Str){ 0 };
	const bool added = ssh_capture(dest, script, &out, &rc) && rc == 0;
	str_free(&out);
	return added;
}

/* The server up: the unit active and its socket there, as bare_driver.py
 * asks -- the unit as well as the socket, since a server that crashed
 * leaves its socket behind. */
static bool x_running(const char *root)
{
	char script[256];
	snprintf(script, sizeof script,
			 "systemctl is-active -q %s && test -S /tmp/.X11-unix/X%d && "
			 "echo up",
			 XORG_UNIT, DISPLAY_NO);
	Str  out = { 0 };
	int  rc  = -1;
	const bool up = ssh_capture(root, script, &out, &rc) && rc == 0 && out.p &&
					strstr(out.p, "up");
	str_free(&out);
	return up;
}

/* Xorg started as a transient unit, as bare_driver.py starts it: no
 * listening socket on TCP, no reset on the last client, the cookie's
 * authority file, and neither blanking nor DPMS, whose screen a paused
 * round would read as its own pixels. */
static bool x_start(const char *root, const char *xorg, const char *there)
{
	char q[700], cq[800], conf[800], script[2200];
	shq(q, sizeof q, there);
	snprintf(conf, sizeof conf, "%s/xorg.conf.d", there);
	shq(cq, sizeof cq, conf);
	snprintf(script, sizeof script,
			 "exec systemd-run --unit=%s --collect --quiet %s :%d vt%d "
			 "-nolisten tcp -noreset -auth %s/xauth -configdir %s -s 0 -dpms",
			 XORG_UNIT, xorg, DISPLAY_NO, VT, q, cq);
	Str  out = { 0 };
	int  rc  = -1;
	const bool ok = ssh_stream(root, script, 20, NULL, &out, &rc) && rc == 0;
	if (!ok)
		fprintf(stderr, "up: Xorg would not start: %s\n",
				out.p ? out.p : "no answer");
	str_free(&out);
	return ok;
}

/* Every connected output on, left to right from the primary, and every
 * disconnected one off, in one xrandr: with no desktop nobody decides where
 * a second monitor goes, and left to itself Xorg lights what was connected
 * when it started and leaves a monitor plugged in later dark. The layout a
 * round reads is this one, each time the server is asked for. */
static void x_arrange(const char *dest, const char *there)
{
	char q[700], script[1000];
	shq(q, sizeof q, there);
	snprintf(script, sizeof script, "DISPLAY=:%d XAUTHORITY=%s/xauth xrandr",
			 DISPLAY_NO, q);
	Str  out = { 0 };
	int  rc  = -1;
	if (!ssh_capture(dest, script, &out, &rc) || rc != 0 || !out.p) {
		str_free(&out);
		return;
	}
	char on[8][64], off[8][64], primary[64] = "";
	int  n_on = 0, n_off = 0;
	for (const char *p = out.p; *p && n_on < 8;) {
		char name[64], state[64], more[64];
		const char *e = strchr(p, '\n');
		more[0]       = '\0';
		const int got = sscanf(p, "%63s %63s %63s", name, state, more);
		if (got >= 2 && !strcmp(state, "connected")) {
			bool was_primary = got == 3 && !strcmp(more, "primary");
			snprintf(on[n_on++], sizeof on[0], "%s", name);
			if (was_primary)
				snprintf(primary, sizeof primary, "%s", name);
		} else if (got >= 2 && !strcmp(state, "disconnected") && n_off < 8) {
			snprintf(off[n_off++], sizeof off[0], "%s", name);
		}
		p = e ? e + 1 : p + strlen(p);
	}
	str_free(&out);
	if (!n_on)
		return;
	if (!primary[0])
		snprintf(primary, sizeof primary, "%s", on[0]);
	Str args = { 0 };
	str_addf(&args, "--output '%s' --auto --primary --pos 0x0", primary);
	char left[64];
	snprintf(left, sizeof left, "%.63s", primary);
	for (int i = 0; i < n_on; i++) {
		if (!strcmp(on[i], primary))
			continue;
		str_addf(&args, " --output '%s' --auto --right-of '%s'", on[i],
				 left);
		snprintf(left, sizeof left, "%.63s", on[i]);
	}
	for (int i = 0; i < n_off; i++)
		str_addf(&args, " --output '%s' --off", off[i]);
	snprintf(script, sizeof script, "DISPLAY=:%d XAUTHORITY=%s/xauth xrandr %s",
			 DISPLAY_NO, q, args.p ? args.p : "");
	str_free(&args);
	Str o = { 0 };
	int r = -1;
	ssh_capture(dest, script, &o, &r);
	str_free(&o);
}

bool bare_up(const char *name)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);
	Str os = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "cat /etc/os-release", &os, &rc) || rc != 0) {
		fprintf(stderr, "up: %s: cannot reach it\n", name);
		return false;
	}
	const Distro *d = distro_of(os.p ? os.p : "");
	str_free(&os);
	char there[600], root[520];
	if (!there_of(dest, there, sizeof there)) {
		fprintf(stderr, "up: %s: no $HOME\n", name);
		return false;
	}
	root_of(dest, root, sizeof root);
	if (!x_cookie(dest, there)) {
		fprintf(stderr, "up: %s: no cookie in %s/xauth\n", name, there);
		return false;
	}
	/* The console's layout given to every keyboard the server opens: a
	 * device keeps the keymap it was made with, and the console's is not
	 * the server's default -- setxkbmap after the start changes the core
	 * keyboard alone, and the rounds type on a device. */
	{
		Keyboard kb;
		keyboard_read(dest, &kb);
		if (kb.layout[0]) {
			Str c = { 0 };
			char dq[700];
			shq(dq, sizeof dq, there);
			str_addf(&c,
					 "mkdir -p %s/xorg.conf.d && cat > %s/xorg.conf.d/"
					 "10-fenestal-keyboard.conf <<'EOF'\n"
					 "Section \"InputClass\"\n"
					 "\tIdentifier \"fenestal keymap\"\n"
					 "\tMatchIsKeyboard \"on\"\n",
					 dq, dq);
			if (kb.model[0])
				str_addf(&c, "\tOption \"XkbModel\" \"%s\"\n", kb.model);
			str_addf(&c, "\tOption \"XkbLayout\" \"%s\"\n", kb.layout);
			if (kb.variant[0])
				str_addf(&c, "\tOption \"XkbVariant\" \"%s\"\n",
						 kb.variant);
			if (kb.options[0])
				str_addf(&c, "\tOption \"XkbOptions\" \"%s\"\n",
						 kb.options);
			str_adds(&c, "EndSection\nEOF\n");
			Str o = { 0 };
			int r = -1;
			ssh_capture(dest, c.p ? c.p : "true", &o, &r);
			str_free(&o);
			str_free(&c);
		}
	}
	const bool was = x_running(root);
	if (!was) {
		/* One server at a time, as bare_driver.py starts them: the
		 * compositors that would hold the display are stopped first. */
		/* One at a time: systemctl refuses the whole transaction when
		 * any unit it names is not loaded, and stops none of them. */
		char stop[400];
		snprintf(stop, sizeof stop,
				 "for u in %s; do systemctl stop $u 2>/dev/null; done; true",
				 WESTON_UNIT);
		Str o = { 0 };
		int r = -1;
		ssh_capture(root, stop, &o, &r);
		str_free(&o);
		if (!x_start(root, d->xorg, there))
			return false;
		bool up = false;
		for (int i = 0; i < 100 && !up; i++) {
			up = x_running(root);
			if (!up)
				sleep_s(0.2);
		}
		if (!up) {
			Str log = { 0 };
			char j[256];
			snprintf(j, sizeof j, "journalctl -u %s -n 5 -o cat", XORG_UNIT);
			ssh_capture(root, j, &log, &r);
			fprintf(stderr, "up: Xorg opened no socket: %s\n",
					log.p ? log.p : "no journal");
			str_free(&log);
			return false;
		}
	}
	x_arrange(dest, there);
	/* The console's layout on the server's keyboard: Xorg starts with US,
	 * and every key the round types would be read by that legend instead
	 * of the console's -- keymap.c's table is given de, and the X server
	 * has to agree. bare_driver.py's xtest_layout(), less the XTEST
	 * device, which this round does not type through. */
	{
		Keyboard kb;
		keyboard_read(dest, &kb);
		if (kb.layout[0]) {
			char q[700];
			shq(q, sizeof q, there);
			Str c = { 0 };
			str_addf(&c, "DISPLAY=:%d XAUTHORITY=%s/xauth setxkbmap",
					 DISPLAY_NO, q);
			if (kb.model[0])
				str_addf(&c, " -model %s", kb.model);
			str_addf(&c, " -layout %s", kb.layout);
			if (kb.variant[0])
				str_addf(&c, " -variant %s", kb.variant);
			if (kb.options[0])
				str_addf(&c, " -option %s", kb.options);
			str_adds(&c, " 2>/dev/null; true");
			Str o = { 0 };
			int r = -1;
			ssh_capture(dest, c.p ? c.p : "true", &o, &r);
			str_free(&o);
			str_free(&c);
		}
	}
	printf("  Xorg :%d on VT %d%s; a program there wants DISPLAY=:%d and\n"
		   "  XAUTHORITY=%s/xauth\n",
		   DISPLAY_NO, VT, was ? " (was up)" : "", DISPLAY_NO, there);
	return true;
}

bool bare_down(const char *name)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);
	char there[600], root[520];
	if (!there_of(dest, there, sizeof there)) {
		fprintf(stderr, "down: %s: no $HOME\n", name);
		return false;
	}
	root_of(dest, root, sizeof root);
	/* One at a time: systemctl refuses the whole transaction when any unit
	 * it names is not loaded, and stops none of them (measured, schenker,
	 * 2026-11-29: --down left Xorg running on its VT). */
	char script[1400];
	snprintf(script, sizeof script,
			 "for u in %s %s; do systemctl stop $u 2>/dev/null; done; true",
			 XORG_UNIT, WESTON_UNIT);
	Str o = { 0 };
	int r = -1;
	ssh_capture(root, script, &o, &r);
	str_free(&o);
	/* The VT that was in front given back, as bare_driver.py's vt_back():
	 * a round's VT is a console nothing has written to. */
	char q[700];
	shq(q, sizeof q, there);
	snprintf(script, sizeof script,
			 "f=%s/vt-saved; v=$(cat $f 2>/dev/null); rm -f $f; case $v in "
			 "tty[0-9]*) chvt \"${v#tty}\" ;; esac",
			 q);
	o = (Str){ 0 };
	ssh_capture(root, script, &o, &r);
	str_free(&o);
	printf("  the servers stopped and the VT given back\n");
	return true;
}

/* ---- weston ------------------------------------------------------------- */

static void keyboard_read(const char *dest, Keyboard *kb)
{
	memset(kb, 0, sizeof *kb);
	Str  out = { 0 };
	int  rc  = -1;
	if (!ssh_capture(dest,
					 "cat /etc/default/keyboard 2>/dev/null || "
					 "cat /etc/vconsole.conf 2>/dev/null",
					 &out, &rc) || rc != 0 || !out.p) {
		str_free(&out);
		return;
	}
	for (const char *p = out.p; *p;) {
		const char *e = strchr(p, '\n');
		const char *eq = memchr(p, '=', e ? (size_t)(e - p) : strlen(p));
		if (eq && !strncmp(p, "XKB", 3)) {
			const size_t nl = (size_t)(eq - p);
			const char *v = eq + 1;
			size_t vl = e ? (size_t)(e - v) : strlen(v);
			if (vl && (v[0] == '"' || v[0] == '\'')) {
				v++;
				vl--;
				if (vl && (v[vl - 1] == '"' || v[vl - 1] == '\''))
					vl--;
			}
			const struct {
				const char *name;
				char       *out;
				size_t      cap;
			} F[] = {
				{ "XKBMODEL", kb->model, sizeof kb->model },
				{ "XKBLAYOUT", kb->layout, sizeof kb->layout },
				{ "XKBVARIANT", kb->variant, sizeof kb->variant },
				{ "XKBOPTIONS", kb->options, sizeof kb->options },
			};
			for (size_t i = 0; i < sizeof F / sizeof F[0]; i++)
				if (nl == strlen(F[i].name) &&
					!strncmp(p, F[i].name, nl))
					snprintf(F[i].out, F[i].cap, "%.*s", (int)vl, v);
		}
		p = e ? e + 1 : p + strlen(p);
	}
	str_free(&out);
}

void bare_console_keyboard(const char *dest, char layout[64],
						   char variant[64], char options[64])
{
	Keyboard kb;
	keyboard_read(dest, &kb);
	snprintf(layout, 64, "%s", kb.layout);
	snprintf(variant, 64, "%s", kb.variant);
	snprintf(options, 64, "%s", kb.options);
}

/* weston.ini's text: no panel, no lock, no animation, no blanking; a repaint
 * window of 10 ms, not weston's 7, whose GL repaint of a full-window wl_shm
 * buffer misses the vblank on the thinkpad's Ironlake (DESIGN *KMS: no
 * window server*); and the console's layout, which weston reads from nowhere
 * else. */
static void weston_ini(const Keyboard *kb, char *out, size_t n)
{
	const char *keys[4][2] = { { "keymap_model", kb->model },
							   { "keymap_layout", kb->layout },
							   { "keymap_variant", kb->variant },
							   { "keymap_options", kb->options } };
	Str s = { 0 };
	str_adds(&s, "[core]\nidle-time=0\nrequire-input=false\n"
				 "repaint-window=10\n"
				 /* Named, not left to the default: weston 15 runs the
				  * kiosk shell here otherwise, which maximises every
				  * window and ignores its unset_maximized -- the round's
				  * maximize-and-restore found it (the Pi, 2026-11-30).
				  * `desktop`, not the module's file name. */
				 "shell=desktop\n\n[shell]\npanel-position=none\n"
				 "locking=false\nanimation=none\nclose-animation=none\n"
				 "startup-animation=none\n\n[libinput]\naccel-profile=flat\n");
	bool any = false;
	for (int i = 0; i < 4; i++)
		if (keys[i][1][0]) {
			if (!any)
				str_adds(&s, "\n[keyboard]\n");
			any = true;
			str_addf(&s, "%s=%s\n", keys[i][0], keys[i][1]);
		}
	snprintf(out, n, "%s", s.p ? s.p : "");
	str_free(&s);
}

bool bare_weston(const char *name)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);
	Str uid = { 0 };
	int rc  = -1;
	if (!ssh_capture(dest, "id -u", &uid, &rc) || rc != 0) {
		fprintf(stderr, "weston: %s: no id -u\n", name);
		return false;
	}
	char u[32], there[600], root[520];
	trimmed(uid.p ? uid.p : "", u, sizeof u);
	str_free(&uid);
	if (!there_of(dest, there, sizeof there)) {
		fprintf(stderr, "weston: %s: no $HOME\n", name);
		return false;
	}
	root_of(dest, root, sizeof root);
	char wsock[512], ini[700];
	snprintf(wsock, sizeof wsock, "/run/user/%s/%s", u, WAYLAND_SOCKET);
	snprintf(ini, sizeof ini, "%s/weston.ini", there);

	Keyboard kb;
	keyboard_read(dest, &kb);
	char text[1400];
	weston_ini(&kb, text, sizeof text);
	/* Written where it differs: a weston started with another ini is the
	 * wrong one, and is stopped and started again. */
	Str  now = { 0 };
	char qini[720];
	shq(qini, sizeof qini, ini);
	char cmd[900];
	snprintf(cmd, sizeof cmd, "cat %s 2>/dev/null", qini);
	ssh_capture(dest, cmd, &now, &rc);
	const bool same = rc == 0 && now.p && !strcmp(now.p, text);
	str_free(&now);

	Str  run   = { 0 };
	char qsock[520], script[700];
	shq(qsock, sizeof qsock, wsock);
	snprintf(script, sizeof script,
			 "systemctl is-active -q %s && test -S %s && echo up",
			 WESTON_UNIT, qsock);
	const bool up = ssh_capture(root, script, &run, &rc) && rc == 0 &&
					run.p && strstr(run.p, "up");
	str_free(&run);

	if (!same || !up) {
		if (!same) {
			char tmp[] = "/tmp/fnl-weston-XXXXXX";
			const int fd = mkstemp(tmp);
			if (fd < 0)
				return false;
			FILE *f = fdopen(fd, "w");
			if (!f) {
				close(fd);
				remove(tmp);
				return false;
			}
			fputs(text, f);
			fclose(f);
			char qdir[620], wscript[1400];
			shq(qdir, sizeof qdir, there);
			snprintf(wscript, sizeof wscript, "mkdir -p %s && cat > %s", qdir,
					 qini);
			Str o = { 0 };
			int r = -1;
			const bool wrote =
				ssh_stream(dest, wscript, 0, tmp, &o, &r) && r == 0;
			str_free(&o);
			remove(tmp);
			if (!wrote) {
				fprintf(stderr, "weston: %s: writing %s failed\n", name, ini);
				return false;
			}
		}
		{
			/* The servers give the display up first -- its own included:
			 * systemd-run refuses a unit that is loaded, and a weston
			 * still running would keep the ini it was started with. */
			char stop[500];
			snprintf(stop, sizeof stop,
					 "for u in %s %s; do systemctl stop $u 2>/dev/null; "
					 "done; true",
					 XORG_UNIT, WESTON_UNIT);
			Str o = { 0 };
			int r = -1;
			ssh_capture(root, stop, &o, &r);
			str_free(&o);
		}
		char qthere[620], qini2[720], start[2400];
		shq(qthere, sizeof qthere, there);
		shq(qini2, sizeof qini2, ini);
		snprintf(start, sizeof start,
				 "rm -f %s; exec systemd-run --unit=%s --collect --quiet "
				 "-p PAMName=login -p User=%s -p TTYPath=/dev/tty%d "
				 "-p TTYReset=yes -p TTYVHangup=yes -p StandardInput=tty-fail "
				 "-p StandardOutput=journal -p StandardError=journal "
				 "-p WorkingDirectory=%s -E XDG_SESSION_TYPE=wayland "
				 "/usr/bin/weston --backend=drm --socket=%s --idle-time=0 "
				 "--debug --config=%s",
				 qsock, WESTON_UNIT, u, VT, qthere, WAYLAND_SOCKET, qini2);
		Str  o = { 0 };
		int  r = -1;
		const bool started =
			ssh_stream(root, start, 20, NULL, &o, &r) && r == 0;
		if (!started) {
			fprintf(stderr, "weston: weston would not start: %s\n",
					o.p ? o.p : "no answer");
			str_free(&o);
			return false;
		}
		str_free(&o);
		/* The VT taken and saved, as bare_driver.py's _vt_take(): a start
		 * that failed must neither save nor switch. */
		char vt[1000], qvt[1100], vtc[2400];
		snprintf(vt, sizeof vt, "%s/%s", there, VT_SAVED);
		shq(qvt, sizeof qvt, vt);
		snprintf(vtc, sizeof vtc,
				 "{ [ -e %s ] || cat /sys/class/tty/tty0/active > %s; } "
				 "2>/dev/null; chvt %d",
				 qvt, qvt, VT);
		Str so = { 0 };
		ssh_capture(root, vtc, &so, &r);
		str_free(&so);
		bool live = false;
		for (int i = 0; i < 150 && !live; i++) {
			snprintf(script, sizeof script,
					 "systemctl is-active -q %s && test -S %s && echo up",
					 WESTON_UNIT, qsock);
			Str w = { 0 };
			live = ssh_capture(root, script, &w, &rc) && rc == 0 && w.p &&
				   strstr(w.p, "up");
			str_free(&w);
			if (!live)
				sleep_s(0.2);
		}
		if (!live) {
			Str log = { 0 };
			char j[256];
			snprintf(j, sizeof j, "journalctl -u %s -n 8 -o cat",
					 WESTON_UNIT);
			ssh_capture(root, j, &log, &r);
			fprintf(stderr, "weston: weston opened no socket: %s\n",
					log.p ? log.p : "no journal");
			str_free(&log);
			return false;
		}
	}
	printf("  weston on VT %d, socket %s; a client there wants "
		   "WAYLAND_DISPLAY=%s\n  and XDG_RUNTIME_DIR=/run/user/%s\n",
		   VT, wsock, WAYLAND_SOCKET, u);
	return true;
}

bool bare_driver_move(const char *name, const char *driver)
{
	/* One of the two the helper takes, and nothing else: the word is sent
	 * as `sh -s <driver>` to a root shell, so it is a whitelist and not a
	 * filter of the characters that happened to be thought of. */
	if (strcmp(driver, "nouveau") != 0 && strcmp(driver, "nvidia") != 0) {
		fprintf(stderr, "driver: '%s' is no driver's name: nouveau or "
						"nvidia\n", driver);
		return false;
	}
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	char root[520];
	root_of(dest, root, sizeof root);
	char self[1024], gpu[1100];
	if (!pf_self_dir(self, sizeof self)) {
		fprintf(stderr, "driver: cannot find this program's directory\n");
		return false;
	}
	snprintf(gpu, sizeof gpu, "%s/../../../tools/gpu-driver.sh", self);
	FILE *probe = fopen(gpu, "rb");
	if (!probe) {
		fprintf(stderr, "driver: no %s\n", gpu);
		return false;
	}
	fclose(probe);
	char script[128];
	snprintf(script, sizeof script, "sh -s %s", driver);
	Str  out = { 0 };
	int  rc  = -1;
	const bool ran = ssh_stream(root, script, 90, gpu, &out, &rc);
	if (!ran) {
		fprintf(stderr, "driver: %s: the helper could not be run\n", name);
		str_free(&out);
		return false;
	}
	/* The last line, with the helper's own prefix turned into what the
	 * round says. */
	char said[512] = "";
	if (out.p) {
		const char *last = out.p, *p = out.p;
		while (*p) {
			const char *e = strchr(p, '\n');
			if (e > p)
				last = p;
			p = e ? e + 1 : p + strlen(p);
		}
		snprintf(said, sizeof said, "%.500s", last);
		char *nl = strchr(said, '\n');
		if (nl)
			*nl = '\0';
	}
	str_free(&out);
	if (rc != 0) {
		if (rc == 2 || rc == 255) {
			fprintf(stderr, "driver: skipped -- %s\n", said[0] ? said : name);
			return false;
		}
		fprintf(stderr, "driver: the GPU on %s did not move to %s: %s\n", name,
				driver, said[0] ? said : "the helper exited non-zero");
		return false;
	}
	const char *at = strstr(said, "fenestal-gpu-driver: ");
	printf("%s\n", at ? at + strlen("fenestal-gpu-driver: kernel driver: ")
					  : said);
	/* NVIDIA's userspace back, as nvidia_userspace(True) does: the stash
	 * emptied into place, whether the boot's unit is there or not. */
	{
		char body[1200];
		snprintf(body, sizeof body,
				 "for f in %s %s %s; do case \"$f\" in /usr/*) : ;; *) exit 1 "
				 ";; esac; if [ -e %s$f ] && [ ! -e $f ]; then mv %s$f $f || "
				 "exit 1; fi; done",
				 "/usr/share/vulkan/icd.d/nvidia_icd.json",
				 "/usr/share/vulkan/implicit_layer.d/nvidia_layers.json",
				 "/usr/share/glvnd/egl_vendor.d/10_nvidia.json",
				 "/var/lib/fenestal/nvidia-off", "/var/lib/fenestal/nvidia-off");
		Str u = { 0 };
		int r = -1;
		if (!(ssh_capture(root, body, &u, &r) && r == 0))
			fprintf(stderr,
					"driver: NVIDIA's userspace was not put back: %s\n",
					u.p ? u.p : "no answer");
		str_free(&u);
	}
	return true;
}

/* ---- setup -------------------------------------------------------------- */

/* bare_driver.py's INSTALL: only what the machine has not got is asked for,
 * which on a live key is nothing. */
#define INSTALL \
	"has() { %s; }\n" \
	"missing=\n" \
	"for p in %s; do\n" \
	"    has \"$p\" || missing=\"$missing $p\"\n" \
	"done\n" \
	"if [ -z \"$missing\" ]; then\n" \
	"    echo \"every package is there\"\n" \
	"else\n" \
	"    %s \"$missing\"\n" \
	"fi\n"

/* As root, after the packages: the account into group input, which the KMS
 * backend reads the devices as; into video and render where the distribution
 * has them, so that the DRM nodes stay reachable when Xorg's VT makes the
 * seat's session inactive and logind takes their ACLs away (a desktop that
 * keeps the user out of them has not got the group); uinput loaded and
 * loaded at boot, which is the Wayland and KMS rounds' hands; nouveau's bus
 * subdev quieted on a machine with an NVIDIA GPU (debug=bus=fatal, read when
 * the module is loaded from the root filesystem -- the helper's loads -- and
 * not from an initramfs): those faults are the graphics engine's init running
 * a VBIOS script that reads 0x619444 three times at every resume
 * (gm107_gr_init_bios_2; freedesktop bug 111392, harmless, no fix), and one
 * more at every bind. nouveau's config=disp=0 was tried first and stops none
 * of them: the reader is not the display's. And the kernel's messages on VT
 * 12: an i915 error over a drawn frame read as the round's own on schenker
 * (2026-11-24). The three the rounds depend on end the script where they
 * fail: its status is otherwise the last thing it ran, and --setup would
 * report success with the account still out of `input`. */
#define SETUP_ROOT \
	"usermod -aG input %s || exit 1\n" \
	"for g in video render; do\n" \
	"    getent group \"$g\" >/dev/null || continue\n" \
	"    usermod -aG \"$g\" %s || exit 1\n" \
	"done\n" \
	"modprobe uinput || exit 1\n" \
	"echo uinput > /etc/modules-load.d/fenestal-uinput.conf || exit 1\n" \
	"if grep -qs 0x10de /sys/bus/pci/devices/*/vendor; then\n" \
	"    cat > /etc/modprobe.d/fenestal-nouveau.conf <<EOF\n" \
	"# nouveau's bus subdev reports MMIO faults; on a GM107 the graphics\n" \
	"# engine's init runs a VBIOS script that reads 0x619444 three times at\n" \
	"# every resume (gm107_gr_init_bios_2; freedesktop bug 111392, harmless,\n" \
	"# no fix). fenestal: tools/drive/bare_driver.py --setup.\n" \
	"options nouveau debug=bus=fatal\n" \
	"EOF\n" \
	"fi\n" \
	"logcons=$(command -v setlogcons)\n" \
	"if [ -n \"$logcons\" ]; then\n" \
	"    cat > /etc/systemd/system/fenestal-logcons.service <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: kernel messages on VT 12, not the VT in front\n" \
	"\n" \
	"[Service]\n" \
	"Type=oneshot\n" \
	"RemainAfterExit=yes\n" \
	"# The redirect is honoured only where VT 12 is allocated, and a machine\n" \
	"# that sets up ttys 1-6 has no VT 12 at all: setlogcons succeeds and " \
	"every\n" \
	"# message still lands on the VT in front. Opening it allocates it, " \
	"and the\n" \
	"# allocation outlives this shell (bare_driver.py, 2026-11-24).\n" \
	"ExecStartPre=/bin/sh -c 'exec 3<>/dev/tty12'\n" \
	"ExecStart=$logcons 12\n" \
	"\n" \
	"[Install]\n" \
	"WantedBy=multi-user.target\n" \
	"EOF\n" \
	"    systemctl daemon-reload &&\n" \
	"        systemctl enable --now -q fenestal-logcons.service || exit 1\n" \
	"else\n" \
	"    echo \"no setlogcons (kbd): the kernel's messages stay on the VT in " \
	"front\"\n" \
	"fi\n"

/* As root: tools/gpu-driver.sh, on stdin, installed for the library's switch
 * (FNL_GPU_DRIVER), and two ways for the account to run it. systemd's socket
 * first: its group's members may connect, the account is put in it, and each
 * connection is a service of its own, in which a move outlives its caller,
 * and whose OnFailure binds a driver again where a move was killed halfway
 * (DESIGN *Another kernel driver, with the window open*). Then a sudoers rule
 * that lets the account run it and nothing else, for a library that asks
 * through sudo, checked by visudo before it is put in place. The harness
 * reaches the helper as root either way. */
#define SETUP_GPU_DRIVER \
	"there=%s\n" \
	"cat > \"$there.new\" && chmod 755 \"$there.new\" && mv \"$there.new\" " \
	"\"$there\"\n" \
	"groupadd -f -r %s && usermod -a -G %s %s || exit 1\n" \
	"units=/etc/systemd/system\n" \
	"cat > \"$units/fenestal-gpu-driver.socket\" <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: an NVIDIA GPU moved between its kernel drivers\n" \
	"\n" \
	"[Socket]\n" \
	"ListenStream=%s\n" \
	"SocketUser=root\n" \
	"SocketGroup=%s\n" \
	"SocketMode=0660\n" \
	"Accept=yes\n" \
	"MaxConnections=8\n" \
	"\n" \
	"[Install]\n" \
	"WantedBy=sockets.target\n" \
	"EOF\n" \
	"cat > \"$units/fenestal-gpu-driver@.service\" <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: a move asked for on the GPU driver socket\n" \
	"OnFailure=fenestal-gpu-driver-rescue.service\n" \
	"\n" \
	"[Service]\n" \
	"ExecStart=$there serve\n" \
	"StandardInput=socket\n" \
	"StandardOutput=socket\n" \
	"StandardError=journal\n" \
	"TimeoutStopSec=60\n" \
	"EOF\n" \
	"cat > \"$units/fenestal-gpu-driver-rescue.service\" <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: an NVIDIA GPU a killed move left with no driver\n" \
	"\n" \
	"[Service]\n" \
	"Type=oneshot\n" \
	"ExecStart=$there rescue\n" \
	"EOF\n" \
	"systemctl daemon-reload &&\n" \
	"    systemctl enable --now -q fenestal-gpu-driver.socket || exit 1\n" \
	"echo \"$there installed behind %s, for group %s,\" \\\n" \
	"     \"which %s is in from the next login\"\n" \
	"command -v sudo >/dev/null || exit 0\n" \
	"rule=/etc/sudoers.d/fenestal-gpu-driver\n" \
	"echo \"%s ALL=(root) NOPASSWD: $there\" > \"$rule.new\"\n" \
	"chmod 440 \"$rule.new\"\n" \
	"if visudo -cqf \"$rule.new\"; then\n" \
	"    mv \"$rule.new\" \"$rule\"\n" \
	"    echo \"and %s may run it through sudo\"\n" \
	"else\n" \
	"    rm -f \"$rule.new\"\n" \
	"    echo \"visudo refused the rule for $there\" >&2\n" \
	"    exit 1\n" \
	"fi\n"

bool bare_setup(const char *name)
{
	char dest[256];
	const bool listed = bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);

	Str os = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "cat /etc/os-release", &os, &rc) || rc != 0) {
		fprintf(stderr, "setup: %s: cannot reach it\n", name);
		return false;
	}
	const Distro *d = distro_of(os.p ? os.p : "");
	str_free(&os);

	/* The same machine as root, and the account a round runs as: the
	 * destination's own, or the one it is logged in as. */
	char root[512];
	const char *at = strrchr(dest, '@');
	snprintf(root, sizeof root, "root@%s", at ? at + 1 : dest);
	char user[64] = "";
	if (at) {
		snprintf(user, sizeof user, "%.*s", (int)(at - dest), dest);
	} else {
		Str u = { 0 };
		if (!ssh_capture(dest, "id -un", &u, &rc) || rc != 0) {
			fprintf(stderr, "setup: %s: no id -un\n", name);
			return false;
		}
		trimmed(u.p ? u.p : "", user, sizeof user);
		str_free(&u);
	}

	/* The packages, as root: minutes of the machine's own network. */
	char pkgs[1024], script[8192];
	packages_of(d, pkgs, sizeof pkgs);
	snprintf(script, sizeof script, INSTALL, d->has, pkgs, d->install);
	Str  out = { 0 };
	bool ok  = ssh_stream(root, script, 900, NULL, &out, &rc) && rc == 0;
	if (!ok) {
		fprintf(stderr, "setup: installing there: %s\n",
				out.p ? out.p : "no answer");
		str_free(&out);
		return false;
	}
	/* The last line, as Python prints it: "every package is there", or the
	 * package manager's own ending. */
	{
		const char *last = "", *p = out.p ? out.p : "";
		while (*p) {
			const char *e = strchr(p, '\n');
			if (e > p)
				last = p;
			p = e ? e + 1 : p + strlen(p);
		}
		char line[512];
		const char *e = strchr(last, '\n');
		snprintf(line, sizeof line, "%.*s", (int)(e ? e - last : 0), last);
		if (*line)
			printf("%s\n", line);
	}
	str_free(&out);

	/* The account's groups, uinput and the log console. */
	snprintf(script, sizeof script, SETUP_ROOT, user, user);
	out = (Str){ 0 };
	if (!ssh_stream(root, script, 0, NULL, &out, &rc) || rc != 0) {
		fprintf(stderr, "setup: setting up input there: %s\n",
				out.p ? out.p : "no answer");
		str_free(&out);
		return false;
	}
	str_free(&out);

	/* tools/gpu-driver.sh, sent on standard input to the script above. */
	char self[1024], root_dir[1024], gpu[1100];
	if (!pf_self_dir(self, sizeof self)) {
		fprintf(stderr, "setup: cannot find this program's directory\n");
		return false;
	}
	snprintf(root_dir, sizeof root_dir, "%.1000s/../../..", self);
	snprintf(gpu, sizeof gpu, "%s/tools/gpu-driver.sh", root_dir);
	FILE *probe = fopen(gpu, "rb");
	if (!probe) {
		fprintf(stderr, "setup: no %s\n", gpu);
		return false;
	}
	fclose(probe);
	snprintf(script, sizeof script, SETUP_GPU_DRIVER, GPU_DRIVER_THERE,
			 GPU_DRIVER_GROUP, GPU_DRIVER_GROUP, user, GPU_DRIVER_SOCKET,
			 GPU_DRIVER_GROUP, GPU_DRIVER_SOCKET, GPU_DRIVER_GROUP, user,
			 user, user);
	out = (Str){ 0 };
	if (!ssh_stream(root, script, 0, gpu, &out, &rc) || rc != 0) {
		fprintf(stderr, "setup: installing %s there failed: %s\n",
				GPU_DRIVER_THERE, out.p ? out.p : "no answer");
		str_free(&out);
		return false;
	}
	printf("%s", out.p ? out.p : "");
	str_free(&out);

	/* The Vulkan drivers' and layers' debug info, by build id, as root: a
	 * driver updated since is a driver whose info --status says is missing. */
	run_debuginfo(root, d->debuginfod, "fetch", 1800, false);

	/* And the machine written down, so a bare round finds it by its name. */
	if (!listed) {
		char path[512], dir[512];
		hosts_path(path, sizeof path);
		snprintf(dir, sizeof dir, "%s", path);
		char *slash = strrchr(dir, '/');
		if (slash) {
			*slash = '\0';
			pf_mkdir_p(dir);
		}
		FILE *f = fopen(path, "a");
		if (f) {
			fprintf(f, "%s %s\n", name, dest);
			fclose(f);
			printf("wrote %s into %s\n", name, path);
		}
	}
	return true;
}

/* ---- staging ------------------------------------------------------------ */

/* ELF's e_machine of `path`, or 0 where it is not ELF. */
static unsigned elf_machine(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return 0;
	unsigned char head[20];
	const size_t  n = fread(head, 1, sizeof head, f);
	fclose(f);
	if (n < 20 || memcmp(head, "\x7f" "ELF", 4) != 0)
		return 0;
	return (unsigned)head[18] | (unsigned)head[19] << 8;
}

/* The tree a processor's Linux programs come from, and ELF's e_machine for
 * it: TREES in bare_driver.py. */
static const char *tree_for(const char *arch, unsigned *machine)
{
	if (!strcmp(arch, "aarch64")) {
		*machine = 0xB7;
		return "linux-arm64";
	}
	*machine = 0x3E;
	return "linux";
}

/* What system a machine runs, as the stage names the tree it takes: the
 * three the matrix drives over ssh -- Linux (the bare machines), macOS and
 * Windows. */
typedef enum { SYS_UNKNOWN, SYS_LINUX, SYS_MAC, SYS_WINDOWS } System;

static System system_of(const char *dest)
{
	Str  o  = { 0 };
	int  rc = -1;
	System s = SYS_UNKNOWN;
	if (ssh_capture(dest, "uname -s", &o, &rc) && rc == 0 && o.p) {
		if (strstr(o.p, "Darwin"))
			s = SYS_MAC;
		else if (strstr(o.p, "Linux"))
			s = SYS_LINUX;
	}
	str_free(&o);
	if (s != SYS_UNKNOWN)
		return s;
	/* cmd is the shell there, and a `cmd /c` inside it comes back with the
	 * ssh wrapper's own quote on it ("'ver\"' is not recognized"): the
	 * variable cmd sets is asked instead. */
	o = (Str){ 0 };
	if (ssh_capture(dest, "set OS", &o, &rc) && rc == 0 && o.p &&
		strstr(o.p, "Windows_NT"))
		s = SYS_WINDOWS;
	str_free(&o);
	return s;
}

/* A program and the bridge staged on a machine whose system is not Linux's:
 * the macOS tree's universal binary, or the win64 tree's .exe. No runtime
 * and no suppressions: those are the checkers' and the bare machines'.
 * `there` is the path the program took, as the round's --remote-dir and the
 * agent's own start want it. */
static bool stage_other(const char *dest, System sys, const char *variant,
						char *there, size_t n)
{
	const bool mac = sys == SYS_MAC;
	const char *tree = mac ? "macos" : "win64";
	char self[1024], root[1024], dir[1200], exe[1400], mcp[1400];
	if (!pf_self_dir(self, sizeof self)) {
		fprintf(stderr, "stage: cannot find this program's directory\n");
		return false;
	}
	snprintf(root, sizeof root, "%.1000s/../../..", self);
	snprintf(dir, sizeof dir, "%s/build/%s/%s", root, tree, variant);
	snprintf(exe, sizeof exe, "%s/fenestal-testbed%s", dir, mac ? "" : ".exe");
	snprintf(mcp, sizeof mcp, "%s/fenestal-mcp%s", dir, mac ? "" : ".exe");
	/* MoltenVK beside the program, where the library opens it directly: a
	 * Metal round still lists Vulkan's GPUs for the titlebar's box, and
	 * without it the listing is an error. */
	char molten[1400];
	snprintf(molten, sizeof molten, "%s/libMoltenVK.dylib", dir);
	for (int i = 0; i < (mac ? 3 : 2); i++) {
		const char *f_name = i == 0 ? exe : i == 1 ? mcp : molten;
		FILE *f = fopen(f_name, "rb");
		if (!f) {
			fprintf(stderr, "stage: no %s -- ./build.sh %s %s\n", f_name, tree,
					variant);
			return false;
		}
		fclose(f);
	}
	char dst[1200];
	if (mac)
		snprintf(dst, sizeof dst, "fenestal/drive/%s", variant);
	else
		snprintf(dst, sizeof dst, "C:/fenestal/drive");
	char mk[1600], o_s[6200];
	Str  o  = { 0 };
	int  rc = -1;
	if (mac)
		snprintf(mk, sizeof mk, "mkdir -p %s", dst);
	else
		snprintf(mk, sizeof mk,
				 "if not exist \"C:\\\\fenestal\\\\drive\" mkdir "
				 "\"C:\\\\fenestal\\\\drive\"");
	ssh_capture(dest, mk, &o, &rc);
	str_free(&o);
	if (mac)
		snprintf(o_s, sizeof o_s,
				 "scp -q -o BatchMode=yes -o ConnectTimeout=5 '%.1200s' "
				 "'%.1200s' '%.1200s' '%.500s:%.1000s/'",
				 exe, mcp, molten, dest, dst);
	else
		snprintf(o_s, sizeof o_s,
				 "scp -q -o BatchMode=yes -o ConnectTimeout=5 '%.1200s' "
				 "'%.1200s' '%.500s:%.1100s/'",
				 exe, mcp, dest, dst);
	const bool sent = sh_run(o_s, &o, &rc) && rc == 0;
	if (!sent) {
		fprintf(stderr, "stage: %s: copying %s failed\n", dest, exe);
		str_free(&o);
		return false;
	}
	str_free(&o);
	if (mac)
		snprintf(there, n, "%s/fenestal-testbed", dst);
	else
		snprintf(there, n, "C:\\fenestal\\drive\\fenestal-testbed.exe");
	printf("stage: %s -> %s:%s\n", exe, dest, there);
	return true;
}

bool bare_stage_dest(const char *dest, const char *variant, char *there,
					 size_t n)
{
	const System sys = system_of(dest);
	if (sys == SYS_MAC || sys == SYS_WINDOWS)
		return stage_other(dest, sys, variant, there, n);
	return false;
}

bool bare_stage(const char *name, const char *variant, char *there, size_t n)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	if (bare_stage_dest(dest, variant, there, n))
		return true;
	{
		const System sys = system_of(dest);
		if (sys == SYS_MAC || sys == SYS_WINDOWS)
			return false;
	}

	Str arch = { 0 }, home = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "uname -m", &arch, &rc) || rc != 0) {
		fprintf(stderr, "stage: %s: cannot reach it\n", name);
		return false;
	}
	if (!ssh_capture(dest, "echo $HOME", &home, &rc) || rc != 0) {
		fprintf(stderr, "stage: %s: no $HOME\n", name);
		str_free(&arch);
		return false;
	}
	char a[64], h[512];
	trimmed(arch.p ? arch.p : "", a, sizeof a);
	trimmed(home.p ? home.p : "", h, sizeof h);
	str_free(&arch);
	str_free(&home);

	unsigned     want = 0;
	const char  *tree = tree_for(a, &want);

	/* This program's own directory is build/<tree>/<variant>/; three
	 * levels up is the tree, and the program to send is the target tree's
	 * beside it. */
	char self[1024];
	if (!pf_self_dir(self, sizeof self)) {
		fprintf(stderr, "stage: cannot find this program's directory\n");
		return false;
	}
	char root[1024];
	snprintf(root, sizeof root, "%.1000s/../../..", self);
	char exe[1200];
	snprintf(exe, sizeof exe, "%s/build/%s/%s/fenestal-testbed", root, tree,
			 variant);
	FILE *probe = fopen(exe, "rb");
	if (!probe) {
		fprintf(stderr,
				"stage: no %s -- ./build.sh %s %s (the %s machine's tree)\n",
				exe, tree, variant, a);
		return false;
	}
	fclose(probe);
	const unsigned got = elf_machine(exe);
	if (got && got != want) {
		fprintf(stderr,
				"stage: %s is built for machine %#x and %s is %s: it takes "
				"the %s tree's\n",
				exe, got, name, a, tree);
		return false;
	}

	/* The directory there: <home>/fenestal-drive/<tree>-<variant>/, and the
	 * program under it. */
	char dst[1200];
	snprintf(dst, sizeof dst, "%s/%s/%s-%s", h, DRIVE_DIR, tree, variant);
	char mk[1400];
	snprintf(mk, sizeof mk, "mkdir -p '%s'", dst);
	Str o = { 0 };
	ssh_capture(dest, mk, &o, &rc);
	str_free(&o);
	if (rc != 0) {
		fprintf(stderr, "stage: %s: cannot make %s\n", name, dst);
		return false;
	}
	/* The bridge too: a round there is reached through
	 * `<dir>/fenestal-mcp <socket>`, the remote's stdio its own. */
	char mcp[1300], dir[1200];
	snprintf(dir, sizeof dir, "%s", exe);
	char *slash = strrchr(dir, '/');
	if (slash)
		*slash = '\0';
	snprintf(mcp, sizeof mcp, "%.1100s/fenestal-mcp", dir);
	char scp[4800];
	snprintf(scp, sizeof scp,
			 "scp -q -o BatchMode=yes -o ConnectTimeout=5 '%.1200s' "
			 "'%.1200s' '%.500s:%.1100s/'",
			 exe, mcp, dest, dst);
	const bool sent = sh_run(scp, &o, &rc) && rc == 0;
	str_free(&o);
	if (!sent) {
		fprintf(stderr, "stage: %s: copying %s failed\n", name, exe);
		return false;
	}
	/* The hands too: uinput devices made there, as root. A tree builds
	 * one; one that is missing is a stage without hands, and a round there
	 * says so rather than typing into nothing. */
	char hands[1300];
	snprintf(hands, sizeof hands, "%s/build/%s/%s/uinput-hands", root, tree,
			 variant);
	FILE *hf = fopen(hands, "rb");
	if (hf) {
		fclose(hf);
		char hscp[4400];
		snprintf(hscp, sizeof hscp,
				 "scp -q -o BatchMode=yes -o ConnectTimeout=5 '%.1200s' "
				 "'%.500s:%.1100s/'",
				 hands, dest, dst);
		Str ho = { 0 };
		int hr = -1;
		sh_run(hscp, &ho, &hr);
		str_free(&ho);
	}
	/* And the scanout's reader, for the KMS round's pictures. */
	char grab[1300];
	snprintf(grab, sizeof grab, "%s/build/%s/%s/kms_grab", root, tree,
			 variant);
	FILE *gf = fopen(grab, "rb");
	if (gf) {
		fclose(gf);
		char gscp[4400];
		snprintf(gscp, sizeof gscp,
				 "scp -q -o BatchMode=yes -o ConnectTimeout=5 '%.1200s' "
				 "'%.500s:%.1100s/'",
				 grab, dest, dst);
		Str go = { 0 };
		int gr = -1;
		sh_run(gscp, &go, &gr);
		str_free(&go);
	}
	snprintf(there, n, "%s/fenestal-testbed", dst);

	/* The suppressions a checker reads, and the runtime it links, this
	 * desktop's own copy: the instrumentation and the runtime are one
	 * compiler's, and the machine's distribution ships another's. A program
	 * of another processor gets no runtime sent -- the copies beside this
	 * host's cross compiler are not the machine's either, and ldd there
	 * says when the machine has not got one (bare_driver.install()). */
	char supp[2][1200];
	int  ns = 0;
	snprintf(supp[ns++], sizeof supp[0], "%.1000s/lsan.supp", root);
	snprintf(supp[ns++], sizeof supp[0], "%.1000s/tsan.supp", root);
	char scp_supp[4400];
	snprintf(scp_supp, sizeof scp_supp,
			 "scp -q -o BatchMode=yes -o ConnectTimeout=5 "
			 "'%.1100s' '%.1100s' '%.500s:%.1100s/' 2>/dev/null",
			 supp[0], supp[1], dest, dst);
	sh_run(scp_supp, &o, &rc);
	str_free(&o);
	if (!strcmp(variant, "asan") || !strcmp(variant, "tsan")) {
		char host[64];
		const char *h_arch = "";
		{
			Str u = { 0 };
			int r = -1;
			if (sh_run("uname -m", &u, &r) && u.p) {
				trimmed(u.p, host, sizeof host);
				h_arch = host;
			}
			str_free(&u);
		}
		if (!strcmp(h_arch, a)) {
			/* The runtimes `exe` links, by soname, and this host's copy
			 * of each from its own compiler. */
			Str need = { 0 };
			int r = -1;
			char dyn[1300];
			snprintf(dyn, sizeof dyn,
					 "readelf -d '%.1100s' 2>/dev/null | "
					 "grep -oE 'lib(asan|tsan|ubsan|lsan)\\.so\\.[0-9]+' | "
					 "sort -u", exe);
			if (sh_run(dyn, &need, &r) && need.p) {
				for (char *line = need.p; *line;) {
					char *nl = strchr(line, '\n');
					if (nl)
						*nl = '\0';
					if (*line) {
						char find[256], path[1024];
						Str  where = { 0 };
						snprintf(find, sizeof find,
								 "gcc -print-file-name='%.120s' 2>/dev/null",
								 line);
						int fr = -1;
						if (sh_run(find, &where, &fr) && where.p) {
							trimmed(where.p, path, sizeof path);
							if (path[0] == '/' && access(path, R_OK) == 0) {
								char rt_scp[2600];
								snprintf(rt_scp, sizeof rt_scp,
										 "scp -q -o BatchMode=yes "
										 "'%.1000s' '%.500s:%.1100s/'",
										 path, dest, dst);
								Str ro = { 0 };
								int rr = -1;
								sh_run(rt_scp, &ro, &rr);
								str_free(&ro);
							}
						}
						str_free(&where);
					}
					line = nl ? nl + 1 : line + strlen(line);
				}
			}
			str_free(&need);
		}
	}

	/* It links there: the same ldd the program will be run under, with the
	 * staged runtime first where one was sent -- ldd without it reports
	 * libasan.so.N not found on a machine that has none installed, and a
	 * checker round runs with it (remote_start() sets the same path). */
	char ldd[1700];
	snprintf(ldd, sizeof ldd, "LD_LIBRARY_PATH='%s' ldd '%s' 2>&1", dst,
			 there);
	Str out = { 0 };
	const bool asked = ssh_capture(dest, ldd, &out, &rc);
	if (asked && out.p && strstr(out.p, "not found")) {
		fprintf(stderr, "stage: %s has not got a library %s links:\n%s", name,
				exe, out.p);
		str_free(&out);
		return false;
	}
	str_free(&out);
	printf("stage: %s -> %s\n", exe, there);
	return true;
}

#endif /* !_WIN32 */
