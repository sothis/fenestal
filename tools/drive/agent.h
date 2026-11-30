/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The agents on the laptops: a Windows desktop's `windows_agent.ps1`,
 * registered there as a scheduled task and asked to run, and a Mac's
 * `mac_agent.m`, built here and ssh's last command. Both answer the same
 * line protocol -- a command a line, `ok ...` or `err ...` back -- so a
 * round asks either one through this, and what a desktop can be asked is
 * one seam.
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

/* The Windows agent on `host`, `script` being windows_agent.ps1's local
 * path: the master ssh with its two reverse ports, the agent and its
 * launcher copied, the scheduled task run, and the agent's connection
 * taken, greeted and found answering (a locked desktop is why). NULL, with
 * `why` filled, where it could not be driven. */
Agent *agent_windows(const char *host, const char *script, char *why,
					 size_t n);

/* The Mac's: the agent built here if it is older than its source, copied
 * over, and started as the last command of a held ssh connection, its
 * stdin and stdout the line. Greeted; its Accessibility and Screen
 * Recording grants and its idle time asked. NULL, with `why`. */
Agent *agent_mac(const char *host, const char *source, char *why, size_t n);

/* The Mac's control connection, for a program started by ssh and the
 * bridge to its port. */
bool agent_ssh(Agent *a, const char *cmd, Str *out, int *rc);

bool agent_windows_p(Agent *a);

/* One question, one answer; `said` gets the line after its `ok`. False
 * where the answer was not one, or the agent went -- the line is whole
 * and newline-terminated, as the agent writes it. */
bool agent_ask(Agent *a, char *said, size_t n, const char *fmt, ...)
	MCP_PRINTF(4, 5);

/* The program started on the Windows desktop, its stderr down the relay
 * port: the bridge's command into `cmd`, the child copying the log into
 * `log_path` as `relay`, and the program's pid there. */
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

void agent_close(Agent *a);

#endif /* FNL_DRIVE_AGENT_H */
