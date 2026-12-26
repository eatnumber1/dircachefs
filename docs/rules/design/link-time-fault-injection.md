---
id: rule-link-time-fault-injection
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: link-time-fault-injection
order: 10
layout: block
title: Syscall fault injection stays link-time
index: code
index_order: 200
index_text: Syscall fault injection stays link-time (russ, 2026-10-16: "I agree. Revert it.").
---

A test must inject a syscall failure with a `--wrap` fake. Each syscall library
must be a separate Bazel target.

<!-- background -->

On 2026-10-12 russ approved replacing the link-time `-Wl,--wrap` fakes with
an injected virtual `Syscalls` class; the
implementation (one 90-method interface over the backing, process-local
and process-control calls, a global `RealSyscalls::Default()` beside the
injected instance, test fakes as virtual-inheritance mixins) was reverted
before it merged, on russ's
agreement ("I agree. Revert it."). Reasons: it collapsed the four syscall
libraries whose split lets the build graph prove that only `backing.cc`
reaches the backing filesystem (russ, 2026-10-09: "Keep it. Mechanical
invariant enforcement is more valuable."); it left two ways to call a
syscall; virtual inheritance is what Google style discourages; and
`--wrap` works (the 49-site fault sweep). The work is kept, unpushed, on
the `attic/virtual-syscalls` branch of the lane-1 checkout. If a concrete
limit of `--wrap` bites (a call inside one object file, link-time
optimisation, target proliferation that hurts), redo it deliberately:
four interfaces mirroring the four libraries, each its own Bazel
library so the backing one stays reachable only from `backing.cc`,
injected through `Context` with no global default other than the one
`main` constructs, fakes as wrappers holding a delegate.
