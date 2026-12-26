---
id: rule-no-raw-syscalls
kind: local
mechanized: //tools:style_checks_test
audience: [author, style-review]
strength: rule
section: 1.5
order: 30
layout: block
title: No raw syscalls
index: code
index_order: 160
index_text: No raw syscalls anywhere (russ, 2026-10-07: a firm rule); one thin wrapper per syscall, named for its manpage.
---

No raw syscalls anywhere: call the `syscalls::` wrappers
(`bedrock/syscalls.h`, `Backing*` for the backing filesystem), no
`std::filesystem` or file stream; add a missing wrapper, never go around it.

<!-- background -->

**No raw syscalls anywhere** (russ, 2026-10-07: a firm rule). Syscalls go
through `bedrock/syscalls.h` (and, for the backing filesystem, its `Backing*`
twins in `bedrock/backing_syscalls.h`), where the failure is handled and
converted into a `Status`: no call of a libc syscall wrapper outside
`bedrock/syscalls.cc`, `bedrock/syscalls_process.cc`, `dcfs/syscalls_flock.cc`
and `dcfs/syscalls_timerfd.cc` (after step 25.41, outside `RealSyscalls`'s
library, with no exceptions), in production code, tests, `dcfs/testonly/`,
`bench/`, any C++ in `tools/` and any C++ under `test/qemu/` (orchestrator
ruling, 2026-10-18, from the 17.6 style review); and no `std::filesystem` or
file stream (`std::ifstream`, `std::ofstream`, `std::fstream`), which open and
walk files behind the wrappers (`bedrock/testonly/files.h` has
`ReadFileToString`, `ListDirectory`, `ListTree`, `RemoveAll` and `FileSize`
over them). A test calls the `Backing*` functions for a backing file or name,
the `syscalls::` wrappers for the rest (a thin function that has a `Backing*`
twin is refused there too, 1.6b), and checks them with
`ASSERT_OK`/`ASSERT_OK_AND_ASSIGN`, or `.IgnoreError()` where failure is
irrelevant; a missing wrapper is added to `syscalls.h`, not worked around. The
`-Wl,--wrap` fakes of a `*_test.cc` define `__wrap_name` and call
`__real_name`, which are not calls of the libc name. Two exceptions, not
judged: `tools/base/fhtest.c` is a copy of fuse-generation-qemu's
`guest/fhtest.c` kept in sync by hand (third-party code, never restyled) and
`tools/base/testutil.c` is a C program for the guest, kept in C alongside it;
neither can use the C++ wrappers; and `tools/banned_symbols_fixture.cc` makes
banned calls on purpose.

The check is the matcher `tools/style_matchers/raw_syscall.query`
(F1572), run by `//tools:style_checks_test` over every C++ file a build
compiles. It judges by the callee, not by text: any mention of a function
with C linkage whose name is in `tools/raw_syscalls_names.txt` is a raw
syscall, also one declared `extern "C"` inside a namespace (it is the same
entity as the global one), wherever it is declared (a
system header, or a file of the repository: glibc declares `capget` in no
header, so `bedrock/syscalls.cc` declares it itself): a call, `::name(`, an
unqualified call, one in a lambda, an initializer or a template, and a
function's address taken or passed. So is a declaration of such a function
outside the wrapper files: it is the first step of a bypass. An overload of a
thin name that `bedrock/backing_syscalls.h` declares in `dcfs::syscalls` on
`BackingFd` or `BackingDirFd`, and a function of C++ linkage that shares a
libc name, are not libc, so the header needs no exemption and is judged like any
other file. The matcher also reports `std::filesystem`, the file streams and
`absl::Now`. The names in the matcher and in the file are one list kept in
two places; `//tools:style_checks_test` fails when they differ. Its findings
that predate the matcher are in `tools/style_checks_allow.txt`, which only
shrinks.

What it does not see: code the build's configuration does not compile (an
`#if` arm that is off), a macro defined and never expanded, a C file and a C++
file no build compiles (the fixtures of the matchers' and other tests, whose
raw calls run nowhere), and a name not in the list. `remove` is not a listed
name (the file calls are `unlink` and `unlinkat`).
