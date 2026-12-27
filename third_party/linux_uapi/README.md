# linux_uapi: the kernel's FUSE protocol header

Why: dcfs speaks the FUSE protocol itself (row F440;
`docs/plan/notes/own-fuse-protocol-2026-12-19.md`, section 2.1), and
`//fusewire:fuse_wire` reads and writes the structs of
`include/uapi/linux/fuse.h`. The sysroot's copy (`linux-libc-dev` 6.12.107,
protocol 7.41) lacks `FUSE_COPY_FILE_RANGE_64` (7.45), which the 6.18 and
newer kernels send, and the FUSE over io_uring structs (7.42); libfuse's copy
(`fuse_kernel.h`, 7.45) leaves with libfuse. So the header of the newest
tested kernel is pinned here, and the protocol minor dcfs speaks moves only
by an edit of this pin, never as a side effect of moving the latest kernel
(`@linux_latest_tarball`).

What is here: `BUILD.bazel`, whose `:fuse_h` puts the pinned file at
`include/linux/fuse.h`; `//fusewire:linux_uapi_fuse` is the library over it,
with `include` on the includer's include path, so `#include <linux/fuse.h>` in a
target that depends on it finds this copy before the sysroot's. Both define the
guard `_LINUX_FUSE_H`, so a translation unit that includes the sysroot's first
gets the older one: `fusewire/fuse_wire.cc` checks `FUSE_KERNEL_MINOR_VERSION`
with a `static_assert`.

## Licence

Line 1 of the file: `SPDX-License-Identifier: ((GPL-2.0 WITH
Linux-syscall-note) OR BSD-2-Clause)`. dcfs elects BSD-2-Clause, which the
dual licence offers, as it does for libfuse's `fuse_kernel.h`
(`tools/licenses.json`, `docs/licenses.md` section 3). The header holds
structs and constants and no functions; it is used unmodified, with its
licence header and copyright notice kept.

## Pin

- Version: Linux v7.3, protocol 7.46 (`FUSE_KERNEL_MINOR_VERSION`).
- URL: `https://raw.githubusercontent.com/torvalds/linux/v7.3/include/uapi/linux/fuse.h`
  (`MODULE.bazel`, `linux_uapi_fuse_h`).
- sha256: `51b9f0f650fbfe85e93949eb499691b14f90336dada852258f22f680b2f37dd1`.
- How the sha256 was obtained (2026-12-19): `sha256sum` of the file
  downloaded from that URL, which equals the sha256 of the file at Linux
  v7.3-rc7 (`git show v7.3-rc7:include/uapi/linux/fuse.h` in a clone of the
  kernel) and at the stable tag v7.3.9 (the second URL, git.kernel.org's
  stable tree), the release `@linux_latest_tarball` builds the latest guest
  kernel from: the header did not change between them.

## Checked against the kernels

`//fusewire:fuse_layout_test` compares what `fusewire/fuse_layout_facts.inc`
lists (the structs, fields, opcodes and flags `//fusewire:fuse_wire` uses) in
this header with the same facts in the `include/uapi/linux/fuse.h` of each
kernel the repository builds, read out of its pinned tarball (`:fuse_h_6_12`,
`:fuse_h_6_18`, `:fuse_h_latest`). A kernel bump so re-checks itself.
`:pin_is_newest_kernel` fails the build if this header is not byte for byte the
newest built kernel's: they are the same file today (v7.3 and v7.3.9, protocol
7.46), and a bump of the latest kernel to a changed header is a bump of this
pin.

## Updating the pin

1. Pick the tag of the newest tested kernel (`@linux_latest_tarball` in
   `MODULE.bazel`) and read the new protocol minor's changes in the header's
   changelog comment.
2. Change the URL's tag and the `sha256` (download the file and
   `sha256sum` it) in `MODULE.bazel`, and the version here and in
   `docs/rules/licenses/_sections.md` (then `tools/bazel run //tools:rules_gen
   -- --write`); check that line 1 still states the same licence.
3. Raise the `static_assert` in `fusewire/fuse_wire.cc` to the new minor and run
   `//fusewire:fuse_wire_test` and the guest tests that use
   `//fusewire:fuse_wire`.
