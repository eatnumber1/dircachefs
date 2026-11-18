---
id: rule-gpl-no-linking
kind: local
mechanized: //tools:gpl_link_test
audience: [author, style-review, correctness]
strength: rule
section: gpl-no-linking
order: 10
layout: block
title: GPL is never linked
index: style
index_order: 585
index_text: GPL code is never linked into a shipped binary (russ, 2026-11-01: "GPL code is fine as long as we don't link against it"); every external repo or target declares its licence in `tools/licenses.json` and `//tools:gpl_link_test` walks the link inputs.
---

**GPL is never linked into a shipped binary** (russ, 2026-11-01: "GPL code
is fine as long as we don't link against it. LGPL and MIT are fine. As long
as the no-linking GPL rule holds, then we can use all of them. If you use
GPL software, add a test that fails if our code links against it. Same goes
for xfstests or any other GPL software we use.").

`//tools:gpl_link_test` enforces it: it walks the link inputs of every
shipped binary (the `cc_binary` rules that are not `testonly`, named in the
`SHIPPED_BINARIES` list of `tools/BUILD.bazel`, which the link-inputs
genquery is built from) and checks every label against `tools/licenses.json`.
The test also checks that list against a walk of the BUILD files, so a new
binary that is not added to the list fails loudly. The walk matches the
literal `cc_binary(` in `BUILD` and `BUILD.bazel` files only, so a
macro-generated binary (such as `test/qemu/qemu_cc_test.bzl`) or a
`BUILD.<name>` overlay is invisible to it, and non-`testonly` `sh_binary` and
`py_binary` rules and the guest images are not walked (fine for a link rule);
the authoritative model is
`bazel query 'attr(testonly, 0, kind(cc_binary, //...))'`. The walk is
`deps()` of each binary, a conservative superset of the actual link inputs.
A label with no declared licence is a failure
(declare it); a declared GPL or AGPL id is a failure, the only allowed GPL id
being `GPL-2.0 WITH Linux-syscall-note` (the kernel UAPI headers, included at
compile time, never linked). GPL software that is used but not linked
(xfstests, gawk, the libfuse tests) is declared in the table too, so the test
fails if it ever becomes a link input.

To declare a licence, add a line to the `decl` of `tools/licenses.json`: a label
prefix (a repository, or a target or file of a repository that mixes licences:
libfuse's `lib/` is LGPL-2.1-only while `include/fuse_kernel.h` is BSD-2-Clause
and `util/` and `test/` are GPL-2.0-only) and the SPDX id, read exactly as
`docs/licenses.md` reads it. The longest matching prefix wins. The blanket
`@@//` PolyForm-Noncommercial-1.0.0 (russ, 2026-11-18,
`docs/rules/licenses/spdx-licenses.md`) covers the GPL-derived first-party files
(`third_party/e2fsprogs/mke2fs.conf`, the `third_party/*` patches,
`dcfs/syscalls.h`'s `struct linux_dirent64`, per `docs/licenses.md`): they are
not link inputs today, but one that becomes a link input resolves
PolyForm-Noncommercial-1.0.0 unless it is declared specifically. A label that
carries no linked code (build configuration, generated headers, a data
dependency that is exec'd at runtime, not linked) goes in `exempt` with the
reason.