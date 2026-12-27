# libc++ and libc++abi built with MemorySanitizer

MemorySanitizer reports a read of memory nothing initialised, and it can only
know what instrumented code initialised: the C++ library has to be built with
`-fsanitize=memory` too, or every `std::string` it fills would read as
uninitialised. This directory builds libc++ and libc++abi that way, for
`--config=msan` only (`.bazelrc`, `build:msan`). Nothing built here is shipped.

## What it is

- The source is `@llvm-raw`, llvm-project 23.1.8, the tarball `MODULE.bazel`
  pins (sha256 there) and the one the toolchain's own release comes from, so
  the instrumented library is the same version as the headers every target
  compiles against. It is no new third-party source: `tools/sbom/pins.json`
  already lists `llvm-raw` under `pkg:github/llvm/llvm-project`.
- `llvm_raw.BUILD` is the build file of `@llvm-raw`'s root package (it used to
  say `# empty`). It holds two `cc_library` targets over the library sources:
  `c++_msan` (libcxx/src, with the shared headers of libc/ that
  `charconv.cpp` includes) and `c++abi_msan` (libcxxabi/src). They compile
  against the toolchain's own libc++ headers, so `__config_site` and the ABI
  settings are the release's, not a second set.
- libunwind stays the release's static library, uninstrumented: it writes
  only the unwinder's own state, and dcfs throws nothing.
- `msan_stdlib` is what `--custom_malloc` (set by `build:msan`) adds to every
  `cc_binary`. Its `-nostdlib++` keeps the toolchain's libc++ out of the
  link, so the binary has one libc++, the instrumented one; its `data`
  carries `llvm-symbolizer` to the tests' runfiles for the reports.

## What it costs

Building the two libraries is 100-odd compile actions, under a minute cold on
the remote executors, then cached. An MSan binary is about 3x slower and uses
2 to 3x the memory (the shadow, and origins with
`-fsanitize-memory-track-origins=2`).

## Settings

libc++ is built with the tree's `-fno-exceptions` (the global `--cxxopt`; it
builds and passes without exceptions); libc++abi is built with `-fexceptions`,
which it needs. dcfs's own code stays `-fno-exceptions` in every build. russ,
2026-12-20, asked "May it keep libc++'s own settings (exceptions on) in the
msan build?", chose "Yes, msan build only". The one-copy rule's record is the
`repository:llvm-raw` row of `tools/repo_shape_libraries.txt`: the libraries
are never shipped, and an msan binary has one libc++ (the toolchain's is kept
out of its link). Both targets are incompatible outside `--config=msan`, so
`tools/bazel build //...` analyses under every other build.

## What the msan build leaves out

Each exclusion names the row that lifts it.

- UML guests (F4005): the instrumented daemon dies in the MSan runtime's own
  start in a UML guest (msan_thread.cpp CHECK AddrIsInStack, before any dcfs
  code); the QEMU guests of the same tests run. The UML targets are
  incompatible under msan (`test/qemu/host_only.bzl`), so the exact-number
  rows of `cancel_test_uml` and `cancel_inventory_test_uml` have no msan rows
  and nothing is measured. The history gate runs a build named `msan`
  (`kPerBuilds`) only for a file that has rows for it.
- xfstests shard 5 on ext4 and btrfs (F1490): 3542 s against the guest's 3540 s
  under MSan (xfs shard 5: 2664 s), busy and not hung. The test is too slow for
  its class under MSan; both are incompatible under msan until shard 5 fits.
- `memory_test` runs under msan with `bytes-per-inode` and `second-tree` as
  expected skips (`expected_skips_msan`), as under ASan: the shadow changes the
  daemon's own bytes per entry (351 against the limit 256) and the growth of the
  halves. Its other verdicts pass.
- Third-party guest helpers are built without msan (`test/qemu/unsanitized.bzl`):
  MSan is sound in the daemon without instrumenting the separate processes
  that drive it.

## libfuse and numactl

None is built any more (F440): dcfs makes its own FUSE mount. libfuse was
built with `-fsanitize=memory` like the rest, and once crashed before `main`:
its dependency numactl set `numa_init` as DT_INIT through `-Wl,-init`, which
runs before the MSan runtime starts; a carried numactl patch dropped that.

## What it does not do

- It is not part of any shipped or default build.
