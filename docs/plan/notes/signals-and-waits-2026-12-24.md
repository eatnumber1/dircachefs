# Signals and waits: what a caller's signal does, and what dcfs does of it

Row F3068. Product, 2026-12-24. Facts, and the decision they allow; the code
waits for lane 112's stack, the model first. Pinned by guest tests on 6.12,
6.18 and 7.3-rc7: `test/qemu/guest/kernel_facts_fuse_interrupt_test.cc` and
`kernel_facts_blocked_disk_test.cc`. Kernel sources are Linux v7.3-rc7, the
same at v6.12 unless said.

## What is known

**The kernel queues one `FUSE_INTERRUPT`**, when a signal wakes a caller in
the first wait of fs/fuse/dev.c:request_wait_answer. Woken: a handled signal
(SA_RESTART or not), SIGTSTP, SIGSTOP, SIGTERM, SIGKILL, SIGQUIT, a
real-time signal, another thread's exit_group or execve, a tracer's
PTRACE_INTERRUPT (no signal pending at all; the freezer wakes a waiter the
same way, not run). Not woken: an ignored signal, a blocked one, SIGCONT's
default. After the INTERRUPT the wait is killable, and once dcfs has read the
request even that is not left until the reply (`wait_for_finish`): a killed
caller is held, and no second INTERRUPT ever comes. The INTERRUPT carries pid
0; the request carries the caller's tid in dcfs's pid namespace (0, and no
/proc entry, if dcfs cannot see it). EINTR from the server fails the call with
EINTR whether the handler has SA_RESTART or not.

**/proc/TID/status** (the tid the request names): SigPnd is the thread's
own, ShdPnd the process's. "SigPnd has SIGKILL" does not tell a deadly
signal: kernel/signal.c:complete_signal makes no SIGKILL of a core-dumping
signal (SIGQUIT), of any signal to a one-thread caller that already has one
pending, or of one to a traced caller. What tells is the mask rule: SigPnd or
ShdPnd has SIGKILL, or a signal that is fatal by default (every one from 32 to
64, 1 to 31 per signal(7)) and not in SigBlk, SigIgn or SigCgt; with TracerPid
set, only SIGKILL. It agreed with what the caller then did (die at the reply or
not) in every case: signals 1 to 31 and a real-time one, SIGQUIT with one and
two threads, a signal after a signal, a deadly signal to the other thread,
another thread's exit_group and execve. A traced caller's SIGTERM is not
marked, and the tracer's choice at the signal-delivery-stop decides: dropped,
the caller finishes its call; passed on, it is killed.
Residuals: TracerPid is 0 for a tracer dcfs's pid namespace cannot see (a gdb
on the host, dcfs in a container), the one false "deadly"; the init of a pid
namespace (SIGNAL_UNKILLABLE) is untested.

**A local file system's wait on its disk ends for no signal at all**, not even
SIGKILL (ext4 on a suspended device-mapper device: the stat stays in D and
returns when the disk answers; a handler then runs, a deadly signal kills). A
hard NFS mount ends such a wait for a fatal signal only
(fs/nfs/inode.c:nfs_wait_bit_killable, TASK_KILLABLE; read, not run).
**getdents64 with a signal pending** delivers its first entry whatever comes
and stops after it, never with EINTR (fs/readdir.c:filldir64; pinned: a signal
that arrives while it waits for the directory's block gives exactly one entry,
the next call the rest, every name once, the handler run).

## Questions asked of it

**1. Waits that natively end for any signal: dcfs has none.**
`fcntl(F_SETLKW)`, OFD locks and a waiting `flock(2)` wait in the VFS
(fs/locks.c:do_lock_file_wait and the flock path, `wait_event_interruptible`):
-ERESTARTSYS, so SA_RESTART restarts the call, no SA_RESTART gives EINTR, a
fatal signal ends it. They never reach dcfs: its INIT reply sets neither
FUSE_POSIX_LOCKS nor FUSE_FLOCK_LOCKS, so the kernel sets no_lock and no_flock
(fs/fuse/inode.c:process_init_reply) and locks the inode itself
(fs/fuse/file.c:fuse_file_lock, fuse_file_flock). A lease break on open is the
VFS's too (fs/open.c:do_dentry_open). A FIFO, socket or device is a local
special inode, so no request waits for a peer. Every request dcfs serves
waits for the backing, never for an event, and none waits for another (one
request at a time).

**2. Where it may look, and what the request needs.** See the table below.
Without a point: a request that is one backing call (a declined READ, STATFS,
READLINK, GETXATTR) and the one or two backing calls after a mutation's
syscall. The longest stretch without one is a backing call: seconds for a
disk spinning up or a syncfs, unbounded for a hung network mount, and up to 15
probes of a population between its points.

**3. Reading the status.** Only for a marked request, at each point after its
INTERRUPT: an open, a read to the end and a close of a 1 KB file, no disk,
about 70 us in the test guest. A tid is reused only after its thread is gone,
and a caller whose request dcfs has read cannot go before the reply
(`wait_for_finish`, uninterruptible), so the tid dcfs holds is the caller's
until it replies. The exception is a connection aborted from outside: the
abort file of /sys/fs/fuse/connections, `umount -f`
(fs/fuse/inode.c:fuse_umount_begin) and, from 6.15 (not in 6.12), a request
older than max_request_timeout (fs/fuse/req_timeout.c:fuse_check_timeout).
Every request then ends at once; dcfs may look at a stranger's status once,
and its reply fails: harmless.

## What dcfs does

(Superseded, 2026-12-27: no request replies `EINTR`, a deadly mark or not, so
no status is read, and an interrupted listing replies the names it has;
[the rule](/docs/rules/design/design-cancellation.md) has what was built. This
part is the plan of 2026-12-24.)

An INTERRUPT marks its request. A mark is deadly (the mask rule) or harmless;
unknown (pid 0, a traced caller but for SIGKILL, an unreadable /proc, an
INTERRUPT with no signal pending) counts as harmless. A harmless mark ends
dcfs's extra work, never the request: the request is answered with its own
result, never EINTR. A deadly mark ends the request at the next point. The
look is asked anew at each point, because a signal that becomes deadly later
brings no second INTERRUPT.

| Point | The request needs | dcfs's extra | Harmless | Deadly |
|---|---|---|---|---|
| resolving a name | that name's probe | none | go on | EINTR |
| the population (listing, each getdents64, each 16 probes) under a request that resolves a name through LookupOrPopulate: LOOKUP, unlink, rmdir, rename (twice) | the one name | the whole population | drop it, record what was probed, answer by ResolveName of the name, always | record the batch in hand, EINTR |
| the same population under READDIR(PLUS), no entry yet | the first entries | the rest | go on to the end of the population | EINTR |
| readdirplus refreshes, a listing's ".." (entries in hand) | the entries built | the rest | short reply, no look (the getdents rule) | short reply |
| "." and ".." lookups, GETATTR, OPENDIR, an open | one or two backing calls | none | go on | EINTR |
| every mutation's syscall | that syscall | none | go on | EINTR before it |
| FSYNC, FSYNCDIR | the fsync | none | go on | EINTR |
| re-resolving after a failed mutation | nothing: it failed | repairing the cache | stop, no further resolve, reply the mutation's own errno | the same |

**A dropped population.** What was probed is recorded: a population skips the
names whose row is present or refused, probes the unknown ones, and keeps the
skipped in `seen` (or PruneDentriesNotIn would delete them). The partial
commit checks the directory's epoch as the full one does, never deletes, and
leaves `children_complete` as it is. The name asked for goes to ResolveName
whatever was probed: "not probed" is never "absent". The plain resolve answers
and records the name, so a steady SIGALRM or profiler signal cannot starve a
stat; the next population skips what is recorded and goes on.

**READDIR with no entry yet** goes on to the end of the population under a
harmless mark; with entries in hand the listing ends short, as today. The
cost: a program that catches the signal and reads a huge directory for the
first time waits for the whole population (14 to 20 s for 20,000 entries on a
slow disk). GNU ls has the default action then (below) and dies. A partial
READDIR is a row of its own (F3080), with the holes found in it.

**The guard.** The partial commit is the population's fill under the
directory's guard, checked as today (CanFill, and the epoch). No request runs
between its snapshot and its commit, so the guard cannot move meanwhile; were
that to change, a refused commit records nothing and the name still goes to
ResolveName.

**Cost.** After a harmless signal the directory may stay incomplete, so the
next lookup of an unrecorded name starts a population again and may wake a
spun-down disk where, without the signal, the directory would have been
complete. Accepted: it happens only after a signal, and today's EINTR leaves
it incomplete too.

**GNU ls.** Its handlers (SIGINT, SIGTSTP and others, `signal_setup`) are
installed at its first coloured output on a terminal (`put_indicator`), after
the first directory is read, so Ctrl+C in the first listing kills ls (the
deadly case). Later directories (`ls -R`, `ls a b`) are read with handlers: the
harmless case, and `process_signals` runs at the end of each entry of the read.
Python, editors and rsync catch SIGINT from the start.

**What stays.**
- One long backing call (a spinning-up disk, a hung mount, syncfs): a program
  killed during it waits for it, as one killed on a held local disk does.
- A caller queued behind another's population: dcfs serves one request at a
  time, so a request waits for the one before it.
- copy_file_range, which dcfs hands to the kernel whole, in one call of the
  request's length, where ext4 natively ends short for any signal
  (fs/splice.c:splice_direct_to_actor checks signal_pending): the call holds
  every other request meanwhile (F3081).
