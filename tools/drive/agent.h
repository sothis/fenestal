/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The agents on the laptops: a Windows desktop's `windows_agent.c`, built
 * in the Windows trees as fenestal-agent.exe and started there by a
 * scheduled task, and a Mac's `mac_agent.m`, built here and ssh's last
 * command. Both answer the same line protocol -- a command a line, `ok ...`
 * or `err ...` back -- so a round asks either one through this, and what a
 * desktop can be asked is one seam.
 *
 * round drove the Windows agent before the stress round needed it; this is
 * that code, and the Mac's beside it.
 */
#ifndef FNL_DRIVE_AGENT_H
#define FNL_DRIVE_AGENT_H

#include <stdbool.h>
#include <stddef.h>

#include "mcp_client.h"

typedef struct Agent Agent;

/* What the Windows agent writes there: its pictures, its programs' logs and
 * the time of its last input. The one directory below C:\fenestal that the
 * desktop's account may write: what the rest holds is run by the ssh session,
 * which is an administrator's (native-windows.md). */
#define AGENT_OUT "C:\\fenestal\\drive\\out"

/* The Windows agent on `host`: the master ssh, fenestal-agent.exe and its
 * bridge from a Windows tree here and its launcher copied, the scheduled task
 * run, and the agent's socket dialled, the agent greeted and found answering
 * (a locked desktop is why). NULL, with `why` filled, where it could not be
 * driven. */
Agent *agent_windows(const char *host, char *why, size_t n);

/* The same, leaving what is running there running: agent_windows() kills a
 * fenestal-testbed or fenestal-dev it finds and ends the task, and this
 * does neither, for a check made after a suspend, whose window an earlier
 * agent started. NULL, with `why`, where the task will not finish and so
 * no agent can be started beside it. */
Agent *agent_windows_keep(const char *host, char *why, size_t n);

/* The Mac's: the agent built here if it is older than its source, copied
 * over, and started as the last command of a held ssh connection, its
 * stdin and stdout the line. Greeted; its Accessibility and Screen
 * Recording grants and its idle time asked. NULL, with `why`. */
Agent *agent_mac(const char *host, const char *source, char *why, size_t n);

/* The Mac's control connection, for a program started by ssh and the
 * bridge to its port. */
bool agent_ssh(Agent *a, const char *cmd, Str *out, int *rc);

bool agent_windows_p(Agent *a);

/* One question, one answer; `said` gets the answer line, its number off
 * (agent_say() in agent.c: `#<n>` both ways). False where the answer was
 * not `ok`, none came within the agent's patience, or the agent went. */
bool agent_ask(Agent *a, char *said, size_t n, const char *fmt, ...)
	MCP_PRINTF(4, 5);

/* The program started on the Windows desktop, its stderr down the agent's
 * second socket: the bridge's command into `cmd`, the child copying the log
 * into `log_path` as `relay`, and the program's pid there. The relay exits
 * with the program's exit code (agent_run_all()'s rule: its low byte, 1
 * for a code whose low byte is 0, 125 where none came). */
bool agent_run(Agent *a, const char *exe, const char *args,
			   const char *const env[], int nenv, char *cmd, size_t cmdn,
			   ProcId *relay, const char *log_path, long *pid);

/* The pointer, the buttons and the keys: evdev codes, as the harness names
 * them, mapped to what each desktop takes. */
bool agent_warp(Agent *a, int x, int y);
bool agent_nudge(Agent *a, double dx, double dy);
bool agent_button(Agent *a, int btn, bool down);
bool agent_wheel(Agent *a, int steps);
bool agent_key(Agent *a, int evdev, bool down);
/* A screenshot at `remote` there, brought to `local`: macOS writes it
 * with ColorSync, so the pixels are sRGB as the checks read them. */
bool agent_shot(Agent *a, const char *remote, const char *local);

/* The program the agent started, still running; and the window found by its
 * image and title (which is what rect, focus and iconic are about). */
bool agent_alive(Agent *a);
bool agent_find(Agent *a, const char *image, const char *title,
				double seconds, long *pid);
/* The desktop's clipboard: the text put, or malloc'd and returned (NULL
 * where it held none). */
bool  agent_clip_put(Agent *a, const char *text);
char *agent_clip_get(Agent *a);
/* The bridge's command for a program the agent did not start (the Mac's,
 * which ssh started): `mcp_path sock` over the held connection, into
 * `out`. */
bool agent_bridge(Agent *a, const char *mcp_path, const char *sock, char *out,
				  size_t n);

/* The first laptop FNL_DRIVE_NATIVE names, else the native-hosts file's
 * first line: the machine a probe runs on when none is named. */
bool agent_first(char *host, size_t n);

/* Whether `name` names a Mac -- FNL_DRIVE_MAC's entries, or the mac-hosts
 * file's lines -- and the name ssh is given for it. */
bool mac_host_dest(const char *name, char *dest, size_t n);

/* The Mac's two grants as its agent sees them, printed; setting up, the
 * system's dialogs raised for whichever is missing and the machine written
 * into the mac-hosts file. False where it could not be reached. */
bool mac_grants(const char *name, bool setup);

/* Whether `name` is a laptop to ask about as one: Windows answers there, or
 * native-hosts (or FNL_DRIVE_NATIVE) alone names it and nothing answers as
 * Windows, `bare` being whether it is a bare machine's name too. Asked of
 * the machine, since one laptop is both under one name. */
bool laptop_is(const char *name, bool bare);

/* What the laptop is and what it still owes a round, printed; setting up,
 * first what can be done over ssh -- the agent's scheduled task, Defender's
 * exclusion, no sleep on mains, the machine written into native-hosts.
 * False where it could not be reached or a part did not run. */
bool laptop_setup(const char *name, bool setup);

/* What a figure from the laptop is read against, a line each on standard
 * output: the Windows build, every GPU and its driver, the panel's mode, the
 * power source and plan, the display's scale; and a Mac's: macOS and its
 * build, the processor, the GPUs, the displays' modes, the power source and
 * the uptime. */
void agent_facts(Agent *a);

/* The cmd.exe line that runs a PowerShell script, encoded (UTF-16LE,
 * base64) so that nothing in it is cmd.exe's to quote. False where it is
 * longer than cmd.exe takes. */
bool ps_command(const char *script, Str *out);

/* `local` copied into the Windows laptop's drive directory; its path there,
 * backslashed as the agent wants it. */
bool agent_install(Agent *a, const char *local, char *there, size_t n);

/* The program started with the agent's `runall`: both of its streams
 * relayed, the relay -- the child `relay` names -- copying them to `to_fd`
 * as they come and leaving with the program's exit code. `pid` is the
 * program's there. */
bool agent_run_all(Agent *a, const char *exe, const char *args,
				   const char *const env[], int nenv, ProcId *relay,
				   long *pid, int to_fd);

/* A program started and left to itself on the desktop: its two streams to
 * `log` there, and it outlives the connection. Its pid there. */
bool agent_spawn(Agent *a, const char *exe, const char *args, const char *log,
				 long *pid);

/* The processes `names` name, killed there. */
bool agent_kill(Agent *a, char *const names[], int n);

/* The window the agent found asked to close, as its own close button
 * asks. */
bool agent_close_window(Agent *a);
/* Another of the program's windows, by a text of its title, asked the same:
 * 1 where it was asked, 0 where no such window is up, -1 where this agent
 * can close no window but the one it found (the Mac's: the library's window
 * there is borderless, with no close button another process can press). */
int agent_close_titled(Agent *a, const char *title);

void agent_close(Agent *a);

#endif /* FNL_DRIVE_AGENT_H */
