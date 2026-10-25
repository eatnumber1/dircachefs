# Clang's libraries from source, one copy of each library (step 25.160 survey)

Survey run 2026-10-24 by Claude Sonnet 5.5 on branch `step-25.160`
(lane 5), read-only except this note. Follow-up F100.

Why: russ, 2026-10-24: "I choose option 3. Our repository should have at
most one copy of any library, to avoid diamond dependency problems like
this. If this means we have to stop using the prebuilt packages, so be it."
The problem is the finding of 25.147, in
`~/.cache/dcfs/foreman-runs/25.147/worker.out`: the pinned LLVM 22.1.8
release's `clang-tidy` and `libclang-cpp.so` are built against libstdc++,
our toolchain uses libc++, and the tarball ships only libc++'s headers, so
neither a clang-tidy plugin nor an in-process libclang tool (25.27a) can be
built against them. Option 3 builds clang's Tooling libraries, and the tools
that load our code, from source against our libc++.

How this was done: upstream text was fetched from `llvmorg-22.1.8` (cited as
URLs or as `file:line` of that tag). The measurements come from a scratch
Bazel workspace outside the repository (`/tmp/s160/exp`, its own output base
and disk cache, Bazel 9.2.0 as `.bazelversion` says, the lane's `--jobs=4`),
which holds the repository's `@dcfs_llvm` rule and toolchain registration
unchanged plus the `llvm-raw` repository of section 1.2. Host: 8 cores, load
average 25 to 45 throughout (other lanes). Every CPU figure is the growth of
the Bazel server's waited-for children (`utime + stime` of
`/proc/<pid>/stat`), or `/usr/bin/time` user seconds for one compile, so it is
inflated by an unmeasured factor by the load; wall times are worse. No full
LLVM build was run.

## 0. Findings in short

1. **The overlay can build what we need, except clangd, with our toolchain
   and libc++.** `clang-tidy`, `clang-format`, `clang-apply-replacements`,
   `clang-include-cleaner` and the libraries `//clang:tooling`,
   `:transformer`, `:tooling_core`, `:tooling_refactoring`, `:libclang` and
   `clang-tidy:utils` are targets of
   `utils/bazel/llvm-project-overlay`. `clang-query` has only a library
   target (we add a small `cc_binary`). clangd has a 13-file shim and no
   binary. Loading the overlay from our `MODULE.bazel` works under Bazel
   9.2.0 with an `http_archive` of the source tarball and one `llvm_configure`
   call; BCR has no LLVM 22 (section 1).
2. **Compiling is the cost, not the integration.** The `clang-tidy` closure is
   3553 compile actions (2881 in the target configuration, 672 for the
   tablegen tools in the exec configuration), 2.5 M lines of source. My
   estimate is 8 to 13 CPU-hours at fastbuild and 12 to 23 at `-O2` (as
   measured under load; section 3). A warm disk cache turns the 2080
   CPU-seconds of tablegen tools into a 71 s no-op (measured).
3. **Plugins versus linking our checks in.** A dlopen'd libc++ plugin in a
   libc++ host works in a smoke test, but needs a dynamic, `-rdynamic`
   clang-tidy that borrows the host's glibc. Registering our checks
   statically in our own `clang-tidy` binary needs none of that and can be
   fully static. Recommended: static registration (section 1.4).
4. **Compiler itself.** Under the reading "no copy of a library is linked
   into or loaded by our code", the prebuilt compiler can stay as stage 0.
   Under the strict reading "no duplicate library anywhere in the pinned
   inputs", it cannot: six Debian runtime `.deb`s (libstdc++6, libgcc-s1,
   zlib1g, libxml2, libicu72, liblzma5) exist only to run the prebuilt
   binaries. Building the compiler too adds only about 330 compile actions
   (+9 % of all compile actions, +11 % of the target-configuration ones)
   over the tools, but needs a toolchain that is not a repository
   (section 2). I recommend tools first and the compiler as a later,
   separate decision.
5. **48 names appear in two or more places in the repository's SBOM today**
   (some are programs, one is a false positive; most are the Debian NFS
   rootfs against Alpine's guests), plus copies the SBOM cannot see
   (section 4). Adding
   LLVM's overlay naively adds three more (zlib-ng, zstd, libpfm). A check
   that fails on a second copy is feasible from the pins and a `genquery`;
   it needs a baseline of exceptions that only shrinks.
6. **Decisions needed from russ** are collected in section 6.

## 1. Can llvm-project's Bazel overlay build this?

### 1.1 What the overlay provides at 22.1.8

Read: `utils/bazel/README.md`, `MODULE.bazel`, `extensions.bzl`,
`configure.bzl`, `.bazelrc`, `.bazelversion` (8.4.2) and the BUILD files under
`utils/bazel/llvm-project-overlay/` of
<https://github.com/llvm/llvm-project/tree/llvmorg-22.1.8>. The README calls
the Bazel build "experimental and best-effort", supported at LLVM's
"peripheral support tier" (README.md, top).

| Wanted | Overlay target | Status |
|---|---|---|
| clang-tidy | `//clang-tools-extra/clang-tidy:clang-tidy` (`cc_binary`, BUILD.bazel:416), `:tool` (library with all checks, :404), `run-clang-tidy` (`native_binary`) | builds; no plugin symbol export (1.4) |
| clang-apply-replacements | `//clang-tools-extra/clang-apply-replacements:clang-apply-replacements` | builds |
| clang-include-cleaner | `//clang-tools-extra/include-cleaner:clang-include-cleaner` | builds; `clang-tidy:misc` already depends on its library |
| clang-format | `//clang:clang-format` (`clang/BUILD.bazel:2304`) | builds |
| clang-query | `//clang-tools-extra/clang-query:lib` only (`BUILD.bazel:11-28`); `tool/ClangQuery.cpp` has no target | we add a `cc_binary` |
| clangd | `//clang-tools-extra/clangd:ClangDaemon`, a "shim" of 13 of about 117 source files (`clangd/BUILD.bazel:14,30-34`); no binary | not buildable without writing a BUILD file |
| clangTooling, clangTransformer, clangToolingCore, clangToolingRefactoring | `//clang:tooling` (:1220), `:transformer` (:1338), `:tooling_core` (:1204), `:tooling_refactoring` (:1267) | build (headers and `.a`) |
| clangTidyUtils (incl. `TransformerClangTidyCheck`) | `//clang-tools-extra/clang-tidy:utils` | builds |
| libclang (C API, 25.27a's other option) | `//clang:libclang` (:2067) | exists; not built here |
| clang driver, lld, llvm-ar, -nm, -objcopy, -objdump, -readobj, -strip, -cov, -profdata, -symbolizer, -ranlib, -as | `//clang:clang` (:2231), `//lld:lld`, `//llvm:llvm-*` | exist (section 2) |

What I built or compiled to check, with our pinned toolchain and libc++, not
the host's: `//llvm:Support` (181 translation units, libraries and all);
`llvm-tblgen` and `clang-tblgen` with every generated header of `//clang:sema`
and `:ast`; then by hand with the exact Bazel command lines `SemaExpr.cpp`,
`ASTContext.cpp`, `StaticAnalyzer/Core/ExprEngine.cpp` and
`clang-tidy/bugprone/ArgumentCommentCheck.cpp`, each of which compiled without
an error against libc++ 22. Not done: link `clang-tidy` or `clang-query`, run
either. So "builds" above for a binary means the overlay declares it and the
parts I compiled worked; the link is unverified.

### 1.2 How to consume it from `MODULE.bazel`

- **BCR has no usable LLVM source module.** BCR's `llvm-project` stops at
  `17.0.4.bcr.1` (`modules/llvm-project/metadata.json`; its `source.json`
  names `bazel-contrib/llvm-project-redist` release tarballs). BCR's `llvm`
  module (0.8.25) is a different project, hermeticbuild/hermetic-llvm
  (section 2.4).
- **The overlay's own module cannot be a dependency** (by reading; I did not
  try an `archive_override`). Its `MODULE.bazel` names the module
  `llvm-project-overlay` and `extensions.bzl:12` creates `llvm-raw` only
  `if ... m.is_root and m.name == "llvm-project-overlay"`, yet
  `use_repo(llvm_repos_extension, "llvm-raw", ...)` is unconditional. The
  README's "Usage in Downstream Projects" (lines 113-116) points to
  `examples/http_archive/WORKSPACE`, which Bazel 9 disables by default.
- **What works (verified, Bazel 9.2.0)**, in the root `MODULE.bazel`:

  ```starlark
  http_archive = use_repo_rule("@bazel_tools//tools/build_defs/repo:http.bzl", "http_archive")
  http_archive(
      name = "llvm-raw",
      build_file_content = "# empty",
      sha256 = "922f1817a0df7b1489272d18134ee0087a8b068828f87ac63b9861b1a9965888",
      strip_prefix = "llvm-project-22.1.8.src",
      urls = ["https://github.com/llvm/llvm-project/releases/download/llvmorg-22.1.8/llvm-project-22.1.8.src.tar.xz"],
  )
  llvm_configure = use_repo_rule("@llvm-raw//utils/bazel:configure.bzl", "llvm_configure")
  llvm_configure(name = "llvm-project", targets = ["X86"])
  ```

  The sha256 is the one I computed on the downloaded 160 MB file (the release
  also has a `.sig`, which I did not verify); the extracted source tree is
  2.4 GB, in Bazel's shared repo contents cache. `targets` (a
  `configure.bzl:206` attribute, default all 20 backends) is `["X86"]`: dcfs
  runs on x86-64 only, and it cuts backend sources from the build.
  `llvm_configure` is `local = True, configure = True`
  (`configure.bzl:203-204`): it re-runs on a server restart, symlinking the
  overlay over the source tree.
- **Same upstream pin as the toolchain.** The source tarball and
  `LLVM-22.1.8-Linux-X64.tar.xz` are both release assets of the tag
  `llvmorg-22.1.8` (the tarball has no `.git`, so I could not check its
  commit); `pins.json`'s `toolchain_runtime.llvm-project` (commit
  `ca7933e4...`) can cover both, so the SBOM keeps one `llvm-project` entry
  (section 5, step 2).
- **Extra repositories the overlay expects**, all named in `select()`s that the
  package loader still resolves: `@llvm_zlib` (zlib-ng 2.0.7) and `@llvm_zstd`
  (`third-party/BUILD.bazel:30,56`, both enabled by default through the bool
  flags `//third-party:llvm_enable_zlib` and `llvm_enable_zstd`), `@pfm` (a
  second libpfm, 4.13.0, `llvm/BUILD.bazel:4432-4441`, default `external`),
  `@com_google_protobuf` (clang-fuzzer only), `@build_bazel_apple_support`
  (`lldb`). Under the one-copy rule none of these may exist as real
  repositories. With the flags off, a plain `bazel build` of the targets in
  1.1 never needs them. The flags are
  `--@llvm-project//third-party:llvm_enable_zlib=false` and
  `--@llvm-project//third-party:llvm_enable_zstd=false` (both set in my
  runs) and `--@llvm-project//llvm:pfm=disable` (not set: nothing I built
  reaches it). But `bazel query 'deps(...)'` fails with "No
  repository visible as '@llvm_zlib'" unless a stub repository of that name
  exists (I used two `new_local_repository` stubs with an empty
  `cc_library`), and `@llvm-project//...` fails on lldb without
  `apple_support`. Consequence: the root module carries two empty stubs, and
  the clang-tidy closure has no compression library. (Clang uses zlib and
  zstd for compressed debug sections and serialized ASTs; clang-tidy checks
  do not need them. Whether any of our `.clang-tidy` options does is
  unverified.)
- **A native `cc_library` is gone in Bazel 9**: the stubs, like every BUILD
  file, must `load("@rules_cc//cc:defs.bzl", ...)`. The overlay's own files
  already do.
- **Flags that upstream's `.bazelrc` sets and a downstream module does not
  inherit** (`utils/bazel/.bazelrc:26,31,35,38`; the first is under
  `build:linux`): `--force_pic`, `--dynamic_mode=off`, `--strip=never`,
  `--features=layering_check`. The
  repository sets `--dynamic_mode=off` itself (`.bazelrc:65`). `--force_pic`
  matters for cost (3.2). The repository's `--per_file_copt` excludes
  `external/` and `@` labels, so `-Werror` does not reach LLVM's sources
  (verified by reading the rule, not by a failing build), and its global
  `--linkopt -Wl,--fatal-warnings` (`.bazelrc:46`) reaches the link of every
  LLVM tool: unverified.
- **Needs from the host**: nothing beyond what the repository already
  assumes (bash and coreutils in genrules, the host glibc to run the stage-0
  compiler, network to fetch 160 MB from GitHub). No host compiler, Python,
  CMake, zlib or ICU. The tablegen tools are compiled and run in the exec
  configuration by the same toolchain.

### 1.3 What the closure weighs

`bazel query 'deps(...)'` over the sources, then line counts of the files
(`/tmp/s160/bin/loc.py`, not kept):

- The union of the closures of clang-tidy, clang-apply-replacements,
  clang-query's library and clang-include-cleaner is 2998 source files and
  2.55 M lines (`deps()` includes the tablegen tools' sources). Of the
  lines, 1.52 M are `llvm/` (Transforms 0.41 M, CodeGen 0.37 M, Target
  0.16 M, Analysis 0.11 M), 0.30 M `clang/lib/Sema`, 0.18 M AST, 0.10 M
  StaticAnalyzer, 0.08 M clang-tidy.
- Why so much LLVM: `//clang:sema` depends on `//llvm:AllTargetsCodeGens`
  (`clang/BUILD.bazel:1085-1086`; `bazel query somepath` confirms the path
  from clang-tidy through `bugprone` and `sema`), so even with one backend the
  X86 code generator is compiled. CMake's clangSema does not link it
  (`clang/lib/Sema/CMakeLists.txt`: `LLVM_LINK_COMPONENTS` is Core, Demangle,
  FrontendHLSL, FrontendOpenMP, MC, Support, TargetParser). Trimming it needs
  a patch to the overlay (3.4). `llvm/lib/CodeGen` and `lib/Target` are 0.52 M
  lines (20 %); Transforms is also reached through FrontendOpenMP (the
  `//clang:basic` closure alone has 220 Transforms files), so a trim saves
  less than the sum.
- `aquery --output=summary` on `deps(clang-tidy)` (the real action counts):
  3553 `CppCompile`, 138 `CppArchive`, 134 `CppLink`, 198 `TdGenerate`.
  Target configuration (`k8-fastbuild`): 2881 compiles (`llvm` 1611, `clang`
  805, `clang-tools-extra` 465); exec (`k8-opt-exec`, so tablegen is built at
  `-O2` regardless of our mode): 672 (`llvm` 622, `clang` 48). The exec side
  compiles `Support` twice (362 = 181 `.pic.o` + 181 `.o`, all with `-O2`,
  read from the `aquery` output); upstream sets `--force_pic` because in opt
  mode "bazel by default builds both PIC and non-PIC object files for tests
  vs binaries" (`.bazelrc:21-26`), which would halve it here.
- Adding clang-format, clang-apply-replacements, clang-query and
  include-cleaner to clang-tidy adds 4 compile actions (2885 target).

### 1.4 Plugin loading

- Upstream: `clang-tidy` has `--load=<pluginfilename>` (`PluginLoader.h`
  included at `ClangTidyMain.cpp:26`; the loader is
  `llvm/lib/Support/PluginLoader.cpp:36-45`, a `dlopen` through
  `sys::DynamicLibrary::LoadLibraryPermanently`). The CMake build exports the
  executable's symbols for plugins when `CLANG_PLUGIN_SUPPORT` is on
  (`clang-tidy/tool/CMakeLists.txt:35,61-62`). Upstream's documentation of
  out-of-tree checks: "The plugin is a shared library whose code lives outside
  the clang-tidy build system", loaded by `-load`, and "There are no
  expectations regarding ABI and API stability, so the plugin must be compiled
  against the version of clang-tidy that will be loading the plugin"
  (`clang-tools-extra/docs/clang-tidy/Contributing.rst:719-741`).
- The overlay compiles the loader in (`LLVM_ENABLE_PLUGINS=1`,
  `llvm/config.bzl:36`, also on our compile command lines) but its
  `clang-tidy` `cc_binary` (BUILD.bazel:416-421) has no `-rdynamic`: a plugin
  loaded into it cannot resolve `clang::tidy::ClangTidyCheck` and the other
  symbols it needs. We would write our own `cc_binary` over `:tool` with
  `linkopts = ["-rdynamic"]`, no patch.
- **Smoke test of the libc++ plugin mechanics (built, run, passed).** A host
  executable and a `linkshared` plugin, both built by our toolchain (each gets
  the toolchain's static libc++), the host linked `-rdynamic -ldl`:
  `dlopen`, `dlsym`, a `std::string` passed and returned across the boundary,
  a `std::runtime_error` thrown in the plugin and caught in the host, a
  `std::map`. All worked. The dynamic executable built against the sysroot's
  glibc 2.41 ran on the host's glibc 2.39. What it does not show: two copies
  of libc++ in one process are still two copies (112 libc++ symbols exported
  by the plugin, 129 by the host), tested only with simple types and without
  iostreams or locales, and the real plugin would also use clang's headers.
- **Static registration instead**: a `ClangTidyModuleRegistry::Add<MyModule>`
  variable is a static initializer (`Contributing.rst:500-535`); in a Bazel
  `cc_library(alwayslink = True)` linked into our own `cc_binary` over
  `:tool`, the in-tree "anchor" hack is not needed. There is then one binary,
  no `dlopen`, no `-rdynamic`, no second libc++, and it can be fully static
  like `main_static`, which a plugin host cannot be (static glibc cannot
  `dlopen`). Cost: the ~200 MB link repeats when our checks change (the
  objects are cached). Recommended; the plugin route stays available.

## 2. Bootstrap

### 2.1 What compiles the from-source tools

`@dcfs_llvm` (the prebuilt clang and lld, libc++, compiler-rt, the Debian
sysroot) is already the toolchain of every action (`MODULE.bazel:488-540`,
`third_party/llvm/README.md`, top). It compiles the overlay, as the
measurements above did. It is "stage 0": it links nothing into the output
except the runtime libraries it supplies (libc++, libc++abi, libunwind,
compiler-rt builtins), which are the single copies we want. The from-source
`clang-tidy` is linked by that lld against those libraries and the sysroot.

### 2.2 Option A: tools from source, compiler stays prebuilt

- Replaces: `@dcfs_llvm//:bin/clang-tidy`, `:bin/clang-query`,
  `:bin/clang-format` (and `clang-apply-replacements`, `clang-include-cleaner`,
  unused today). Users in the repository: `tools/style_checks.bzl:193-212`
  (query, tidy and the libstdc++/libgcc_s/zlib files they need as `_runtime`),
  `tools/BUILD.bazel:94-123,1045-1056,1149-1150`, `tools/style_fix.py:25`.
- Stays: everything `toolchains_llvm` runs. `clang`, `lld`, `llvm-ar` and the
  rest still link libstdc++, libgcc_s and zlib dynamically
  (`readelf -d` of `bin/clang-22`: `libz.so.1 libstdc++.so.6 libgcc_s.so.1`;
  `lld` adds `libxml2.so.2`), so the six Debian `runtime_debs` and the
  `RUNPATH` patching stay. Each prebuilt binary also has its own static copy
  of clang and LLVM (clang-22 259 MB, lld 191 MB, clang-tidy 175 MB, clangd
  102 MB, clang-query 75 MB, clang-include-cleaner 73 MB; `libclang-cpp.so`
  181 MB) and of zstd (`ZSTD_compress` is in `clang-22`, `clang-tidy`, `lld`).
- Cost: the build of section 3; the carried `MODULE.bazel` lines; a cache
  design for CI (3.5). Nothing else changes for dcfs's own targets.
- Does the one-copy rule hold? For every library our code links or loads:
  yes, libc++ is the only C++ library. For the repository's pinned inputs:
  libstdc++, libgcc_s, zlib 1.2.13, libxml2, ICU and liblzma stay as a second
  C++ runtime, a second unwinder and so on, used only by stage 0.

### 2.3 Option B: the compiler from source too

- Adds to the tools: `//clang:clang`, `//lld:lld`, and `//llvm:` `llvm-ar`,
  `-nm`, `-objcopy`, `-objdump`, `-readobj`, `-strip`, `-cov`, `-profdata`,
  `-symbolizer`, `-ranlib`, `-as`: 3215 target plus 672 exec compile actions
  against 2885 plus 672 for the tools alone, about 330 more (+9 % of all
  compile actions), from `aquery` on the union.
- Gains: the six runtime `.deb`s and the `patchelf`/`RUNPATH` step in
  `llvm.bzl` go; a stage-1 compiler linked statically (libc++ and the sysroot's
  static glibc, as `main_static` is) needs no host glibc at all, removing the
  "host glibc 2.36 or newer" requirement (`third_party/llvm/README.md:120-124`);
  the 2.1 GB `@dcfs_llvm` refetch shrinks if the tarball's binaries are
  dropped. libstdc++ then appears nowhere in the repository.
- Costs: (1) the upstream overlay has no `libcxx` or `libcxxabi` package
  (`ls utils/bazel/llvm-project-overlay`: bolt clang clang-tools-extra
  compiler-rt libc libunwind lld lldb llvm mlir third-party); its `libunwind`
  is a headers-only target and its `compiler-rt` has source lists for the
  builtins, `profile` and `orc_rt` but only header groups for the sanitizers
  (`compiler-rt/BUILD.bazel`, read not built), so libc++, libc++abi, libunwind
  and, for the existing `--config=asan`, `ubsan` and coverage, the sanitizer
  runtimes still come from the tarball, which therefore stays a pin;
  (2) `toolchains_llvm` takes a `toolchain_root` repository with `bin/clang`
  in it, and a repository rule cannot contain a Bazel-built artifact, so the
  compiler would need a hand-written `cc_toolchain` whose compiler files are
  built targets, or a second, separate Bazel invocation that publishes a
  pinned tarball (a "prebuilt package" again, though ours); (3) every action
  then waits for the compiler build, and a compiler bug becomes our bug;
  (4) the version-bump procedure changes.
- Does the one-copy rule hold? Mostly: libc++, compiler-rt and libunwind
  would still be the tarball's, one copy each; no libstdc++ anywhere.

### 2.4 Prior art: hermetic-llvm (BCR `llvm` 0.8.25)

README of <https://github.com/hermeticbuild/hermetic-llvm> and
`modules/llvm/0.8.25/MODULE.bazel` in BCR (read, not built). It is a complete
version of option B: LLVM built from source by Bazel using the upstream overlay
plus its own BUILD files for `compiler-rt`, `libcxx`, `libcxxabi`,
`libunwind` and the sanitizer runtimes; `llvm.version(llvm_version = ...)`
selects a release and `--@llvm//toolchain:bootstrap_stage=stage1_from_source`
builds the compiler "from source with the stage0 prebuilt seed"; libc++ is the
default C++ library. Against us: its default is LLVM 23.1.2 (we pin 22.1.8;
`third_party/llvm/README.md`, "Pin", has the history); it brings its own
`zlib-ng`, `zstd`, `libxml2` and `mimalloc` `bazel_dep`s (its `MODULE.bazel`),
which the one-copy check would see; its glibc
story is stubs for dynamic linking, with static linking documented for musl
only, while dcfs links Debian's `libc.a` statically. Replacing
`toolchains_llvm`, the sysroot and the extraction with it is a migration of its
own, not a slice of this step. Worth a separate survey if russ picks option B.

### 2.5 Recommendation

Option A now (it is what unblocks plugins, rewrites with `Transformer` and
25.27a, and is the part russ's rule needs for "diamond problems like this
one"), with the plan of section 5 leaving B as a gate. B's marginal build cost
is small; its cost is the toolchain structure. If russ reads the rule
strictly (no duplicate library in any pinned input), B is required, and 2.3's
(2) is the work.

## 3. Cost on this host

### 3.1 Measurements

Scratch workspace, lane limits (`--jobs=4`, `--local_resources=cpu=4`),
load average 25 to 45 on 8 cores. "CPU" is the growth of the server's
children times; "wall" is elapsed.

| What | Wall | CPU | Notes |
|---|---:|---:|---|
| first `bazel build //llvm:Support` in a fresh output base | 1757 s | 1166 s | includes the cold `@dcfs_llvm` fetch: by subtracting the next row about 1390 s wall and 580 CPU-s (README: 9.4 min wall, 3.8 CPU-min at load 13 on 4 cores), while other lanes were unpacking it too |
| `//llvm:Support`, fastbuild, no cache, clean | 369 s | 586 s | 181 compiles: 3.2 CPU-s each (466 lines average) |
| the same at `-c opt` (`-O2`) | 787 s | 1309 s | 7.2 CPU-s each: 2.2x |
| tablegen tools and generated headers of `//clang:sema` (`--output_groups=compilation_prerequisites_INTERNAL_`), clean, cache on | 1498 s | 2080 s | the exec side: about 670 compiles at `-O2`, all `.inc` files; the same set clean again with the disk cache: **71 s, 0 CPU** |
| effective parallelism | | | CPU/wall = 1.4 to 1.7 cores of the 4 jobs, from load |

One translation unit by hand with the exact command line from `aquery`
(user seconds; "fast" is the fastbuild command line, which has no `-O` flag,
"opt" adds `-O2 -DNDEBUG`):

| File | Lines | Fast | `-O2` |
|---|---:|---:|---:|
| `llvm/lib/Support/*.cpp` (mean of 181) | 466 | 3.2 | 7.2 |
| `clang-tidy/bugprone/ArgumentCommentCheck.cpp` | 371 | 19.8 | 21.1 |
| `StaticAnalyzer/Core/ExprEngine.cpp` | 4172 | 22.1 | 27.5 |
| `AST/ASTContext.cpp` | 15231 | 29.2 | 52.9 |
| `Sema/SemaExpr.cpp` | 21752 | 48.3 | 90.2 |

Memory per compile: 0.2 to 0.9 GB.

### 3.2 Estimate for the tools of option A

Counts from `aquery` (1.3), per-unit CPU-seconds from the table, a range
because I measured Support (small units) and five clang units:

| Part | Units | Fastbuild | `-O2` |
|---|---:|---:|---:|
| exec: tablegen (measured) | 672 | 2.1 k | 2.1 k |
| target `llvm` | 1611 | 5.2 to 10.3 k (3.2 to 6.4 each) | 11.6 to 22.6 k (7.2 to 14 each) |
| target `clang` | 805 | 16 to 24 k (20 to 30 each) | 22 to 43 k (27 to 53 each) |
| target `clang-tools-extra` | 465 | 7 to 10 k (15 to 22 each) | 10 to 14 k (21 to 30 each) |
| **Total CPU-seconds** | | **30 to 46 k (8 to 13 h)** | **45 to 82 k (12.5 to 23 h)** |

Links (about 134 `CppLink`, the five tools at 70 to 200 MB) are not
measured. Wall: divide by the 1.6 effective cores I got under load, or by 8
on an idle host if CPU time did not change; both ends:

| | Fastbuild | `-O2` |
|---|---|---|
| at today's load | 5 to 8 h | 8 to 14 h |
| idle 8-core host (lower bound) | 1.0 to 1.6 h | 1.6 to 2.8 h |

The tools should be built at `-O2` (an unoptimized clang-tidy runs on every
file of every style check; I did not measure how much slower, step 3 of
section 5 does). Only `//tools/llvm:*` should be in opt, not the whole build
(a configuration transition on the tool targets).

### 3.3 Disk

Measured: `@dcfs_llvm` 2.1 GB, `llvm-raw` source 2.4 GB (shared by all lanes
through the repo contents cache), the disk cache of the `Support` libraries
89 MB (objects plus `.a` plus `.so`), of the sema prerequisites 169 MB.
Extrapolated, not measured: objects of the 2881 target units at about 0.1 to
3 MB each, plus archives and the five binaries, 3 to 5 GB in the output base,
and as much in the disk cache. The shared cache is 100 GB today against a
150 GB cap (`.bazelrc:30`).

### 3.4 Levers (each worth a measurement before it is adopted)

- `--force_pic` (upstream's recommendation): exec `Support` 362 units to 181,
  and no PIC/non-PIC pairs in opt mode.
- Use the prebuilt `llvm-tblgen`/`clang-tblgen` of the tarball instead of
  building 672 exec units. Needs a patch to the overlay's `tblgen =` labels;
  the tools are stage 0 and link nothing, and the tablegen output depends on
  the sources only. Saves the 2.1 k CPU-seconds (5 % of fastbuild).
- Cut `//clang:sema`'s dependency on `AllTargetsCodeGens` (1.3): up to 20 %
  of the lines (not measured; Transforms stays), and nothing if something
  else needs the code generator (`clang:codegen` for the driver in option B).
- `targets = ["X86"]` is already applied.

### 3.5 What the cache saves, and CI

Measured: re-running the tablegen/sema prerequisites after `bazel clean` with
the populated disk cache took 71 s, no compiles; the two tablegen links were
in that set, so a hit covers links too. After the first build, a change to
our check library recompiles that library and relinks `clang-tidy` (tens of
seconds, not measured); a bump of the LLVM pin or a flag that reaches the
overlay (`-c`, `--copt`, a toolchain flag) rebuilds everything. The global
`--copt -D_FILE_OFFSET_BITS=64` (`.bazelrc:26`) reaches the overlay's
compiles too, so changing a global `--copt` misses (`--per_file_copt`
excludes `external/`).

CI does not have this: a runner starts from GitHub caches of at most 4 GB per
job and 10 GB per repository, evicting the oldest (`ci.yml:36-41`), with a
120-minute job limit set at twice a 50-minute cold estimate (`ci.yml:137-139`,
measured on 4 cores). Even if the CPU figures of 3.2 held on an
idle 4-core runner, a cold LLVM build would be 2 to 6 hours of wall time
(30 to 82 k CPU-seconds / 4), so the tools need a cache entry of their own,
keyed by the LLVM pin and flags alone and saved on a miss only (the pattern
of the `@dcfs_llvm` cache, `ci.yml:53-62`), and a way to build it once (the
`cold` workflow input exists). A remote cache would send content outside the
repository: not without the maintainer's say.

## 4. Libraries with more than one copy

### 4.1 Method

`python3 tools/sbom/sbom.py generate` over the lane's pins and each
`alpine_package` repository's `resolved.json` (`/tmp/s160/osv`, 8 shipped and
207 test-only entries), grouped by the last purl path component after an alias
table (`xz-utils` = `xz`, `libzstd` = `zstd`, `libcap2` = `libcap`,
`gnutls28` = `gnutls`, `cyrus-sasl2` = `cyrus-sasl`, `libtasn1-6` =
`libtasn1`, `lzo2` = `lzo`, `procps-ng` = `procps`, `libinih` = `inih`,
`sqlite3` = `sqlite`, `gcc-12` = `gcc`, `userspace-rcu` = `liburcu`,
`linux-lts` = `linux`); `bazel mod graph` for the module graph;
`readelf -d`, `strings` and `grep` on the unpacked `@dcfs_llvm`, the
python-build-standalone interpreter and the numpy wheel of the lane's output
base. `sbom.py` collapses entries with the same purl into one and appends the
extra `dcfs:pin` value (`sbom.py:469-478`): a package that two repositories
fetch at one version is one entry with two pins, and nothing says which
repository each came from, so the check below reads the inputs, not the
SBOM alone.

### 4.2 Inventory

**(a) Linked into or loaded by what we build.** One copy each in the Bazel
graph today: `abseil-cpp` 20260817.0, `gloop`, `libfuse` 3.18.2, `liburing`
2.14, `numactl` 2.0.19.bcr.1, `sqlite3` 3.53.4, `googletest` 1.18.0.bcr.1,
`google_benchmark` 1.9.5, `protobuf` 36.2, `re2`, `zlib` 1.3.2, `boringssl`,
`jsoncpp`, `libpfm` 4.11.0.bcr.1, `tcmalloc` (`bazel mod graph`; the shipped
SBOM lists only the first six; `zlib`, `re2`, `boringssl`, `tcmalloc`,
`jsoncpp`, `libpfm` and `pybind11_bazel` are transitive modules that the SBOM
does not list at all; none is in the shipped SBOM, which `sbom_test` ties to
`//dcfs:linked_deps`). The libc of the dcfs binaries is the Debian trixie
glibc 2.41 `libc.a` of the sysroot, and their C++ library is libc++ 22.1.8
(`pins.json` `toolchain_runtime`).

**(b) The LLVM tarball and its runtime packages (`@dcfs_llvm`).**

| Library | Copies | Used by |
|---|---|---|
| C++ standard library | libc++ 22.1.8 (`lib/x86_64-unknown-linux-gnu/libc++.a`, `.so`, `libc++abi.a`, `.so`; static in every dcfs binary and test tool) and libstdc++ 12.2.0-14 (`lib/libstdc++.so.6`) | libc++: our code; libstdc++: clang, lld, clang-tidy, clang-query, clang-format, clangd (`NEEDED`), the `llvm-*` binaries not inspected |
| unwinder | LLVM libunwind (`libunwind.a`, `.so`) and libgcc_s 12.2.0-14 (`lib/libgcc_s.so.1`) | our code; the prebuilt tools |
| LLVM and Clang libraries | one static copy in each of `clang-22`, `lld`, `clang-tidy`, `clangd`, `clang-query`, `clang-include-cleaner` (none lists `libclang-cpp` or `libLLVM` as `NEEDED`) and the shared `libclang-cpp.so.22.1`; the `llvm-*` binaries not inspected | each binary alone |
| zlib | Debian zlib1g 1.2.13 (`lib/libz.so.1`) | all of the above |
| zstd | a static copy inside `clang-22`, `clang-tidy`, `lld` (symbols `ZSTD_compress`), version not determined | the prebuilt tools |
| libxml2, ICU 72, liblzma 5.4.1 | one each | `lld` (libxml2, which loads ICU and liblzma) |
| glibc | trixie 2.41 headers and `libc.a` (`sysroot/`, linked statically), the host's glibc (2.39 here) that runs every prebuilt binary | dcfs; the LLVM tools |

**(c) Debian rootfs of the NFS tests (`third_party/debian`, bookworm, 149
packages), Alpine guests and host tools (10 `alpine_package` repositories,
78 origin packages), the Debian cloud image (trixie, opaque).** From the
SBOM: 48 canonical names appear in two or more places:

```text
acl attr bash btrfs-progs bzip2 coreutils cyrus-sasl diffutils e2fsprogs
elfutils findutils gcc gdbm glibc gmp gnutls grep inih libbpf libcap
libcap-ng libedit libffi libidn2 libnl3 libseccomp libtasn1 libunistring
liburcu liburing linux lzo ncurses nettle numactl openssl p11-kit pcre2
perl procps readline sqlite strace util-linux xfsprogs xz zlib zstd
```

Of these, 43 are Debian bookworm against Alpine 3.24; 2 are Alpine against a
Bazel module at the same version (`liburing` 2.14 and `numactl` 2.0.19;
`alpine_xfstests_tools` names `numactl`); 1 is Debian bookworm against a
Bazel module (`sqlite`: 3.53.4 shipped, 3.40.1 in the rootfs); 1 is bookworm
against trixie (`glibc` 2.36 and 2.41); and `linux` is a false positive (UAPI
headers against the kernel). Several of the 43 are programs rather than
libraries (bash, grep, coreutils, perl). One SBOM entry hides further copies
because equal purls merge: the NFS rootfs also fetches the very `libstdc++6`,
`libgcc-s1`, `libicu72`, `liblzma5` and `zlib1g` that `llvm.bzl` unpacks
(`MODULE.bazel:488-530` against `third_party/debian/debs.lock`; `libxml2` is
only in the toolchain). The SBOM also has Debian `libunwind` 1.6.2 in the
rootfs and an Alpine `gcc` origin entry (15.2.0-r5, where Alpine's
`libstdc++` and `libgcc` packages come from) for the QEMU closure: two more
C++ runtimes.

**(d) Bundled inside binaries we fetch.** python-build-standalone 3.12
(`rules_python`, runs `extract.py` and `apk.py`): zlib 1.3.1, OpenSSL 3.5.4,
expat 2.6.3, libffi, liblzma, bzip2, zstd, SQLite, all inside
`libpython3.12.so`. The numpy 2.5.4 wheel (the only Python lock,
`tools/embeddings/requirements_lock.txt`) bundles `libscipy_openblas64_`,
`libgfortran` and `libquadmath` (`numpy.libs/`). The repository
`protobuf++protoc+prebuilt_protoc` is a prebuilt `protoc` (its own protobuf
and Abseil). `pandoc`, `act`, `buildozer`, `sibylfs_checker` and the JDK 21
are static or self-contained binaries with libraries I did not enumerate.

**(e) What from-source LLVM adds if left at defaults**: zlib-ng 2.0.7,
zstd 1.5.2 or newer (overlay: `llvm_zlib`, `llvm_zstd`), libpfm 4.13.0
(`@pfm`), and LLVM's own `third-party/unittest` googletest and
`third-party/benchmark` if their targets are built. All avoided by the flags
of 1.2 and by building only the targets of 1.1.

### 4.3 A mechanical check

Goal: fail when the pins or the graph give a library a second copy, with
reasons for those we accept, so the count only goes down.

- **Inputs, all deterministic and offline.** (1) `MODULE.bazel` (the
  `llvm_distribution` debs and `http_archive`s), `third_party/debian/debs.lock`
  and each Alpine `resolved.json`, read before `sbom.py` merges duplicates;
  (2) the resolved external repositories of the closure of each product
  target, by `genquery` like `//dcfs:linked_deps` (the module graph in
  `MODULE.bazel.lock` does not contain the selected versions, so the lock
  cannot give it; `bazel mod graph` needs a server); one `genquery` per
  product: `//dcfs:main`, `//dcfs:main_static`, `//tools/llvm:clang-tidy`, and
  so on; (3) a checked-in `tools/sbom/libraries.json`: canonical library name
  for each Debian source, Alpine origin, Bazel module and bundled copy,
  its universe (`build`, `toolchain`, `guest-debian`, `guest-alpine`,
  `host-tools`, `bundled:<tool>`), and the alias table above.
- **Rule.** Within one universe a canonical library has one provider and one
  version; across universes it may repeat only as an entry of
  `tools/sbom/one_copy_exceptions.json` with a reason and a plan step that
  closes it. A pin whose library name is not classified fails (as `sbom_test`
  fails on a pin with no `pins.json` entry), so a new package cannot hide; an
  exception that no longer matches fails, so the list shrinks.
- **Test first**: a fixture with two zlibs in one universe, a classified pin
  missing from `libraries.json` and a stale exception, each failing before
  the checker exists (`sbom_test.py` shows the pattern).
- **What it would flag today** (by hand, from the grouping of 4.1 and the
  inspection of 4.2(b); there is no implementation yet), with the universes
  above. *Within the toolchain universe*: the C++ library (libc++ and
  libstdc++) and the unwinder (libunwind and libgcc_s). The prebuilt tools'
  many static copies of clang and LLVM are one `llvm-project` pin, so a
  pin-level check does not see them; only the binary-level inspection of
  4.2(b) does. *Across universes*: the 47 other SBOM names of 4.2(c), the
  Python bundle's zlib, OpenSSL, SQLite, expat and liblzma against the Debian,
  Alpine and Bazel copies, and Debian's zlib1g 1.2.13 (toolchain) against
  Bazel's zlib 1.3.2 (build graph, unlinked). If the rule covers only what we
  build and the toolchain, the baseline is the two toolchain pairs plus the
  cross-universe pairs between `build` and `toolchain`; if it covers the
  guests, add the 47.
- Scoping the Bazel side to the closure of products keeps unused modules
  (`boringssl`, `tcmalloc` that only `gloop` declares) from being flagged
  while they are not linked.

## 5. Recommended plan

Each slice starts with the failing test, shown before the change; tests run
in QEMU guests unless host-only (`HOST_ONLY_COMPATIBLE`) like the existing
`clang_tidy_inventory_test`. Step numbers are placeholders for the plan.

1. **25.160a: the one-copy check and its baseline.** Fixture test (above)
   fails; add `tools/sbom/one_copy.py`, `libraries.json`, the per-product
   `genquery`s and `one_copy_exceptions.json` with today's items, each
   naming the step that closes it. `sbom_test` stays green. Needs russ's
   answer on scope first (6.1). Cheap, and every later slice shows up in it.
2. **25.160b: `@llvm-project` pinned, nothing built from it but `Support`.**
   Failing test: a `cc_test` that links `llvm/Support/StringRef.h` and
   `Support` and runs in a guest (no repository yet). Add the 1.2 block to
   `MODULE.bazel`, the three flags to `.bazelrc`, the two stub repositories
   (an empty `cc_library` each; a test asserts they stay empty so no second
   zlib or zstd is hiding), and the one `pins.json` pin shared with
   `toolchain_runtime` (a test that the source tarball's tag matches the
   toolchain's). `bazel mod`/fetch cost: 160 MB. Record the cold and warm
   times of `Support` as measured here.
3. **25.160c: static clang-tidy from source, pinned flags, no tool swap
   yet.** Failing tests: (i) `//tools/llvm:clang-tidy --version` prints
   `22.1.8`; (ii) a fixture check registered through
   `ClangTidyModuleRegistry` (a `TransformerClangTidyCheck` with a rewrite,
   25.147's need) reports its diagnostic and fix-it. `-c opt` on those targets
   by a configuration transition; `--force_pic` measured separately. Ask
   russ before the first full build (3.2). Measure and record the real cold
   and warm numbers in this note.
4. **25.160d: swap the users, with goldens.** Failing test first: the
   existing `clang_tidy_inventory_test`, the style-matcher goldens
   (`tools/style_matchers`) and `style_fix` run against the from-source
   `clang-tidy`/`clang-query`/`clang-format`/`clang-apply-replacements` (query
   gets its `cc_binary` over `tool/ClangQuery.cpp`) and must produce
   byte-identical output to the prebuilt 22.1.8 over `//dcfs/...` and `tools/`
   (same source, same options: any difference is investigated). Then change
   `style_checks.bzl:193-212` and `tools/BUILD.bazel`, and drop the
   `libgcc_s`/`libstdc++`/`libz` `_runtime` files from those actions.
5. **25.160e: the in-process Tooling for 25.27a.** Failing test: a tiny
   `cc_binary` over `@llvm-project//clang:tooling` that parses a fixture and
   prints a node count. Unblocks the AST engine; no libclang `.so`.
6. **25.160f: retire the prebuilt clang-based tools.** Failing test:
   `extract_test` with the skip list gaining `clang-tidy`, `clang-query`,
   `clang-format`, `clang-apply-replacements`, `clang-include-cleaner`,
   `clangd`, `libclang-cpp` where `toolchains_llvm`'s template lets it
   (`KNOWN_NEEDED` lists them today because it symlinks them); record the
   refetch and disk saving; update README.md. `clangd` is not rebuilt (no
   target, nobody uses it).
7. **25.160g: cost levers, one by one.** Each a measured change with a before
   and after in this note's tables: `--force_pic`, prebuilt tablegen, the
   `AllTargetsCodeGens` patch. A carried patch needs russ's yes (6.5).
8. **25.160h: CI cache for the tools.** Failing: the `cold` workflow input
   exceeds its timeout with the tools in the graph; add the keyed cache
   entry; passes.
9. **Gate: the compiler from source (option B).** Not a step until russ
   decides (6.2). If yes, first a survey of hermetic-llvm and of a
   `cc_toolchain` over built compiler files, then slices per tool.

## 6. For russ

1. **Scope of the rule.** The 47 cross-ecosystem pairs are mostly the Debian
   NFS rootfs against Alpine's guests and host tools. Does "at most one copy
   of any library" cover guest userlands and host tools, or the libraries
   that are linked into or loaded by what we build and run on the host (the
   build graph and the toolchain)? Covering the guests means choosing one
   distribution for them, which also contradicts 2026-10-18's "I don't want
   to switch to compiling the kernel ourselves" and the use of prebuilt Alpine
   packages (`third_party/linux/README.md`) unless that statement is
   superseded.
2. **Compiler.** Tools only (A), or the compiler as well (B)? B is the only
   way to drop libstdc++, libgcc_s, zlib1g, libxml2, ICU and liblzma from the
   pinned inputs and the host-glibc requirement, but costs a custom toolchain
   (2.3).
3. **Budget.** A full tools build is about 8 to 23 CPU-hours as measured under
   load (3.2) and 3 to 5 GB of disk; may slice 25.160c run it once on this
   machine, and may CI hold the cache (3.5)?
4. **Plugin or static.** Recommended: our checks linked into our own
   `clang-tidy` (1.4).
5. **Carried patches** against the overlay (trim `AllTargetsCodeGens`, use
   prebuilt tablegen) would cut up to 20 % of the lines and about 5 % of
   the fastbuild CPU (both unmeasured estimates, 3.4). The alternative is
   an unpatched overlay and more CPU.
6. **clangd**: not moved (no upstream target; unused); it stays in the
   tarball, unreferenced, while `toolchains_llvm`'s template needs the
   symlink.

## 7. What I did not verify

- A link of `clang-tidy`, `clang-query` or `clang-format` from source, their
  behaviour, or that the overlay's objects survive the global
  `--linkopt -Wl,--fatal-warnings`.
- A full-closure compile: the CPU figures in 3.2 are extrapolations from one
  library and five translation units under load; the idle-host wall times are
  arithmetic, not measurements.
- The source tarball's `.sig`; the toolchain pin's own sha256 was not
  recomputed.
- Disk figures for the full build (3.3).
- Anything about hermetic-llvm beyond its README and BCR metadata.
- Python lock files beyond `tools/embeddings/requirements_lock.txt` (there
  are no others); the JDK, Go and Haskell binaries' bundled libraries.
- Whether `toolchains_llvm` 1.11.1 accepts a `bin/` without the clang-based
  tools (25.160f's test answers it).

## 8. Rulings (2026-10-24)

Compiler (6.2): option A, tools only (russ, 2026-10-24: "Ok to your
option A for now"), with hermetic-llvm still under discussion.

## Appendix: reproduction

The scratch workspace is not kept. It was the repository's `MODULE.bazel`
lines for `rules_python` (3.12 toolchain), `alpine_index`, `alpine_package`
for `alpine_patchelf`, `toolchains_llvm`, `llvm_distribution(@dcfs_llvm)` and
the `llvm.*` toolchain registration, a copy of `third_party/llvm` and
`third_party/alpine`, the block of 1.2, two `new_local_repository` stubs
named `llvm_zlib` and `llvm_zstd`, and this `.bazelrc`:

```
common --enable_bzlmod
common --downloader_config=tools/bazel_downloader.cfg
build --repo_env=BAZEL_DO_NOT_DETECT_CPP_TOOLCHAIN=1
build --copt -D_FILE_OFFSET_BITS=64
build --dynamic_mode=off
build --jobs=4
build --local_resources=cpu=4
build --local_resources=memory=20000
build --@llvm-project//third-party:llvm_enable_zlib=false
build --@llvm-project//third-party:llvm_enable_zstd=false
```

Commands:

```bash
bazel build @llvm-project//llvm:Support
bazel build --output_groups=compilation_prerequisites_INTERNAL_ \
    @llvm-project//clang:sema
bazel aquery --output=summary \
    'deps(@llvm-project//clang-tools-extra/clang-tidy:clang-tidy)'
# the command line that was then run by hand under /usr/bin/time:
bazel aquery --output=text \
    "mnemonic('CppCompile', inputs('.*/Sema/SemaExpr.cpp', @llvm-project//clang:sema))"
```

The CPU figure is the delta of `cutime + cstime` of the server in
`/proc/<pid>/stat` across the command.

Docs read before using the Bazel features above: the `aquery` page
(<https://bazel.build/query/aquery>: `--output=summary`, `mnemonic()`,
`inputs()`) and `--output_groups` in the command-line reference. The group
name `compilation_prerequisites_INTERNAL_` is in neither; I took it to be
the group behind `--compile_one_dependency` (not checked), which does not work
for files outside the main repository, and I found it by trying, so it may
change between Bazel versions.
