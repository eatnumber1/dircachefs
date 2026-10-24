---
id: rule-no-raw-syscalls
kind: local
mechanized: //tools:raw_syscalls_test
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

**No raw syscalls anywhere** (russ, 2026-10-07: a firm rule). Syscalls go
through `dcfs/syscalls.h` (and, for the backing filesystem, its door-guarded
twins in `dcfs/backing_syscalls.h`), where the failure is handled and
converted into a `Status`: no call of a libc syscall wrapper
outside `dcfs/syscalls.cc`, `dcfs/syscalls_process.cc` and
`dcfs/syscalls_flock.cc` (after step 25.41,
outside `RealSyscalls`'s library, with no exceptions), in production code,
tests, `dcfs/testonly/`, `bench/`, any C++ in `tools/` and any C++ under
`test/qemu/` (orchestrator ruling, 2026-10-18, from the 17.6 style review);
and no `std::filesystem` or file stream (`std::ifstream`, `std::ofstream`,
`std::fstream`), which open and walk files behind the wrappers
(`dcfs/testonly/files.h` has `ReadFileToString`, `ListDirectory`, `ListTree`,
`RemoveAll` and `FileSize` over them). A test calls the `backing::`
functions for a backing file or name, the `syscalls::` wrappers for the rest
(a thin function that has a `backing::` twin is refused there too, 1.6b), and
checks them with `ASSERT_OK`/`ASSERT_OK_AND_ASSIGN`, or
`.IgnoreError()` where failure is irrelevant; a missing wrapper is added to
`syscalls.h`, not worked around.
The `-Wl,--wrap` fakes of a `*_test.cc` define `__wrap_name` and call
`__real_name`, which are not calls of the libc name. Two exceptions, not
scanned: `tools/fhtest.c` is a copy of fuse-generation-qemu's
`guest/fhtest.c` kept in sync by hand (third-party code, never restyled) and
`tools/testutil.c` is a C program for the guest, kept in C alongside it;
neither can use the C++ wrappers; and `tools/banned_symbols_fixture.cc`
makes banned calls on purpose. `//tools:raw_syscalls_test` enforces the rule
over `dcfs/`, `dcfs/testonly/`, `bench/` and `test/qemu/` (`test/qemu/`
from 25.34;
names in
`tools/raw_syscalls_names.txt`). It cannot catch a call through a macro or
function pointer, a name not in the list, a stream or filesystem type named
without `std::`, a raw string literal containing a quote, or a local
function that shares a name (a false positive: rename it); `remove` is not a
listed name, because it would flag the `std::remove` algorithm (the file
calls are `unlink` and `unlinkat`).
