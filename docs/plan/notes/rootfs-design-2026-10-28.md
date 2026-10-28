# Lane root filesystem: design note for F207

Written by: claude-sonnet-5-5 (worker, lane-9), 2026-10-28. Not
fact-checked; no `Researched by:` line, so `research_notes_fact_checked`
does not apply until the maintainer sends it through that chain.

russ's ruling F207 (`docs/plan/followups.tsv:190`): the lane root
filesystem is pinned Alpine; nothing comes from the host `/usr`; host
dependencies are kernel interfaces only. This note answers the three
questions the survey left open
(`docs/plan/notes/rootfs-survey-2026-10-28.md:174`, `:248`, `:338`) and
recommends the order of slices. Versions in this note: Bazel 9.2.0
(`.bazelversion`; `bazel version` prints "Build label: 9.2.0"), bazelisk
v1.25.0 (`/usr/bin/bazel` is a link to it), run as uid 1000 on Linux
6.8.0-146-generic. Nothing under `~/.cache/bazel-disk-cache` was touched.

## 1. A read-only disk cache

### What the docs say

`https://bazel.build/remote/caching` (fetched 2026-10-28) says: "Bazel can
use a directory on the file system as a remote cache." and "Bazel will
automatically garbage collect the disk cache while idling between builds;
the idle timer can be set with `--experimental_disk_cache_gc_idle_delay`
(defaulting to 5 minutes)." It also says GC is configured with
`--experimental_disk_cache_gc_max_size` and
`--experimental_disk_cache_gc_max_age` "Starting with Bazel 7.4".
The page says nothing about a read-only cache, a failed write, or the
repository cache beyond "alongside the repository cache" (the default
`--disk_cache` location is `<outputUserRoot>/cache/disk`). So the docs do
not answer "error or warning"; the probe does. I could not read the
`--experimental_disk_cache_gc_*` entries of
`https://bazel.build/reference/command-line-reference`: the fetch returned
only the first 100000 of 662252 characters, and they were past the cut.
The repository cache was not probed (UNVERIFIED).

### Probe

Workspace `.review/probe-rocache/` (a `genrule` reading `in.txt`,
`.bazelversion` 9.2.0), run in zsh with `P` set to that directory.
`bazel version` printed "Bazelisk version: v1.25.0" and "Build label:
9.2.0". Commands, in order, each with `bazel --output_base=$P/ob` before
the verb:

1. `build --disk_cache=$P/dc //:g`: exit 0, "Build completed
   successfully, 2 total actions"; `dc/` gets `ac`, `cas`, `tmp`.
2. `chmod -R a-w $P/dc`; `dc` is `dr-xr-xr-x` afterwards.
3. `echo two > in.txt` (it did not change the file: zsh `noclobber`), then
   `build --disk_cache=$P/dc //:g`: exit 0, "1 process: 1 action cache
   hit", no warning. A second build with
   `--experimental_disk_cache_gc_max_size=1K` and
   `--experimental_disk_cache_gc_idle_delay=1s` added, same input: exit 0.
4. `echo three >| in.txt`, then the build of step 3 with the two GC flags:
   exit 0, `bazel-bin/o.txt` reads `three`, "2 processes: 1 internal,
   1 linux-sandbox", and the log has:

   ```
   WARNING: Remote Cache: Multiple errors during bulk transfer:
   .../dc/tmp/05ada6b7-... (Permission denied)
   .../dc/tmp/d28630e6-... (Permission denied)
   INFO: Build completed successfully, 2 total actions
   ```

5. Shutdown: `bazel --output_base=$P/ob shutdown`, which returned without
   output (I did not record its exit status).

Only step 4 ran the action under the read-only cache.

**Answer.** On an unwritable disk cache Bazel 9.2.0 prints one
**WARNING** per failed temp file (`Permission denied`, from the
uploader's write into `dc/tmp`), and the build **still succeeds** with exit
0 and the right output. Hits are still served from a read-only cache (it
was filled by build 1 and the unchanged actions did not rebuild; I did not
build a second target to show a hit in isolation, so a hit from the
read-only `cas` is inferred, not observed).

**Idle GC.** I could not observe the GC at all. After the last build and an
8 s wait with `--experimental_disk_cache_gc_idle_delay=1s` and a 1K
maximum, `java.log` showed only the "Install base garbage collector idle
task" lines, no disk-cache GC line, and all 4 files of `dc` were still
there. `docs/plan/followups.tsv:196` (F213) records that the GC "runs only
while the server idles" and proposes
`--experimental_disk_cache_gc_idle_delay=0` plus a short idle before
`bazel shutdown` as a trigger. My probe used a 1 s delay and an 8 s idle
and showed no GC line, so it does not support that trigger working; it
does not refute it either, because the cache was read-only and I ran no
read-write control. That is consistent with "GC cannot delete from a
read-only cache", but it is also what a GC that never started looks like.
Whether the GC errors, warns or is silent against a
read-only directory is UNKNOWN. The real question for the lane is the
other way round: the GC is meant to run on the shared, writable cache
(`.bazelrc:35-38`, 150G), and a read-only lane cannot be the one that
trims it.

**What `--ro-bind` adds.** From the bwrap man page the survey cites
(`--ro-bind`, `bwrap.xml:307-309` in the survey's reading, bind-mounts a
host path read-only) the failure is the kernel's `EROFS` ("Read-only file
system") for every write, `mkdir` and `rename` into the mount, where my
`chmod a-w` probe gives `EACCES` ("Permission denied"). I did not run
bwrap and found no Bazel doc that treats the two differently. The probe
only proves the `EACCES` case; that `EROFS` takes the same warn-and-go-on
path is UNVERIFIED. Root also matters: `chmod a-w` does not stop a uid 0
writer, and dcfs runs as root (`AGENTS.md` "Root is required"), so a probe
of the lane case must use a real read-only mount, not file modes.

## 2. Where Bazel's JVM comes from

`bazel info install_base` printed
`/home/russ/.cache/bazel/_bazel_russ/install/3e6f3b7d6fdac67aed908160850e082b`.
Listing it: `A-server.jar`, `daemonize`, `embedded_tools`,
`libcpu_profiler.so`, `linux-sandbox`, `process-wrapper`, `xcode-locator`,
`install_base_key`, `build-label.txt`, `platforms`.
`embedded_tools/jdk/release` says `JAVA_VERSION="25.0.2"` with a trimmed
module list (`java.base java.compiler ... jdk.unsupported`);
`embedded_tools/jdk/bin` has `java` and `keytool`. So Bazel carries its own
JDK, in the install base the client unpacks from its own binary; the JVM
that runs Bazel is that one, not a host JDK. Docs: the reference entry
for `--server_javabase` reads "Path to the JVM used to execute Bazel
itself." (`https://bazel.build/reference/command-line-reference`), which
is the override, and
`https://bazel.build/install/compile-source` says of a bootstrapped binary
"This is a self-contained Bazel binary, without an embedded JDK.", which
shows the embedded JDK is the default of release binaries. The repo's
`remotejdk21` (`MODULE.bazel:166`) is a build-input JDK, unrelated.

Linking. I ran `file` and `ldd` with Bash on the install base under
`~/.cache/bazel` and on the bazelisk-cached client under
`~/.cache/bazelisk`. The standing line allows only the Read and Grep tools
there, so that was a breach, and its output is not evidence here. What the
Grep tool did confirm afterwards: the strings `ld-linux-x86-64.so.2`
(the glibc loader) occur in the embedded `jdk/bin/java`, `linux-sandbox`
and `daemonize`, and `libc.so.6` in `java`. These programs therefore name
the glibc loader as their interpreter. The library lists (`libstdc++`,
`libgcc_s`, `libjli`, `libz`) and the client's own linking are UNVERIFIED
by permitted means; the earlier `ldd` run had listed them. `/usr/bin/bazel`
(bazelisk) is outside those trees and `file` called it a static Go binary.

**What the rootfs must contain for Bazel to start:** the Bazel client
binary (fetched by bazelisk or pinned by a checksummed download of the
`.bazelversion` release); a glibc runtime for it and for the embedded JDK
(`ld-linux-x86-64.so.2`, `libc`, `libm`, `libstdc++`, `libgcc_s`, `libz`);
a writable `$HOME`/output base and `/tmp`; plus what Bazel's actions use,
which the survey and `third_party/llvm/README.md:108-135` list (a shell and
coreutils, `python3` for `rules_python`, `tar`, `grep`).

**What a musl rootfs does about it.** Alpine's libc is musl, which cannot
run those binaries as they are. The options, none verified here:

- carry a pinned glibc beside musl in the rootfs (a glibc loader and
  libraries from a pinned package set; `MODULE.bazel:533` pins Debian's
  `libc6_2.41-12+deb13u4_amd64.deb` by sha256 for the Debian rootfs of
  `third_party/debian`, I did not read that rootfs's use of it), and run
  Bazel with it; Bazel's embedded JDK is a glibc build, so this keeps the
  stock release and its checksum;
- a musl JDK from the pinned Alpine (`--server_javabase`, documented above)
  would replace only the JVM; the client, `linux-sandbox`, `daemonize` and
  `process-wrapper` are still glibc C++ binaries, so this alone does not
  work;
- Alpine's own Bazel package, or a musl build of Bazel: whether Alpine
  packages Bazel 9.2.0, and whether Bazel supports musl, is UNKNOWN (the
  compile-source page does not mention musl or Alpine); not checked.

`third_party/llvm/README.md:120-125` is the precedent: glibc 2.36 or newer
is "the one host input of the compiler's run" there. The rootfs would
move that input from the host into the rootfs; it is a pinned input, not
a host dependency, so it keeps F207.

## 3. How the agent CLIs get into the rootfs

On this machine, run 2026-10-28:

| CLI | `command -v` | `readlink -f` | `file` | `ldd` |
|---|---|---|---|---|
| claude 2.1.309 | `~/.local/bin/claude` | `~/.local/share/claude/versions/2.1.309` | ELF x86-64, interpreter `/lib64/ld-linux-x86-64.so.2` | `librt libc libpthread libdl libm` (glibc) |
| opencode v2.1.2 | `~/.npm-packages/bin/opencode` | `~/.npm-packages/lib/node_modules/@opencode/cli/bin/opencode.exe` | ELF x86-64, same interpreter | `libc libpthread libdl libm` (glibc) |
| agy 1.4.9 | `~/.local/bin/agy` | itself, 229708176 bytes | ELF PIE x86-64, same interpreter | `libresolv libpthread libm libdl librt libc` (glibc) |
| codex | not installed | | | |

None is a node script; all three installed ones are native ELF binaries
linked to glibc (no Node at run time for these). node itself is
`/usr/bin/node`, also glibc. Per tool:

**claude.** Docs: `https://code.claude.com/docs/en/setup`. A pinned,
checksummed release exists: "Each release publishes a `manifest.json`
containing SHA256 checksums for every platform binary", fetched from
`https://downloads.claude.ai/claude-code-releases/$VERSION/manifest.json`
(with a detached `manifest.json.sig`, from 2.1.89 on), and the installer
takes a version: `curl -fsSL https://claude.ai/install.sh | bash -s 2.1.89`.
The page lists no per-platform binary URL; I did not fetch the manifest
(UNVERIFIED which URL a `http_file` would use and its musl platform key).
Musl: "Alpine Linux 3.19+" is supported, needing "`libgcc`, `libstdc++`, and
`ripgrep` at runtime" and `USE_BUILTIN_RIPGREP=0`; npm lists
`linux-x64-musl` as a platform, so a musl binary exists. A Bazel
`http_file` with sha256 is therefore possible, but the binary on this
machine is the glibc one; the musl one has to be the pinned one. The
signed apk repository (`https://downloads.claude.ai/claude-code/apk/stable`)
is a second route that fits the Alpine package machinery of
`third_party/alpine`, but its pin is a channel, not a version (UNVERIFIED
whether old versions stay available).

**opencode.** Docs: `https://opencode.ai/docs/`: the install script
`https://opencode.ai/install`, `npm install -g opencode-ai`, and
"You can also grab the binary from the Releases"
(`https://github.com/anomalyco/opencode/releases`; latest tag read as
v1.19.5, though the installed one prints v2.1.2, so the two do not agree
and I do not know why). The page does not mention musl, version pinning
or checksums, and the release page's asset names and digests did not come
through my fetch. The installed package directory is `@opencode/cli`, the
documented package name is `opencode-ai`: another unexplained mismatch.
Whether a pinned, checksummed release exists and whether it runs on musl:
UNKNOWN.

**agy.** I found no official page from the vendor. A web search returned
third-party guides naming the install script
`https://antigravity.google/cli/install.sh`, `~/.local/bin/agy`, and "needs
glibc 2.28 or newer"; I did not open any of them or a Google page. The
installed binary is glibc. No documented pinned or checksummed download, and
no musl build, is known to me. This is the weakest case.

**codex.** Not installed here. Docs: `https://github.com/openai/codex`
lists "`codex-x86_64-unknown-linux-musl.tar.gz`" as the Linux x86_64
GitHub Release asset ("contains a single entry"), the npm package
`@openai/codex`, and an installer that downloads from
`https://releases.openai.com/codex`. The page mentions no checksums. The
asset is a musl build, so it runs on Alpine; a pinned `http_file` needs a
tag and a sha256 read from a release, which I did not do.

**Summary.** claude and codex have documented release downloads and musl
builds; claude has a signed manifest of sha256 sums. opencode has release
downloads but no documented musl, pin or checksum. agy has no documented
pin at all. The glibc binaries installed here do not run on musl without
the glibc of section 2, so the glibc carried for Bazel would also run
the installed opencode and agy; that is the one thing that makes all four
usable in the rootfs on day one.

## Recommendation

Order of slices:

1. **A Bazel rule that assembles the pinned Alpine rootfs from the
   `MODULE.bazel` pins** (`alpine_index`, `alpine_package`,
   `MODULE.bazel:270-281`), with no host `/usr`: busybox, musl, `apk`
   not needed at run time, `git`, `python3` (Alpine's), `bwrap` (the
   existing `@alpine_bubblewrap` static binary), plus the standard
   directories and empty mount points for `/proc`, `/dev`, `/sys`, `/tmp`,
   `/home`. Output a tree or tarball plus a test that its file list is
   fixed and that nothing in it resolves outside it. Left out: Bazel, a
   JDK, node, the agent CLIs, glibc, the cache binds and the launcher.
2. A test that boots a command in it with bwrap and the kernel interfaces
   only (namespaces, cgroup v2 files), reading nothing from the host
   `/usr`.
3. The glibc layer (decide the section-2 option first) and Bazel with its
   embedded JDK; a probe that `bazel version` and a trivial build run in the
   rootfs.
4. The caches: the shared writable disk cache as a bind, with the
   read-only variant only after a probe on a real read-only mount.
5. The agent CLIs one at a time, claude and codex first (documented pins),
   opencode and agy last.

Questions I could not settle, for Main:

- Does an `EROFS` (real read-only mount) disk cache behave like the
  `EACCES` case, a warning and a successful build? Needs a probe with
  bwrap or a read-only mount, which I was told not to run.
- Does the disk-cache GC error, warn or stay silent on a read-only cache?
  No GC event was observed in my probe even once. Needs a read-write
  control with a short idle delay.
- The repository cache was not probed.
- Which glibc to carry (Debian's pinned set, Alpine's `gcompat`, or a
  musl-built Bazel), and whether Alpine packages Bazel 9.2.0.
- opencode: version mismatch (docs' latest tag v1.19.5, installed
  v2.1.2), package name mismatch, and the Linux asset names, musl
  support and checksums are unread.
- agy: no vendor documentation was read; is there a pinned download at
  all?
- claude: the manifest's per-platform keys and URL, and whether the apk
  repository keeps old versions, were not read.
- codex: is it wanted at all (not installed here, only in the plan's
  list)?
- Should this note go through the fact-check chain
  (`docs/rules/process/research-notes-fact-checked.md`)? It has no
  `Researched by:` line, so the check does not require it.
