/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * An NVIDIA GPU moved between nouveau and NVIDIA's own module while the
 * machine runs, with no reboot (DESIGN *Another kernel driver, with the
 * window open*). Built in every Linux tree as fenestal-gpu-driver and
 * installed as /usr/local/sbin/fenestal-gpu-driver by `round --setup`, from
 * the tree the machine's processor takes, which puts systemd's socket in
 * front of it -- /run/fenestal-gpu-driver.sock, for the group fenestal-gpu
 * -- and a sudoers rule beside it; called by the library's KMS backend
 * (FNL_GPU_DRIVER) through the socket, or through sudo where there is none,
 * and by the harness as root (`round --driver`, `bare-run --driver`), which
 * copies it over for the one move.
 *
 *   fenestal-gpu-driver list                every NVIDIA GPU, one a line:
 *                                           its address, the driver bound
 *                                           ("none") and the drivers this
 *                                           kernel has a module for
 *   fenestal-gpu-driver <driver> [address]  that driver bound, as root
 *   fenestal-gpu-driver serve               a move, read as a line from
 *                                           stdin, and `status: <n>`
 *                                           written after its lines: the
 *                                           socket's service, whose client
 *                                           sees no exit status
 *   fenestal-gpu-driver rescue              an NVIDIA GPU left with no
 *                                           driver bound to one: the
 *                                           service's OnFailure
 *
 * The two drivers let the GPU go differently, each the way it survives:
 *
 *   NVIDIA's module stays loaded and the GPU is unbound from it through
 *   sysfs. Loading it was 1.7 of the 1.9 s a move onto it took, and bound
 *   again it takes 0.4 s; with nothing bound it is cheap for its userspace,
 *   which without it spent 2.5 s a load trying to load it. Held open, its
 *   unbind waits for the holder to close and then completes -- a stall and
 *   not damage -- so the holders are looked for first, and named while it
 *   waits.
 *
 *   nouveau is unloaded, never unbound: an unbind with a Vulkan device open
 *   on it panicked the kernel (7.2.11, in nouveau_ttm_fini), where unloading
 *   refuses, atomically, while anything holds the module -- an open node, a
 *   descriptor in flight, a buffer another driver imported. By rmmod, which
 *   unloads nouveau alone: modprobe -r also unloads what it alone used,
 *   which the next move onto it loads again. It is loaded again ahead of
 *   that move, while NVIDIA's module drives the GPU (preload()).
 *
 * A move once begun is finished. From the lock on, hangup, interrupt,
 * terminate and a closed pipe are ignored, here and in what this runs -- an
 * ignored signal stays ignored across exec: a helper stopped between the
 * one driver letting go and the other binding would leave the GPU with no
 * driver. SIGKILL is left, and the service answers it with `rescue`.
 *
 * Only an NVIDIA display device bound to one of the two, or to nothing, is
 * moved, named by an address this machine lists (gpus()), whatever route
 * the request came by: the sudo rule lets the account pass any words, and a
 * path of its own would have root write through its symlinks. Two callers
 * take turns (LOCK). Exit status: 0 bound, 2 the GPU is held open -- each
 * holder printed as `held: <pid> <name>` -- and 1 anything else. Every line
 * goes out as it is made: the library logs each as it comes, so that a move
 * that waits says what for while it waits.
 */
/* flock(), pipe2() and the rest of Linux's own: the file is Linux's alone
 * (sysfs, the kernel's modules). */
#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEVICES "/sys/bus/pci/devices"
/* In /run and not /run/lock, which is world-writable on Debian, and made
 * root's alone: a lock any account may open is one it may hold, and every
 * move and rescue would wait it out. */
#define LOCK "/run/fenestal-gpu-driver.lock"
#define MAX_GPUS 8

/* The two drivers, in the order the list and the library name them. */
static const char *const DRIVERS[] = { "nouveau", "nvidia" };
#define DRIVER_COUNT (sizeof DRIVERS / sizeof DRIVERS[0])

/* The GPU a move or a rescue is on, and its sysfs directory. */
static char g[32], P[96];
static int  lock_fd = -1;
/* NVIDIA's persistence daemon, stopped by set_aside(). */
static bool persisted;

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void say_to(FILE *f, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("fenestal-gpu-driver: ", f);
	vfprintf(f, fmt, ap);
	fputc('\n', f);
	fflush(f);
	va_end(ap);
}

#define say(...) say_to(stdout, __VA_ARGS__)

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2), noreturn))
#endif
static void fail(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fflush(stdout);
	fputs("fenestal-gpu-driver: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

static long long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void nap_ms(long ms)
{
	struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
	while (nanosleep(&t, &t) != 0 && errno == EINTR) {
	}
}

/* argv run with our streams, or with both on /dev/null where `quiet`; its
 * exit status, 1 where it could not be run or was killed. */
static int run(const char *const argv[], bool quiet)
{
	fflush(stdout);
	fflush(stderr);
	const pid_t pid = fork();
	if (pid < 0)
		return 1;
	if (pid == 0) {
		if (lock_fd >= 0)
			close(lock_fd);
		if (quiet) {
			const int nul = open("/dev/null", O_RDWR);
			if (nul >= 0) {
				dup2(nul, 1);
				dup2(nul, 2);
			}
		}
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

static bool on_path(const char *name)
{
	const char *path = getenv("PATH");
	char        dir[512];
	if (!path || !path[0])
		path = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
	for (const char *p = path; *p;) {
		const size_t n = strcspn(p, ":");
		snprintf(dir, sizeof dir, "%.*s/%s", (int)n, p, name);
		if (n && access(dir, X_OK) == 0)
			return true;
		p += n + (p[n] == ':');
	}
	return false;
}

/* The first line of a small file, trimmed; "" where it cannot be read. */
static void read_line(const char *path, char *out, size_t n)
{
	FILE *f = fopen(path, "r");
	out[0]  = '\0';
	if (!f)
		return;
	if (fgets(out, (int)n, f))
		out[strcspn(out, "\n")] = '\0';
	fclose(f);
}

/* `text` and a newline written to a sysfs file, as echo writes it: one
 * write, its error the kernel's answer. */
static bool put(const char *path, const char *text)
{
	char buf[128];
	snprintf(buf, sizeof buf, "%s\n", text);
	const int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "fenestal-gpu-driver: %s: %s\n", path,
				strerror(errno));
		return false;
	}
	const ssize_t w   = write(fd, buf, strlen(buf));
	const int     err = errno;
	close(fd);
	if (w != (ssize_t)strlen(buf)) {
		fprintf(stderr, "fenestal-gpu-driver: %s: %s\n", path,
				strerror(w < 0 ? err : EIO));
		return false;
	}
	return true;
}

static bool is_gpu(const char *addr)
{
	char p[160], v[32];
	snprintf(p, sizeof p, DEVICES "/%s/vendor", addr);
	read_line(p, v, sizeof v);
	if (strcmp(v, "0x10de"))
		return false;
	snprintf(p, sizeof p, DEVICES "/%s/class", addr);
	read_line(p, v, sizeof v);
	return !strncmp(v, "0x03", 4);
}

static int by_name(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

/* Every NVIDIA display device, in the directory's order (sorted, as the
 * shell's glob gave them). */
static int gpus(char out[MAX_GPUS][32])
{
	DIR *d = opendir(DEVICES);
	int  n = 0;
	if (!d)
		return 0;
	for (struct dirent *e; (e = readdir(d)) && n < MAX_GPUS;) {
		const size_t len = strlen(e->d_name);
		if (e->d_name[0] != '.' && len < 32 && is_gpu(e->d_name))
			memcpy(out[n++], e->d_name, len + 1);
	}
	closedir(d);
	qsort(out, (size_t)n, sizeof out[0], by_name);
	return n;
}

/* The driver bound to `addr`, "none" where there is none. */
static void bound(const char *addr, char *out, size_t n)
{
	char p[160], l[256];
	snprintf(p, sizeof p, DEVICES "/%s/driver", addr);
	const ssize_t k = readlink(p, l, sizeof l - 1);
	if (k <= 0) {
		snprintf(out, n, "none");
		return;
	}
	l[k]             = '\0';
	const char *base = strrchr(l, '/');
	const int   w    = snprintf(out, n, "%s", base ? base + 1 : l);
	/* No driver's name is that long; a cut one would name another. */
	if (w < 0 || (size_t)w >= n)
		snprintf(out, n, "?");
}

static bool bound_is(const char *driver)
{
	char b[64];
	bound(g, b, sizeof b);
	return !strcmp(b, driver);
}

/* A module this kernel has: nouveau is the kernel's own, and NVIDIA's is
 * built for it by the package's DKMS, or not. */
static bool have(const char *module)
{
	const char *argv[] = { "modinfo", "-n", module, NULL };
	return run(argv, true) == 0;
}

static bool loaded(const char *module)
{
	char p[128];
	struct stat st;
	snprintf(p, sizeof p, "/sys/module/%s", module);
	return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_driver(const char *word)
{
	for (size_t i = 0; i < DRIVER_COUNT; i++)
		if (!strcmp(word, DRIVERS[i]))
			return true;
	return false;
}

/* The GPU's DRM nodes, card* and renderD*, as sysfs names them. */
static int nodes(char out[][32], int max)
{
	char dir[160];
	snprintf(dir, sizeof dir, "%s/drm", P);
	DIR *d = opendir(dir);
	int  n = 0;
	if (!d)
		return 0;
	for (struct dirent *e; (e = readdir(d)) && n < max;) {
		const size_t len = strlen(e->d_name);
		if ((!strncmp(e->d_name, "card", 4)
			 || !strncmp(e->d_name, "renderD", 7))
			&& len < 32)
			memcpy(out[n++], e->d_name, len + 1);
	}
	closedir(d);
	return n;
}

static int by_pid(const void *a, const void *b)
{
	const long x = *(const long *)a, y = *(const long *)b;
	return (x > y) - (x < y);
}

/*
 * The processes holding the GPU open on `driver`: its DRM nodes, and for
 * NVIDIA's also every /dev/nvidia*, one set for all of NVIDIA's GPUs -- not
 * on nouveau, where a program with NVIDIA's userspace loaded holds
 * /dev/nvidiactl and nothing of the GPU. A buffer another driver imported
 * and a descriptor in flight between two processes are in no table read
 * here; for nouveau the unload sees them, and for NVIDIA's they are an
 * unbind that waits. Each holder printed to `out` as `held: <pid>
 * <name>`; their count.
 */
static int holders(FILE *out, const char *driver)
{
	char       dri[16][32];
	const int  nn     = nodes(dri, 16);
	const bool nvidia = !strcmp(driver, "nvidia");
	long  *pids = NULL;
	size_t np = 0, cap = 0;
	DIR   *proc = opendir("/proc");
	for (struct dirent *e; proc && (e = readdir(proc));) {
		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		char fdd[288];
		snprintf(fdd, sizeof fdd, "/proc/%s/fd", e->d_name);
		DIR *fds = opendir(fdd);
		bool hit = false;
		for (struct dirent *f; fds && !hit && (f = readdir(fds));) {
			if (f->d_name[0] == '.')
				continue;
			char p[560], l[256];
			snprintf(p, sizeof p, "%s/%s", fdd, f->d_name);
			const ssize_t k = readlink(p, l, sizeof l - 1);
			if (k <= 0)
				continue;
			l[k] = '\0';
			if (nvidia && !strncmp(l, "/dev/nvidia", 11))
				hit = true;
			for (int i = 0; !hit && i < nn; i++)
				hit = !strncmp(l, "/dev/dri/", 9) && !strcmp(l + 9, dri[i]);
		}
		if (fds)
			closedir(fds);
		if (!hit)
			continue;
		if (np == cap) {
			cap        = cap ? cap * 2 : 16;
			long *more = realloc(pids, cap * sizeof *pids);
			if (!more)
				break;
			pids = more;
		}
		pids[np++] = atol(e->d_name);
	}
	if (proc)
		closedir(proc);
	if (np)
		qsort(pids, np, sizeof *pids, by_pid);
	for (size_t i = 0; i < np; i++) {
		char p[64], comm[64];
		snprintf(p, sizeof p, "/proc/%ld/comm", pids[i]);
		read_line(p, comm, sizeof comm);
		fprintf(out, "held: %ld %s\n", pids[i], comm);
	}
	fflush(out);
	free(pids);
	return (int)np;
}

static bool systemctl(const char *verb, bool quiet)
{
	const char *argv[] = { "systemctl", verb, "nvidia-persistenced", NULL };
	const char *qv[]   = { "systemctl", verb, "--quiet",
					 "nvidia-persistenced", NULL };
	return run(quiet ? qv : argv, quiet) == 0;
}

/* NVIDIA's persistence daemon holds the GPU open by design: set aside
 * before the holders are looked for, and started again only once the GPU
 * is on NVIDIA's module and ready -- where it was running, or is
 * enabled. */
static void set_aside(void)
{
	if (systemctl("is-active", true)) {
		systemctl("stop", false);
		persisted = true;
	}
}

static void persist_back(void)
{
	if (bound_is("nvidia") && (persisted || systemctl("is-enabled", true)))
		systemctl("start", false);
}

/*
 * The GPU let go of by `driver` (see the top for why each its own way).
 * NVIDIA's unbind is watched from beside it: a holder that came after the
 * look is a write that sleeps until it closes, and its caller would see
 * nothing for as long. The watcher ends itself once the GPU is let go, and
 * is ended at once by SIGUSR1 -- SIGTERM is ignored here, and so in it. The
 * lock is not passed to it, or the watcher would hold it for its last half
 * second.
 */
static bool leave(const char *driver)
{
	if (!strcmp(driver, "none"))
		return true;
	if (strcmp(driver, "nvidia")) {
		const char *argv[] = { "rmmod", driver, NULL };
		return run(argv, false) == 0;
	}
	fflush(stdout);
	fflush(stderr);
	const pid_t watch = fork();
	if (watch == 0) {
		if (lock_fd >= 0)
			close(lock_fd);
		for (int i = 1;; i++) {
			nap_ms(500);
			if (!bound_is("nvidia"))
				_exit(0);
			if (i % 6 == 0) {
				say("NVIDIA's module has waited %d s to let %s go, for:",
					i / 2, g);
				holders(stdout, "nvidia");
			}
		}
	}
	const bool ok = put("/sys/bus/pci/drivers/nvidia/unbind", g);
	if (watch > 0) {
		kill(watch, SIGUSR1);
		while (waitpid(watch, NULL, 0) < 0 && errno == EINTR) {
		}
	}
	return ok;
}

/*
 * The GPU bound to `driver` through driver_override, so that no other
 * driver takes it: by sysfs where the module is loaded, and otherwise by
 * loading it, which binds the free GPU the override names it for. NVIDIA's
 * companions and device nodes with it.
 */
static bool attach(const char *driver)
{
	char ov[128], bind[128];
	snprintf(ov, sizeof ov, "%s/driver_override", P);
	if (!put(ov, driver))
		return false;
	bool ok;
	if (loaded(driver)) {
		snprintf(bind, sizeof bind, "/sys/bus/pci/drivers/%s/bind", driver);
		ok = put(bind, g);
	} else if (!strcmp(driver, "nvidia")) {
		const char *drm[] = { "modprobe", "nvidia_drm", "modeset=1", NULL };
		const char *uvm[] = { "modprobe", "nvidia_uvm", NULL };
		ok          = run(drm, false) == 0 && run(uvm, false) == 0;
	} else {
		const char *argv[] = { "modprobe", driver, NULL };
		ok           = run(argv, false) == 0;
	}
	put(ov, "");
	if (!ok)
		return false;
	/*
	 * NVIDIA's nodes, which its module does not make: the GPU's and the
	 * control node (minor 255), then UVM's and modeset's. A call takes one
	 * branch -- with -u, -c names a minor of UVM's -- so each is a call of
	 * its own. ready() waits for nvidiactl, which on a machine booted on
	 * nouveau nothing else makes. Minor 0: a move is offered for one GPU.
	 */
	if (!strcmp(driver, "nvidia") && on_path("nvidia-modprobe")) {
		const char *c[] = { "nvidia-modprobe", "-c", "0", "-c", "255", NULL };
		const char *u[] = { "nvidia-modprobe", "-u", "-c", "0", NULL };
		const char *m[] = { "nvidia-modprobe", "-m", NULL };
		run(c, false);
		run(u, false);
		run(m, false);
	}
	return true;
}

static bool exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

/*
 * Bound to `driver`, and its nodes there for a program to open: udev makes
 * a DRM node after the bind returns and gives it its group after that, and
 * a node that is not yet the group's is not the user's to open (DESIGN
 * *KMS: no window server*). A render node at least, which both drivers make
 * in the bind. Five seconds for the bind, five more for the nodes, and one
 * for the group, past which it goes on -- a system whose rules give none would
 * otherwise wait it out at every move. Not udevadm settle, which waits for
 * every event queued on the machine.
 */
static bool ready(const char *driver)
{
	for (int i = 0; !bound_is(driver); i++) {
		if (i >= 500)
			return false;
		nap_ms(10);
	}
	char dri[16][32];
	for (int i = 0;; i++) {
		const int n      = nodes(dri, 16);
		bool      ok     = true;
		bool      render = false;
		for (int k = 0; k < n; k++) {
			char dev[544];
			snprintf(dev, sizeof dev, "/dev/dri/%s", dri[k]);
			render |= !strncmp(dri[k], "renderD", 7);
			ok &= exists(dev);
		}
		ok &= render;
		if (!strcmp(driver, "nvidia") && !exists("/dev/nvidiactl"))
			ok = false;
		if (ok)
			break;
		if (i >= 500)
			return false;
		nap_ms(10);
	}
	for (int i = 0; i < 100; i++) {
		const int n  = nodes(dri, 16);
		bool      ok = true;
		for (int k = 0; k < n; k++) {
			char        dev[544];
			struct stat st;
			snprintf(dev, sizeof dev, "/dev/dri/%s", dri[k]);
			if (stat(dev, &st) == 0 && st.st_gid == 0)
				ok = false;
		}
		if (ok)
			return true;
		nap_ms(10);
	}
	return true;
}

/*
 * The GPU, on no driver, given one: NVIDIA's module first where it is
 * loaded, which binds in 0.4 s, and the other where that one will not, each
 * loaded first where it is not. `rebound` names the driver that bound with
 * its nodes. One that binds and makes none: NVIDIA's lets go safely, so the
 * other is tried, and it is bound again where that one fails too -- a
 * driver with no nodes is more than none; nouveau is never unbound, and is
 * kept.
 */
static bool rebind(char *rebound, size_t n)
{
	const char *order[2] = { "nouveau", "nvidia" };
	if (loaded("nvidia")) {
		order[0] = "nvidia";
		order[1] = "nouveau";
	}
	rebound[0] = '\0';
	for (int i = 0; i < 2; i++) {
		if (!bound_is("none"))
			break;
		if (!have(order[i]))
			continue;
		if (attach(order[i]) && ready(order[i])) {
			snprintf(rebound, n, "%s", order[i]);
			return true;
		}
		if (bound_is("nvidia"))
			leave("nvidia");
	}
	if (bound_is("none") && have("nvidia"))
		attach("nvidia");
	return !bound_is("none");
}

static int list(void)
{
	char      all[MAX_GPUS][32];
	const int n = gpus(all);
	for (int i = 0; i < n; i++) {
		char b[64];
		bound(all[i], b, sizeof b);
		printf("%s %s", all[i], b);
		for (size_t k = 0; k < DRIVER_COUNT; k++)
			if (have(DRIVERS[k]))
				printf(" %s", DRIVERS[k]);
		printf("\n");
		fflush(stdout);
	}
	return 0;
}

/* The lock, which every caller takes in turn: a move, a preload, a
 * rescue. NULL where it is held, or the reason it is not. */
static const char *lock_take(int seconds)
{
	static char why[160];
	const mode_t m = umask(077);
	lock_fd = open(LOCK, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	umask(m);
	if (lock_fd < 0) {
		snprintf(why, sizeof why, "cannot open %s", LOCK);
		return why;
	}
	for (int i = 0; flock(lock_fd, LOCK_EX | LOCK_NB) != 0; i++) {
		if (errno != EWOULDBLOCK && errno != EINTR)
			snprintf(why, sizeof why, "cannot lock %s: %s", LOCK,
					 strerror(errno));
		else if (i >= seconds * 10)
			snprintf(why, sizeof why, "another move held %s for %d s", LOCK,
					 seconds);
		else {
			nap_ms(100);
			continue;
		}
		close(lock_fd);
		lock_fd = -1;
		return why;
	}
	return NULL;
}

static void lock(int seconds)
{
	const char *why = lock_take(seconds);
	if (why)
		fail("%s", why);
}

static void unlock(void)
{
	if (lock_fd >= 0)
		close(lock_fd);
	lock_fd = -1;
}

static void ignore_signals(void)
{
	signal(SIGHUP, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	signal(SIGTERM, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
}

static void set_gpu(const char *addr)
{
	const int w = snprintf(g, sizeof g, "%s", addr);
	if (w < 0 || (size_t)w >= sizeof g)
		fail("%s is no PCI address", addr);
	snprintf(P, sizeof P, DEVICES "/%s", g);
}

static int move(const char *want, const char *addr)
{
	if (!is_driver(want))
		fail("no driver %s here: one of nouveau nvidia", want);
	char      all[MAX_GPUS][32], names[MAX_GPUS * 33] = "";
	const int n = gpus(all);
	for (int i = 0; i < n; i++) {
		strcat(names, all[i]);
		strcat(names, " ");
	}
	if (!addr) {
		if (!n)
			fail("no NVIDIA GPU on this machine");
		addr = all[0];
	}
	bool listed = false;
	for (int i = 0; i < n; i++)
		listed |= !strcmp(all[i], addr);
	if (!listed)
		fail("%s is not an NVIDIA display device here: one of %s", addr,
			 names);
	set_gpu(addr);
	if (!have(want)) {
		char rel[128] = "";
		read_line("/proc/sys/kernel/osrelease", rel, sizeof rel);
		fail("this kernel (%s) has no %s module", rel, want);
	}
	if (geteuid() != 0)
		fail("binding a driver wants root");

	lock(30);
	ignore_signals();

	char now[64];
	bound(g, now, sizeof now);
	if (strcmp(now, "none") && !is_driver(now))
		fail("%s is on %s, which this moves nothing from", g, now);
	if (!strcmp(now, want)) {
		say("%s is on %s already", g, want);
		return 0;
	}
	if (!strcmp(now, "nvidia"))
		set_aside();
	/* The holders looked for with their lines held back: a GPU nobody
	 * holds prints nothing, and one that is held says so first. */
	char  *held = NULL;
	size_t hn   = 0;
	FILE  *mem  = open_memstream(&held, &hn);
	if (!mem)
		fail("no memory for the holders' list");
	const int nh = holders(mem, now);
	fclose(mem);
	if (nh) {
		persist_back();
		say("%s is held open, so %s stays bound:", g, now);
		fputs(held ? held : "", stdout);
		fflush(stdout);
		free(held);
		return 2;
	}
	free(held);
	const long long t0 = now_ms();
	if (!leave(now)) {
		persist_back();
		say("%s would not let %s go", now, g);
		holders(stdout, now);
		return 2;
	}
	const long long t1       = now_ms();
	long long       t2       = t1;
	const bool      attached = attach(want);
	if (attached)
		t2 = now_ms();
	if (!attached || !ready(want)) {
		if (bound_is(want))
			leave(want);
		if (strcmp(now, "none") && bound_is("none") && attach(now))
			ready(now);
		/* A GPU on no driver is one nothing can draw on, a move from none
		 * included, and nothing else would give it one: the service ends
		 * well, so its OnFailure does not run, and the caller may be gone.
		 * Where that binds the driver asked for, with its nodes, the move
		 * is made. */
		char rebound[16] = "";
		if (bound_is("none"))
			rebind(rebound, sizeof rebound);
		persist_back();
		if (!strcmp(rebound, want)) {
			say("%s: %s to %s at the second try", g, now, want);
			return 0;
		}
		char b[64];
		bound(g, b, sizeof b);
		fail("%s did not bind %s; back on %s", want, g, b);
	}
	const long long t3 = now_ms();
	persist_back();
	say("%s: %s to %s in %lld ms (let go %lld, bound %lld, nodes %lld)", g,
		now, want, t3 - t0, t1 - t0, t2 - t1, t3 - t2);
	return 0;
}

/*
 * nouveau loaded ahead, while NVIDIA's module drives the GPU, so that the
 * move onto it binds and does not load. The override, left in place, keeps
 * nouveau off the GPU, which it would otherwise take whenever NVIDIA's
 * module let go of it. Only for one NVIDIA GPU, as the library moves one;
 * never where nouveau is loaded already, or the kernel has none. Run after
 * the move it follows has been answered, never in its way.
 */
static void preload(void)
{
	/* Not taken, it is skipped, quietly: the move it follows was answered,
	 * and a failure here would fail the service under it, whose OnFailure
	 * is the rescue. */
	if (lock_take(30))
		return;
	char      all[MAX_GPUS][32];
	const int n = gpus(all);
	if (n != 1)
		return;
	set_gpu(all[0]);
	if (!bound_is("nvidia") || loaded("nouveau") || !have("nouveau"))
		return;
	char ov[128];
	snprintf(ov, sizeof ov, "%s/driver_override", P);
	if (put(ov, "nvidia")) {
		const char *argv[] = { "modprobe", "nouveau", NULL };
		run(argv, false);
	}
}

/* Standard streams onto /dev/null: what a preload owed after an answer
 * writes is no caller's, and a pipe it held open would keep the caller
 * waiting until it ends. */
static void detach_streams(void)
{
	fflush(stdout);
	fflush(stderr);
	const int nul = open("/dev/null", O_RDWR);
	if (nul < 0)
		return;
	dup2(nul, 0);
	dup2(nul, 1);
	dup2(nul, 2);
	if (nul > 2)
		close(nul);
}

/* The service killed in the middle of a move -- by SIGKILL, which nothing
 * here can ignore -- leaves the GPU with no driver, and this is its
 * OnFailure: given one as a move that missed both ways is (rebind()). */
static int rescue(void)
{
	lock(60);
	ignore_signals();
	char      all[MAX_GPUS][32];
	const int n = gpus(all);
	for (int i = 0; i < n; i++) {
		set_gpu(all[i]);
		if (!bound_is("none"))
			continue;
		char rebound[16];
		if (rebind(rebound, sizeof rebound)) {
			char b[64];
			bound(g, b, sizeof b);
			say("%s had no driver; bound to %s", g, b);
		} else
			say_to(stderr, "%s had no driver, and neither driver bound it",
				   g);
	}
	return 0;
}

/* A PCI address as sysfs spells it: 0000:01:00.0. */
static bool is_address(const char *w)
{
	static const char SHAPE[] = "hhhh:hh:hh.f";
	if (strlen(w) != sizeof SHAPE - 1)
		return false;
	for (size_t i = 0; SHAPE[i]; i++) {
		const char c = w[i];
		if (SHAPE[i] == 'h' && !((c >= '0' && c <= '9')
								 || (c >= 'a' && c <= 'f')))
			return false;
		if (SHAPE[i] == 'f' && !(c >= '0' && c <= '7'))
			return false;
		if ((SHAPE[i] == ':' || SHAPE[i] == '.') && c != SHAPE[i])
			return false;
	}
	return true;
}

/* A client that says nothing is let go: the socket takes eight at a time,
 * and eight that wait would be every move refused. By _exit(), since the
 * unit takes an end by a signal for a move killed halfway and runs its
 * rescue. */
static void unasked(int sig)
{
	(void)sig;
	_exit(0);
}

/*
 * One request a connection -- a driver's name and an address, as a move's
 * arguments -- its words checked here before anything runs as root on
 * them: the client is anyone in the socket's group. The status is written
 * as a line, as the last thing the client is sent; a preload owed then runs
 * with the connection closed. The list is not asked for here: what it reads
 * is sysfs's, which the library reads itself. The move runs in a child, so
 * that its fail() ends it and not this: its status is the client's, and
 * the service fails only where it was killed, which is what its OnFailure
 * answers.
 */
static int serve(void)
{
	ignore_signals();
	char line[256] = "";
	signal(SIGALRM, unasked);
	alarm(10);
	const bool whole = fgets(line, sizeof line, stdin)
					   && strchr(line, '\n') != NULL;
	alarm(0);
	signal(SIGALRM, SIG_DFL);
	line[strcspn(line, "\r\n")] = '\0';
	for (size_t k = strlen(line); k && line[k - 1] == ' ';)
		line[--k] = '\0';
	/* Split as the shell's `read w1 w2 w3` splits: the third takes the
	 * rest. */
	const char *w[3] = { "", "", "" };
	char       *p    = line + strspn(line, " ");
	for (int i = 0; i < 3 && *p; i++) {
		w[i] = p;
		if (i == 2)
			break;
		p += strcspn(p, " ");
		if (*p)
			*p++ = '\0';
		p += strspn(p, " ");
	}
	if (!whole)
		w[0] = "";
	const bool ok = is_driver(w[0]) && (!w[1][0] || is_address(w[1]))
					&& !w[2][0];
	if (!ok) {
		say("not a request: %s %s %s", w[0], w[1], w[2]);
		printf("status: 1\n");
		fflush(stdout);
		return 0;
	}
	fflush(stdout);
	fflush(stderr);
	int         r   = 1;
	const pid_t pid = fork();
	if (pid == 0) {
		dup2(1, 2);
		exit(move(w[0], w[1][0] ? w[1] : NULL));
	}
	int st = 0;
	if (pid > 0) {
		pid_t got;
		while ((got = waitpid(pid, &st, 0)) < 0 && errno == EINTR) {
		}
		r = got == pid && WIFEXITED(st) ? WEXITSTATUS(st) : 1;
	}
	printf("status: %d\n", r);
	fflush(stdout);
	detach_streams();
	if (r == 0)
		preload();
	return 0;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	/* What the caller left set is not what this runs by: an ignored SIGCHLD
	 * would have every waitpid() below answer ECHILD and every module tool
	 * read as failed, and as root by a rule that allows this program alone,
	 * the tools are found on a PATH of the system's, not on the caller's --
	 * sudo keeps the caller's where its rules set no secure_path -- and are
	 * given nothing else of it: modprobe takes options from
	 * MODPROBE_OPTIONS, a file of commands to run among them, which sudo
	 * keeps where its rules turn env_reset off. */
	signal(SIGCHLD, SIG_DFL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	if (geteuid() == 0
		&& (clearenv() != 0
			|| setenv("PATH",
					  "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:"
					  "/sbin:/bin",
					  1)
				   != 0))
		fail("no environment of its own");
	const char *verb = argc > 1 ? argv[1] : "";
	if (!strcmp(verb, "list"))
		return list();
	if (!strcmp(verb, "serve"))
		return serve();
	if (!strcmp(verb, "rescue"))
		return rescue();
	if (!verb[0])
		fail("usage: fenestal-gpu-driver list | <driver> [address] | serve "
			 "| rescue");
	if (argc > 3)
		fail("one driver and at most one address, not %d words", argc - 1);
	const int r = move(verb, argc > 2 ? argv[2] : NULL);
	/* The lock let go of first, or the preload, waiting for it, would wait
	 * out its 30 s behind this process's own descriptor; and the preload's
	 * output sent away, or the caller's pipe stays open until it ends. */
	unlock();
	if (r == 0) {
		fflush(stdout);
		fflush(stderr);
		if (fork() == 0) {
			detach_streams();
			preload();
			_exit(0);
		}
	}
	return r;
}
