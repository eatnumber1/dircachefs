---
id: rule-gpl-no-linking
kind: local
mechanized: //tools:gpl_link_test
audience: [author, style-review, correctness]
strength: rule
section: gpl-no-linking
order: 10
layout: block
title: No AGPL, and no GPL beyond the ledger, is linked
index: style
index_order: 585
index_text: A shipped binary links no AGPL and no GPL that `tools/licenses_violations.txt` does not list (russ, 2026-11-01: "GPL code is fine as long as we don't link against it"); every external repo or target declares its licence in `tools/licenses.json` and `//tools:gpl_link_test` walks the link inputs; static GPL and LGPL linking is a violation (LGPL: russ, 2026-11-02, "fails if any LGPL library gets linked in a static build"), listed in the ledger for now (russ, 2026-11-18: "keep a ledger of them").
---

**No AGPL, and no GPL that the ledger below does not list, is linked into a
shipped binary** (russ, 2026-11-01: "GPL code is fine as long as we don't link
against it. LGPL and MIT are fine. As long as the no-linking GPL rule holds,
then we can use all of them. If you use GPL software, add a test that fails if
our code links against it. Same goes for xfstests or any other GPL software we
use.").

`//tools:gpl_link_test` enforces it: it walks the link inputs of every
shipped binary (the `cc_binary` rules that are not `testonly`, named in the
`SHIPPED_BINARIES` list of `tools/BUILD.bazel`, which the link-inputs
genqueries are built from) and checks every label against `tools/licenses.json`.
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
(declare it); a declared AGPL id is a failure, and so is a declared GPL or
LGPL id that the ledger below does not list, the only GPL id that needs no
row being
`GPL-2.0 WITH Linux-syscall-note` (the kernel UAPI headers, included at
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

**The ledger** (russ, 2026-11-18: "Ignore GPL and LGPL static linking
violations for now, but keep a ledger of them. We will need to address them
later."). That LGPL linked into a static build is a violation is russ's
earlier ruling (russ, 2026-11-02, row F437: "Let's add a test that fails if
any LGPL library gets linked in a static build."). What follows is a reading
of the 2026-11-18 words, not russ's words (the first clause follows row
F1073's slice (e), "so a new one fails until it is added"; the rest is
Church's reading, 2026-11-18): a new link of GPL or LGPL code is admitted by
a row, AGPL (which the ruling does not name) still fails, and the list is
meant to shrink as the rows' work lands.
Until then (russ: "for now"), GPL and LGPL code linked statically into a shipped
binary is a violation that is listed, not failed. `.bazelrc` sets
`--dynamic_mode=off`, so every Bazel `cc_library` a shipped binary reaches is
linked statically, and each declared LGPL id (libfuse `lib/`, libnuma) or GPL id
(not AGPL, and not the kernel UAPI id) in the walk of that binary is a
violation. The ledger is `tools/licenses_violations.txt`, one row per (binary,
library, licence) with the reason and the F number of the row that removes it,
and `//tools:gpl_link_test` keeps it current both ways: a violation with no row
fails ("add it to the ledger"), and a row whose violation no longer occurs fails
("remove it"). Each binary is walked on its own (`link_inputs_*` genqueries,
one per `SHIPPED_BINARIES` entry), because a row names the binary. LGPL linked
dynamically is not a violation and is not listed (`main` uses the host's glibc
dynamically).

glibc is a sysroot input with no Bazel label, so the label walk cannot see it,
and it is never admitted (russ, 2026-12-19, F1627: one binary ships, glibc
linked dynamically and everything else static). Every shipped `cc_binary` whose
rule asks for `fully_static_link` or `-static` takes the sysroot's `libc.a` and
fails (`static_glibc_problems`), and a ledger row for glibc is refused. The
fully static builds (`//dcfs:main_static`, `//test/qemu:pressure_probe`, the
`tools/kernel_bugs` helpers) are `testonly`: the QEMU initramfs and the tests
use them, and they are not shipped. That check reads the BUILD text (a literal
`cc_binary(` rule, as the shipped-binaries walk does), so a binary that gets
its static link from a macro or a flag set elsewhere is not seen.
**The start-up objects of a dynamic glibc program are outside the ruling.** A
dynamic link still takes three files of glibc's `libc6-dev` from the sysroot
statically: the start-up objects `Scrt1.o`, `crti.o` and `crtn.o`, which any
dynamic glibc program contains. Asked on 2026-12-19 how they should be treated
under the 2026-11-02 ruling, russ chose "Allowed as they are": they need no
ledger row, and the allowance does not rest on a link exception.
`//tools:sysroot_objects_test` shows that no sysroot object defining a global
or weak symbol beyond those of `tools/sysroot_objects.txt` is linked into any
shipped binary, so such a new object fails the build; an object with no global
symbol (`crtn.o`) is not seen by it and rests on the linker trace of
2026-12-19 (`bazel build //dcfs:main --linkopt=-Wl,--trace`). docs/licenses.md
says what the files are.

`//tools:shipped_glibc_test` reads the shipped `//dcfs:main` itself: its only
dynamic dependencies are glibc's libraries, and its highest `GLIBC_` symbol
version is the stated floor.
