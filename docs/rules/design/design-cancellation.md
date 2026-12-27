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
point must come before a backing syscall. When an interrupted request has no
partial result, dcfs must answer the interrupted request with `EINTR`. After
the backing syscall of a mutation, dcfs must not stop the mutation.

<!-- background -->

**Goal** (Phase 22, russ 2026-10-06): a process interrupted while it waits
on dcfs (Ctrl+C, a signal, a timeout) gets its answer promptly, and the
slow work dcfs was doing for it stops. The kernel sends `FUSE_INTERRUPT`
for a request whose caller got a signal, but keeps waiting for the
request's reply, even for a SIGKILLed caller (`request_wait_answer` in
`fs/fuse/dev.c`: once dcfs has read a request, only its reply ends the
wait). So a request dcfs stops must still be replied: `EINTR`.

**Interruption points, not threads** (russ approved option (b), 2026-10-07).
dcfs serves one request at a time, so an interrupt cannot stop a backing
syscall already issued; dcfs looks for one at interruption points
(`CheckInterrupted`, `dcfs/interruption_point.h`), each just before a backing
syscall:

- before `LookupOrPopulate`'s probe of a name; in `PopulateDirectory`
  (a lookup's or a readdir's), before its first read, before each
  getdents64 call (64 KiB of entries each), and every 16 probes (the slow
  case: one request of 14-20 s for 20,000 entries at 10 ms per I/O,
  `cancel_inventory_test`);
- before a refresh of attributes that is the request's own work (a
  `GETATTR`, an `OPENDIR`, a `LOOKUP` of "." or ".."), and before
  `ParentOf` asks the backing filesystem for ".."; in a listing, before
  each entry's backing reads but the first's (below);
- before every mutation's phase-2 syscall (create, unlink, rename, link,
  setattr, the xattr changes, a fallback write, fallocate,
  copy_file_range, ioctl);
- before a cold open's open by handle, before the question to a server whether
  it lets the caller (`DirCacheFS::AskAsCaller`), and before `FSYNC`'s and
  `FSYNCDIR`'s fsync.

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

**The tri-state rule holds through it** (`formal/dcfs.tla`'s `Interrupt`,
with `GuardsBalanced`; `formal/README.md`): an interrupted fill of one
name or of attributes commits nothing. Nor does a population interrupted
while it reads the names: only once it knows every name does "no row" say
that a name is absent. It leaves the open directory and the names it read
in memory, and the next population goes on from there
(`Context::interrupted_readings`), after it has compared the directory's
times. A change of names through dcfs leaves them: each changed name is
probed again at the end. One interrupted once it knows every name keeps
what it has: it probes no more names and commits once, under the guards of a whole one: the names it probed, each other one as
unknown, and the directory as complete. So nothing is probed twice, and
each unknown name is probed when a request needs it
(`formal/listing.tla`). On NFS, where each batch of names is probed before
the next is read, the batch is recorded as the population leaves it, in a
commit of its own that is not synced, and the directory stays incomplete
until the last. A listing of such a
directory gives the names that were not probed last, in the order of their
inode numbers, so that their probes too go across the disk once; that of
one not interrupted has the backing's order. The commit comes before the
reply, so the interrupted program waits for it, and every other request
with it, once for a directory: 80 ms for 20,000 names, 7 s for a million.
It is not split: the interrupt that starts it is there already, so a split
one would stop at its first part each time. A mutation
interrupted after its phase 1 and before its syscall ends (`Mutation::End`,
releasing its guard) with its names and attributes still unknown and dirty,
which is sound because the backing filesystem is unchanged; a mutation has
no interruption point after its syscall, so it is never interrupted between
its syscall and its phase 3: the change exists, phase 3 records it, and the
request replies success. A failed mutation's re-resolution of its names
(`ReresolveAfterFailure`) is a fill with interruption points of its own: its
first `EINTR` ends the request with `EINTR` (the names stay unknown), and a
rename skips its second name. An `FSYNC` has one interruption point, before
the backing `fsync`; once the fsync has run, its durable point and the reply
follow, so an `FSYNC` replied `EINTR` did not sync, and repeating it is
harmless anyway. The model's variants show what breaks otherwise (an
interrupt after the syscall that puts the old name back: `CacheNeverWrong`;
the same before the syscall without the kernel's lock: `TriState`; an
interrupted mutation that never Ends: `GuardsBalanced`).

**How soon, counted in work** (step 22.5; `formal/README.md`, "Timely
interrupts"). The model makes acting on an interrupt an obligation: the
interrupt arrives at any moment of a request (`InterruptArrives`), and at
an interruption point an interrupted request can only reply `EINTR`. It
then proves a bound per kind of request on the backing syscalls it takes
after the arrival (`InterruptBound`): two for a create whose syscall was
done (the probe of its new name, then the parent's statx before phase 3's
transaction), one for any other mutation past its syscall (its statx
before phase 3's transaction), for a readdirplus (its first entry's
refresh) and for two of F's requests (`frelease`, `fgetcap`),
none for a lookup, a readdir, a getattr or a sync point; and none before
an interruption point it reaches (`InterruptPrompt`). And that an
interrupted request eventually replies, `EINTR` if it reaches an
interruption point, provided no request is postponed forever by the
others (`InterruptedReplies`, `InterruptActedOn`). The count is of the
model's steps, each a few syscalls on one object; it leaves out work with
no backing syscall (cache queries and commits), the syscall a request is
blocked in when the interrupt comes (below), and the probes of one batch
of a population (at most 15 after the interrupt: the model's `PD_commit`
stands for the checks amid the reads and before each batch).
`InterruptSweepTest` holds
the code to the bound in its own calls, for each scenario it lists (each
kind of request, F's included), interrupted from each of its backing
calls on. Trace validation holds the code to the obligation where it sees
the interrupt: an interruption point that saw it and let its caller go on
would be rejected (`trace_fault_interruption_point_ignored_test`,
`..._population_test`).

**An interrupted listing replies what it has** (russ, 2026-10-17, the
most useful result, `docs/style.md` 1.12; behave like the backing,
2026-10-18). The kernel's own `getdents` never
fails with `EINTR` for a signal before it has delivered an entry: it
checks for one only after the first (`fs/readdir.c:366`, `filldir64`;
Linux v7.3-rc7), and a short batch is then a valid result. So a `READDIR`
or `READDIRPLUS` builds its first entry whatever comes, honours an
interruption point only once it has one, and stopped there replies the
entries it has, which the next call continues from their last offset.
(Its population comes before, and is interruptible: `EINTR`.)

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
and start-up recovery (no caller). The request answers at its next
interruption point after the syscall returns. The coroutine and io_uring
rewrite lifts this: each request carries a cancellation token checked at
every await (the same interruption points), and `IORING_OP_ASYNC_CANCEL`
cancels in-flight backing I/O that io_uring can cancel; a call with no
io_uring operation (the four of [Where dcfs is going](#where-dcfs-is-going),
`syncfs` and the like) stays uninterruptible until it returns; the rules above
carry over unchanged.
