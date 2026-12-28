---
id: rule-design-cancellation
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: design-cancellation
order: 10
layout: block
title: Cancellation
index: protocol
index_order: 60
index_with: requests-cancellable
---

dcfs must check for an interruption at each interruption point. An interruption
point must come before a backing syscall. dcfs must not answer an interrupted
request with `EINTR`. dcfs must not stop a mutation.

<!-- background -->

**Goal** (Phase 22, russ 2026-10-06; row F3068): a process interrupted while
it waits on dcfs (Ctrl+C, a signal, a timeout) gets its answer promptly, the
slow work that dcfs did beyond what it asked for stops, and it gets the answer
that the backing filesystem would give it. No wait on a local disk ends for a
signal, not even for SIGKILL, and `getdents` never fails for one: it looks for
a signal only once it has an entry (`fs/readdir.c:filldir64`; ext4, xfs and
btrfs look for a deadly one at most; Linux 6.12, 6.18 and 7.3;
`kernel_facts_blocked_disk_test.cc`). russ, 2026-12-27: "Under "behave like the
backing", if the backing guarantees one page of results, then we should do the
same". It guarantees one name. So no request replies `EINTR`: a signal is not
always a wish to stop (a timer, a resized window, Ctrl+Z and `fg`). The one
exception is an open on NFS whose program the signal ends (row F3219, below).

The kernel sends `FUSE_INTERRUPT` for a request whose caller got a signal, but
keeps waiting for the request's reply, even for a SIGKILLed caller
(`request_wait_answer` in `fs/fuse/dev.c`: once dcfs has read a request, only
its reply ends the wait).

**Interruption points, not threads** (russ approved option (b), 2026-10-07).
dcfs serves one request at a time, so an interrupt cannot stop a backing
syscall already issued; dcfs looks for one at interruption points
(`CheckInterrupted`, `dcfs/interruption_point.h`), each just before a backing
syscall that the request can do without. There are three:

- in a listing that has an entry to reply, before each unknown name that it
  probes;
- there too, before the backing reads of the next entry;
- in an open on NFS that asks for the names that the cache lost
  (`AskForLostNames`), before each name. This open must find the name, so it
  acts on a deadly signal only (row F3219): `Interrupts::Killed` reads the
  caller's `/proc/<tid>/status`. The open then fails with `EINTR`. Any other
  signal ends none of it.

What a request itself asks for has none: the probe of its one name, the refresh
of its attributes, an open, an fsync, a mutation's syscall and what follows it.

How an interruption point learns of the interrupt: the kernel queues a
request's `FUSE_INTERRUPT` only after dcfs read the request, and libfuse's
own loop reads the next message only once the handler has returned, so a
request never saw its own interrupt. `SessionLoop` (`fusewire/session_loop.h`,
the daemon's loop) drains `/dev/fuse` without blocking at each interruption
point (one `poll`): an interrupt goes to libfuse at once (`do_interrupt`
marks the request, `fuse_req_interrupted` reports it), and the drain stops
at the first other message, which is queued and served after the current
request: at most one request is read ahead per interruption point, so a long
request does not pull the kernel's whole queue into dcfs's memory. The
kernel delivers interrupts ahead of queued requests (`fuse_dev_do_read`),
so the drain finds an interrupt before any request. dcfs turns
`FUSE_CAP_SPLICE_READ` off, so every message arrives in memory and a drained
one is never a pipe that libfuse would have to read during the current
request. No thread, and nothing runs while dcfs is idle. In `cancel_test`
(dm-delay, 10 ms per I/O) an interrupted `ls` of an unlisted 20,000-entry
directory returns 0.7-0.9 s after the signal (12.1 s without interruption
points), and a SIGKILLed `find` of another one 0.7-1.0 s after the kill
(under TCG: 1.2 s and 0.8 s).

Owning the loop also means owning its end. dcfs refuses an `INIT` it
cannot accept (an old protocol version, a required flag the kernel did not
offer, `default_permissions` absent from the mount options) by ending the
session: `SessionLoop::Run` returns an `EPROTO` status when the message it
just processed was `INIT` and the session has ended, so the daemon exits
non-zero instead of reporting a clean unmount.

**What a listing leaves for the next request** (`formal/listing.tla`). A request
reads one part of a directory's names at most, whether a signal comes or not
([Population policy](#population-policy)), and leaves
the open directory and the names that it read in memory. The next one that
needs a part goes on from there (`Context::interrupted_readings`), after it has
compared the directory's times. The directory stays incomplete: only once
every name is known does "no row" say that a name is absent. A change of names
through dcfs leaves the place: each changed name keeps the row that the change
gave it.
A listing replies with names of the part that was read, at least one: it
records them as unknown and probes them itself, as it does any unknown name. A
part whose every name is gone by then brings the next part, not the end of the
listing.

A lookup or a mutation resolves its one name alone, and leaves such a reading
as it is. A mutation runs to its end
whatever comes, and so does the re-resolution of its names if it failed
(`ReresolveAfterFailure`): it replies its own errno. The model's variants show
what breaks where a mutation is stopped (an interrupt after the syscall that
puts the old name back: `CacheNeverWrong`; the same before the syscall without
the kernel's lock: `TriState`; an interrupted mutation that never Ends:
`GuardsBalanced`).

**How soon, counted in work** (step 22.5; `formal/README.md`, "Timely
interrupts"). The interrupt arrives at any moment of a request
(`InterruptArrives`), and a listing that has an entry probes no further name
once it is interrupted (`InterruptActedOn`). The model then proves a bound per
kind of request on the backing syscalls it takes after the arrival
(`InterruptBound`): its own, that of each name that it resolves, and a listing's
read of the names with the probe that gives it an entry. And that an interrupted
request eventually replies, provided no request is postponed forever by the
others (`InterruptedReplies`), never with `EINTR` (`NeverEintr`). The count is
of the model's steps, each a few syscalls on one object; it leaves out work with
no backing syscall (cache queries and commits), and the syscall a request is
blocked in when the interrupt comes (below). `InterruptSweepTest` holds the code
to the bound in its own calls, for each scenario it lists (each kind of request,
F's included), interrupted from each of its backing calls on: each replies its
own answer, a listing with a name, after at most one getdents64 and 16 probes
more. Trace validation holds the code to the obligation where it sees the
interrupt: an interruption point that saw it and let its caller go on would be
rejected (`trace_fault_interruption_point_ignored_test`).

**An interrupted listing replies what it has** (russ, 2026-10-17, the
most useful result, `docs/style.md` 1.12; behave like the backing,
2026-10-18). A short batch is a valid result of `getdents`. So a `READDIR` or
`READDIRPLUS` builds its first entry whatever comes, honours an interruption
point only once it has one, and stopped there replies the entries it has, which
the next call continues from their last offset.

**One rule for what follows a model request.** After the model's request
has replied, the code may still read the backing filesystem for other
objects: a listing's ".." and entries (a `READDIR`'s ".." through
`ParentOf`, a `READDIRPLUS`'s refreshes), and a `LOOKUP`'s reply entry,
refreshed when its attributes are unknown. Such a read has an
interruption point only where a short reply is possible, a listing with
entries already built; a `LOOKUP` has one answer and cannot reply short,
so its reply entry's refresh has none.

**What cannot be interrupted yet**: a backing syscall already blocked in
the kernel: the first I/O to a disk spinning up (seconds), a hung network
mount, `syncfs` or `fsync` of much dirty data, DESTROY's reconciliation
and start-up recovery (no caller). The request goes on once the syscall
returns. The coroutine and io_uring
rewrite lifts this: each request carries a cancellation token checked at
every await (the same interruption points), and `IORING_OP_ASYNC_CANCEL`
cancels in-flight backing I/O that io_uring can cancel; a call with no
io_uring operation (the four of [Where dcfs is going](#where-dcfs-is-going),
`syncfs` and the like) stays uninterruptible until it returns; the rules above
carry over unchanged.
