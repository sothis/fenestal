# The harness

Everything under `tools/drive/` drives a real window on a real desktop: the
round (`round.c` and `stress.c`), the pace instrument (`pace_sweep.c`), the
benchmark (`bench_sweep.c`), the signal and selftest rounds, and the ways into
a Windows laptop, a Mac and a Linux or FreeBSD machine with no desktop. The
library's own DESIGN is the spec; this is how the measurements in it are
taken, and what the harness has to know about the desks it runs on. What it
found about the *library* on Windows itself -- the size request's cost, the
reaper, the monitors, the scales, suspend and resume, Intel's stall -- is in
DESIGN.md, under *Backend notes*, *Measured on Windows itself*.

`status.c` says what was last run where, and `docs/benchmarks.md` holds the
latest full set of figures. What the harness owes is TODO.md's *The harness*.

The tools are the Linux tree's and run from
`build/linux/linux-x86_64-v2/release/`, whatever tree they drive. `round`,
`pace` and `bench` are built in every tree and start the program beside them, so
`--variant` there says which tree that is and chooses no other.

## A benchmark run, brought home

`build/linux/linux-x86_64-v2/<variant>/bench [--variant v] [--backend
x11|wayland] [--env name] [--seconds 20] [--label name] [--out dir] [--schema
path] [--] [--bench-<key>=<value> ...]` runs the testbed's benchmark mode with
`--bench-emit`, so the record arrives on stderr between its two marker lines,
and keeps each as `bench-sweep` does (`benchkeep.c`): checked against
`tools/bench/schema.json` (`--schema` names it where the program is not in a
tree), stamped with the commit, written where `bench_report.c` reads them (the
state directory's `bench/`, unless `--out` or `FNL_BENCH_OUT` names another),
and a line in the ledger under `--env`, the backend's name by default. A record
that fails its check is not kept, nor is any where the program then exits on an
error; one of a run that was invalid or aborted, which the program ends with 2
for, is kept with its reason and counted as a failure. The program's own copies
are in `build/drive/bench/`. The program's log is
`build/drive/bench-<backend>-<variant>.log`. One environment a run, with up to
31 `--bench-*` options passed after `--`; a word too long for its place is
refused, not cut.

## Pacing, read through the port

`build/linux/linux-x86_64-v2/<variant>/pace
[--variant v] [--backend x11|wayland]
[--rates 0,60,250] [--seconds 12] [--settle 4] [--draw] [--no-vsync]` runs
`fenestal-dev pace` for each rate and asks the window itself what it did, by
the port's `process` before and after: the frames it presented a second and the
share of one core it took. One cell of `pace_sweep.c`'s matrix, in the
environment it is run in.

## A round through the port

`build/linux/linux-x86_64-v2/<variant>/round
[--variant v] [--backend x11|wayland|kms|none]
[--renderer r] [--env <name>] [--output <monitor>] [--skip <reason>]
[--ssh host --remote-dir dir] [--agent host] [--command "<cmd>"]
[--socket <path> | --connect "<cmd>"] [--log <file>] [--keep-alive]
[--validation auto|on|off] [--pass NAME=VALUE] [--timeout <s>] [--quiet]
[<program> [<args>...]]` starts the testbed -- or the program named -- with
`FNL_MCP=1` and drives it through the port: keys, the titlebar's own controls,
the window's knobs (a resize, maximize and restore), the pointer and its
capture, the frame read back, a move to another GPU, the log's cleanliness by
the level the sink was handed, the forced faults in a Debug tree, a move to
another output (under Wayland a fullscreen one's, the one a client can place), a
second window through its own port, and the way out: no window server, no
portal, no consent and no input taken from the desk.

- `--env` names the environment in the ledger (an `@machine:device` name
  `status.c` reads), `--output` pins the round to a monitor, and `--skip`
  writes a skipped line and exits 3.
- `--pass NAME=VALUE` (repeated) is a word for the program alone -- a
  checker's `LD_PRELOAD` and `ASAN_OPTIONS`, which a launcher that set them
  around this one would have turn its own leaks into reports.
- `--ssh host --remote-dir dir` runs it on that machine
  (`<dir>/fenestal-testbed`, its port over `ssh host <dir>/fenestal-mcp
  <socket>`).
- `--agent <host>` is a Windows desktop: the program staged there is started
  by its agent (`fenestal-agent.exe`, by the scheduled task, because a program
  started from a service session has no window), its stderr comes back from the
  agent's own `AF_UNIX` socket in `%TEMP%` through `fenestal-agent-link.exe`
  over one held ssh's standard input and output, and the port is driven through
  the bridge the same way; no loopback port is opened there.
- `--command` reaches the port of the program it starts through a bridge
  command; `--socket <path>` and `--connect "<cmd>"` join one another program
  started, by its socket or through a command that speaks the port's framing,
  with `--log` for that program's log and `--keep-alive` to leave it running;
  without it the round's last checks ask that program to leave.
- INT, TERM or HUP ends the program the round started, on another machine
  too, and exits 130; a program it joined is left alone.
- `FNL_ROUND_DEBUG=1` prints each command it runs, on this desk and on another
  machine, and `FNL_DRIVE_AGENT_DEBUG=1` what an agent was asked to start.

It is built in every tree, the Windows one included, where it starts its own
`.exe` (CreateProcess) and joins its Winsock `AF_UNIX` port.

`round --status <machine>`, `--setup <machine>`, `--up <machine>`,
`--weston <machine>`, `--driver <machine> <driver>`, `--down <machine>` and
`--stage <machine> [--variant v]` are the machines' side (`bare.c`, and
`agent.c` for a laptop's or a Mac's status and setup):

- `--status` prints what a bare machine has and still owes a round: the facts,
  the missing packages, which of Xorg and weston is up, the group and device a
  round needs, the debug info a checker would name frames from.
- `--setup` does what it is owed, as root over ssh: the packages, the
  account's groups, uinput loaded and at boot, nouveau quieted and the
  kernel's messages off the VT in front, `fenestal-gpu-driver`
  (`tools/gpu_driver.c`, from the tree
  the machine's processor takes) installed behind its socket, the
  drivers' debug info fetched by build id, and the machine written into the
  host file by the name ssh knows it by.
- `--up` starts the machine's Xorg (the cookie in the account's
  `fenestal-drive/xauth`, its configuration, log and pid in root's
  `~/fenestal-drive`, the server a transient unit on VT 7, every output
  arranged left to right)
  and says the `DISPLAY` and `XAUTHORITY` a program there wants; `--weston`
  starts weston instead (its ini in `fenestal-drive/weston.ini`, a login
  session unit on the same VT, the socket `wayland-fenestal`) and says the
  `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR` a client wants.
- `--driver` moves the NVIDIA GPU there to another kernel driver (`nouveau` or
  `nvidia`) by `fenestal-gpu-driver`, copied over and run as root, with no
  reboot and its userspace
  put back; stop the servers first.
- `--down` stops the servers and gives the VT back.
- `--stage` copies this tree's program to
  `<machine>:~/fenestal-drive/<tree>-<variant>/`, with the suppressions and
  a checker's sanitizer runtime, and proves it links there with the machine's
  own `ldd`. The helpers root runs there (`uinput-hands`, `input-hold`,
  `kms_grab`) are streamed as root into root's own `~/fenestal-drive`, mode
  0700, never the account's directory.

A bare machine is named by `FNL_DRIVE_BARE` or the `bare-hosts` file (`name
user@address`). DESIGN *Driven from inside*.

## The stress round

```sh
R=build/linux/linux-x86_64-v2/release
$R/stress                 # every environment
$R/stress x11-vulkan      # one of them
$R/stress --variant tsan  # under a checker
$R/stress --capture       # opt in to pictures
$R/stress --list          # the environments there are
```

`stress [--variant v] [--capture] [--validation auto|on|off] [--quiet] [--round
<program>] [--list] [<env>...]` is the round over every environment. It starts
the program itself, asks the window server's half through `env.c` (the X server
through `x11q.c`, a hand through `portal --serve`, pictures from the compositor
and read by `shot.c`, which runs ImageMagick), and hands the library's own
checks to `round --keep-alive` against the same window, whose counts are folded
into this one's. The bare machines are started over ssh with the program staged
there -- once a variant, where one environment is started many times, as
`pace-sweep`'s rates are -- and driven by `uinput-hands` (`uinput_hands.c`, run
there as root), and the laptops and the Mac are `agent.c`'s. The port serves
one client, so the stress round lets go of it before round connects.

Its sections are the opening, the geometry, fullscreen, a drag by the titlebar
and one by the corner (with eight resizes back to back, and the window's own
pixels read for the black a frame that does not fill it leaves), the size
floor, the grab ring's corner, minimize and the reason the library then gives
for not being on screen, a move to another monitor by the window server and by
the output list, the wheel, text entry, display modes, the clipboard (a 640 KB
paste among it), a picture in the overlay, the drawn pointer, the second window
(F10, F12's three views, the window server's close where one can be sent --
`WM_DELETE_WINDOW` on X11, `WM_CLOSE` by the Windows agent's `closetitled`; the
Mac's borderless window offers none -- and F10 again, its keys put in through
the port), touch (`CAP_TOUCH`: a tap and the press it makes, two fingers, a
palm, and the titlebar dragged and maximised by a finger), a gamepad (`CAP_PAD`:
the bare machines' `uinput-hands` makes one -- buttons, hat, triggers, sticks
and the rumble the program asks for), the library's round and the leaving: the
program asked to end, its exit status read where it can be, and its log read for
a checker's or the layer's report. A window with no room around it is taken in
by the port's size knob before its corner is dragged.

**One round rather than one per environment**, for the reason `pace_sweep.c`
is one table: a file per environment asks mostly the same questions a
different way each and answers them to a different depth each, with nobody
having decided the difference -- a per-environment round is how a gap in one
of them hides. Written once, the differences are declared rather than
incidental: a section or a check asks for a capability (`CAP_SERVER_RECT`,
`CAP_WM_PROPS`, `CAP_UNMINIMIZE`, `CAP_REMAP_KEY` and the others in `env.h`),
and the environment says what it has in its row of `CATALOG` in `env.c`.
Nothing in the round tests an environment by name.

Those differences are facts about the window server rather than about this
library. A Wayland client is never told where its window is, so the rectangle
checks do not apply to it, and it cannot ask to be unminimized, which is why
the off-screen skip is checked where a window can be brought back. A section
an environment has not the capability for is left out of its round; a check
that finds at run time that the place cannot answer is printed `n/a` with the
reason beside it and counted apart, never as a pass.

**A checker round runs under the validation layer.** `--variant asan`, `tsan`
or `gc` hands the program `FNL_VK_VALIDATION=1`, which puts
`VK_LAYER_KHRONOS_validation` in the library's own instance, with sync and
best-practices validation, unless `--validation off` declines it; `on` asks
for it at release too. The library's round then checks that the layer is in
the program, by the state's own `validation`: a loader that cannot find a
layer says nothing, and a round run without it would read as one run with it.
What the layer says lands in the log, which the round's own check of warnings
and the leaving's search for `VUID-` and `Validation Error` read. A laptop's
program and this desk's are also handed the loader's own variables (`VK_*`);
where those name the layer in a release round, stress asks whether the
program has it loaded (`env_has_module()`: the agent's `module`, the maps
elsewhere) and stops the round, a failure, where it has not.

**A Linux environment names its backend.** The Linux tree the harness
drives, `linux-x86_64-v2` (the x86-64 baseline; the v3 and v4 trees are
release builds for users and are driven by no environment), has Wayland,
X11 and KMS, so an environment is a tree and a backend -- `x11-vulkan` is
`linux-x86_64-v2` told `FNL_BACKEND=x11`, `kms-vulkan-bare` the same told
`kms` -- and the variable goes to the program here and over the bare
machine's ssh alike. Never the library's own choice: this desktop offers both
window servers, and a round of one under the other's name would pass for it.
The library's round checks that the log's `backend:` line and the state have
the backend it was named. A Windows or macOS tree has one backend and is told
none; the variable is kept from it, since such a build refuses a name it has
not got.

**And every environment names its renderer.** Every tree has every renderer of
its system in each program -- the Windows ones Direct3D 12 and Vulkan, the
Linux ones Vulkan, `macos-universal` Metal and Vulkan -- so
`win64-vulkan-native` and `win64-d3d12-native`, and `macos-metal-native` and
`macos-vulkan-native`, are each one tree told
`FNL_RENDERER=vulkan`, `d3d12` or `metal`. Left to itself the library takes
the first renderer of its system's order and steps down on a failure, so a
round of one renderer under another's name would pass for it. Neither variable
is ever inherited from the harness's own environment, here or forwarded to a
machine. `FNL_GPU` is the *device*, a different question.

**Text entry** is what a key types, Shift, Space, Ctrl and a held key's
repeats; the library's composer on X11's spare keycode (`CAP_REMAP_KEY`), the
desk's layout switched through gsettings (`CAP_DESK_LAYOUT`), the compositor's
input method (`CAP_INPUT_METHOD`), and on the bare machines the console's own
layout key by key with its dead sequences (`CAP_KNOWN_LAYOUT`, tables for `de`
and its `nodeadkeys`) and, on KMS, the second group (`CAP_LAYOUT_GROUPS`). The
laptops' and the Mac's dead keys are a layout loaded and switched to under the
window by the agent (`CAP_DEAD_LAYOUT`). `FNL_NO_INPUT_METHOD=1` in front of a
round types through the library's composer instead of the input method.

**Display modes** are KMS's: picks from the titlebar's mode and output lists,
and a hotplug forced from root where the harness can. A forced status the
machine's kernel sends no uevent for is said and not judged.

**Pictures are opt-in.** `--capture` takes the composited frame: the bar gone
in fullscreen and back after it, and on KMS the drawn pointer. Without it the
bar is not looked for and the pointer's check is `n/a`, that its reason.
The overlay picture's check needs none of it: it reads the frame the library
itself read back, over the port.

**A soak is the long run no round is.** `soak [<target>]` holds `fenestal-dev
pace` resizing at 15 sizes a second for an hour by default and samples its
resident set (*The selftest, and the instruments*). Opt-in: nothing runs it.

**A round writes down that it ran.** The library's round leaves a line in the
ledger (`ledger.c`) under the environment's name, its machine and device with
it: the commit, whether the tree had changes, the variant, the checks and the
failures by name. `pace_sweep.c` leaves one for each column and `bench_sweep.c`
one for each record, with the GPU the program said it was on. The file is
`~/.local/state/fenestal/ledger.jsonl`, beside the portal's token and for the
same reason: it has to outlive `rm -rf build`, and it is this desk's account of
its own machines and so not tracked. `FNL_DRIVE_LEDGER` names another file,
and set to nothing writes none.

A round in which nothing ran exits **77**, which automake and meson both read
as *skipped*, and which is neither the 0 of a round that passed nor the 1 of
one that found something. A place that cannot run -- no tree, no machine, no
grant, somebody at it -- is a skipped environment with the reason; a program
that was launched and did not come up is a failed one, with the end of its log.

## The scanout

`kms_grab [--output <connector>]`, staged in root's own `~/fenestal-drive` and
run there as root by the stress round, is `kms_grab.c`: what a bare display is
scanning out, as a PPM on stdout, taken straight into the local file over ssh
(nothing of the screen's is left in a temporary file there). An output named
must be a kernel connector's (`[A-Za-z0-9-]`), since the name goes into root's
command line, and the cursor is read only where its format is ARGB8888 and
its pitch and length fit. The CRTC driving the output -- or the first lit one
-- its framebuffer mapped through `MAP_DUMB` (the fake offset used before
`GEM_CLOSE`, or i915 refuses the mmap), read out of its layout (linear, or
Intel's X and Y tiling) or, where the CPU may not map it -- i915's display
path, amdgpu's VRAM -- exported and imported into Mesa's EGL through `dlopen`
and read back by the GPU; and the cursor plane on that CRTC blended in by its
ARGB. It is what makes the KMS pictures the *screen* and the drawn pointer's
check possible: what differs from the scene where the pointer is, and nothing
where it is not.

## FreeBSD

`bare.c` stages the `freebsd-x86_64` tree's programs (`tree_for()`, by `uname
-s` and `uname -m`) and runs the rounds there: Xorg through `daemon(8)` with a
pidfile (there is no systemd and no logind), the console's `rc.conf` keymap
turned into XKB names (`de.noacc` is `de` with `nodeadkeys`), the VT given back
with `vidcontrol`, and sway in place of weston -- seatd-launch on a seat of its
own, every toplevel floating at the size it asked for, the socket its own
`wayland-N` under the drive directory, and `grim` for the pictures. The hands
are the portable `uinput-hands`, which includes FreeBSD's
`dev/evdev/uinput.h`: the same structs, the ioctls its own macros encode.
`env.c` takes the forced hotplug and the KMS scanout off a FreeBSD machine's
capabilities -- no sysfs for a forced unplug, and no Linux DRM ioctls for the
picture -- and `--status` prints its facts off `sysctl`, `kldstat` and `pkg`.
sway gives a floating view no maximized state, which the library's round fails
on there.

Two hazards there. Xorg must be given the modesetting driver: a `-configdir`
drops the machine's own configuration, Xorg then autoselects the legacy Intel
driver, and i915 panics the kernel on its GTT mapping -- so the round writes a
Device section beside its keyboard InputClass. And a server already up without
that directory keeps the US keymap on the device the round types through, so
`bare_up()` asks the server's own command line by its pid (`ps -axo args |
grep` matches the shell running it) and restarts it when it is not the round's.

## The portal

`build/linux/linux-x86_64-v2/<variant>/portal
[--probe | --status | --consent | --serve |
--move <dx> <dy> | --key <evdev> <0|1> | --button <code> <0|1> |
--screenshot <file> | --record <s> <file>]` is the compositor's own account
of a window (`portal.c` over `dbus.c`, a bus client of this tree's own): the
xdg desktop portal's RemoteDesktop session takes input through the compositor,
and Screenshot takes the frame as the compositor drew it, with no D-Bus
library. The input grant is a restore token in the state directory, so a
desktop already granted is not asked twice. `--serve` holds one session open,
prints `ready`, and reads `move <dx> <dy>`, `key <evdev> <0|1>`,
`button <code> <0|1>` and `scroll <axis> <steps>` a line from stdin, answering
`ok` or `err ...`: a round that aims the pointer makes many small moves, and a
session per move would cost more than the input. `--record` runs
`screencast --record` (`screencast.c`), the program beside it, in its place:
a ScreenCast session whose PipeWire stream GStreamer reads into a Matroska
file, the descriptor taken over the bus after the `NEGOTIATE_UNIX_FD` a client
must ask for, and `gst-launch` started by fork and exec and ended by its pid.
`screencast [--consent | --status | --record <s> <file>]` has the grant and the
token (`screencast-token.json`) the recording uses.

## The hold

A round holds the machine's own input: for its length the keyboards, mice and
touchpads of the machine it drives are held away from the desktop, so that a
hand there cannot land in the middle of a drag. `input-hold serve <seconds>`,
run as root by ssh, is `input_hold.c`: the devices grabbed (`EVIOCGRAB`) -- on
this desk as `root@localhost`, with the key `FNL_DRIVE_ROOT_KEY` names, or
else the path in `~/.local/state/fenestal/root-key`, or else whatever ssh's
own configuration gives (`root_key()` in `env.c`), and on a bare machine the
copy staged beside the hands. Linux classifies the devices through sysfs,
whose `device` link leads to `/devices/virtual/` for uinput's; FreeBSD has
none, so each device is asked for its capabilities and `BUS_VIRTUAL` names
uinput's there. What the harness sends is never one of them -- the portal's
input enters the compositor, a bare machine's enters through uinput -- and a
key or button still down is waited for before the grab, since it would swallow
the release. The grab goes with the process: its stdin's end is the release,
and so is the time limit (30 minutes) or Ctrl+Alt+Escape, which exits 3 -- the
sweep stops after that round. The laptops' and the Mac's are the agents' own
hooks and event tap (`hold`, `held`, `release`; Control+Option+Escape on the
Mac), which let the agent's own input through. `FNL_DRIVE_HOLD=0` holds
nothing. On this desk, with no key nothing is held and the round still runs;
a key made for this alone should be limited in root's `authorized_keys` to
`restrict,command="/usr/local/libexec/input-hold serve 1800"`, a root-owned
copy.

## Status

`build/linux/linux-x86_64-v2/release/status [--stale <n>] [<filter>...]` is
`status.c`: what was last run where, read from the ledger. Each instrument
writes its own lines, one JSON object a run (`round`, `pace`, `bench`, `mcp`,
`soak`); this reads them back as a block for each environment and device, and
under it the latest run of each kind -- the instrument, the variant, whether the
validation layer was recorded in front -- with the commit it ran at and how many
commits the tree has moved since. The environments are the ones a bare round
would drive today, from the same matrix the stress round uses, so a row nobody
has run is printed as `never`; the devices each machine was written with, and
its kernel drivers, are blocks of their own, a laptop's from when they are
written down for it and not from when one is first run on. A line for a round
that was skipped is shown where it is later than the figures. `--stale` leaves
out the rows younger than that many commits, and the positional filters keep the
environments whose names hold any of them.

## The selftest, and the instruments

`build/linux/linux-x86_64-v2/release/selftest` is `selftest.c`: each Debug
tree's testbed started with `FNL_SELFTEST=<bug>` on both of this desktop's
backends, its stderr read for the report the checker exists to give -- asan,
ubsan and the assertion in the asan tree; tsan and the assertion in the tsan
tree; the assertion in the gc tree -- and `NOT REPORTED` counted. A tree that is
not built is a skipped row, and a signal ends the probe program with the test.

`signals [<target>] [--variant tsan] [--runs 40] [--seed 1]` sends INT, TERM or
HUP at random moments -- mostly while frames run, one run in four before the
window is up, a second signal into a teardown now and then -- and passes a run
whose program ends with status 0, or by that signal where it came before the
handler was in or was the second, and whose log holds no report. `soak
[<target>] [--variant release] [--minutes 60] [--warmup 2] [--rate 15]` runs
`fenestal-dev pace` for the time asked, which it must last and then end by
itself, and samples the resident set every ten seconds; after the warm-up it
must stay within 5%. Under asan or tsan the growth is printed and not judged --
asan's quarantine climbs to 256 MiB of its own -- and the checker's reports
decide instead; what it leaves is a line in the ledger. Both take one of this
desktop's own environments and send no input.

## The pacing sweep

`build/linux/linux-x86_64-v2/release/pace-sweep [<target>...] [--variant <v>]
[--rates <a,b,...>] [--seconds <s>] [--settle <s>] [--window <s>] [--draw]
[--border] [--no-vsync] [--no-late-latch]` is `pace_sweep.c`: every
environment a round would drive, told each rate of sizes to ask for, in one
table -- the presents a second while the program drove, from the count it
prints when it stops, and the share of one core over the window inside the
drive, from the port's `process` tool in every environment alike. A cell is
`fenestal-dev`'s `pace` mode started where a round starts its program
(`env.c`): the tree's own on this desk, staged and taken to a bare machine, or
started through a laptop's agent, with the column's backend, renderer and GPU
named. A sweep with no `--rates` has the default rates and the `draw` row; a
column leaves its `cells` in the ledger, and status shows them.

A sweep with no `--rates`, or one given `--border`, has the `border` row as
well: a hand on the border, timed, where every other row is the caller asking
for sizes -- on Win32 the manager's own loop, from the press to the release.
The testbed is started as a round starts it and left to rest for three seconds
(`BORDER_REST`), so that the row is a settled window's with its late-latch
hold learnt; then its bottom-right corner is held and carried 200 by 150
points in and back, a third of a second each way, for `--seconds`. The rate is
the frames the `--frame-times` lines count under the press over the time they
span, the CPU over the whole gesture (`border_cell()`, `env_scrub()`,
`logtail.c`). The window is the testbed's, since `fenestal-dev` drains no
events, so the row has the testbed's scene in it and is read across. An
environment with no edge to aim at -- `CAP_EDGE_RESIZE` -- has no cell:
Wayland's edges are the grab ring, and a KMS window has none.

## The benchmark sweep and its check

`build/linux/linux-x86_64-v2/release/bench-sweep [<target>...] [--variant <v>]
[--out <dir>] [--sizes <WxH[,WxH...]>] [--hands] [--] [--bench-<key>=<value>
...]` is `bench_sweep.c`: `fenestal-testbed`'s own benchmark mode started in
each environment a round would drive, as a round starts its program (`env.c`),
told `--bench-run --bench-quit --bench-emit` and whatever follows `--`. The
records come home on its stderr between their markers, which is the one way home
every environment has; each is checked against the schema, written to the state
directory's `bench/` (or `--out`) with the tree's commit added, and recorded
in the ledger, so status shows the latest. `--sizes` runs each environment
once per area. `--hands` moves the pointer round a small circle over the
window, a step every 10 ms or as fast as the machine's input answers, through
each measure, for the record's latency rows: the program's own
`bench: measuring,` and `bench: measured` lines, read off the log as it is
written (`logtail.c`), say when, and the pointer is put over the window's
middle at each measure's start on a bare X server, a laptop and the Mac.
Everywhere but this desk, whose portal reaches whatever is focused.

`build/linux/linux-x86_64-v2/release/bench-check <record.json>...` is
`benchcheck.c`: a fenestal-bench/1 record against `tools/bench/schema.json`,
read as data by the JSON Schema keywords it knows, with the schema's `pattern`s
searched by a reader of its own; a pattern it does not know is a problem said,
not one ignored.

## The bench report

`build/linux/linux-x86_64-v2/release/bench-report [<record or directory>...]` is
`bench_report.c`. Markdown by default, a row a series -- the mean of its
complete runs with the standard deviation beside it, invalid and aborted runs
counted and left out -- with the presented size, the image a second and what a
frame cost; `--csv` a line a run with every metric a column; `--compare A B`
two records or two series by id, each metric of B against A with the change in
per cent; `--fit` each place's line in the area, a frame's fixed cost and its
cost a megapixel, GPU and CPU, with the standard errors; `--html` the table or
the comparison as one self-contained page whose charts are inline SVG (the
interval's distribution on the tail axis, frame by frame, the run's series,
the library's phases). Every record is checked first, as `bench-check` checks
it, and one that fails is named and left out.

## The port's check

`build/linux/linux-x86_64-v2/release/mcp-check <name> --socket <path>` (or
`--command "ssh host fenestal-mcp"`, how Windows and a Mac are reached) is
`mcp_check.c`: the port checked against a testbed started with `FNL_MCP` set and
`--text-input`. `fenestal-mcp --dir` prints the private directory the port uses;
the round and stress ask it rather than keep a second copy of the rule. It
drives it as an agent would -- state, a key and a modifier,
text a character an event, the titlebar's controls found by `controls` and
clicked (the antialiasing drop-down, the frame-rate spinner with a wheel notch,
the vsync box), a capture and its geometry against the window and the grab ring,
a cropped capture, the pointer's motion and buttons, a drag, the title,
fullscreen, an `events until`, and a move to another GPU where the machine has
one -- and says PASS or FAIL a check, `--no-gpu` and `--no-fullscreen` leaving
out what the machine has no second of. The capture's size is its PNG's IHDR. A
line goes to the ledger as `mcp` with the environment's name. It is not part
of `stress.c`, whose environments it does not start; what it found and where
it has passed is DESIGN *Driven from inside*.

## Measuring the pace

`fenestal-dev pace` (`tools/drive/pace.c`) is the harness that drives the
*library* rather than the window server. It is a caller: it includes the public
header and no other of the library's, registers no callbacks but the empty one
`--draw --no-vsync` asks with, and asks for its own sizes at a fixed rate from
a thread of its own through `fnl_request_size_pt()`, which is `[any]` on every
backend precisely so a caller may. CMake builds `fenestal-dev` into every tree
beside the testbed, so it exists for the checker variants and for the cross
targets as well.

```sh
R=build/linux/linux-x86_64-v2/release
./build.sh
$R/pace-sweep                 # every target, release
$R/pace-sweep x11-vulkan      # one of them
$R/pace-sweep --variant tsan  # under a checker
$R/pace-sweep --rates 0,15,60 --seconds 8
```

`bench_sweep.c` is the other half: `fenestal-testbed`'s benchmark mode, a frame
with an application in it, measured under options every one of which the
record names (DESIGN *Benchmarking*). With `--sizes 640x360,1280x720` a
record a size: the window is asked for it in points and, on KMS, whose window
is its output, as a display mode. `bench-report --fit` reads such records into
a frame's fixed cost and its cost a megapixel, which one size cannot separate.

```sh
R=build/linux/linux-x86_64-v2/release
$R/bench-sweep kms-vulkan-bare@schenker
$R/bench-sweep x11-vulkan-bare -- --bench-repeats=3 \
    --bench-vsync=off --bench-frames
$R/bench-sweep --hands win64-d3d12-native@schenker:nvidia
$R/bench-sweep --sizes 640x360,1280x720 x11-vulkan-bare
$R/bench-report  # every record, a row a series
$R/bench-report --compare <a> <b>
$R/bench-report --fit
$R/bench-report --html > report.html
```

Why a program of its own: the rounds are clicks and keys, timed by what the
harness waits for -- and a figure taken that way measures the harness. This one
puts the same stream of sizes through every environment and prints the answers
side by side.

Why side by side: a pacing rule that is wrong on two platforms of three -- the
rebuild anchor in DESIGN *Frame pacing* is one -- does not show in either's own
column. Reading down one says nothing: 90 fps looks like a client that is
simply fast. Reading across a row, against its neighbours, says it at once.

Registering no callbacks is the other half of what it is for. What
`--frame-times` reports then is the library's own floor, with nothing of a
caller's in it; the testbed is the other measurement and answers the other
question. Both are worth having, because they separate a regression here from a
regression in the testbed.

A single sweep is an indication; DESIGN.md's tables are two sweeps agreeing.
`docs/benchmarks.md` keeps the latest full set, every platform side by side.

## Driving a window

`tools/drive/` has **one way in** to this desktop: the RemoteDesktop portal,
for both of its backends. `portal.c` is the session and `hands.c` what speaks
to it; `x11q.c` is what an X server can be *asked* about a window, and presses
and types nothing. `env.c` is what a round may ask of a window whichever server
is holding it, the aiming with it. `stress.c` is the round itself, one over
every environment, and `options_wayland.sh` sweeps the command line under the
checkers.

**Nothing here uses XTEST, and nothing should.** XWayland runs with
`-enable-ei-portal`, so every XTEST request from every X client is itself
routed through the RemoteDesktop portal -- by XWayland, on the client's behalf,
and with no restore token, because XWayland has nowhere to keep one. The first
injected event of each process therefore raises a consent dialog. Until
somebody answers it mutter holds a full-screen guard window above the stack and
no X client receives pointer input, so a round that meets one fails from end to
end, every failure reading as a finding about window management. The symptom is
XTEST that looks "intermittent"; the cause is the dialog.

The portal session this harness already holds a token for has none of that.
What is injected there enters the compositor as real input and reaches an X
window through XWayland the way a mouse does -- which is also the truer test,
since it is the path a hand takes. Aiming is steered two ways (`env_move_to()`):
on X11 by reading the pointer and the window rectangle back from the server,
which needs nothing from the application; and by where the library says the
pointer is, the port's `state`, where no server answers.

**The Win32 build is driven on Windows itself.** `win64-vulkan-native` and
`win64-d3d12-native` are one mingw-w64 tree on a Windows laptop reached over
ssh: `win64-clang-ucrt`'s, or `win64-gcc-ucrt`'s where only that one has the
round's variant or `FNL_DRIVE_WIN64=win64-gcc-ucrt` names it (`win64_tree()` in
`bare.c`). What only that desktop knows -- the rectangle, the foreground
window, the monitor, the pointer, the clipboard -- is answered by
`fenestal-agent.exe`
(`windows_agent.c`, built in the Windows trees beside `fenestal-mcp`, so the
laptop compiles nothing and needs no runtime but the system's), which the
harness copies in and which connects *out* to it, because Windows' firewall
lets a connection out unasked; the same agent starts the program and
sends the input. `env.c` is what is done with an answer, and `agent.c` the
asking and the way in. Input is the agent's `SendInput` -- scancodes, absolute
moves over the virtual desktop, and relative ones for a captured pointer, since
the library reads a captured pointer from raw input and raw input counts only
device motion -- which enters above the device drivers: Windows marks the events
injected and then delivers them as it would a hand's, but nothing below that is
exercised. The agent knows a captured pointer by the cursor confined to the
window's client area, and moves any other absolutely, so that the user's pointer
speed and acceleration, which scale a relative move, do not shorten a drag. A
key the agent holds would never repeat -- the repeat is
the keyboard's or its driver's, below `SendInput` -- so the agent sends the
press again itself, after the delay and at the rate that user has set. The
program is the agent's child, started on the desktop because the agent is on
it; a program started from an ssh session has no desktop to open a window on.
Its stderr comes back to `agent.c`, which writes it to the round's log. The
clipboard's other program is the agent and not `xclip`, which is on the wrong
desktop (`env_clipboard_put()`, `env_clipboard_get()`). The picture is the
screen's own device context, every monitor together, so it is what Windows
composed.

ssh is the way there and the way home. One connection is held for the round,
which the agent's commands and the port's bridge are multiplexed over; the
agent listens on two `AF_UNIX` sockets in `%TEMP%` under random names
(`fnl-agent-<n>.sock` and `...-run.sock`), reached by a copy of
`fenestal-mcp.exe` named `fenestal-agent-link.exe` over that ssh's standard
input and output, so no loopback port is opened and nothing listens on the
network at either end; the staging's copies are connections of their own. It
runs from `C:\fenestal\drive`, which `--setup` leaves to Administrators and
SYSTEM, the account read and execute alone (`LAPTOP_ACL`), and its writes go
to `C:\fenestal\drive\out`. The agent reaches the desktop through a scheduled
task, `fenestal-agent`, registered once by the laptop's user to run only while
they are logged on; the harness asks for it to be run and writes the one-line
`agent.cmd` it runs, since the port is new each round. A question goes as
`#<n> <question>` and its answer comes back as `#<n> <answer>`, so an answer
that came after the harness gave up on it is passed over and not taken for the
next question's; the Mac's agent speaks the same lines. A program the agent
started brings its exit code home down the relay that carries its stderr, and
is ended at a round's end as its close button would end it. It needs, once: the
OpenSSH server on the laptop and a key in it, that task, and a desktop that is
logged in and not locked -- `tools/drive/native-windows.md` has each as a
command. `FNL_DRIVE_NATIVE` names the machines as `~/.ssh/config` knows them,
commas between them, and a round is `win64-vulkan-native@<name>`; GPUs go after
a name as they do in the file, and one named without any takes the file's. With
that unset they are the lines of `~/.local/state/fenestal/native-hosts`, so a
bare round drives the laptop.

A round types into that desktop and overwrites its clipboard, and a laptop is a
machine somebody may be sitting at, so it is asked first: Windows says when the
last input was and not whose, so each agent leaves the time of its own last one
in a file as it goes, and input later than that inside two minutes
(`FNL_DRIVE_NATIVE_BUSY`) is a hand, and a skipped environment. A laptop just
booted reads busy for its first two minutes, the logon's input, so `power boot`
waits the window out before it returns and the check needs no exception.

A laptop that is on its live key instead is brought to Windows and back by
`power boot <name> windows|stick`, which sets the firmware's next boot for one
boot only (efibootmgr from the key, `bcdedit {fwbootmgr} bootsequence` from
Windows) and waits for the system asked for; `power wake <name>` is
Wake-on-LAN, to the ports `power learn` found, and both laptops wake from off
into the stick (aspire on its own port, with Wake on LAN on in its BIOS, since
a USB adapter is unpowered when it is off). fpbox wakes the same way into
FreeBSD, which `power where` calls `freebsd` and `power boot` leaves alone:
its `em0` arms the magic packet by default, and `learn` warns of a port that
can wake but is not set to. A
machine listed in `cold-hosts` (schenker) goes into Windows and macOS from off
instead: next boot set from the key, powered off, woken. A restart from the key
into Windows can leave its panel dark, and a start from off does not.

A machine listed in `menu-hosts` has no key: all its systems are on its own
disks behind one GRUB menu, whose default is its installed Linux, and that is
its `stick`. `power boot` leaves the menu a choice for one start with the
machine's own `boot-next` (`/usr/local/bin/boot-next` on Linux and macOS,
`C:\fenestal\boot-next.cmd` on Windows), which writes `next_entry` into the
`grubenv` on the menu's EFI partition; the menu clears it as it reads it, so
the start after is the default's again. There macOS goes to Windows directly,
unless the machine is in `cold-hosts` as well and not booted `--warm`.

`round --status <name>` says how a machine is set up and `--setup <name>` does
what can be done over ssh -- the task, Defender's exclusion, no sleep on mains,
the name written down. A round opens with what its figures are read against:
the Windows build, each GPU and its driver, the panel's mode, the power source
and plan, the scale. `VK_*`, `FNL_VK_*`, `FNL_GPU`, `FNL_FAULT`, `MESA_*` and
`LP_*` in the harness's environment are handed to the program there
(`FORWARD_WIN`), so the
layer goes in front of a round as on this desktop; the SDK's layer needs the
Visual C++ runtime, and without it is registered and does not load.
`build/linux/linux-x86_64-v2/release/native-run` (`tools/probe/native_run.c`)
runs one program on the laptop and prints what it says.

**A laptop's GPUs are part of what a round is called.** After a machine's
name in `native-hosts` go the devices a round is run on there, each by a
part of its name as `FNL_GPU` takes one -- `schenker intel nvidia` -- and a
bare round is then `win64-vulkan-native@schenker:intel` and
`win64-vulkan-native@schenker:nvidia`, one after the other, with a
`pace_sweep.c` column for each. Written down rather than asked of the machine,
so that `status.c` knows what a laptop is owed while it is off; a machine with
none written gets one round on the device the library picks. A target on the
command line is an environment and as much of `@machine:device` as narrows it.
`FNL_GPU` in the environment is one device for one run, whatever is written.

**A monitor is named for each machine.** `FNL_DRIVE_OUTPUT` names an output
of this desktop, as `xrandr --listmonitors` does: an X11 window that opens on
another is moved there (a Wayland one stays where the compositor put it, and
says where). On another machine the round moves the window through the port
(the library's own `fnl_request_output()`) to the output
`FNL_DRIVE_BARE_OUTPUT` names on a bare machine, `FNL_DRIVE_NATIVE_OUTPUT` on a
laptop or `FNL_DRIVE_MAC_OUTPUT` on a Mac, and waits for the state to name it;
a window that will not go is a skipped environment. A value is an output for
every machine, or `machine=OUTPUT` entries, comma between, since one machine's
names are not another's (`aspire=eDP-1,schenker=HDMI-A-1`). Unset, the
window opens where that window server puts it; `round --output` pins a round
through the port the same way.

**And on a Mac.** `macos-metal-native` and `macos-vulkan-native` are the one
`macos-universal` tree, told each of its two renderers, on schenker booted from
its macOS stick, which to `env.c` are the laptop's environment once more: the
same questions, answered by an agent of the Mac's own (`mac_agent.m`, which
`agent.c` compiles here with the cross toolchain and copies over each round).
Getting in is simpler than on Windows. A program started from an ssh session as
the logged-in user reaches the window server, so there is no scheduled task and
no forwarded port: the agent is the last command of one session, its stdin and
stdout the line, and the program is started in another, its output a log there
that is fetched as the round goes. One master connection carries both and the
port's bridge. What only a hand on the Mac can give is two grants to
`/usr/libexec/sshd-keygen-wrapper`, which is what an ssh session is to the
privacy database: Accessibility, without which a posted event is dropped
without a word, and Screen Recording, without which a window's title is
withheld and a picture is the wallpaper. The agent is asked for both before a
round and the round is skipped, saying which, when either is missing.
`round --status <name>` says which are there, and `round --setup <name>` raises
Accessibility's and Screen Recording's dialogs on the Mac and writes the
machine down; the machines are `FNL_DRIVE_MAC`'s or the lines of
`~/.local/state/fenestal/mac-hosts`, and `power boot schenker macos` takes
schenker there. The desk's variables a laptop is handed reach a Mac's program
too, with `MTL_*` and `MVK_*` (`FORWARD_MAC`). A checker round there runs under
Khronos' loader and layer (`tools/vulkan_macos.c` builds them once; the staging
puts them beside the program) and Metal's API validation.

Input is posted `CGEvent`s at the HID tap, which macOS delivers as a hand's;
modifiers go as flag changes with the side's device bit, and a held key is
repeated by the agent at the user's own delay and rate, since the repeat is the
keyboard's and a posted press has none. The pointer is moved by absolute events
-- a relative one carries only a captured pointer's deltas -- so a drag there
is a warp a step at a time. The text checks type S and not A: no event of
virtual keycode 0 reaches an app. The picture is `screencapture`, matched to
sRGB on the Mac by ColorSync before it comes back: matched here through the
profile it is written with, the testbed's field, sRGB 14, read 10, under every
rendering intent. The busy check is the laptop's, against the HID idle clock:
input in the last two minutes that came after the agent's own last
(`FNL_DRIVE_MAC_BUSY`) is a hand, and `power boot` waits that window out before
it returns, as it does for Windows -- there until IOHIDSystem's own idle clock
(`HIDIdleTime`, the one the agent reads) has passed it from the desktop's login
on, which Remote Login's answer precedes. The clock is not reset by every
posted event, so only input *after* the agent's counts. The agent finds a
window by its title before an untitled one: AppKit gives each program untitled
windows of its own besides, off screen on the same layer, and the first of
those has no rectangle a round can use.

**Its displays.** The macOS stick is an OpenCore install (`-wegnoegpu` in
its boot arguments, the discrete GPU off), and it drives both panels, the
built-in one and the external PL4071UH on its HDMI, from power-up. Four
things make that so, and each is needed:

- The firmware's hidden "Primary IGFX Boot Display" is LFP, so that the
  firmware lights the built-in panel beside the external; at its default
  it lights the external alone. A BIOS reset to defaults undoes it.
- An OpenCore driver of the lab's, run before macOS, switches off every
  pipe the firmware lit beside the built-in panel's. Apple's Kaby Lake
  driver always scans the built-in panel out of a framebuffer slot in
  stolen memory, and only slot 0 -- the firmware's boot pipe -- shows a
  picture there; booted on the external, the panel trains its link, takes
  slot 1 and stays black. With the panel dark the driver also raises its
  supply, or macOS finds no EDID over AUX and drops it.
- `igfxagdc=0`: with AGDC on, an external plugged in later stops at "AGDC
  managing Display" and never gets a pipe.
- `igfxonln=1 igfxonlnfbs=0x01`: on wake the framebuffer driver asks the
  HDMI port for its status over DisplayPort AUX, times out and frees the
  port; forcing framebuffer 1 online keeps the external across a display
  sleep. WhateverGreen ignores the list without `igfxonln`.

The external's 3840x2160 mode is 30 Hz over that port and has shown
artifacts when set at boot; 2560x1440 @60 is the one to keep, set with a
display configuration (`CGBeginDisplayConfiguration()`,
`CGConfigureDisplayWithDisplayMode()`, `CGCompleteDisplayConfiguration()`
with `.permanently`), since `CGDisplaySetDisplayMode()` reports success and
changes nothing. Beside the disabled GPU `pmset`'s `gpuswitch` is 1
(integrated).

**And X11 with nobody managing it.** Every X window above is on XWayland
under mutter, so every question the library puts to a window manager has
been answered, and the paths behind `_NET_SUPPORTING_WM_CHECK` being unset
-- the drag, the edges, fullscreen and maximize done by the library, the
server's focus with nobody to give it -- are reached by no environment on
this desktop. `x11-vulkan-bare` runs them: the `linux-x86_64-v2` tree's binary,
told to open X11, on another machine's Xorg, with no window manager, desktop or
compositor there (`bare.c`). Xorg is started as root on `:9`, on VT 7, as the
transient unit `fenestal-xorg`, and left up between rounds; the program runs as
the machine's own account, started over ssh, and the server's socket is
forwarded to a loopback port here with its cookie rewritten for that port. So
the questions are `x11q.c`'s, put from this machine to that server; the pointer
is warped by the core protocol, which is exact where libinput accelerates a
relative one, and the keys and buttons are uinput's, as below. Both reach that
machine and nothing of this one. The console's layout is given to every
keyboard there by an InputClass.

Every ssh the harness makes there is bounded and shared (`ssh_opts()` in
`mcp_client.c`): a connect gives up after ten seconds and a connection that
stops answering after sixty, a command not done in sixty is ended (`timeout`;
longer only where a script says its work is minutes), and the commands to one
machine are sessions on one connection, a master started by itself the first
time it is wanted and kept ten idle minutes, its socket in
`$XDG_RUNTIME_DIR/fenestal-ssh`. ssh's own failure is not an answer: a
program is not taken for gone on one, and the log fetched while a round reads
it replaces the last copy only once it is whole. Keys go there only while the
program answers on its port and, on X11 and weston, has the keyboard: once a
KMS program is gone, a key would reach the console.

The machines are `FNL_DRIVE_BARE`'s or the lines of
`~/.local/state/fenestal/bare-hosts`, a name and the ssh destination
(`pi4 user@pi4`), and a round there is `x11-vulkan-bare@pi4`. A
`KEY=VALUE` word after the destination is that machine's: every program a round
starts there is given it, and one `bare-run` starts, unless its `--env` names
the variable too (`fpbox fpbox MESA_VK_WSI_DEBUG=noshm`, the mode that
machine's Xorg wants). Of this desk's environment `VK_*`, `FNL_VK_*`,
`FNL_GPU`, `FNL_FAULT`, `MESA_*` and `LP_*` reach it (`FORWARD_BARE` in
`env.c`), and nothing else; the layer is also the round's `--validation on`.

`round --setup <name>` installs what a minimal Debian or Arch with Xorg lacks
-- the Vulkan loader and Mesa's drivers, `vulkan-tools`, the validation layers,
`xclip`, weston, and xkeyboard-config's files (the KMS backend reads its layout
from them, with no tool) -- puts the account in group `input` and, where the
distribution has them, `video` and `render` -- Xorg's VT switch leaves the seat
with no active session and logind then removes the DRM nodes' ACLs, which a
desktop that keeps the user out of those groups has nothing else to fall back
on -- loads `uinput` now and at every boot, sends the kernel's messages to VT
12, installs `fenestal-gpu-driver` for the library's own move between kernel
drivers, fetches the debug info of the installed Vulkan drivers and layers and
of Mesa's drivers, so that a checker names their frames, and writes the name
down. On Arch the packages come from the database of the machine's last update
(`pacman -S`), so none is newer than what it is installed beside; where the
mirrors have moved on it says to update the machine first, which it leaves to
you. `--status`, `--up` and `--down` are the rest; `--down` gives the panel's
VT back with the servers, since a round's VT is a console nothing has written
to and a panel left on it is black. The distributions are told apart by
`/etc/os-release`, and `DISTROS` holds what differs between their packages; a
machine booted from its stick is Arch. The tree a machine is sent is its system
and processor's (`tree_for()`): `linux-arm64` on the Raspberry Pi 4 (`pi4`),
`freebsd-x86_64` on FreeBSD, `linux-x86_64-v2` elsewhere, and an environment
whose tree is not built is skipped with the reason.

`x11-vulkan-bare` declares no `CAP_UNMINIMIZE` (iconifying is a request to a
manager) and no `CAP_DESK_LAYOUT` (GNOME's layout is not that server's). It
speaks for the X server's behaviour and not for frame rates where lavapipe
draws, as on fpbox. `pace_sweep.c` has a column for it all the same,
`bare@fpbox`, since what it measures there is the pacing and the CPU, and a
lavapipe machine is where a loop nothing throttles shows:
the column is what found the spacing short of a refresh
(DESIGN *Frame pacing*). Give that machine `MESA_VK_WSI_DEBUG=noshm` on its
line, or Mesa's MIT-SHM path leaks a segment a swapchain image and the 250 row
stops the machine's X server taking any more (DESIGN *X11*).

The checker rounds run there too, with this desktop's sanitizer runtimes
shipped beside the binary: the instrumentation and the runtime are one
compiler's, and the machine's distribution ships another's. The ARM tree's are
the Pi's own, since the runtimes beside Ubuntu's cross compiler are not the
Pi's. Under ASan the drivers a round meets are preloaded
(`bare_checker_env()`), since an unloaded one leaves its globals' allocations
reported as leaks from an unknown module; under TSan `tsan-lavapipe.supp` goes
with `tsan.supp`, as one file, and Mesa's drivers are loaded before the program
starts, so that a suppression keyed on one of their functions matches.

A bare round drives the machine as it drives the laptops, and asks first as a
laptop is asked: a console login there with a key pressed in the last two
minutes (`FNL_DRIVE_BARE_BUSY`) makes it a skipped environment, since a round
takes the panel to VT 7. Read off the tty, not the X server, whose idle time
the last round's own input moved.
`build/linux/linux-x86_64-v2/<variant>/bare-run`
(`tools/probe/bare_run.c`) is `native-run` for it: one program copied over, run
on that server for so many seconds, and its stdout and stderr printed here;
with `--kms` on the bare display instead, with `--weston` on weston (how
`heldpresent-run` runs that probe), and with `--driver` the NVIDIA
GPU moved to that kernel driver first.

**A second monitor there is arranged, not left to Xorg.** With no desktop,
nobody decides where a monitor goes: Xorg lights what is connected when it
starts and leaves one plugged in later dark. So each time a round asks for
the server, `x_arrange()` in `bare.c` sets the layout in one `xrandr`: the
primary (the panel) at the origin, every other connected output right of
the one before, every disconnected output off. The library's round then moves
the window to the other output and back, where there is one.

**The same machine with weston, or with nothing.** `wayland-vulkan-bare`
runs the same `linux-x86_64-v2` binary on weston there, told to open Wayland,
and `kms-vulkan-bare` runs it told to open KMS, with neither server up, so that
it opens the DRM node first and has the panel. A tree's programs go to a
directory of their own in the account's home, `fenestal-drive/<tree>-<variant>`,
which every round of one tree shares; what root runs or writes for it --
`uinput-hands`, `input-hold`, `kms_grab`, Xorg's configuration, log, pid and
saved VT and blink -- is in root's own `~/fenestal-drive`, mode 0700, out of
the account's reach. weston is started by root as a login session of the
account's (`PAMName=login`, VT 7, unit `fenestal-weston`, socket
`wayland-fenestal`), which is what has logind hand it the seat; its
`weston.ini`, written into `fenestal-drive` where it differs, has no panel, no
lock, no animation and an unaccelerated pointer, the console's layout, a
repaint window of 10 ms, since at weston's 7 the thinkpad's Ironlake misses
every vblank, and `shell=desktop`: weston 15 with no shell named runs kiosk,
which maximises every window and ignores `unset_maximized`. Only one of Xorg
and weston runs at a time: asking for either stops the other, and a KMS round
stops both. `round --weston <name>` starts weston by hand.

Both, and the bare Xorg, are driven by uinput: `uinput-hands`, staged there and
run by root, makes a keyboard and a mouse the kernel offers like any others, so
weston reads them through libinput and the KMS backend through evdev itself.
They are made before the program starts, since a bare display reads its
keyboard at open; a touchscreen, at its first `touch` command, and a gamepad
at `pad 1` (the commands
are `uinput_hands.c`'s header). weston and KMS have nobody to say where a
window is, so the pointer is aimed by the port's `state`, as the native
Wayland window's is.

A finger is aimed otherwise: the touchscreen's fractions land where the server
maps the device, which is the server's choice of output, so `env_touch_fit()`
taps twice near the screen's middle and fits the window points the echo reports
(`EV touch down`), and `env_touch()` aims by that. A round whose touches land
outside the window says so in the touch section's first check
(`section_touch()`, `CAP_TOUCH`) and runs none of the rest.

The weston round's picture is `weston-screenshooter`'s, which weston allows
under `--debug`, and the library's line at open says which optional globals
weston left unbound. The round moves the window between no monitors there: a
compositor places it. The KMS round has what a window that is the output has --
a pointer only the library draws (`CAP_DRAWN_POINTER`), the output's modes in
the titlebar (`CAP_DISPLAY_MODES`) -- and not `CAP_RESIZABLE`, so the round's
fullscreen and size sections are left out. Where its device takes no
display -- lavapipe, as on the Pi -- it runs the copy path:
lavapipe answers `vkGetDrmDisplayEXT` with
`VK_ERROR_EXTENSION_NOT_PRESENT`, so each frame is drawn headless and flipped
on by the backend (DESIGN *KMS: no window server*). Its picture is the
framebuffer the CRTC scans out, read by root there (*The scanout*): the screen
itself.

**This desktop is a bare machine too, booted into its console.** The GRUB
entry `fenestal-console` (`grub-reboot fenestal-console`, then
`systemctl reboot -i`) comes up with no display manager; `~/.ssh/config`
names it `black` as the account and as root, so
`FNL_DRIVE_BARE="black user@black" FNL_DRIVE_BARE_BUSY=0
build/linux/linux-x86_64-v2/release/stress kms-vulkan-bare@black` runs a KMS
round on it -- `BUSY=0` because the hand that started the round is logged in on
tty1, and `modprobe uinput` first, which is not persistent there. The DRM node
is the seat's by logind's ACL. It is not in `bare-hosts`: a bare sweep
from a GNOME session would try to take the display GNOME holds.

Kernel drivers written after a machine's address in `bare-hosts` (`schenker
user@schenker nouveau nvidia`) are a KMS round each,
`kms-vulkan-bare@schenker:nouveau`: the harness moves the GPU to that driver
first and back after, as `round --driver <name> <driver>` moves it by hand.
KMS's alone: under Xorg or weston the GPU may be the server's, and those
rounds run on the driver the machine booted (DESIGN *Another kernel driver,
with the window open*).

**The portal types into the desktop, not into a window**, and the harness
asks before every key. A key goes to whatever the compositor holds focused,
and a window can lose the focus half a second after opening, with a round's
next keystrokes going to another program. So `env.c` checks first (`guard()`)
-- the X server's input focus *and* the manager's `_NET_ACTIVE_WINDOW` on X11,
the library's own `active` on Wayland and on an agent's machine -- asks for the
focus where the window has not got it, and a key that cannot be shown to be
going to the window under test is not sent: the round says so instead of typing
into somebody's chat. A bare machine has no desktop to type into and is not
asked. The rounds also overwrite the real clipboard.

**The harness waits on evidence, not on a clock, and only asks for the
focus.** `x11q_focus()` sends `_NET_ACTIVE_WINDOW` and nothing beside it. A
`SetInputFocus` of the harness's own is the alternative, and it is wrong: under
a Wayland compositor it moves the X server's answer without moving where the
compositor sends a key, so the server says "focused" about a window that is
sent nothing. Both accounts have to agree before a key goes. What a key did is
then read from the library's echo, over the port (`env_mark()`, `env_since()`);
a transition is waited for in what the library reports of it -- fullscreen on
the echoed `window` event (`transition()`) -- and a minimize on the manager's
`_NET_WM_STATE_HIDDEN`, because a titlebar can echo no press. `env_quiet()`
waits for the echo to have said nothing more, `env_rect_still()` for the server
to stop moving a rectangle, and `patience()` stretches a wait for a checker
tree. What is left on a clock is `PAUSE` and the short naps between two steps
of a gesture, for the places with nothing to wait on.

**Any program built on the library can be driven.** The port (`FNL_MCP=1`) and
the echo (`src/core/echo.c`, `FNL_ECHO_EVENTS=1`) are the library's and not the
testbed's: the echo runs inside `fnl_poll_event()` on the event being returned,
so it is exactly a caller's view, with not a line in the program. `round
<program>` drives another than the testbed. A library built with
`-DFNL_DEV_TOOLS=OFF` has no port and reads neither variable.

Driving the native Wayland window needs three pieces, none of which needs root:

* **Input** -- the `org.freedesktop.portal.RemoteDesktop` portal. One consent
  dialog, and `persist_mode: 2` returns a restore token that skips it
  afterwards. mutter injects the events into its own stack, so what is under
  test is the whole path: libinput vocabulary → mutter →
  `wl_pointer`/`wl_keyboard` → `src/backend/wayland`. There is no second way
  in on this desktop: `wtype` wants a virtual-keyboard protocol mutter does not
  implement, and `ydotool` wants `/dev/uinput`, which is `root:root 0600` -- so
  the portal is what "none of which needs root" costs.
* **Aiming** -- the portal offers only *relative* motion, and absolute would
  need a ScreenCast stream and a PipeWire consumer. The port's `state` has the
  pointer in window points, and the harness steers by that: nudge, read back
  where the library says the pointer is, correct. A Wayland client is never
  told where its window is, so neither is anything outside it -- and this
  sidesteps the question entirely, along with the scale factor and the grab
  ring, because all three cancel out of a difference between two points in the
  same space.
* **Seeing** -- the Screenshot portal, for what the *compositor* made of the
  frame, beside the Mesa layer's view of what the client *produced*. The two can
  disagree; only one of them can tell you so.

Artifacts land in `build/drive/`, which `rm -rf build` clears. Each
environment's program log there is `<environment>-<variant>.log`, written again
by its next round, by a sweep's cell, and by another machine's round of the
same environment: copy one that matters. **The restore token does not live
there**:

```sh
R=build/linux/linux-x86_64-v2/release
$R/portal --consent  # once per machine
$R/portal --status   # held, and where
$R/portal --forget   # both tokens gone; the next asks again
```

It goes in `$XDG_STATE_HOME/fenestal/portal-token.json`, defaulting to
`~/.local/state/fenestal/`, because it is a credential this desktop handed the
user rather than an artifact of a build -- and `rm -rf build` is this project's
only clean. Under `build/` every clean would cost a consent dialog, and not an
idempotent one: losing the token does not revoke the grant, it *orphans* it,
and each one stays in the portal's own permission store
(`~/.local/share/flatpak/db/remote-desktop`).

**The Screenshot portal is a second permission, and the client cannot carry
it.** The API has no restore token and no persist mode, so unlike the input
grant there is nothing for the harness to save: whether a picture costs a dialog
is entirely the desktop's stored permission, which only the desktop can create.
On this one it is already stored -- `~/.local/share/flatpak/db/screenshot`, a
blanket grant for non-sandboxed callers -- and a request is usually answered
from it.

*Usually*, and not more than that: the same command, on the same machine with
the same grant in the store, has put up dialogs, and neither the store nor the
API accounts for it. What a dialog nobody answers costs is not the picture. It
is modal, so it takes the keyboard from whatever else is running, and it maps
mutter's guard window, which stops pointer input reaching *any* X client -- so
rounds that have nothing to do with the capture fail end to end, every failure
reading as a finding about window management. So captures are opt-in, and the
reason is that "usually" rather than a figure.

**Taking the input consent deliberately is the other half**, and it is not
tidiness. The dialog is modal and takes the keyboard, so a round that meets one
has already lost the focus checks it is about to make -- whether or not
somebody eventually clicks Allow. So `portal --serve` asks for a session with
no prompt: with no grant each of this desktop's environments is skipped, saying
how to get one. A round that could not run has not found a bug, and reporting
it as one is how a suite stops being read.

**`No such interface “org.freedesktop.portal.RemoteDesktop”` out of
`portal` is a stale portal frontend, not a missing portal.**
`xdg-desktop-portal` chooses its backend once, at its own startup, from
`$XDG_CURRENT_DESKTOP`, and can outlive the session that started it; one still
carrying another desktop's value loads a backend that implements no
RemoteDesktop and never exports the interface. The tell is *partial*
availability: `gdbus introspect --session --dest org.freedesktop.portal.Desktop
--object-path /org/freedesktop/portal/desktop` lists `Screenshot`, which has a
gtk implementation, and neither `RemoteDesktop` nor `ScreenCast`.
`systemctl --user restart xdg-desktop-portal.service` fixes it, because the
systemd user manager's environment is the current session's. It also drops
every portal session on the desktop -- an in-flight file dialog or screen share
goes with it -- and it is worth typing before concluding anything about the
backend.

## Capturing a frame

A pixel value is read off a real frame. Mesa's screenshot layer takes the image
out of the swapchain, which is also the *right* place to look -- it is the
buffer the client actually produced, with no compositor between:

```sh
VK_LOADER_LAYERS_ENABLE=VK_LAYER_MESA_screenshot \
VK_LAYER_MESA_SCREENSHOT_CONFIG="frames=150,output_dir=/tmp/shots" \
    FNL_BACKEND=wayland FNL_RENDERER=vulkan \
        ./build/linux/linux-x86_64-v2/release/fenestal-testbed
```

Three things to know before reading numbers off the result.

It **does not compose with the validation layer** -- enable both and no file is
written.

It **crashes the process on any swapchain rebuild**. Resize, maximize or press
`F11` with the layer loaded and the program takes a SIGSEGV inside the layer,
which keeps per-swapchain state and does not survive the old one being retired.
It is the layer's bug; the same sequence without it round-trips indefinitely. So
a capture run and a resize run are two different runs, which is why the Wayland
round takes its pictures through the Screenshot portal instead.

The **PNG holds linear light, not sRGB**. On an `_SRGB` surface the swapchain
bytes are encoded, and the layer writes those values decoded. The titlebar,
authored as sRGB 41, reads 6. Compare against the authored value linearised.

And capture with **motion off**: `scene_time == 0` is the one instant
reproducible across runs and machines.
