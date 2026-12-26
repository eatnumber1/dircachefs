# The pinned C/C++ toolchain

Every C and C++ target, in the target and the exec configuration alike, is
built by clang, linked by lld against a statically linked libc++ (with
libc++abi, libunwind and compiler-rt's builtins), all from LLVM's own
release tarball, against a glibc sysroot of pinned Debian packages.
`toolchain.bzl` configures it with `toolchains_llvm`; `.bazelrc` sets
`BAZEL_DO_NOT_DETECT_CPP_TOOLCHAIN=1`, so the build never falls back to a host
compiler. `//tools:toolchain_test` checks the compiler and its version and
`//tools:toolchain_hermetic_test` that nothing it finds outside the
workspace is the host's (below).

## What `@dcfs_llvm` is

One repository (`llvm.bzl`, step 7.1b), handed to `toolchains_llvm` by
`toolchain.bzl` as its toolchain root and `sysroot`:

- LLVM's release (clang, lld, libc++, compiler-rt, llvm-ar and the other
  tools), laid out as `toolchains_llvm`'s `BUILD.llvm_repo` expects.
  `extract.py` leaves out what no build step uses (the static libraries of
  LLVM, clang, MLIR and flang, lldb, and the tools of flang and MLIR) and
  every link whose target it left out: 1.9 of the archive's 11.6 GB are
  written. `extract_test` checks the skip list against what `toolchains_llvm`
  refers to (its tool list, the fixed sources of its BUILD template) and that
  no written link dangles.
- `sysroot/`: the target's glibc headers, static libraries and `crt*.o`, and
  the Linux UAPI headers, merged from pinned Debian packages. Debian's absolute
  symlinks are written as relative ones, so the tree is movable. dcfs's
  binaries are statically linked against this glibc: the host's glibc does not
  matter to them.
- `bin/clang.cfg` (and `clang++.cfg`, `clang-cpp.cfg`): the default
  `--sysroot` of every clang the repository provides, and the linker
  (`-fuse-ld=lld`), runtime (`--rtlib=compiler-rt`) and unwinder
  (`--unwindlib=libunwind`) as link-only flags, so a configure script's probe
  (liburing's) sees the same headers and links the same way as the build.
  `clang++.cfg` adds `-stdlib=libc++`. The files are inputs of compile and
  link actions (the `clang_cfg` filegroup, which `llvm.bzl` adds to the
  `clang` filegroup of `toolchains_llvm`'s BUILD template), so sandboxed
  actions read them like a raw `$(CC)` in a genrule does: a compile with `--copt=-v` prints
  `Configuration file: external/+llvm_distribution+dcfs_llvm/bin/clang.cfg`.
  `--unwindlib=libunwind` is in the file only; `toolchain_hermetic_test`
  checks that clang reads this file and no other.
- `lib/`: the shared libraries the release's binaries link besides libc:
  libstdc++, libgcc_s, zlib, libxml2 (which `ld.lld` needs) and what libxml2
  loads (ICU, liblzma). The binaries' RUNPATH is `$ORIGIN/../lib`, so they find
  these before the host's. A RUNPATH covers a library's direct dependencies
  only, so the libraries that load others (libxml2, ICU) get `$ORIGIN` as their
  own RUNPATH, set with Debian trixie's patchelf (`patchelf_debs`, run through
  its own glibc's loader) when the repository is fetched;
  the fetch fails if it finds no library to patch.

## What triggers a refetch

The repository is fetched again when any of these changes: an attribute of
`llvm_distribution` in `MODULE.bazel` (a URL, a sha256, a package), `llvm.bzl`,
`extract.py` (its skip list), the hermetic Python interpreter, the
`patchelf_debs`, or the template `BUILD.llvm_repo.tpl` of
`toolchains_llvm`. The rule watches each of them (`rctx.watch`): a path taken
from a label is not watched by itself, and before it was, editing
`extract.py` ran `bazel fetch` for 1.2 s without refetching, while the same
edit now makes it refetch. A refetch unpacks the archive again:
3.8 CPU minutes, 9.4 minutes of wall time at load 13 on a 4-core machine
(decompressing dominates); writing all of the 12 GB took 12 to 17 minutes at
load 20. `extract.py` has since decoded the archive's blocks on up to 4
threads: 51 s instead of 234 s on a 4-CPU machine, with 0.4 GiB of memory
instead of 45 MiB and no more CPU time (2026-12-26).

A fetch is shared across output bases. The rule returns
`repo_metadata(reproducible = True)`: what it writes depends only on its
attributes and the files it watches (every download is pinned by sha256, and
neither extract.py nor patchelf reads the host), so Bazel's repository
contents cache (`<repository cache>/contents`) keeps the fetched repository
under a key of those inputs, and another output base with the same inputs
links it instead of extracting the release again. Only a change of an input
above, or a Bazel upgrade, makes a lane extract again;
`tools/repo_shape.py` (`repository_rules_reproducible`) keeps every
repository rule of the tree marked.

## Pin

LLVM:

- LLVM 22.1.8: `LLVM-22.1.8-Linux-X64.tar.xz` from
  `https://github.com/llvm/llvm-project/releases/download/llvmorg-22.1.8/`,
  sha256
  `df0e1ecf16caf3489a272a5eea4eec9b0d82878f6477fa309504f918a0006384`
  (1.9 GB; 12 GB unpacked). The sha256 is the one in `toolchains_llvm`
  1.11.1's release table (`toolchain/distributions/github.jsonc`); it was
  not computed here. Obtained 2026-10-06. The upstream commit of the release
  tag is `ca7933e47d3a3451d81e72ac174dcb5aa28b59d1` (`pins.json`'s
  `toolchain_runtime`: the static C++ runtime is in every binary).
- LLVM 22.1.8 and not the newest the module lists (23.1.2): 23.1.2's
  `ld.lld` needs `libicui18n.so.70`, which Ubuntu 24.04 (ICU 74) does not
  have. With the ICU shipped in `lib/` the host's ICU no longer matters, so
  this limit is gone; moving to LLVM 23 means finding the ICU it needs.
- Module: `toolchains_llvm` 1.11.1 from the Bazel Central Registry.

Debian: every package is a `.deb` named by URL and sha256 in `MODULE.bazel`.
The sha256s are the `SHA256` fields of the `Packages.xz` of the suite and
snapshot named below (obtained 2026-10-07; `Packages.xz` is served over TLS by
snapshot.debian.org, and Bazel's downloader checks each `.deb` against its
hash). The snapshots are those of `third_party/debian`:
`debian/20261006T082722Z` for bookworm and trixie (one timestamp for every
package of the sysroot), `debian-security/20261006T081244Z` for the security
update. The sysroot's two glibc packages were moved from bookworm to trixie
in step 7.1c (2026-10-08); their sha256s are the `SHA256` fields of that
snapshot's trixie `Packages.xz` (fetched with curl over TLS into a scratch
directory), and Bazel checks each `.deb` against them.
The glibc packages are 2.41-12+deb13u6 (DSA-6693-1), which trixie's
security archive carries (`debian-security/20261210T131311Z`, `trixie-security`
`Packages.xz`, same method) and the `debian/20261006T082722Z` snapshot does not.

| Package | Suite and snapshot | Why |
|---|---|---|
| `libc6`, `libc6-dev` 2.41-12+deb13u6 | trixie | the sysroot's glibc: headers, `libc.a` and the other static libraries, `crt1.o`, `ld-linux`. `libc6-dev` is not shipped: the shipped `//dcfs:main` links the host's glibc dynamically (F1627), and only the `testonly` static builds take this `libc.a`. Trixie's layout is the one bookworm's had (the extraction and the skip list are unchanged); its glibc has fewer unfixed OSV records than bookworm's (README.md, "Dependency vulnerability scanning") |
| `linux-libc-dev` 6.12.107-1 | trixie | the sysroot's Linux UAPI headers (`linux/openat2.h`, `btrfs.h`, `fs.h`, `statx.h`). dcfs needs 6.8 or later (`STATX_MNT_ID_UNIQUE`); bookworm's are 6.1. UAPI headers do not depend on the libc |
| `libstdc++6`, `libgcc-s1` 12.2.0-14+deb12u1 | bookworm | run clang, lld and the other LLVM tools (`GLIBCXX_3.4.30`) |
| `zlib1g`, `libxml2`, `libicu72` | bookworm | run `ld.lld` (libxml2, and what it loads) and the other tools |
| `liblzma5` 5.4.1-1+deb12u2 | bookworm-security (`debian-security/20261006T081244Z`) | loaded by libxml2; the security update the rootfs of `third_party/debian` has |

`patchelf_debs` are trixie's `patchelf` 0.18.0-1.4 with `libc6`, `libstdc++6`
and `libgcc-s1` (the pins of `trixie_host` in `MODULE.bazel.lock`); they are
unpacked for the fetch and deleted. The tree they leave differs from the one
Alpine's patchelf 0.18.0 made in `bin/clang-22` only (sha256
`6b752aafc570725569d385ded912ea2cf1675384a2b1789e67a7da6fe9d2c8d8` with
Alpine's, `4fc8a94a28e4615e31f927211e814c476b6a91290e6f216f57004fc4010ce0b1`
with Debian's); the other 5794 entries are identical. The difference was
accepted on 2026-12-15 (every C++ action rebuilt once).

## What is still the host's

The host's kernel, Bazel, and what Bazel's own actions use. Verified by
building `//dcfs:main_static //tools/base:testutil //tools/base:fhtest` with
`--disk_cache=`, `--action_env=PATH=/usr/bin:/bin` and `--sandbox_block_path`
on: `/usr/include`, `/usr/local/include`, `/usr/lib/gcc`, `/usr/libexec/gcc`,
the host's `gcc`, `cc`, `c++`, `g++`, `x86_64-linux-gnu-{gcc,g++,ld}`, `ld`,
`ld.bfd`, `ld.gold`, every file of the host's `libc6-dev` under
`/usr/lib/x86_64-linux-gnu` (`libc.a`, `crt1.o`, ...), and the host's
`libstdc++`, `libgcc_s`, `libxml2`, `libicu*`, `liblzma` and `libz` shared
objects. On a remote executor the same holds because the shared libraries of
`lib/` are inputs of the toolchain's actions (the `runtime_libs` filegroup,
which `llvm.bzl` gives the compile and link actions through `clang_cfg` and
each tool's own filegroup; the tools linked into `toolchains_llvm`'s `bin/`
also get a second RUNPATH entry, relative to the execroot, because `$ORIGIN`
is the symlink's directory there): `//tools:toolchain_hermetic_test` runs 19
tools (`tools/toolchain_probe.bzl`) on an executor under `LD_DEBUG=libs`,
requires a record of each, and fails on any library that is not glibc's from
the image's library directories or from `@dcfs_llvm`'s `lib/`;
`//tools:toolchain_libs_declared_test` checks that each file set of the
toolchain reaches `runtime_libs`. What remains:

- **glibc's runtime** (`libc.so.6`, `libm.so.6`, `ld-linux-x86-64.so.2`),
  which runs the LLVM binaries (their interpreter, `PT_INTERP`, is the host's
  `/lib64/ld-linux-x86-64.so.2`) and every other program of an action. It
  cannot be carried today: running the binaries through the sysroot's loader
  breaks clang's `/proc/self/exe` lookup of its own directory (the loader's
  path is what it finds). A statically linked or source-built toolchain would
  remove it. The host's glibc must be 2.36 or newer:
  the release needs 2.34, and Debian's libstdc++6 (12.2) needs 2.36. Ubuntu
  24.04 (2.39) qualifies, Ubuntu 22.04 (2.35) does not. It is the one host
  input of the compiler's run; dcfs's own binaries do not link it.
- **bash, `mktemp`, `realpath`, `rm`**: `toolchains_llvm`'s `cc_wrapper.sh`.
  Bazel's genrules and `sh_test`s need a shell and coreutils anyway.
- **The python-build-standalone interpreter** of `rules_python`: Bazel fetches
  it, so it is pinned, but it is a binary that runs on the host's glibc. It
  runs `extract.py`.
- Fetching: `rules_distroless` (the Debian rootfs of `third_party/debian`)
  runs the host's `tar` and `grep` in its repository rules; `@dcfs_llvm`
  itself uses neither (Bazel and `extract.py` unpack the archives).

The liburing patch in `third_party/` exists because of this toolchain; see
its README.

## From another module

`toolchains_llvm`'s own `llvm` extension stops in every module but the root
one, so `toolchain.bzl` has an extension that calls the repository rule under
it. A module that depends on this one registers the toolchain in its own
`MODULE.bazel`:

```starlark
llvm = use_extension("@dircachefs//third_party/llvm:toolchain.bzl", "toolchain")
use_repo(llvm, "llvm_toolchain")
register_toolchains("@llvm_toolchain//:all")
```

Without those lines Bazel may pick the machine's compiler: it takes the
toolchains of the root module first and then those of its dependencies in
order, and `rules_cc` registers what it detects on the machine.

Only the root module's overrides apply, so nothing here may need a patch of
`toolchains_llvm`. It had one: `extra_compiler_files` made each .cfg file and
library an umbrella of the toolchain's module map, and clang warned about each
in every compile. The files now come through the `clang` filegroup, which the
map does not list. `//tools/warnings:umbrella_fixture` fails to compile if the
map lists a file again.

## Updating the pins

LLVM: change `url`, `sha256` and `strip_prefix` of `llvm_distribution` in
`MODULE.bazel`, `llvm_version` in `toolchain.bzl` and
`llvm_major_version`, and the `llvm-raw` source archive (below: its URL,
sha256 and `strip_prefix`; `source_overlay_test` fails unless its tag is the
toolchain's); the version must be one `toolchains_llvm` lists for
Linux x86_64 (take the sha256 from its `github.jsonc`). Run `ldd` on the
unpacked `bin/ld.lld` to see what else it needs. After a new LLVM or a new
`toolchains_llvm`, check the skip list: `bazel test
//third_party/llvm:extract_test` compares it with the new template (add to
`KNOWN_NEEDED` what the new `toolchains_llvm` refers to), then build
everything: a file the list leaves out shows up as a missing input or a
dangling link. Change the version in
`tools/toolchain_test.cc` and `tools/toolchain_fixtures/llvm_22.txt`, and
`toolchain_runtime` in `tools/sbom/pins.json` (version, tag and the commit
`git ls-remote` gives for the peeled tag). Then run the hermeticity build
above, `--config=asan //dcfs/...` and `bazel build --config=ubsan //...`.

Debian: pick a snapshot timestamp (a real run; the listing is
`https://snapshot.debian.org/archive/debian/?year=2026&month=10`), then for
each package look up its `Filename` and `SHA256` in
`.../dists/<suite>/main/binary-amd64/Packages.xz` of that snapshot (the
`debian-security` archive has its own timestamps) and put the URL and sha256
in `MODULE.bazel`. Keep `libc6` and `libc6-dev` at one version, and use one snapshot timestamp
for the sysroot's packages. Then update the shipped glibc's expectation in
`tools/sbom/sbom_test.cc`, list the OSV records of the new version
(`api.osv.dev`, ecosystem `Debian:13`, package `glibc`) and update the
ignores in `osv-scanner.toml`. Keep
`libstdc++6`, `libgcc-s1` and the other runtime libraries at versions whose
glibc requirement the build hosts meet (`objdump -T lib/*.so* | grep -o
'GLIBC_[0-9.]*' | sort -uV | tail -1` in the unpacked repository). A new
`libicu` soname changes the file names in `lib/`; nothing else names them.
Then add a row for every new binary package to `tools/sbom/debian_sources.tsv`
(its source package and versions, from the same `Packages.xz`; a fifth column
names a release other than bookworm), or `//tools/sbom:sbom_test` fails.
Changing any pin refetches the whole repository (see "What triggers a
refetch").

## The source overlay

`MODULE.bazel` also pins llvm-project's source and the Bazel overlay that
ships in it (`utils/bazel`), to build clang's libraries against our libc++
(the one-copy effort, `docs/plan/notes/llvm-from-source-2026-10-24.md`).
Nothing in the tools is built from it yet: the only target is
`//third_party/llvm:support`, LLVM's Support library, which
`//third_party/llvm:support_test` links into a guest test and runs.

- `llvm-raw`: `llvm-project-22.1.8.src.tar.xz` from
  `https://github.com/llvm/llvm-project/releases/download/llvmorg-22.1.8/`,
  sha256
  `922f1817a0df7b1489272d18134ee0087a8b068828f87ac63b9861b1a9965888`
  (160 MB; the unpacked tree is 2.4 GB according to the survey). The sha256
  is the one the survey computed on its download (2026-10-24); Bazel checked
  this step's fetch (2026-11-02) against it. The release's `.sig` was not
  verified. It is an asset of the same tag as `LLVM-22.1.8-Linux-X64.tar.xz`,
  so `pins.json` keeps its one `llvm-project` pin
  (`toolchain_runtime`, tag and commit) and lists `llvm-raw` under
  `repository` with the same purl; `source_overlay_test` checks that the
  source URL, `strip_prefix`, `dcfs_llvm`'s URL, `llvm_version` and
  `pins.json` name one version.
- `llvm-project`: the overlay, made by `llvm_configure` from
  `@llvm-raw//utils/bazel:configure.bzl` with `targets = ["X86"]` (the
  attribute defaults to all 20 backends, `configure.bzl` `DEFAULT_TARGETS`).
  The overlay's own `MODULE.bazel` cannot be a dependency (it creates
  `llvm-raw` only as the root module, `extensions.bzl`), so this follows its
  README, "Usage in Downstream Projects": import LLVM, then call the
  configuration rule. Read at `llvmorg-22.1.8`: `utils/bazel/README.md`,
  `configure.bzl`, `extensions.bzl`, `MODULE.bazel`, `.bazelrc`,
  `llvm-project-overlay/llvm/BUILD.bazel` and `third-party/BUILD.bazel`.
  The overlay is used unchanged: no patch (russ, 2026-10-24: "In general I'd
  prefer leaving our third-party dependencies unmodified."), and flags are
  not patches.
- The overlay's `select()`s name `@llvm_zlib//:zlib-ng`, `@llvm_zstd//:zstd`
  and `@pfm//:pfm_external` / `:pfm_system`, and Bazel resolves the labels of
  every branch when it loads the package. Each is an empty `cc_library` in a
  stub repository that `MODULE.bazel` makes with `empty_libraries.bzl`, never
  a second zlib, zstd or libpfm
  (`docs/rules/style/one-copy-of-each-library.md`);
  `tools/repo_shape_libraries.txt` lists each as supplying no library, and
  `source_overlay_test` reads the BUILD file of each stub and fails if one
  is not empty.
- `overlay.bzl`'s `llvm_library` carries the switches that make the overlay
  take the empty branches (`llvm_enable_zlib=false`, `llvm_enable_zstd=false`,
  `pfm=disable`) in an outgoing transition. Flags in `.bazelrc` would do the
  same, but any flag that names `@llvm-project` makes every Bazel command
  load that repository first, so a command that has nothing to do with LLVM
  would fetch the source and run `llvm_configure` in an output base that has
  not (below, the timings). Depend on `//third_party/llvm:support`, not on
  `@llvm-project//llvm:Support`, which would try to link the defaults. The
  guest test checks `llvm::compression::zlib::isAvailable()` and
  `zstd::isAvailable()` are false. Not yet checked: that the settings reach a
  tool built in the exec configuration (tablegen), which Support does not
  need; 25.160c has to.
- `LLVM_VERSION_STRING` of the overlay's `llvm-config.h` is `22.1.8None`, not
  `22.1.8`: `configure.bzl` does not parse the empty `LLVM_VERSION_SUFFIX` of
  `cmake/Modules/LLVMVersion.cmake` and joins `None`. The guest test compares
  `LLVM_VERSION_MAJOR`, `_MINOR` and `_PATCH`.
- Everything is compiled by `@dcfs_llvm`'s clang against its libc++, like any
  target. `--per_file_copt` excludes `external/`, so `-Werror` does not reach
  LLVM's sources.

Measured 2026-11-02 on this host (8 cores, other lanes running; load average
7 to 15), lane limits `--jobs=4 --local_resources=cpu=4`, Bazel 9.2.0.
`//third_party/llvm:support` is 211 actions, 187 of them `CppCompile`
(`bazel aquery 'deps(//third_party/llvm:support)'`). CPU is the growth of
`cutime + cstime` of the Bazel server in `/proc/<pid>/stat`; the times are
Bazel's own, from `--profile` (wall clock of the command, without the wait
that `tools/agents/bazel_gate.py` then made for a free slot, which is not
Bazel's time and has since been deleted):

| What | Wall | CPU |
|---|---:|---:|
| fetch `@llvm-raw` and `@llvm-project` (`bazel fetch --repo=`), source not yet on disk | 120 s | 100 s, in the server |
| `llvm_configure` alone (`bazel fetch --force --repo=@llvm-project`) | 90 s | not read |
| `//third_party/llvm:support`, cold (`bazel clean`, `--disk_cache=` off) | 253 s | 426 s in children, 82 s in the server |
| the same again (nothing changed) | 1.1 s | 0 |
| after `bazel clean`, disk cache on and populated | 32 s | 0.6 s in children |

The cold row's wall time includes Bazel's loading and analysis of the
`@llvm-project//llvm` package. The cold figures are one run each.

Disk, from `df -B1 --output=used,avail /dev/loop1`, the xfs filesystem that
is mounted at the Bazel cache directory (it holds the output bases of all
lanes, which other builds write to). After `bazel clean`, `df` read 171 224 125 440 bytes used; after
`bazel build --disk_cache= //third_party/llvm:support` (cold, the same
invocation as the cold row above) it read 171 314 507 776. The difference,
90 382 336 bytes (about 86 MiB), is the disk the built Support and its 211
actions' outputs took, if nothing else wrote to that filesystem meanwhile,
which was not checked: it is one reading, not a measurement with a
noise estimate. `bazel clean` itself freed 915 877 888 bytes, but that is this
lane's outputs of every earlier target, not Support's. The fetched source
(`@llvm-raw`, `@llvm-project`) is not measured: it was on disk before this
reading, and a `df` bracket of the fetch earlier showed about 725 MB of free
space gone, with the same shared-filesystem caveat; a `du` of the repository
directory is barred for workers (no command may name Bazel's directories).

## Upstream issue worth filing

toolchains_llvm 1.11.1's `cc_wrapper.sh` copies a response file line by line
with `while IFS= read -r opt`, which drops a last line without a trailing
newline (ninja's and meson's response files have none; the link then fails
with "clang: error: no input files"). We carried a patch while QEMU was built
from source; with a packaged QEMU nothing hits it, so it is dropped.
