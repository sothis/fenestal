# Draft: a report to pelf

A draft for pelf's issue tracker (`https://github.com/xplshn/pelf`), not
yet sent. Everything in it is from DESIGN.md *FreeBSD AppBundles*, where
the runs are; the changes are `PELF_FIXES` in `tools/linuxpack.c`, which
this tree applies when it builds the runtime. What is missing before it can
go is marked **owed**, at the end.

## Summary

The noEmbed AppBundle runtime of release 196 (commit `d3cb5c7`), built for
FreeBSD with `GOOS=freebsd GOARCH=amd64 CGO_ENABLED=0 go build -tags
noEmbed ./appbundle-runtime`, does not start a bundle on FreeBSD 15.1 with
ZFS, and once that is worked around, cannot mount the image or leave it
unmounted after the program ends. Three small changes make it run there,
mounted through FUSE and extracted alike; a fourth makes a missing tool's
message say what to install. And its pool under `/tmp` is one name for
every user, taken as it is found and searched for the tools of a fresh
machine, so on a shared machine another user's program runs; the fifth
change makes it a directory of the run's own.

## Where

FreeBSD 15.1-RELEASE-p7, amd64, root on ZFS (`/tmp` is `zroot/tmp`,
`xattr=sa`); `fusefs-squashfuse` 0.5.2 and `squashfs-tools` 4.6.1 from
pkg; `fusefs` loaded and `vfs.usermount=1` for the mounted runs. The
bundles are squashfs (zstd) after the runtime, with `.pbundle_runtime_info`
as pelf writes it.

## What happens

1. **No bundle starts.** Every run stops with:

   ```
   AppBundle Runtime Error: Failed to read placeholders and markers:
   failed to set xattr: xattr.FSet <bundle> user.RuntimeConfig: invalid argument
   ```

   `readPlaceholdersAndMarkers()` caches the parsed section in an extended
   attribute named `user.RuntimeConfig` and returns the write's error.
   `pkg/xattr` on a BSD sets the whole name in `EXTATTR_NAMESPACE_USER`,
   and ZFS on FreeBSD refuses a name of that shape: `setextattr user
   user.x v file` fails with `EINVAL`, `setextattr user x v file`
   succeeds. A read-only filesystem would refuse any name. Since it is a
   cache, ignoring the error lets the run go on and costs only the cache.

2. **The image is never mounted.** squashfuse is run with `-o ro,nodev`,
   and FreeBSD's `mount_fusefs` refuses `nodev`:

   ```
   mount_fusefs: -o dev: option not supported
   fuse: failed to mount file system: No error: 0
   ```

   The runtime then extracts, so the program runs, but every start is a
   full extraction. FreeBSD keeps device files on devfs alone, so `nodev`
   has nothing to say there; `-o ro` mounts (`squashfuse on ... (fusefs,
   nosuid, read-only, mounted by <user>)`).

3. **The mount outlives the program.** `fuseUnmount()` runs `fusermount3
   -u`, which FreeBSD does not have, so the cleanup's retries all fail and
   the mount and its squashfuse stay after the program has exited.
   `syscall.Unmount(mountDir, 0)` unmounts it: `vfs.usermount=1` lets the
   user who mounted it do so.

4. **The message for a missing tool.** With `squashfuse` or `unsquashfs`
   missing and no `.pbundle_static_tools` section, `checkDeps()` reports
   `failed to extract static tools: static_tools section not found`, which
   does not name what is missing. Both are required even to extract,
   because every command of the filesystem is looked for first.

5. **The pool in `/tmp` is shared.** The runtime's work directory is
   `/tmp/.pelfbundles`, taken as found, owned by whoever started one first,
   and `lookPath()` searches it for `squashfuse` and `unsquashfs` before
   `PATH`. On a machine with other users -- and on a fresh FreeBSD, which
   has neither tool -- that first user can put a program of their choosing
   there and have it run when the next starts a bundle; the directory is
   also not writable by a second user. The pool is made with
   `os.MkdirTemp()`, a directory of the run's own (`/tmp/.pelfbundles-<n>`)
   and removed when empty; its programs are the packaged copies or the
   system's on `PATH`.

## The changes

As this tree makes them to a copy of the source (`PELF_FIXES`):

```diff
--- a/appbundle-runtime/appbundle-runtime.go
+++ b/appbundle-runtime/appbundle-runtime.go
@@ readPlaceholdersAndMarkers
-	if err := xattr.FSet(f.file, "user.RuntimeConfig", []byte(xattrData)); err != nil {
-		return fmt.Errorf("failed to set xattr: %w", err)
-	}
+	_ = xattr.FSet(f.file, "user.RuntimeConfig", []byte(xattrData))
@@ fuseUnmount
 func fuseUnmount(mountDir string) {
+	if runtime.GOOS != "linux" {
+		_ = syscall.Unmount(mountDir, 0)
+		return
+	}
--- a/appbundle-runtime/noEmbed.go
+++ b/appbundle-runtime/noEmbed.go
@@ imports
 	"path/filepath"
+	"runtime"
 	"strings"
@@ squashfs MountCmd
-				"-o", "ro,nodev",
+				"-o", T(runtime.GOOS == "linux", "ro,nodev", "ro"),
 				"-o", "uid=0,gid=0",
@@ checkDeps
 	if missingCmd {
+		if ef, err := elf.NewFile(fh.file); err == nil && ef.Section(".pbundle_static_tools") == nil {
+			return nil, fmt.Errorf("this AppBundle needs %s on PATH%s", strings.Join(fs.Commands, " and "), T(runtime.GOOS == "freebsd", " (pkg install fusefs-squashfuse squashfs-tools)", ""))
+		}
@@ appbundle-runtime.go, cfg
-	cfg := &RuntimeConfig{
-		exeName:              "",
-		poolDir:              filepath.Join(os.TempDir(), ".pelfbundles"),
+	pool, err := os.MkdirTemp("", ".pelfbundles-")
+	if err != nil {
+		return nil, nil, fmt.Errorf("failed to create the pool: %w", err)
+	}
+	cfg := &RuntimeConfig{
+		exeName:              "",
+		poolDir:              pool,
```
And the runtime's cleanup removes the directory where it is empty.

The dwarfs mount passes `ro,nodev` too and would want the same; it was
not tried.

## Owed

- The account that files it.
- A FreeBSD build in pelf's own `cbuild.sh` would have shown the first
  of these at once; whether upstream wants FreeBSD runtimes published is
  theirs to say, and the report should ask rather than assume.
