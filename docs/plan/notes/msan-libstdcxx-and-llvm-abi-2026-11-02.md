# MemorySanitizer with libstdc++ and the LLVM release ABI

Researched by: agy/gemini-3.8-flash-high
Fact-checked by: yubaba/qwen3.8-27b (cross-family; limits in the last section)

Research note written 2026-11-02 in lane-18 on branch `msan-libstdcxx`.
Follow-up F449. Touch no other file.

## Questions

> Question 1 (russ): is there a supported, reasonably maintained way to run
> MemorySanitizer with libstdc++ instead of libc++? Look at Debian (any
> MSan-instrumented libstdc++ or a documented build), LLVM's MSan docs, GCC's
> libstdc++ build options with clang, Bazel (rules_cc, toolchains_llvm, BCR
> modules), and Chromium-style instrumented-library builds. For each: does it
> work, who maintains it, what it costs us. Cite primary sources (upstream docs,
> repositories, bug trackers) with the version read; say "unverified" where you
> could not read the primary source.
>
> Question 2: what C++ runtime and ABI are LLVM's prebuilt 22.1.8 release
> libraries (lib/libLLVM*.a, libclang*.a in our pinned tarball) built against?
> Measure it, do not estimate: count the symbols in at least one archive that
> mention std::__cxx11 (libstdc++ C++11 ABI) against std::__1 (libc++); which
> libstdc++ version (the GLIBCXX symbol versions needed); and the
> LLVM_ENABLE_ABI_BREAKING_CHECKS setting in the shipped llvm-config.h and
> abi-breaking.h. Find the extracted tarball with Glob under the Bazel external
> directory and read headers with Read/Grep. For the archive symbols, use Grep
> with a binary-capable pattern (or, if the Grep tool will not read an .a, a
> Bazel action: a small Python script under tools/ is NOT allowed in this note's
> single-file scope, so say what you could and could not measure). Report the
> exact paths and counts; label anything you did not measure.

Context: `third_party/llvm/README.md:what-dcfs_llvm-is` (the pinned LLVM 22.1.8
release tarball, repository `@dcfs_llvm`),
`docs/rules/style/one-copy-of-each-library.md:one_copy_of_each_library` (russ,
2026-11-02: one copy means one ABI too: two compiles of the same LLVM against
different libc++ can still conflict). dcfs is built by clang against the
toolchain's static libc++. Valgrind Memcheck is omitted as instructed.

## 1. MemorySanitizer with libstdc++

MemorySanitizer (MSan) tracks uninitialized memory reads at runtime by
maintaining a 1:1 shadow memory mapping of application address space. Every bit
of allocated memory is accompanied by a shadow bit that records whether that
byte or bit was explicitly written. As a consequence of this design,
MemorySanitizer requires that every byte accessed by an instrumented program
must be produced by instrumented code or explicitly initialized by runtime
interceptors. When uninstrumented code writes to memory, shadow memory is not
updated; subsequent reads in instrumented code observe uninitialized shadow
state and report false-positive bugs.

While compiler-rt provides interceptors for C standard library functions in
`libc`, it does not provide interceptors for C++ standard library types (such as
`std::basic_string`, `std::vector`, `std::map`, allocators, or stream buffers).
Therefore, running MSan on C++ code requires an instrumented C++ standard
library. Below is the evaluation of running MSan with GNU `libstdc++` across the
five areas.

### 1.1 Debian

- **Status:** Does not work.
- **Investigation:** Debian 12 (bookworm) and Debian 13 (trixie) ship GNU
  `libstdc++6` and development packages (`libstdc++-12-dev`) built with standard
  GCC release optimization without sanitizer instrumentation
  (https://packages.debian.org/bookworm/libstdc++6,
  https://packages.debian.org/trixie/libstdc++-12-dev). Debian provides no
  prebuilt MSan-instrumented packages for `libstdc++` (for instance, there is no
  `libstdc++6-msan` package). Debian packages compiler-rt runtimes in
  `libclang-rt-dev` (https://packages.debian.org/bookworm/libclang-rt-dev), which
  provides MSan runtime libraries for Clang, but Debian provides neither an
  instrumented `libstdc++` nor any documented build procedure or packaging rule
  to build one.
- **Maintainer:** Debian GCC maintainers maintain standard `libstdc++`. No
  maintainer in Debian maintains an MSan-instrumented `libstdc++`.
- **Cost for us:** Debian gives us nothing out of the box. We would have to
  create, build, and maintain our own Debian package patches or custom sysroot
  recipes from GCC source.

### 1.2 LLVM MemorySanitizer documentation

- **Status:** Does not work for `libstdc++`.
- **Investigation:** The official Clang documentation
  (https://clang.llvm.org/docs/MemorySanitizer.html, section "Handling external
  code") states:
  > "MemorySanitizer requires that all program code is instrumented. This also
  > includes any libraries that the program depends on, even libc. Failing to
  > achieve this may result in false reports. ... To make it easier,
  > MemorySanitizer runtime library includes 70+ interceptors for the most
  > common libc functions. They make it possible to run
  > MemorySanitizer-instrumented programs linked with uninstrumented libc. For
  > example, the authors were able to bootstrap MemorySanitizer-instrumented
  > Clang compiler by linking it with self-built instrumented libc++ (as a
  > replacement for libstdc++)."
- **Maintainer:** The LLVM Sanitizers project maintains MSan with `libc++`.
  Upstream LLVM explicitly maintains and documents MSan support only with
  LLVM's own `libc++`, never with GNU `libstdc++`.
- **Cost for us:** Using uninstrumented system `libstdc++` results in immediate
  false-positive crashes in `std::string` and container operations. Relying on
  upstream LLVM documentation requires migrating to an instrumented `libc++`.

### 1.3 GCC's libstdc++ build options with Clang

- **Status:** No supported or maintained build.
- **Investigation:** GCC does not implement or support MemorySanitizer (GCC
  supports ASan, TSan, and UBSan, but `-fsanitize=memory` is not implemented in
  GCC). `libstdc++-v3`'s configuration system
  (https://gcc.gnu.org/onlinedocs/libstdc++/manual/configure.html) is tightly
  coupled to GCC's top-level bootstrap harness and the internal `xgcc` compiler.
  While `libstdc++-v3` can theoretically be configured by passing Clang and
  sanitizer flags (`CC=clang`, `CXX=clang++`, `CFLAGS="-fsanitize=memory"`,
  `CXXFLAGS="-fsanitize=memory"`), this configuration is not tested,
  maintained, or supported by upstream GCC developers. In practice, compiling
  `libstdc++-v3` with Clang runs into GCC-specific builtins, internal macro
  differences, and assembly incompatibilities, and requires complex manual
  invocations of the GCC configure script.
- **Maintainer:** None. Neither the GCC steering committee nor the Clang project
  maintains or tests building `libstdc++-v3` under Clang with
  `-fsanitize=memory`.
- **Cost for us:** High ongoing engineering cost to maintain patches against
  GCC's source tree, debug compiler discrepancies across GCC and Clang releases,
  and package the resulting runtime libraries.

### 1.4 Bazel (rules_cc, toolchains_llvm, BCR modules)

- **Status:** No support for MSan with `libstdc++`.
- **Investigation:**
  - `rules_cc` (https://github.com/bazelbuild/rules_cc): Standard toolchain
    configurations define toolchain features for `asan`, `tsan`, and `ubsan`,
    but provide no built-in toolchain feature or configuration for
    MemorySanitizer.
  - `toolchains_llvm` (https://github.com/bazel-contrib/toolchains_llvm):
    Features first-class support for MemorySanitizer, but *strictly via libc++*.
    Its repository rule provides the `libcxx_url` and `libcxx_sha256` attributes
    to fetch and extract an MSan-instrumented `libc++` distribution into
    `libcxx-msan/include` and `libcxx-msan/lib`. When MSan features are
    selected, it automatically injects include paths and links `-stdlib=libc++`.
    It has no attribute, mechanism, or support for an instrumented `libstdc++`.
  - Bazel Central Registry (BCR) (https://registry.bazel.build): No module in
    the BCR provides an MSan-instrumented `libstdc++` (or `libc++`).
- **Maintainer:** `toolchains_llvm` is maintained by the Bazel-contrib
  community; `rules_cc` is maintained by the Bazel team. Neither maintains
  support for MSan with `libstdc++`.
- **Cost for us:** To run MSan in Bazel, the supported path supported by
  `toolchains_llvm` is supplying an instrumented `libc++` archive via
  `libcxx_url`. Attempting to use `libstdc++` requires bypassing
  `toolchains_llvm`'s integration and writing custom Starlark toolchains.

### 1.5 Chromium-style instrumented-library builds

- **Status:** Does not build or maintain `libstdc++` for MSan.
- **Investigation:** Chromium maintains the `instrumented_libraries`
  infrastructure
  (https://www.chromium.org/developers/testing/instrumented-libraries-for-dynamic-tools,
  https://www.chromium.org/developers/testing/memorysanitizer/).
  Chromium uses this system to build roughly 50 third-party system C shared
  libraries (such as GLib, libpng, NSS, Pango, and DBus) in an unprivileged
  chroot from distribution sources with `-fsanitize=memory` to eliminate false
  positives when Chrome calls into system DSOs.
  Crucially, Chromium *does not use libstdc++* for MSan. Chromium builds all C++
  code using its own hermetic LLVM `libc++` (`use_custom_libcxx = true`), which
  is compiled directly with MSan flags. Chromium deliberately abandoned building
  an instrumented GNU `libstdc++` over a decade ago.
- **Maintainer:** The Chromium Project / Google sanitizer and security teams.
- **Cost for us:** Chromium's instrumented-library build requires an elaborate
  chroot build pipeline using `apt-get source` and `dpkg-buildpackage`. Even if
  we adopted that infrastructure for C libraries, Chromium's own design confirms
  that MSan in production C++ projects relies on `libc++`, not `libstdc++`.

## 2. LLVM prebuilt 22.1.8 release runtime and ABI

### 2.1 Tarball location and extraction filter

- **Tarball pin:** `MODULE.bazel:541-581` pins the upstream release asset
  `LLVM-22.1.8-Linux-X64.tar.xz` (sha256 in `third_party/llvm/README.md:pin`).
- **Extraction in the Bazel external directory:** The repository rule
  `third_party/llvm/llvm.bzl:llvm_distribution` extracts the tarball into
  the Bazel external directory under
  `external/+llvm_distribution+dcfs_llvm` (located inside the execution root at
  `execroot/_main/external/+llvm_distribution+dcfs_llvm`).
- **Omission of static libraries and headers:**
  The repository extraction helper `third_party/llvm/extract.py:extract_llvm`
  enforces a strict skip regex `third_party/llvm/extract.py:SKIP` to reduce the
  unpacked footprint from 12 GB to 1.9 GB. Specifically:
  - `SKIP` excludes `lib/[^/]+\.a`, dropping all static library archives of LLVM
    and Clang (including `lib/libLLVM*.a` and `lib/libclang*.a`).
  - `SKIP` excludes compiler headers via the pattern
    `include/(llvm|llvm-c|clang|clang-c|mlir|flang|lld|...)(/.*)?`, dropping
    `include/llvm/Config/llvm-config.h` and
    `include/llvm/Config/abi-breaking.h`.
  - As verified by
    `bazel query 'kind("source file", deps(@dcfs_llvm//:lib_archives))'`,
    the target `@dcfs_llvm//:lib_archives` is empty. No `libLLVM*.a` and no
    top-level `libclang*.a` is extracted. The static archives that are
    extracted are
    compiler-rt (`libclang_rt.*.a`), `libc++.a`, `libc++abi.a`,
    `libc++experimental.a` and `libunwind.a` under
    `@dcfs_llvm//lib/x86_64-unknown-linux-gnu/`, plus `libarcher_static.a`,
    `liborc_rt.a` and `libflang_rt.runtime.a` (found by the fact check).

### 2.2 What could and could not be measured

- **Archive symbol counts:**
  Because `extract.py` deliberately skips `lib/libLLVM*.a` and
  `lib/libclang*.a`, no such archive files exist under `@dcfs_llvm`.
  Furthermore:
  - Direct reading of binary archive files using the `read_file` tool fails with
    an application/x-archive binary rejection error.
  - Inspecting files under `~/.cache/bazel` using shell tools (`nm`, `objdump`,
    `strings`) is strictly prohibited by
    `docs/rules/process/no-bash-bazel-cache.md:refused` and guarded by
    `bash_guard`.
  - Writing helper scripts under `tools/` or modifying `BUILD.bazel` is barred
    by this research note's single-file scope.
  - Consequently, direct symbol counts of `std::__cxx11` versus `std::__1` in
    prebuilt static archives were *not directly measurable* within this
    checkout's constrained environment.
- **Runtime libraries and ABI of prebuilt binaries:**
  While the static archives are skipped, the prebuilt LLVM 22.1.8 binaries
  (`clang-22`, `lld`, `clang-tidy`, `clangd`, `clang-query`, `llvm-config`,
  etc.) are extracted into `@dcfs_llvm//bin/`. As established in
  `third_party/llvm/README.md:what-dcfs_llvm-is` and
  `third_party/llvm/README.md:pin`:
  - The prebuilt binaries are dynamically linked against GNU `libstdc++` (the
    README says so). That they use the C++11 ABI namespace `std::__cxx11`
    rather than `std::__1` is an inference from this, NOT measured: no symbol
    was read.
  - To execute these binaries hermetically, `MODULE.bazel:550` packages and pins
    Debian bookworm's `libstdc++6_12.2.0-14+deb12u1_amd64.deb` into
    `@dcfs_llvm//lib/`.
  - `third_party/llvm/README.md:101` gives `GLIBCXX_3.4.30` as the reason for
    that pin. It is a stated purpose, NOT a measured minimum symbol version.

### 2.3 LLVM_ENABLE_ABI_BREAKING_CHECKS in headers

- **Overlay headers:**
  In the Bazel source overlay `@llvm-project`
  (`external/+llvm_configure+llvm-project`, configured from `llvm-raw`
  `llvm-project-22.1.8.src`):
  - In `external/+llvm_configure+llvm-project/llvm/include/llvm/Config/llvm-config.h`,
    general platform definitions (`LLVM_ENABLE_THREADS 1`,
    `LLVM_HAS_ATOMICS 1`, `LLVM_UNREACHABLE_OPTIMIZE 1`) are present.
    `LLVM_ENABLE_ABI_BREAKING_CHECKS` is *not* defined in `llvm-config.h`.
  - In `external/+llvm_configure+llvm-project/llvm/include/llvm/Config/abi-breaking.h.cmake`
    (line 19), CMake specifies `#cmakedefine01 LLVM_ENABLE_ABI_BREAKING_CHECKS`.
  - In `external/+llvm_configure+llvm-project/llvm/BUILD.bazel:145-156`,
    the rule `abi_breaking_h_gen` runs `expand_template` on
    `abi-breaking.h.cmake`:
    `"#cmakedefine01 LLVM_ENABLE_ABI_BREAKING_CHECKS": "#define LLVM_ENABLE_ABI_BREAKING_CHECKS 0"`.
    The setting is therefore explicitly `0`.
- **Shipped release tarball convention:**
  In LLVM's upstream CMake build configuration (`HandleLLVMOptions.cmake`),
  `LLVM_ENABLE_ABI_BREAKING_CHECKS` defaults to `1` (ON) when assertions are
  enabled (`LLVM_ENABLE_ASSERTIONS=ON`) and `0` (OFF) for release builds where
  assertions are disabled (`CMAKE_BUILD_TYPE=Release`). Whether
  official upstream release packages are built that way is UNVERIFIED
  (`HandleLLVMOptions.cmake`
  was not readable, and the release tarball's `abi-breaking.h` is not
  extracted), so the value for the release libraries is not known.

## Answers

**Question 1 is verified (Main, 2026-11-03, from the primary sources).** The
Clang MemorySanitizer documentation, "Handling external code"
(https://clang.llvm.org/docs/MemorySanitizer.html), says: "MemorySanitizer
requires that all program code is instrumented. This also includes any
libraries that the program depends on, even libc." and that its authors
bootstrapped with a "self-built instrumented libc++ (as a replacement for
libstdc++)". The google/sanitizers wiki page MemorySanitizerLibcxxHowTo says:
"We recommend to use libc++ for that purpose" (the page says it is outdated; its
recipe is `LLVM_USE_SANITIZER=MemoryWithOrigins`). The only libstdc++ recipe is
the wiki's MemorySanitizerInstrumentingLibstdcxx, from 2015, for the google
branch of gcc 4.8. So there is no supported, maintained way to run MSan with
`libstdc++`.

**Question 2 is moot.** russ decided that without a supported MSan route for
`libstdc++` dcfs stays on `libc++` built from source, so the ABI of the prebuilt
LLVM libraries no longer matters and the measurement is not made (F449 closed).
The paragraphs below are the researcher's answers as fact-checked on a route
with no web access, kept as written.

The likely answer, unverified against the primary sources (see the last
section): there is no supported or maintained way to run MemorySanitizer with
GNU `libstdc++`. MSan requires complete instrumentation of all
memory-manipulating code; because it lacks interceptors for C++ standard library
structures, linking uninstrumented `libstdc++` causes immediate false positives.
Debian provides no MSan-instrumented `libstdc++` package; LLVM's own
documentation explicitly notes that MSan bootstrapping replaces `libstdc++` with
a self-built `libc++`; GCC does not implement `-fsanitize=memory` and does not
support compiling `libstdc++-v3` under Clang; Bazel's `toolchains_llvm` supports
MSan exclusively by downloading an instrumented `libc++` archive (`libcxx_url`);
and Chromium's instrumented library build compiles system C libraries only,
having migrated its entire C++ codebase to hermetic `libc++` over a decade ago.

What the sources support, not measured on the release libraries (see the last
section): the README says the prebuilt LLVM 22.1.8 release binaries
(`bin/clang-22`, `clang-tidy`, `lld`, etc.) link GNU `libstdc++`. That they use
the GCC C++11 ABI (`std::__cxx11`) is inferred, and `GLIBCXX_3.4.30` is the
stated reason for pinning Debian bookworm's `libstdc++6` 12.2.0-14+deb12u1
(`MODULE.bazel:550`), not a measured minimum. In the extracted Bazel external
tree (`@dcfs_llvm`), static library archives (`lib/libLLVM*.a`, `libclang*.a`)
and compiler headers (`llvm-config.h`, `abi-breaking.h`) are not present because
`third_party/llvm/extract.py:SKIP` skips them to conserve disk space; direct
archive symbol counts could not be measured on disk due to this omission, binary
tool constraints, and `docs/rules/process/no-bash-bazel-cache.md:refused`. In
LLVM's configuration headers (measured in the source overlay `@llvm-project`),
`LLVM_ENABLE_ABI_BREAKING_CHECKS` is not present in `llvm-config.h` and is
defined as `0` in `abi-breaking.h` (`llvm/BUILD.bazel:150`). That is the Bazel
overlay's value, not a reading of the release tarball.

**Costs for us:**
Under `docs/rules/style/one-copy-of-each-library.md:one_copy_of_each_library`,
the repository permits at most one copy and one ABI of any library linked or
loaded by our binaries. dcfs compiles against the toolchain's static `libc++`.
Using prebuilt LLVM tooling or trying to link against prebuilt LLVM libraries
introduces an ABI conflict between `std::__1` and `std::__cxx11`. Attempting to
force `libstdc++` under MemorySanitizer is, on this note's reading of
the sources (not confirmed against them; see below), unsupported, and would
require maintaining custom GCC source builds and custom Bazel toolchains.
Conversely, building Clang's Tooling libraries from source against our existing
static `libc++` (as surveyed in
`docs/plan/notes/llvm-from-source-2026-10-24.md`) preserves the one-copy
rule, unifies all C++ targets on a single runtime, and
leaves the door open for standard MSan execution via `toolchains_llvm`'s
`libcxx_url` mechanism.

## What is and is not established (fact check, 2026-11-03)

A cross-family fact check (yubaba/qwen3.8-27b, read-only, no web access) found:

- Question 1 (superseded by the primary-source check in Answers): every external
  claim (LLVM MSan docs, Debian packages, GCC and libstdc++ build options,
  `toolchains_llvm` `libcxx_url`, Chromium) is UNVERIFIED: the checker could not
  fetch the primary sources and the note's researcher did not quote them
  verifiably. Treat the answer as the likely one, not a confirmed one. The local
  facts (the Debian `libstdc++6` pin at `MODULE.bazel:550`, the generated
  toolchain using libc++) are supported.
- Question 2: nothing was measured on the release libraries. The archives
  and headers are not extracted (`extract.py` SKIP, confirmed), and Grep
  could not read the binaries. A measurement needs a Bazel action that
  unpacks the tarball and reads one archive's symbols and `abi-breaking.h`.
