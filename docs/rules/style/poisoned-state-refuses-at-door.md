---
id: rule-poisoned-state-refuses-at-door
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.6b
order: 30
layout: bullet
title: Poisoned state refuses at its door
index: code
index_order: 390
index_with: syscall-helpers-not-in-syscalls
index_note: (russ, 2026-10-11)
---

**Poisoned global state is a subsystem that refuses at its door, not a
crash** (russ, 2026-10-11, on RestoreRoot: a `Status` "means we maybe need
a style guide exception for the times when global state is poisoned and
it's now a disaster to proceed ... That's an option! Make all filesystem
interaction go through a wrapper that can poison itself. Then we don't
have to crash outright and can just make the 'fs interaction' subsystem
be broken."). A failure a caller must not be able to ignore is not
conveyed in a `Status` the caller inspects; the subsystem whose state is
poisoned records that itself, every entry point of that subsystem refuses
from then on, and whatever runs the subsystem asks it at its own door
and begins the orderly shutdown. For the backing filesystem
(`dcfs/backing_door.h`): every backing syscall is made by a door-guarded
function of `backing_syscalls.h` (namespace `dcfs::backing`, CamelCase
after a `Backing` prefix: `backing::BackingRead`, `backing::BackingOpenat`;
25.57), whose dependents the build graph limits to `backing.cc` and its
lower layers, startup, the mount.dcfs wrapper's modules and tests
(`dcfs/backing_syscalls_users.txt`, 1.8), and each function's first line
is the one guard, `RETURN_IF_ERROR(BackingDoor())`, followed by the thin
`syscalls::` call of the name less the prefix (the layering is
`backing::ReadFile`, `backing::BackingRead`, `syscalls::read`, `::read`).
The thin `syscalls::` functions pass no door, so one that has a
`backing::` twin is called by nothing but its twin; dcfs's
own descriptors (a pipe, a socket, a procfs file, the unit tests of the thin
`read` itself and a test's read of a guest pipe) are the listed exceptions.
dcfs's own files off the backing filesystem (the daemon's lock
file in `/run/dcfs`) use `syscalls.h`'s by-path calls, which have no twin,
so a poisoned daemon still releases its lock. A credential switch that
cannot be undone calls `PoisonBacking()` (`RestoreRoot`), every `backing::`
function then refuses with `EIO`, and `SessionLoop::Run` checks the door
before each
message, serves nothing more and returns the refusal, so the daemon
unmounts, keeps its dirty set and exits non-zero. No global session
pointer: the loop that owns the session ends it. The poisoned flag is
the one global of the daemon (1.8). The door stays free functions, not
an injected `Backing` object (1.6, "Decision, no `Backing` class").
`tools/style_matchers/backing_door_guard.query` reports a function
whose enclosing namespace is a named one other than `dcfs::syscalls`
(`dcfs::backing` today, any nested one too) defined in
`backing_syscalls.cc` or `.h` whose body does not call `BackingDoor()`:
the file makes a function a door, not the namespace's name. Linkage does
not matter: a `static` function of a named namespace there is a door
too, so a helper goes in an anonymous namespace, whose functions (like
member functions and lambdas) are no door;
`tools/style_matchers/door_defined_in_tu.query` reports a door
`backing_syscalls.h` declares that the translation unit of
`backing_syscalls.cc` does not define (a door defined in another file
would pass the guard check unread);
`tools/style_matchers/thin_syscall_twin.query` reports a call of a thin
`syscalls::` function that has a `backing::` twin (its names are checked
against `backing_syscalls.h`) anywhere but in the two layers themselves,
and the sites on dcfs's own descriptors are
`tools/thin_syscall_twin_sites.txt`, a list that only shrinks (a new site
calls the twin); and
`BackingSyscallsTest.EveryWrapperRefusesOnceTheDoorIsPoisoned` walks
every `backing::` function (a new function joins its list) to show each
refuses before its syscall.
