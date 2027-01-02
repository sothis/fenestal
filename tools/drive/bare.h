/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The bare machines' matrix for `round`: which a round can drive, what one
 * has and still owes (`--status`), and the tree's program copied to it
 * (`--stage`); the host file, the distributions' package names and paths,
 * the facts and status the scripts print, and the server management (Xorg,
 * weston, the GPU's driver move).
 *
 * POSIX only: ssh, scp and a shell are how a machine is reached, and a
 * Windows round drives its own window.
 */
#ifndef FNL_DRIVE_BARE_H
#define FNL_DRIVE_BARE_H

#include <stdbool.h>
#include <stddef.h>

/* The VT a round's Xorg and weston run on, ttyv6 on FreeBSD. */
#define BARE_VT 7

/* Root's own directory on a bare machine, in root's home, where ssh starts a
 * command of root's: the helpers it runs for a round (uinput-hands,
 * input-hold, kms_grab), the configuration it gives Xorg and what it writes.
 * Never the account's fenestal-drive/, where any program of the account's
 * could put another file in their place and have root run it. */
#define BARE_ROOT_DIR "fenestal-drive"

/* An entry of FNL_DRIVE_BARE or the bare-hosts file: `name user@address
 * [kernel drivers...] [KEY=VALUE...]`, comma-separated between machines.
 * `dest` is the ssh destination, or `name` itself where the file has none. */
bool bare_dest(const char *name, char *dest, size_t n);

/* A script run on `dest` over ssh: its whole output, malloc'd and NUL
 * terminated (`*out` is NULL when it said nothing), and its status. Free
 * `*out` with free(). False where ssh itself could not run. */
bool bare_sh(const char *dest, const char *script, char **out, int *rc);
/* The same, ended after `seconds` rather than SSH_BOUND_S: for a script
 * whose work is minutes (a fuzz replay), and that says so. */
bool bare_sh_for(const char *dest, const char *script, int seconds,
				 char **out, int *rc);

/* The same script as root there: a forced hotplug and a scanout read are
 * root's, and nothing else a round asks is. */
bool bare_root_sh(const char *dest, const char *script, char **out, int *rc);

/* The machine's console keyboard, its XKB* names and their values, off
 * Debian's /etc/default/keyboard or else systemd's /etc/vconsole.conf: what
 * the KMS backend reads for itself and what "known-layout" types through.
 * Empty strings where the machine configures none. */
void bare_console_keyboard(const char *dest, char layout[64],
						   char variant[64], char options[64]);

/* `root@<address>` for the machine `dest` reaches: the account's word
 * replaced by root's, or root at the same place. */
void bare_root(const char *dest, char *out, size_t n);

/* The account's home there, trimmed. False, with `out` empty, where the
 * machine names none or one that is no plain path (pf_plain_path()). */
bool bare_home(const char *dest, char *out, size_t n);

/* The KEY=VALUE words of a machine's line, quoted, with a space after
 * each: what a program there is handed beside its own (`MESA_*`, `LP_*`,
 * `VK_*`). False where it has none. */
bool bare_line_env(const char *name, char *out, size_t n);

/* Whether `name` is one the file or the environment lists -- what `--status`
 * ends with ("a round drives it without being told"). */
bool bare_listed(const char *name);

/* What the machine has and what it still owes a round, printed
 * (`--status`). False where it cannot be reached. */
bool bare_status(const char *name);

/* What a figure from the machine is read against, indented a line each on
 * standard output, as agent_facts() prints a laptop's: the system and its
 * kernel, the processor, the GPUs and their kernel drivers, the server and
 * Mesa versions, the Vulkan devices, the temperature and the uptime. False
 * where it could not be asked. */
bool bare_facts(const char *dest);

/* The tree's program copied to the machine, into its fenestal-drive/
 * directory, and proven to link there: the path there in `there`. `variant`
 * is the build tree's (`release`, `asan`, ...); the tree itself is the
 * machine's processor's (`uname -m`). False, with a line, where it cannot
 * be sent or it would not run. */
bool bare_stage(const char *name, const char *variant, char *there,
				size_t n);

/* The same for a machine named by its ssh destination rather than by an
 * entry of the bare-hosts file -- a laptop's, whose Windows or macOS the
 * staging detects -- or false where it is neither. */
bool bare_stage_dest(const char *dest, const char *variant, char *there,
					 size_t n);

/* Khronos' loader and validation layer for a Mac (tools/vulkan_macos.c's
 * --build), where they sit: true with `out` the directory holding the
 * five files a checker round puts beside the program, false when none is
 * built. */
bool bare_mac_loader_dir(char *out, size_t n);

/* The machine's X server started, if it is not (`--up`): the cookie made in
 * its DRIVE_DIR, Xorg as a transient unit on the round's VT, and every output
 * arranged. False where it would not start, with what the unit said. */
bool bare_up(const char *name);
/* Whether that server is running, and nothing done about it: what a start
 * after bare_up()'s own asks. */
bool bare_x_up(const char *name);
/* Whether the machine runs FreeBSD: its /dev/uinput, its Xorg and its
 * compositor are the system's own, and the round's checks that lean on
 * Linux's -- sysfs's forced unplug, DRM's Linux ioctl encoding -- are off
 * there. */
bool bare_is_freebsd(const char *dest);

/* The Wayland socket a bare machine's compositor made, and its runtime
 * directory: weston's fixed name under logind's /run/user/<uid> on Linux,
 * and sway's own wayland-N under <there>/run on FreeBSD, found there. */
bool bare_wayland_env(const char *dest, const char *there, char *run,
					  size_t rn, char *display, size_t dn);

/* weston started on the round's VT as a login session of the account's
 * (`--weston`), its ini written into the machine's DRIVE_DIR and the VT
 * taken and saved. False where it would not start, with what the unit
 * said. */
bool bare_weston(const char *name);

/* fenestal-gpu-driver on the machine as root (`--driver <machine>
 * <driver>`): the NVIDIA GPU moved to another kernel driver, and NVIDIA's
 * userspace put back where the boot has it. False where the move could not be
 * made, the reason said. */
bool bare_driver_move(const char *name, const char *driver);

/* The servers stopped and the VT the first bring-up found given back
 * (`--down`). */
bool bare_down(const char *name);

/* The console's cursor blink off (`quiet`) or put back as it was, on a Linux
 * machine: on amdgpu each blink is a commit of the card's that held a KMS
 * round's flip a refresh. The program, started over ssh, has no VT of its
 * own to put in graphics mode as the library does from the console (DESIGN
 * *The console stops drawing*). Nothing on FreeBSD. False where the machine
 * did not answer. */
bool bare_console_blink(const char *name, bool quiet);

/* ---- the probe tools' side (POSIX only) ---------------------------------- */

/* The first machine FNL_DRIVE_BARE names, else the bare-hosts file's first
 * line: the machine a probe runs on when none is named, as hosts()[0] is. */
bool bare_first(char *name, size_t n);

/* The machine's processor as `uname -m` says it ("x86_64", "aarch64"), or
 * "". */
bool bare_arch(const char *dest, char *out, size_t n);

/* The tree a machine takes in place of `tree`'s -- its processor's -- or
 * `tree` itself where no tree is built for it. */
void bare_tree_name(const char *name, const char *tree, char *out, size_t n);

/* A program copied to the machine's fenestal-drive/<label>-<variant>/,
 * made there, with the two suppressions and -- where its processors match
 * this desk's -- the sanitizer runtime it links; `there` is its path
 * there. False, with a line, where it cannot be sent or would not start
 * there. */
bool bare_send(const char *name, const char *local, const char *label,
			   const char *variant, char *there, size_t n);

/* tsan.supp and tsan-lavapipe.supp under the tree `root` joined as one file
 * in its build/drive -- TSAN_OPTIONS takes one -- its path in `path`, or the
 * plain tsan.supp's where it could not be written: what a bare machine's
 * tsan round is sent, and this desk's is told. */
void bare_tsan_supp(const char *root, char *path, size_t n);

/* `command` run on the machine with this program's own standard input,
 * output and error, its status returned: for a program run to be read as
 * it runs, and not driven. `prog` names it there -- `seconds` after the
 * start the machine is told `pkill -x` by the name's first fifteen
 * characters, and the ssh is given fifteen seconds more. -1 where the
 * machine could not be reached. */
int bare_run_stream(const char *name, const char *command, const char *prog,
					double seconds);

/* What the machine is owed before a round can drive it, done there as root
 * (`--setup`): the packages, the account's groups
 * and uinput, nouveau quieted and the kernel's messages off the VT in front,
 * fenestal-gpu-driver installed behind its socket, the Vulkan drivers' debug
 * info fetched by build id, and the machine written into the host file. False
 * where one of those failed; each prints what it did. */
bool bare_setup(const char *name);

#endif /* FNL_DRIVE_BARE_H */
