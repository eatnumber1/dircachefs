# LLVM: the toolchain and the source

## The toolchain

Every C and C++ target, in the target and the exec configuration alike, is
built by the toolchain of the module `bedrock`: LLVM's own release (clang, lld,
libc++, compiler-rt), against a glibc sysroot of pinned Debian packages.
bedrock's `README.md` ("The toolchain") says what it is, and its
`third_party/llvm/toolchain.bzl` has the pins. `.bazelrc` sets
`BAZEL_DO_NOT_DETECT_CPP_TOOLCHAIN=1`, so the build never falls back to a host
compiler.

`MODULE.bazel` takes two repositories of it: `@llvm_toolchain`, which it
registers, and `@dcfs_llvm`, the release itself with `sysroot/`, for the actions
that run a tool or read a file of it by name.

An action that runs a tool takes two targets: `@dcfs_llvm//:bin/llvm-nm`, the
program to run, and `@dcfs_llvm//:llvm-nm`, all that it needs. The first is a
small static program that starts the real one with the C library of the
release. Without the second it finds nothing to start.

No program of the machine takes part in a compile or a link, and none of its
libraries, the C library included. Checked by:

- `//tools:toolchain_test`: the compiler and its version;
- `//tools:toolchain_hermetic_test`: a link and 19 tools
  (`tools/toolchain_probe.bzl`), run under `LD_DEBUG=libs`: each has a record,
  and every library it loads is one of the release's `lib/`;
- `//tools:toolchain_libs_declared_test`: each file set of the toolchain names
  those libraries, so that an executor has them;
- `@bedrock//third_party/linux:uml_toolenv_test`: the same of a kernel's build.

Bazel's own actions, and our genrules, still run the machine's shell.

The liburing patch in `third_party/` exists because of this toolchain; see its
README.

## From another module

A module that depends on this one registers the toolchain in its own
`MODULE.bazel`:

```starlark
llvm = use_extension("@bedrock//third_party/llvm:toolchain.bzl", "toolchain")
use_repo(llvm, "llvm_toolchain")
register_toolchains("@llvm_toolchain//:all")
```

Without those lines Bazel may pick the machine's compiler: it takes the
toolchains of the root module first and then those of its dependencies in
order, and `rules_cc` registers what it detects on the machine.
`test/non_root_module` is such a module.

## Updating the pins

The toolchain moves with the commit of `bedrock` in `MODULE.bazel`. If the new
commit has another LLVM or another package:

- `tools/sbom/toolchain_files.txt`: the new downloads
  (`//tools/sbom:sbom_test` prints them). A new binary package needs a row in
  `tools/sbom/debian_sources.tsv`.
- For another LLVM: `toolchain_runtime` in `tools/sbom/pins.json` (version, tag
  and the commit that `git ls-remote` gives for the peeled tag), the `llvm-raw`
  source archive below (`source_overlay_test` fails unless its tag is the
  toolchain's), and the version in `tools/toolchain_test.cc` and
  `tools/toolchain_fixtures/llvm_23.txt`.
- For another glibc: the expectation in `tools/sbom/sbom_test.cc`, and the
  ignores in `osv-scanner.toml` (`api.osv.dev`, ecosystem `Debian:13`, package
  `glibc`).

Then build everything, `--config=asan //dcfs/...` and
`tools/bazel build --config=ubsan //...` too.

## The source overlay

`MODULE.bazel` also pins llvm-project's source and the Bazel overlay that
ships in it (`utils/bazel`), to build clang's libraries against our libc++
(the one-copy effort, `docs/plan/notes/llvm-from-source-2026-10-24.md`).
Nothing in the tools is built from it yet: the only target is
`//third_party/llvm:support`, LLVM's Support library, which
`//third_party/llvm:support_test` links into a guest test and runs.

- `llvm-raw`: `llvm-project-23.1.8.src.tar.xz` from
  `https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.8/`,
  sha256
  `3c29e3e3f31b01df916fabbbf3590bb1901e6e88f96daa1891f9722a33916433`
  (180 MB). The sha256 is the one computed on the download (2026-12-26). The
  release's signature was not
  verified. It is an asset of the same tag as `LLVM-23.1.8-Linux-X64.tar.xz`,
  so `pins.json` keeps its one `llvm-project` pin
  (`toolchain_runtime`, tag and commit) and lists `llvm-raw` under
  `repository` with the same purl; `source_overlay_test` checks that the
  source URL, `strip_prefix`, the toolchain's URL and version and
  `pins.json` name one version.
- `llvm-project`: the overlay, made by `llvm_configure` from
  `@llvm-raw//utils/bazel:configure.bzl` with `targets = ["X86"]` (the
  attribute defaults to all 20 backends, `configure.bzl` `DEFAULT_TARGETS`).
  The overlay's own `MODULE.bazel` cannot be a dependency (it creates
  `llvm-raw` only as the root module, `extensions.bzl`), so this follows its
  README, "Usage in Downstream Projects": import LLVM, then call the
  configuration rule. Read at `llvmorg-23.1.8`: `utils/bazel/README.md`,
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
- LLVM 23's overlay also selects on `@llvm//platforms/config:gnu` and `:musl`,
  of the registry's module `llvm`, which it has as a development dependency
  only. `libc_settings.bzl` makes a repository of that name with the two
  settings and nothing else: glibc on Linux, never musl.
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
- `LLVM_VERSION_STRING` of the overlay's `llvm-config.h` is `23.1.8None`, not
  `23.1.8`: `configure.bzl` does not parse the empty `LLVM_VERSION_SUFFIX` of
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
that the Bazel wrapper then made for a free slot, which is not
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
`tools/bazel build --disk_cache= //third_party/llvm:support` (cold, the same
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
