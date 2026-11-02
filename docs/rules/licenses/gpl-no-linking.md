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
shipped binary (the `cc_binary` rules that are not `testonly`, found by a
walk of the BUILD files, so a new one is walked without an edit to the list)
and checks every label against `tools/licenses.json`. The walk is `deps()` of
each binary, a conservative superset of the actual link inputs. A label with
no declared licence is a failure (declare it); a declared GPL or AGPL id is
a failure, the only allowed GPL id being `GPL-2.0 WITH Linux-syscall-note`
(the kernel UAPI headers, included at compile time, never linked). GPL
software that is used but not linked (xfstests, gawk, the libfuse tests) is
declared in the table too, so the test fails if it ever becomes a link
input.

To declare a licence, add a line to the `decl` of `tools/licenses.json`: a
label prefix (a repository, or a target or file of a repository that mixes
licences: libfuse's `lib/` is LGPL-2.1-only while `include/fuse_kernel.h` is
BSD-2-Clause and `util/` and `test/` are GPL-2.0-only) and the SPDX id, read
exactly as `docs/licenses.md` reads it. The longest matching prefix wins. A
label that carries no linked code (build configuration, generated headers, a
data dependency that is exec'd at runtime, not linked) goes in `exempt` with
the reason.
