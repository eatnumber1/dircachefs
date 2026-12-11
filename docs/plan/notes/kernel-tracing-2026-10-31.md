# Kernel tracing for validation (design note, 2026-10-31)

Owner: foreman-10. russ, 2026-10-31: "Do it as its own effort that starts now."
Status: survey and design, no code. Nothing here is measured yet except where
it says "measured"; the overhead section is a plan.

## Intent, requirements, property, check

(`docs/rules/process/design-from-intent.md`.)

**Intent.** Two uses of one mechanism.

1. A *flight recorder* in every guest test: the next failure that will not
   reproduce (F317's power-cut stall was the first) explains itself, as
   `docs/rules/process/nonreproducible-failure-ratchet.md` asks.
2. *Validation across the syscall boundary*: `docs/philosophy.md` asks for
   "the closure over all software involved in dcfs ... the kernel, etc." Today
   `formal/Trace.tla` checks dcfs's own protocol events, and the model's
   kernel-side environment (what the VFS sends, in which order, what the
   backing journal had committed at a power cut) is assumed.

Costs that matter: a test's verdict must not change; the recorder must be cheap
enough to leave on in every guest; nothing new in shell (C++ over shell);
nothing the repo has to build from the kernel source (step 3.2 is retired).

**Requirements.** R1: the recorder runs for the whole test, and (a) its own code
and its capture never change a test's verdict (the harness's verdict, which
reads the serial log as well as the exit status), (b) a test whose verdict flips
because tracing shifted its schedule is a nondeterministic test found, and is
reported, not hidden ("It changes no verdict", below). R2: a failing, timed-out
or power-cut test leaves the trace in its outputs without the test's or the
guest's cooperation (the guest may be killed by the host). R3: kernel events and
dcfs events are one stream with a defined total order. R4: every kernel event a
check relies on exists in the kernel that runs (6.18.59, below), cited by file
and line. R5: a missing, empty or incomplete trace (lost events: `overrun` or
`dropped` nonzero, a refused marker write, a stream with a ragged head) is "no
answer", never a pass (`fail-no-answer.md`).

**Property.** Modelled before the code that enforces it: the kernel-side
properties in "Trace.tla over one stream", and the recorder's capture channel
(the host may kill the guest at any point; a kept stream is a prefix of what
the guest wrote; a lost event is visible) as its own small model, S0b below.

**Check.** Against the intent, not a count: a seeded stall (a test that hangs on
purpose) must produce, even when the host kills the guest, a stream in which the
hung request's `fuse_request_send` has no `fuse_request_end` and the waiting
task's last `sched_switch` is visible; and the validation use (intent 2) is
checked by feeding a real run's stream to the extended `Trace.tla` and by the
known-bug cells below.

## The kernel that runs (exact pin)

`third_party/linux/README.md`: every guest boots Alpine's `linux-virt`,
branch v3.24, series 6.18, patch floating. Today that is
**6.18.59-r0** (Alpine index, 2026-10-31).

Alpine's aports `main/linux-lts/APKBUILD` (3.24-stable, `pkgver=6.18.59`) builds
kernel.org's linux-6.18 plus `patch-6.18.59` plus seven patches: powerpc boot
wrapper, zstd level for x86 vmlinux, `kexec_load_disabled`, objtool AWK, a
powerpc config gcc check, an AMD reset-reason print on Xen domU, and
`sophgo-fixes`. Their diffs (fetched from the same aports branch) touch only
`arch/powerpc`, `arch/x86/boot/compressed/Makefile`, `tools/objtool/Makefile`,
`init/main.c` and `kernel/kexec_core.c`, `arch/x86/kernel/cpu/amd.c` and
`arch/riscv/boot/dts/sophgo`: nothing in tracing, FUSE, the VFS, the block layer
or a filesystem. So the source of what runs is **v6.18.59 stable** (commit
1253a6aa5d10, fetched from `git.kernel.org/.../stable/linux.git`), not v6.18.
Every citation below is at v6.18.59. The config is the apk's
`/boot/config-6.18.59-0-virt`.

Stable moved lines the first survey cited at v6.18: `fs/fuse/dev.c`
(`trace_fuse_request_send` 380 and 390 became 386 and 396,
`trace_fuse_request_end` 467 became 496), `fs/namei.c` (`lock_rename` 3357
became 3386; `lock_rename_child` at 3401 is new), `kernel/trace/trace.c`
(`TRACE_MARKER_MAX_SIZE` 7158 became 7164, `tracing_mark_write` 7386 became
7409), `include/trace/events/btrfs.h` (`btrfs_sync_file` 757 became 758,
`btrfs_sync_fs` 788 became 790) and `fs/xfs/xfs_trace.h` (`xfs_log_force` 1630
became 1631). `fs/fuse/fuse_trace.h`, `block.h`, `jbd2.h`, `writeback.h`,
`sched.h`, `lock.h` and `rwsem.c` are byte-identical between the two.
Because the pin floats, the next patch bump can move lines again: a guest
test must check that each tracepoint it needs exists by name in tracefs
(`events/<system>/<event>`), never by line.

### The kernel floats by design, so every run records what it ran

The pin is the branch, not a version and a hash: `third_party/alpine/alpine.bzl`
(module docstring) and `third_party/alpine/README.md` ("The pin is the
branch") say "No package version appears in our tree", "Nothing is recorded in
MODULE.bazel.lock", and `alpine_package` "takes the branch's current version
of each named package". What is checked is authenticity (the index's and each
apk's RSA signature, the index's `C:` checksum, the data hash), not identity.

That is the ruling of the rule kernel-pin-major-minor (deleted on
2026-12-10, when russ moved to pinning the exact patch version; russ,
2026-10-18: "if the Alpine precompiled kernels float with their patch version,
and a pinned one won't be available long-term, I don't want to switch to
compiling the kernel ourselves ... we'll pin to a major+minor, and let the patch
version float"): Alpine does not keep old patch builds, so an exact pin would
not stay available, and a from-source build is ruled out. The patch version
floats by design, and this note does not propose to change that. A lockfile of
versions and hashes was considered and withdrawn (Main, 2026-10-31) for that
reason.

What follows from the float, for this effort: a trace or a failure can only be
tied to a kernel if the run records which one it used, and the tracepoints and
lines cited in this note can move at any patch release (they did between
v6.18 and v6.18.59), which is why a guest test checks tracepoints by name in
tracefs, never by line.

**Every guest log and dump records what ran** (in scope for S1). The host
writes, next to the sha256 lines the `for artifact in` loop of
`test/qemu/scripts/run-qemu.sh` already logs for the kernel and initramfs (and
its `qemu binary:` echo for QEMU's version), the resolved
package names and versions of the guest's kernel, QEMU and tools. The host
writes it, not the guest: `resolved.json` is in the host's Bazel output base,
and the guest's `uname -r` omits the apk's `-rN` revision. The guest also
records `uname -r` at the head of `flight-bootN.raw`'s stream, so a dump read
later names its kernel by itself. It changes no verdict: it adds lines to the
serial log that the verdict regexes do not match (S1's verdict-inputs test
covers it).

### What the config offers

From `boot/config-6.18.59-0-virt`:

| Option | State | Consequence |
|---|---|---|
| `TRACING`, `EVENT_TRACING`, `TRACEPOINTS`, `FTRACE` | y | tracefs, the ring buffer, event tracing, `trace_marker` |
| `KPROBES`, `KPROBE_EVENTS`, `UPROBE_EVENTS` | y | a probe on any non-inlined kernel function, no module |
| `PROBE_EVENTS_BTF_ARGS`, `DEBUG_INFO_BTF` | y | a probe reads a function's arguments by name, and a probe argument of type `%pd` fetches a dentry's name (`Documentation/trace/kprobetrace.rst`: "VFS layer common type(%pd/%pD)"; not tried on `lock_rename` yet) |
| `FTRACE_SYSCALLS` | y | `syscalls:*` events: dcfs's own syscalls, and the test's |
| `BPF_SYSCALL`, `BPF_EVENTS`, `BPF_JIT` | y | eBPF is possible (not needed for recording) |
| `MODULES`, `MODVERSIONS`, `MODULE_SIG` (not `_FORCE`) | y | an out-of-tree module needs the vermagic and CRCs of `linux-virt-dev`; `MODULE_SIG_FORCE` is off, so an unsigned module should load (not tried) |
| `FUNCTION_TRACER` | **no** | no function or function_graph tracer: only tracepoints and kprobes |
| `TRACER_SNAPSHOT` | **no** | no `snapshot` file: the capture streams out of the guest instead (below) |
| `BLK_DEV_IO_TRACE` | **no** | no `blktrace`; the `block:*` tracepoints still exist |
| `HIST_TRIGGERS`, `SYNTH_EVENTS`, `USER_EVENTS` | **no** | no in-kernel aggregation; user space reads raw events |
| `LOCKDEP` | **no** (support only) | no `lock:lock_acquire`; `lock:contention_begin` still exists |
| `XFS_DEBUG`, `BTRFS_DEBUG`, `EXT4_DEBUG` | no | the tracepoints below are not under them |
| `PREEMPT_DYNAMIC` | y (`PREEMPT_NONE` default) | scheduling points as in any server kernel |

### The tracepoints the pinned kernel has (v6.18.59)

- **FUSE**: two events, `fs/fuse/fuse_trace.h:80` `fuse_request_send` and
  `:104` `fuse_request_end`. Send carries `connection` (dev_t), `unique`,
  `opcode`, `len`; end carries `connection`, `unique`, `len`, `error`.
  `fs/fuse/dev.c:386` and `:396` (send, at the point the kernel assigns
  `unique`: the request is queued for the daemon, not yet read by it) and
  `:496` (end). No nodeid, no name, no uid/pid, no "daemon read it" event, no
  event for `FORGET`, `BATCH_FORGET` or `FUSE_INTERRUPT` (below).
  `fs/fuse/inode.c:1501` is where the kernel offers `FUSE_PARALLEL_DIROPS`;
  `:1375` is where it honors the daemon's choice (not requesting it keeps
  the kernel's per-directory serialization).
- **VFS**: no tracepoint in `fs/namei.c` or `fs/dcache.c`. `lock_rename`
  (`fs/namei.c:3386`), `lock_rename_child` (`:3401`) and `unlock_rename`
  (`:3440`) are exported functions, but `do_renameat2` calls `lock_rename` in
  the same file (`:5343`), so the compiler inlines it and a kprobe on the symbol
  does not see an ordinary rename (tried in a guest:
  `//test/qemu:flight_probe_test`,
  `KprobeOnLockRenameDoesNotSeeTheInKernelRename`). `vfs_rename`, which
  `do_renameat2` calls with both parents locked, is probed instead: a kprobe
  with BTF argument names and the `%pd` type prints both dentries' names (the
  exact probe is in the same guest test; the `%pd` syntax is from the kernel's
  selftest `kprobe_args_vfs.tc` at v6.18.59). The
  directory's inode lock is taken inline (`inode_lock` is a header function), so
  it has no probe; what is visible is `lock:contention_begin`
  (`kernel/locking/rwsem.c:1066` read, `:1153` write), which fires only when the
  lock was *contended*.
- **Block**: `include/trace/events/block.h`: `block_rq_issue` (`:252`),
  `block_rq_complete` (`:167`), `block_bio_complete` (`:307`), plus insert,
  merge, plug, split, remap. Sector, length, device, and the
  `rwbs` flags: flush and FUA are visible there.
- **jbd2 (ext4's journal)**: `include/trace/events/jbd2.h`:
  `jbd2_start_commit` (`:57`), `jbd2_commit_logging` (`:78`),
  `jbd2_end_commit` (`:92`; its transaction id and head), `jbd2_checkpoint`,
  `jbd2_handle_start`. A transaction's `tid` ties a commit to its end.
- **XFS**: `fs/xfs/xfs_trace.h` (745 call sites at v6.18): `xfs_log_force`
  (`:1631`) and the log-item and AIL classes. XFS's tracepoints live in
  the `xfs` module, so they exist only once it is loaded. The same holds for
  `fuse:*`, `jbd2:*` and `btrfs:*` (`FUSE_FS`, `JBD2`, `BTRFS_FS` are `=m`
  in the config): enable them after the module loads.
- **btrfs**: `include/trace/events/btrfs.h`: `btrfs_transaction_commit`
  (`:183`), `btrfs_sync_file` (`:758`), `btrfs_sync_fs` (`:790`).
- **Writeback**: `include/trace/events/writeback.h`:
  `writeback_write_inode_start` (`:370`) and `writeback_write_inode`
  (`:377`), `writeback_single_inode_start` (`:812`) and
  `writeback_single_inode` (`:819`), dirty, queue, written.
- **Scheduler**: `include/trace/events/sched.h` (switch, wakeup, wait).
- **`trace_marker`**: `kernel/trace/trace.c:7164` defines
  `TRACE_MARKER_MAX_SIZE` as 4096; `:7409` is
  `tracing_mark_write`. One `write(2)` becomes one `print` event, cut at 4096
  bytes and again at `ring_buffer_max_event_size - meta_size` (`:7189-7190`),
  so a write can return fewer bytes than asked, and returns `-EBADF` when the
  buffer is off (`:7196`).

Read from `Documentation/trace/ftrace.rst` and `kprobetrace.rst` at
v6.18.59 before relying on them: `trace_marker` ("synchronizing user space
with events happening in the kernel"); `overwrite` ("If '1' (default), the
oldest events are discarded"; `per_cpu/cpuN/stats` reports overrun);
`instances` (separate buffers); and `trace_clock`, below.

## The order: `trace_clock=counter`

ftrace's buffers are per CPU. Its default clock, `local`, "is very fast and
strictly per CPU, but on some systems it may not be monotonic with respect to
other CPUs" (`ftrace.rst`, `trace_clock`). `global` is in sync but slower.
`counter` is "literally an atomic counter ... in sync with all CPUs. This is
useful when you need to know exactly the order events occurred with respect to
each other on different CPUs." So the *total order* R3 asks for is
`trace_clock=counter`: the sequence number is the order, and a read is meant to
merge the per-CPU buffers by it (the host tool does the merge; the stats and
ring-buffer reads also use counter values, so ids have gaps with no loss: the
loss check is the per-CPU "read events" count, below). The cost: no wall time in
the stamps (the start and last records carry `CLOCK_MONOTONIC`, so a person can
place the stream in time), and one shared atomic per event (contention; not yet
measured).

## Tool choice

**In-tree ftrace/tracefs (recommended).** For: it is in the kernel the repo
already pins; no build, no module, no signing, no version coupling beyond
tracepoint names; `trace_marker` joins user and kernel events in one buffer with
one order (R3) at the price of a `write(2)`; kprobes with BTF reach `vfs_rename`
and its arguments without a module; the instance runs with `overwrite=0` and a
C++ reader streams its binary `trace_pipe_raw` out of the guest. Against: no
snapshot, no function tracer, no in-kernel filtering by histogram; the raw text
format is verbose (a binary `trace_pipe_raw` reader is possible and is the
cheaper choice if size matters).

**eBPF.** For: in-kernel filtering and aggregation (a per-request latency
histogram, a drop of uninteresting events); BTF and `BPF_EVENTS` are on.
Against: it needs a loader (libbpf and a compiler for BPF C, a new toolchain in
Bazel for no capability the recorder needs: recording is ftrace's job); a BPF
program is code that itself needs verification; its map and ring buffer are
separate from ftrace's buffer, so the single stream (R3) is lost unless the
program writes into the ftrace buffer (`bpf_trace_printk`, a debug facility).
Use eBPF only if a check later needs in-kernel aggregation (none does today).

**LTTng.** For: a fast per-CPU binary format (CTF), a real userspace tracer
(`lttng-ust`), `babeltrace` readers, session control. Against: Alpine v3.24
ships `lttng-ust` and its tools but, in the index scan of 2026-10-31, no
`lttng-modules` (an `APKINDEX` name search, not exhaustive), so the kernel side
is an out-of-tree module set built against `linux-virt-dev` (vermagic and
`MODVERSIONS` CRCs must match the apk; they change with every patch release the
pin floats over) through Bazel: a build and a signing or taint question per
kernel bump, which the pin deliberately avoided (russ, 2026-10-18: "I don't want
to switch to compiling the kernel ourselves", `third_party/linux/README.md`).
Its userspace stream and kernel stream are separate sessions with their own
clocks, joined after the fact; the single totally ordered stream is not what it
gives. Its events are the same kernel tracepoints we get from tracefs. LTTng's
advantages (throughput, binary size) matter at rates far beyond a test guest's.
Not recommended.

Decision: ftrace/tracefs, `trace_marker`, kprobes; eBPF and LTTng are
out unless a later need names a capability they alone have.

## Should the repo build its own kernel to get more tracing?

Today no: `//third_party/linux:vmlinuz` is the apk's boot image
(`third_party/linux/BUILD.bazel`), `kernel_config_test.py`
checks `required_options.txt` against the apk's config, and the from-source
build (phase 3, about 690 s cold, host flex/bison/libelf/bc) is retired.

What a build would buy: `TRACER_SNAPSHOT` (a snapshot of the buffer at the
instant a trigger fires without stopping the recorder), `BLK_DEV_IO_TRACE`,
`FUNCTION_TRACER` and function_graph (the path inside `lock_rename`'s callers),
`HIST_TRIGGERS` (per-request aggregation in the kernel), `USER_EVENTS`,
`LOCKDEP` (lock_acquire events).

What it would cost: the cold build every cache miss; a patch-version chase by
hand (Alpine's patches and fixes stop arriving); a kernel that is no longer the
one dcfs users run (Alpine's config is close to a distribution default: what the
closure covers is "the software dcfs's behavior depends on"; a custom kernel is
a different kernel); `kernel_config_test` becomes a config we own. Value check:
every capability above is a convenience for the recorder or reads inside the
kernel; none is needed for R1 to R5. The capture streams out of the guest
(below), so no snapshot is needed. A built kernel stays an option if a check
needs `FUNCTION_TRACER` (a step that would trace `lock_rename`'s callers) or
`LOCKDEP`: that is the trigger to revisit, with a separate design note.
Recommendation: use what Alpine ships.

## The join: dcfs's events carry `unique`, nodeid and names

The kernel's two FUSE events carry `unique` but no nodeid or names. dcfs sees
the same `unique` in each request's `fuse_in_header`. Two facts from the
code and the library, both read:

- `dcfs/session_loop.cc` receives each message itself
  (`fuse_session_receive_buf`) and already parses the header
  (`HeaderOf`, `struct fuse_in_header`). So `unique` is at hand
  in `SessionLoop::ServeNext`, without a libfuse accessor.
- libfuse 3.18.2's public API has **no** `fuse_req_unique`:
  `include/fuse_lowlevel.h` at tag fuse-3.18.2 has no such function; `unique` is
  a private field (`lib/fuse_lowlevel.c:3540` `req->unique = in->unique`). The
  value must come from the raw header, in the loop, and travel to the request
  frame. `events::Request` (`dcfs/protocol_events.h`) had no `unique` before
  S2a, which added it.

Design: the loop reads `unique` from the header and puts it in `events::Request`
(this half has merged, S2a); the recorder's request frame
(`TraceRecorder::RequestBegin`) carries it; and a new sink writes each protocol
event to `trace_marker` as a `DCFS` line (the `unique`, the directory, the
JSON), the same record `TraceRecorder::WriteLine` writes today
(`DCFS-TRACE <trace> <dir> <json>`) under the limits in "The sink's errors are
not fatal" (the longest events, listings, are bounded by the sink; an oversized
record counts as a lost marker, "no answer", never a silent truncation). Joining
on `unique` and `connection` gives one record per request: queued (kernel
`fuse_request_send`), read (the receive point: `SessionLoop::Drain` reads ahead
into `queued_`, `dcfs/session_loop.cc`, so the sink marks the real
`fuse_session_receive_buf` return, not the first protocol event), each protocol
step with its nodeid and names, each backing syscall (`syscalls:*`), the reply
(dcfs), completed (`fuse_request_end`, with `error`). It needs no kernel change.

Caveats, so the join is an equality and not a hope (read at v6.18.59,
`fs/fuse/dev.c`):

- `FORGET` and `BATCH_FORGET` have **no kernel event**: they are queued by
  `fuse_queue_forget` (`:430`), and their `unique` comes from
  `fuse_get_unique_locked` (`:1327`, `:1358`) with no `trace_fuse_request_send`
  (that is called only from the two `fuse_request_assign_unique*` functions,
  `:386`, `:396`). dcfs has no protocol-event frame for them either
  (`Forget` and `ForgetMulti` in `dcfs/fuse_ops.cc`: only the invariant
  checks' request frames name them), so the join has nothing on either side
  for them.
- A `FUSE_INTERRUPT` is sent with the target's `unique` OR'd with
  `FUSE_INT_REQ_BIT` (`:1277`), so it links to its target by
  masking one bit, and it too has no `fuse_request_send` event of its own.
- `unique` is not reused within a connection: `fuse_get_unique_locked`
  (`dev.c:308-312`) adds `FUSE_REQ_ID_STEP` to a per-queue counter, so
  (`connection`, `unique`) is a key (the 6.18.59 file, read directly).
- `connection` is the FUSE superblock's anonymous `s_dev` (`fc->dev`; read at
  the v7.3 tree `inode.c`/`super.c` only, **unverified at v6.18.59**), not
  the `/dev/fuse` node, and anonymous device numbers can be reused. Fault
  tests kill and restart dcfs (`fd_start` and `fd_crash` in
  `test/qemu/guest/fault_dcfs_lib.sh`), each restart a
  new connection whose counter starts again, so "one mount per test" is false.
  The key is (`connection`, `epoch`, `unique`), the epoch starting at each
  `FUSE_INIT` send.

## Where kernel events check the model's environment

The model `formal/dcfs.tla` assumes a kernel side. Each row below names the
assumption, the tracepoints that could check it in a real run, the
tracing-visible state, and what is *not* visible (so the closure says what it
can't, per `philosophy.md`).

| # | Model assumption | Checked by | Not visible |
|---|---|---|---|
| A1 | The VFS sends dcfs requests of the kinds and in the order the model's environment allows (`RELEASE` after `OPEN`; nodeid lifetime as `formal/lifetime.tla` defines it: a nodeid reaches the kernel by a LOOKUP *or* a READDIRPLUS entry or the reply of CREATE, MKDIR, MKNOD, SYMLINK or LINK, so "a LOOKUP before an operation on the child" is false for real traffic). `FORGET` has no kernel event, so it is **not checkable** with these events | `fuse_request_send`/`_end` (opcode, `unique`), joined with dcfs's frames | a request the kernel answers from its own dentry/attr cache never reaches FUSE; the absence is checkable only against the cache timeout, which needs time, and the counter clock has none beyond the occasional `CLOCK_MONOTONIC` marker |
| A2 | The kernel serializes operations in one directory (`KernelDirLock`, `formal/Trace.tla`'s `DCFS_TRACE_LOCK`) | `fuse_request_send` order per directory, and the *consequence*: two requests on one directory are never both between "read by dcfs" and "reply". kprobes on `fuse_lock_inode`/`fuse_unlock_inode` (ordinary functions, `fuse_i.h:1409-1410`, not inlined; used by `dir.c` and also `readdir.c`) see the FUSE mutex, and `vfs_rename` sees renames only | `KernelDirLock` (`formal/README.md`) is the parent's `i_rwsem` **plus** FUSE's per-directory mutex (`fs/fuse/fuse_i.h:197`); the mutex has no tracepoint but has the kprobes above, and the inline `inode_lock` has neither (`lock:contention_begin` shows only a *contended* rwsem). Revalidation LOOKUPs (`fuse_dentry_revalidate`, on timeout or `LOOKUP_REVAL`) may be sent without the mutex and without the parent's `i_rwsem` (v7.3 `dir.c:391-433`, unverified at v6.18.59), contradicting the model's "every lookup": the consequence check is limited to the locked request kinds, and the model's assumption is the thing to correct if a trace shows otherwise. With one daemon thread the consequence holds trivially, so the check has force only once dcfs is multi-threaded; and with `FUSE_PARALLEL_DIROPS` requested the FUSE mutex is not taken at all, so `KernelDirLock` itself stops holding and the model's switch must be turned off for that configuration |
| A3 | A rename holds both parents and the victim across the request | `vfs_rename` entry and return (kprobes, both dentries' names by BTF and `%pd`) vs the request's frame span; the span lies inside the lock, so it shows the lock held at least that long, not its start (`lock_rename` is inlined into `do_renameat2`) | the child's lock |
| A4 | Writeback: dirty data reaches the backing in an order the durability model allows; `FSYNC` completes only after the data is durable | `writeback_*`, `block_rq_issue`/`complete` with the `rwbs` FUA/flush flags, filesystem sync events (`jbd2_*`, `xfs_log_force`, `btrfs_sync_file`), against dcfs's `FSYNC` frame | the device's volatile cache (QEMU's virtio-blk cache mode decides what the flush means) |
| A5 | Crash consistency: after a power cut the backing shows, per operation, the old or the new state (the model's old-or-new assumption, `formal/README.md` "The backing filesystem's crash consistency") | ext4: `jbd2_end_commit` tid and `jbd2_commit_logging` give the last *committed* transaction at the cut, and `jbd2_handle_start` ties operations to a transaction; XFS: `xfs_log_force` and the log-item/AIL events; btrfs: `btrfs_transaction_commit`, `btrfs_sync_fs` | the trace itself at a cut: the guest buffer dies with QEMU, so A5 needs the streamed channel ("Flight recorder design"); what the *device* held when power was cut (the guest cannot see the host's cut; the host can: QEMU's own trace backend, or the test harness's cut marker in the stream); recovery's replay (mount-time, a second boot's trace) |
| A6 | `FUSE_PARALLEL_DIROPS` off means lookup/readdir are serialized per directory; with it on, only the model's concurrent-request states occur | A2's events and `fuse_request_send` interleaving per directory | the kernel's dentry-state machine (`d_alloc_parallel`) has no event |
| A7 | Replies and interrupts: a request interrupted is answered `EINTR` or completes, never both | `fuse_request_end.error` against dcfs's reply; the interrupt itself has no kernel event (its `unique` is the target's with `FUSE_INT_REQ_BIT`, seen only in dcfs's header read) | the interrupt's arrival, the userspace thread's signal timing: **checkable only from the dcfs side** |

A1's `FORGET` half and A7's interrupt half pass vacuously with these
events and are listed as not checkable, not as checked. A3 and A5 are the two
with the most closure to gain: A5 is
the assumption most obviously about software the tests do not control.
For every row, the check *adds* a trace-vs-model comparison; none replaces an
existing check, and each states in its table row what it still cannot see.

## `Trace.tla` over one stream

Today `Trace.tla` reads `$DCFS_TRACE` (newline-delimited JSON, one
directory's projection), one step per dcfs event. Extension:

1. The stream is the `trace_marker` stream plus kernel events, read in
   `counter` order. The dcfs events keep their JSON; a kernel event becomes a
   JSON line from the reader (`k`, `unique` and `op` keys, as in
   `{"k":"fuse_send","unique":7,"op":"RENAME"}`), with its counter as `seq`.
2. The kernel side is new model state, so it is a new model, not an edit of
   `dcfs.tla`'s traced actions: `formal/kernel.tla` has the variables the
   dcfs model does not (the kernel's request queue by `unique`, the committed
   journal transaction id, the held rename parents) and the environment
   actions `KFuseSend(u, op)`, `KFuseEnd(u, err)`, `KJournalCommit(tid)`,
   `KRename(p1, p2)`. How it composes with `dcfs.tla` (a product whose kernel
   actions touch no dcfs variable, or a refinement) is the first step of the
   model work and is open here.
3. New trace-level properties: *Matched* (every `fuse_request_send` of a request
   kind has a dcfs frame with the same `unique` and a matching
   `fuse_request_end`; *Matched* is scoped by an explicit opcode set, the ones
   the model has frames for, since `INIT`, `DESTROY`, `STATFS`, `ACCESS`,
   `FLUSH`, `READ`, `WRITE`, `RELEASE`, `RELEASEDIR` and the xattr reads send a
   `fuse_request_send` with no dcfs frame, and `FORGET`, `BATCH_FORGET` and
   `INTERRUPT` send none; and normal kernel paths give a send with no end (a
   caller killed while its request is pending, `dev.c:539-555`) or an end with
   no send (a request queued on a connection already gone, `dev.c:407-411`; an
   abort after a daemon kill ends every in-flight request with no dcfs reply),
   so each of those is a modelled exception, not a violation); *OrderedByLock*
   (A2: frames of one directory do not overlap, when the lock is claimed);
   *CommitBeforeAck* (A4/A5: an `FSYNC` reply follows the journal's commit of
   its transaction, where "its transaction" is the jbd2 handle tid of dcfs's
   backing fsync, tied by pid; an fsync that starts no handle finds no
   transaction, and that is "no answer", never a pass). A4 and A5 overlap
   `formal/durability.tla`, which has no trace spec (the `dcfs_durability` row
   of `tools/repo_shape_models.txt`); the model step says whether
   `KernelTrace.tla` is durability's trace spec. Each is checked by TLC against
   the trace as the others are.
4. Known-bug cells: a trace with a dcfs frame no kernel send explains
   ("phantom request"), a send with no frame (a lost request), an `FSYNC`
   reply before `jbd2_end_commit` (the property must fail on it), as the
   model's other cells do (`formal/README.md`, "Known bugs: the model's own
   tests").
5. It is a new `formal/kernel.tla` with its own `KernelTrace.tla`
   (`formal-model-everything.md`: a model that adds or changes actions gets its
   own trace spec); the registry row (`tools/repo_shape_models.txt`) names
   both. `Trace.tla` EXTENDS `dcfs` and takes no kernel action, so
   `KernelTrace.tla` cannot simply extend `Trace`: it reuses its trace-reading
   operators (`Log`, `Events`, `ObsVal`) by the same definitions or by a shared
   module, a choice for the model step.
6. The projection: the Opus review's recommendation is adopted for now,
   `KernelTrace.tla` checks the whole run's joined stream (its start state
   allows a stream that begins mid-run, or validation runs capture with no
   loss), and `Trace.tla`'s directory projection stays as it is. It is still
   open to foreman-8. `Trace.tla` projects one directory. Kernel events
   that name a directory (`vfs_rename` by `%pd`, a FUSE request by the node
   of its dcfs frame) attach to it; `sched_switch`, `block_*`, `jbd2_*` and
   `writeback_*` name no directory and carry no `unique`, so A4 and A5 are
   per-run properties of the whole stream, A2, A3 and A6 per-directory. Whether
   the unit is one directory, one request or one run is the question for
   foreman-8 (below), and the model step settles it.

The extension is a model change first, tested by a trace file written by hand
(no kernel), then the code (the sink and the reader), then the guest run.

## Flight recorder design

What the harness does today decides the design (read at this commit, after
the Opus deciding review of 2026-10-31):

- The host ends a guest itself: `timeout` around QEMU
  (`QEMU_TIMEOUT` in `test/qemu/scripts/run-qemu.sh`, and the verdicts after
  it), and `kill -KILL` of QEMU when the `--kill-on` branch reads its marker
  (a power cut's boot 1), and at the time limit from that branch's watchdog
  subshell. No guest-side watchdog
  exists anywhere under `test/qemu/guest/`.
- The guest's `TEST_UNDECLARED_OUTPUTS_DIR` is `/tmp/test_undeclared_outputs`
  (set in `test/qemu/guest/init`), a tmpfs that dies with the guest. The host
  copies only profraw out; the serial log is the only artifact path
  (`test/qemu/README.md`, "The serial console log").
- The verdict is not only the test's exit status: the host also greps the
  whole serial log (`KERNEL_FAIL_RE` and `OOM_RE` in `run-qemu.sh`).
- QEMU passes no `-icount` or record/replay option, and the recorder and its
  checks run under KVM like every other guest test: TCG is the fallback for a
  host without `/dev/kvm`, and TCG with `-icount` is for a specific run that
  needs determinism, never an assumption of this design (russ, 2026-10-31: "Make
  sure TCG and -icount are used surgically for determinism when needed. It's a
  big performance penalty.").
- A buffer inside the guest therefore dies with the guest on a timeout or a
  cut, which are exactly F317's cases ("boot 1 never reached the cut",
  `docs/plan/log.md`). A dump taken by a guest process after the test fails
  cannot work.

**So the recorder streams out of the guest, and the host keeps the stream.**

1. *Where.* A tracefs instance of its own (`instances/dcfs-flight`; the global
   buffer is used by cost attribution, `test/qemu/README.md` "tracing", and
   `tools/nfs_stock_trace.cc` (`EnsureTracefs`, `Arm`) already shows the
   instance pattern). `trace_clock=counter`, `buffer_percent=0` (so a poll or
   splice wakes on any data and a hung run's events do not sit in the ring until
   half a buffer is full: `trace.c:6609`, default 50 at `:10479`), the events
   below, `tracing_on=1`, set after init's `insmod`s and before the test body.
   The event set comes from the test's own module list (`/etc/dcfs-modules`, the
   `insmod` loop of `test/qemu/guest/init`), not a fixed list: an event of a
   module the test did not load would make setup "partial" and so every such
   trace no answer, and `partial` is defined against the derived set. The
   instance's `mkdir` allocates the default 1408 KiB per CPU before
   `buffer_size_kb` can shrink it (`trace.c:944-946`, `:10184`), a transient the
   memory budget must cover.
2. *How out.* A small C++ reader (`guest/trace_recorder`, a Bazel `cc_binary` in
   the initramfs; no shell) reads the instance's binary `trace_pipe_raw` and
   writes it to a **virtconsole** port, an hvc tty put in raw mode. A generic
   virtio port is no use for the normal end: its write returns once the buffer
   is queued, not once QEMU has used it (`virtio_console.c:624-625`, `:836`,
   v6.18.59), so init cannot know the last record is out; only a console port
   waits for the host's acknowledgement: its write spins until QEMU has returned
   the buffer (`:636-638`), so the bytes are in QEMU's file when the guest's
   `write(2)` returns, and `tcdrain` on the raw tty adds only the retry path of
   hvc's output buffer (`hvc_console.c:481-484`). (A `virtconsole` cannot be
   opened as `/dev/vport*`: `:1034-1041`.) The stream is self-describing: the
   reader frames each page with its CPU and length and ships
   `events/header_page`, the `format` of every enabled event and the sub-buffer
   size first, because module and kprobe event type ids depend on the test's
   module set. A single write to a port is capped at 32 KiB (`:817`), so the
   reader handles short writes. `CONFIG_VIRTIO_CONSOLE=y` in the pinned kernel
   (`CONFIG_VIRTIO_CONSOLE` in `third_party/linux/required_options.txt`). The
   host side of the port is a `-chardev file` in `run-qemu.sh` writing to a file
   named by the run's `--log-name` in `TEST_UNDECLARED_OUTPUTS_DIR`: a power-cut
   test is two QEMU runs (the `--power-cut` usage in `run-qemu.sh`), the
   scenarios of `fault_power_test` would otherwise collide on one name, and
   QEMU's file chardev truncates on open unless `append=on`
   (`file_chr_open` in QEMU's `chardev/char-file.c`, read in an upstream tree
   at VERSION 11.1.50, not at the pinned v11.0.3). QEMU writes the file as
   data arrives, so it survives `timeout` and `kill -KILL` (the host page
   cache outlives QEMU; unverified, S1's second red test kills a guest). There
   is no supervisor, deadline or in-guest dump.
3. *When kept.* Every run keeps its file: R2 needs only failing runs to keep it,
   but a power-cut test's boot 1 ends "PASS (killed at the cut)" and the verdict
   that matters comes at boot 2, so deleting by a per-boot verdict would delete
   the trace of the failure (`run-qemu.sh`: the `--power-cut` branch runs boot 1
   with `--kill-on`, whose verdict is `PASS (killed at the cut)`). The size
   decides later (S6): a delete rule is added only if the measurement shows it
   matters. The reader's first record says whether its setup worked, and at a
   normal end it sets `tracing_on=0`, does its last drain with `O_NONBLOCK` (a
   blocking read of `trace_pipe_raw` never returns after `tracing_on=0`:
   `trace.c:8468-8479`), and sends a last record with `per_cpu/*/stats`'
   counters (`dropped`, `overrun`, `commit overrun`, and "read events":
   `Documentation/trace/ftrace.rst:774-790` at v6.18.59, `trace.c:8912`), so no
   event arrives after the count is taken. The host decides from what it
   received only, and only after the guest is off or dead: no setup record, a
   failed or partial setup, an empty stream, or a missing or nonzero loss count
   is no answer; and the number of events the host tool decoded for each CPU
   must equal that CPU's "read events", which also catches a console that lost
   data. At a normal end init waits for the reader to finish, which includes the
   `tcdrain`, before it powers off (before S1.2d2, `finish` in
   `test/qemu/guest/init` did not wait: `sync; sleep 0.2; reboot -f`, and its
   comment says the console's last bytes get lost at that reboot; the model's
   `reboot_without_wait` was that init; `finish` now runs
   `flight_recorder stop` first and waits for the drain). The init wait can
   hang if the host side is not connected, so the host side is always
   connected. The instance runs
   with `overwrite=0`: the reader consumes the ring, and a full ring drops the
   newest event, which the counters show. Overwrite mode would lose the oldest
   page instead, a different model, and is not used.
4. *Reading it back.* A host-side C++ tool turns the file into text or into the
   JSON of the Trace.tla extension. It reads the binary format from
   `Documentation/trace/ftrace.rst` (`trace_pipe_raw`) and
   `include/linux/ring_buffer.h`'s page layout, which S1's third red test
   exercises before anything depends on it. The tool merges the per-CPU pages
   by counter, treats a first record that is not the start marker as
   `incomplete`, and treats a torn last record from a kill as `incomplete`. It
   does not use gaps in the ids: the counter is one global atomic shared by
   every instance (`kernel/trace/trace_clock.c:148-157`), a read of
   `per_cpu/cpuN/stats` uses a value for its `now ts:` line (`trace.c:8904`),
   and a nested reserve reads the clock twice (`ring_buffer.c:4623`), so gaps
   with no loss are routine and would make nearly every real trace
   `incomplete`.

Streaming changes two things the first draft got wrong: `trace_pipe_raw`
*consumes* events, so the in-guest buffer is only a few pages deep and a slow
console loses events instead of overwriting them: lost events show in
`per_cpu/cpuN/stats` (`dropped`, `overrun`, `commit overrun`) and a stream with
any of the three nonzero in the run is **no answer** (R5 below),
never a trace with a hole. And the reader's own CPU time and the console's
throughput are the overhead to measure, not the buffer's size.

**Events** (the minimum that answers "what was stuck on what"): `fuse:*`,
`sched:sched_switch`, `sched:sched_wakeup`, `sched:sched_process_exit`,
`block:block_rq_issue`, `block:block_rq_complete`, `jbd2:jbd2_start_commit`,
`jbd2:jbd2_end_commit`, `jbd2:jbd2_commit_logging`, `xfs:xfs_log_force` (when
xfs is loaded), `btrfs:btrfs_transaction_commit`, `btrfs:btrfs_sync_fs`,
`writeback:writeback_write_inode`, `lock:contention_begin`,
`lock:contention_end`, kprobes on `fuse_lock_inode`/`fuse_unlock_inode` and
`vfs_rename` (A2, A3), and dcfs's `trace_marker` stream. The reader writes a
start marker as the first record after `tracing_on=1`, carrying
`CLOCK_MONOTONIC`: the counter clock's first value in a fresh instance is not 1
(the guest printed 2), so a stream is complete from its start marker.
`sched_switch` is the loud one; its rate decides whether the console keeps up
(measured in S6, and the reader's own pid is filtered from the sched events: it
would otherwise wake itself).

**dcfs's markers only exist in the traced binary.** `TraceRecorder` lives in
`//dcfs:main_static_traced` (`dcfs/BUILD.bazel`: "Only
//test/qemu's traced initramfs uses it"), so a plain guest has the kernel's
events but no dcfs markers. Whether every guest should run the traced binary
is a cost question for S1 (the recorder's work per event is a `write(2)`); the
default is: kernel events in every guest, dcfs markers in the guests that
already run the traced binary.

**The sink's errors are not fatal.** Today `TraceRecorder::WriteLine` ends in
`CHECK_OK` and retries a short write (`dcfs/testonly/trace_recorder.cc`). At
v6.18.59 `tracing_mark_write` (`kernel/trace/trace.c:7409`) caps a write at
`TRACE_MARKER_MAX_SIZE` (4096, `:7164`) and `write_marker_to_buffer` cuts it
again to `ring_buffer_max_event_size(buffer) - meta_size` (`:7189-7190`), so a
write returns *fewer bytes than asked*, and returns `-EBADF` when the buffer is
off (`:7191-7196`; also `-EINVAL` when `markers` is off, `:7417-7421`). The
existing retry loop would send the cut record's tail as a second `print` event,
the silent split the note forbids, and the `CHECK_OK` would abort dcfs when the
buffer is stopped. The marker sink therefore (a) never retries a short write,
(b) bounds dcfs's own record size below the limit and counts an oversized one as
a lost marker, (c) counts a refused write and keeps going, and (d) reports the
count in the last marker, so a lost marker is no answer, not a hole.

**What the recorder can do to a verdict** (the first draft missed these):

- *The harness's verdict reads the serial log*, so the reader must write
  nothing to the console that matches `KERNEL_FAIL_RE` or `OOM_RE`; a kernel
  `WARN` caused by tracing (a full buffer, a refused write) would fail a
  test that would otherwise pass.
- *Strace goldens and syscall budgets*: dcfs's marker writes appear as syscalls
  (`test/qemu/guest/strace_lib.sh` classifies unknown ones as "other",
  `test/qemu/guest/syscall_budgets.txt`), so a test that compares dcfs's
  syscalls sees them. The sink is enabled only where the test's strace
  comparison excludes `trace_marker`, or the comparison is taught to; S2 lists
  the tests.
- *Cost attribution*: the reader runs outside the test's cost cgroup
  (`COST_CGROUP` in `test/qemu/guest/init` and `cost_cpu_us` in
  `test/qemu/guest/cost_lib.sh`), but tracepoint and kprobe work runs in the
  context of the task that hits it, and the daemon and the test binary are in
  the cgroup (`COST_EXEC`, `/tests/cost_exec.sh`, in `test/qemu/guest/init`),
  so tracing does
  count against the CPU budgets: the on/off test compares CPU within the
  tolerance, not exactly.
- *Memory*: guests have 192 or 256 MiB (the `MEM=` defaults in `run-qemu.sh`),
  and the per-CPU ring pages count against `require_no_reclaim` and the OOM
  regex; the instance's `buffer_size_kb` is set small and measured.
- *Timing*: tracing shifts a nondeterministic test's schedule (below).
- *Slots*: the channel is a virtio-mmio device, and the microvm has four usable
  slots; see "The channel and the four slots".
- *kprobes*: with the recorder's kprobes enabled, an `O_TRUNC` open of
  `kprobe_events` fails with `EBUSY` (`kernel/trace/trace_kprobe.c:1341-1344`),
  so a test that clears probes that way (`flight_probe_test`) disables its
  events first or uses a append.

R1(a) is restated against the harness's real verdict: the recorder and its
reader never write to the serial log text the verdict reads, never touch a
test's filesystems, and never run in its cost cgroup; the S1 test shows this by
running a passing test with the recorder on and comparing its verdict inputs
with the recorder off: the verdict lines and the failure-pattern matches
(`KERNEL_FAIL_RE`, `OOM_RE`) equal, the I/O counts equal, the CPU within the
tolerance (the serial log and the cost differ from run to run, so they are not
compared byte for byte).

**The channel and the four slots.** The microvm has four usable virtio-mmio
slots, and a fifth device fails the guest with `genirq: Flags mismatch irq 8`
and a call trace that `KERNEL_FAIL_RE` matches (`test/qemu/README.md`, "SCSI
disks"; the SCSI disks section of `run-qemu.sh`). A virtio-serial device is one
more slot, so the worst-case tests do not fit it: counted from the BUILD files
(macros may hide more), `nfs_test` and `nfs_backing_test` use 4 slots in a plain
build and about 32 tests use 3 and a fourth with the coverage disk, which
`bazel coverage` adds. The choices, each to be measured and the first slice of
S1 to pick: (a) move those tests' disks to SCSI (one slot for all of them) or
drop the filler disk; (b) carry the coverage tar on a second port of the same
virtio-serial device, which frees the coverage slot; (c) check QEMU's microvm
`ioapic2` for more slots (not read); (d) a `qemu_test` refusal for a test that
would need more than four slots. A second ISA UART is not an option: the repo
measured the serial console at about 8 KB/s (`test/qemu/README.md`,
"Coverage"), far below a `sched_switch` stream, so every trace would be no
answer.

**Setup failure.** If the recorder cannot mount tracefs, make the instance,
set `trace_clock` or enable an event, the test still runs and its verdict is
unchanged; the host writes `recorder-setup-failed` naming the step, and a
failing test's outputs then say "no trace", which is no answer, never
"nothing found" (R5). The recorder's own guest test (S1) fails on any setup
failure, so the failure is caught where it is tested, not in every test.

**Overhead, to measure** (not yet measured): the same test with the recorder
off and on, under KVM: wall time, events per second, bytes lost
(`per_cpu/cpuN/stats`), console throughput, the reader's CPU. Tracepoints
are static keys (unverified until read), so a disabled event costs a nop;
`counter` adds a shared atomic. The first measurement picks the event set and
the instance's buffer size; the numbers go in this note.

## Timing perturbation

KVM runs real threads at wall speed, so tracing shifts interleavings, and
that is the mode the recorder and its checks run in, like every other guest
test. The plan is to measure the recorder's cost under KVM, report it, and
never use the traced run's timing as evidence of the untraced run's. A test
that flips with the recorder on is a nondeterministic test found, and is
reported (R1(b)).

Determinism is an option for one specific run, never a default: TCG with
`-icount` gives deterministic execution (`qemu-options.hx`, "-icount": the
virtual CPU runs one instruction every 2^N ns of virtual time) but not cycle
accuracy, and its cost is TCG's, which the repo measures at 2 to 12 times
KVM's time (`test/qemu/BUILD.bazel`, the `tcg_boot_test` comment) before
`-icount`'s own slowdown. A run that needs it (a nondeterminism under
investigation, foreman-8's closure) names the reason and the cost in its own
note and passes the option for that run only; `run-qemu.sh` passes none today
and this effort adds none.

## Foreman-8's closure work

foreman-8 removes nondeterministic tests by mapping runs onto model states;
richer traces give richer states, so this effort is its *input*, not its
twin. The seam: foreman-8 owns the mapping from a run to model states and the
choice of tests; this effort owns the stream (what it contains, its order, its
capture). Coordination: foreman-8 states the model variables it cannot yet
observe (the kernel's request queue, the committed journal transaction at a
cut), and the A1 to A7 table says which tracepoint supplies each. Open
question to foreman-8 (sent 2026-10-31): is the unit one request, one
directory (`Trace.tla`'s projection) or one run? The Opus review's answer, which
this note adopts for now: `KernelTrace.tla` checks the whole run's joined
stream, and `Trace.tla`'s directory projection stays as it is.

## Production path and slices

The path, first input to last output: the guest boots; init mounts tracefs and
starts the reader after the `insmod`s (S1); the test runs; dcfs writes markers
(S3, with `unique`: S2); the kernel's events join them; the reader streams the
instance over the virtio-console to `flight-bootN.raw` on the host; the test
ends, times out or is cut; the host keeps `flight-bootN.raw` (S1 keeps every
run's file, S6 decides a delete rule: item 3, "When kept", of the capture
channel in "Flight recorder design"); on a validation run the
host tool turns it into the `KernelTrace.tla` input (S4) and TLC checks it
(S5).

- **S0** (this note, no code): merged, reviewed three times.
- **S0b recorder model**: merged (`formal/flight_recorder.tla`, its README, the
  registry row with a gap line). The test's verdict never depending on the
  recorder, the sink's refused writes (S3) and the host's keeping of a
  timed-out run's file are outside it; S1's tests cover the first, and S1.2f's
  time-limit kill test covers the last.
- **S1.0 guest probe**: merged (`//test/qemu:flight_probe_test`): tracefs,
  instance, counter clock, markers, stats names, fuse events, the `vfs_rename`
  kprobe.
- **S1.1 the three red tests of the channel**, first, so they become known
  before anything depends on them, with the host-side check run by `run-qemu.sh`
  after QEMU exits (a small C++ check binary named by the test:
  `--flight-check`; the shell holds only an option and two calls, because the
  shell of `test/qemu/` only shrinks, and the CPU-pinning block moved to C++ in
  the same change to pay for them). Done: (1) *the port itself*, merged when
  this note says so: the guest writes a pattern with all 256 byte values (0x00,
  0x0a and 0x0d included, 300000 bytes) through `/dev/hvc0` in raw mode, and the
  host file equals the pattern byte for byte, under KVM (16 ms, about 18 MiB/s;
  a one-off forced-TCG run took 67 ms and is not kept as a test, because the
  recorder is a KVM matter; the UART is capped at about 11.5 KB/s). A tty write
  is one call for the guest; the hvc driver moves it in pieces of its 4 KiB
  output buffer. Test (1) does not show that the file is written as bytes
  arrive: (2) does. Done: (2) *survival*
  (`//test/qemu:flight_channel_kill_test`): the guest sends the pattern, drains
  and prints a marker, the host kills QEMU with `--kill-on` at the marker (the
  harness's existing marker kill, not a timeout), and the file is the whole
  pattern, so the bytes were in QEMU's file when the guest's write and drain
  returned and reached it as they arrived (the test does not show that `tcdrain`
  itself waited: the write is already synchronous on a console port,
  `virtio_console.c:636-638`, `hvc_console.c:480-490`); a control that printed
  the marker before the send failed the run, so the check is not vacuous. Moved
  to S1.2 for (2): the time-limit kill (the `--kill-on` watchdog subshell of
  `run-qemu.sh`) and two boots with different `--log-name`s keeping two files
  (the file name then comes from `--log-name`, not the fixed `flight.raw`).
  Done: (3) *the format*: a guest with at least 2 vCPUs writes known markers
  pinned to each CPU over several sub-buffers with a partial last page, and the
  host decoder returns exactly those payloads, merged in counter order, with
  each CPU's decoded count equal to its "read events" and "dropped events" zero.
  Each test reports the slot count it used; a refusal in `qemu_cc_test` for a
  spec over four slots is part of S1.2 (option (d) above), and the first slice
  picks among options (a) to (c). The init wait is S1.2's, not test (1)'s.
- **S1.2 the reader and the wiring**: the guest reader, the init wait, the
  package-version and `uname -r` record, and the decoder
  S1.1 needs (the decoder is S4's, built here as a library; S4 adds the JSON
  for `KernelTrace.tla`). Test first: a guest test whose child hangs, ended by
  `--kill-on` on a guest marker (a timeout is load-sensitive), must leave a file
  holding the hung request's `fuse_request_send` with no `fuse_request_end`
  after it and the waiting task's last `sched_switch`; and an on/off test that
  runs a passing guest with the recorder on and off and compares the verdict
  lines, the failure matches, the I/O counts and the CPU within the tolerance.
  There is no host keep step in S1.2: every run keeps its file and S6 decides a
  delete rule (Main, 2026-11-18; "Flight recorder design", item 3, "When kept").
  The flight-recorder trace spec moved to S4/S5, where its input, the decoder
  JSON S4 builds, will exist (Main, 2026-11-18); the gap line stays until then.
  The time-limit kill and the two-boot file names, moved from S1.1's test (2),
  come here too. S1.2d2 (the recorder program and its init wiring) is
  `test/qemu/guest/flight_recorder.cc`: `flight_recorder start` stands where
  init printed `boot: kernel ...` and `stop` where `finish()` ran `sync`, so
  that `guest/init` keeps its shell-line count (the cap only shrinks); `start`
  returns once the recorder's setup is done, `stop` waits on a pidfd for the
  recorder, which has drained the port by then. Without a filter on its own pid
  the recorder records its own context switches and never goes idle (a 3.3 MB
  stream from a test that wrote 600 markers), so the `sched_switch` filter
  excludes it. The command-line word `dcfs_flight_recorder=off` (the channel
  tests, which use the port themselves) or `=fail` (the test that the recorder
  does not change a verdict) sets what it does.
- **S2 `unique` in `events::Request`**, in two slices: S2a the slot and the
  events (merged), S2b the trace line and the real receive point. From
  `SessionLoop::ServeNext`'s header read, through the recorder's frame, and
  the real receive point marked (below); unit test with hand-built buffers
  (`dcfs/dir_cache_fs_test.cc` already builds `fuse_in_header`s).
- **S3 `trace_marker` sink**: with the non-fatal write above; guest test: the
  markers appear in `counter` order next to `fuse_request_send`.
- **S4 the decoder's JSON and `KernelTrace.tla`**, with its model and
  known-bug cells first, then A2/A5's checks one row at a time. The
  flight-recorder trace spec (moved here from S1.2, Main 2026-11-18) is built
  with it, and `gap: flight_recorder` comes off with it.
- **S5 TLC on the decoder's output**: TLC checks `KernelTrace.tla` against a
  decoded trace, after S4.
- **S6 overhead**: the measurement settles the event set and the buffer size.
- **S7 the recorder on in every guest**: after S6, in a separate step whose
  test is the large tier's result with the recorder on equal to the result
  with it off (R1(b): a test that flips is reported).

## Unverified, and open

- Overhead, console throughput and the instance's buffer size: unmeasured.
- The capture channel is a design, not tried: QEMU's `virtio-serial` with a
  `virtconsole` on a `-chardev file` (QEMU's docs, to be read before S1.1), that
  the host file keeps what QEMU wrote before `kill -KILL`, that the hvc write is
  synchronous with the host (`virtio_console.c:636-638`), and the binary
  `trace_pipe_raw` format (`ftrace.rst`, `include/linux/ring_buffer.h`): the
  three red tests of S1.1.
- v6.18.59 was read for `trace.c:7164-7196`, `:7409-7440` and the files under
  "The kernel that runs"; `fuse_lock_inode`, `readdir.c`, `inode.c`'s
  `fc->dev` and the revalidation path were read only in the v7.3 tree.
- `-icount`: not passed by this harness. It is an option for a specific run that
  needs determinism, with its cost stated ("Timing perturbation"); the recorder
  and its checks do not assume it or TCG.
- Verified in a guest on 6.18.59 (`//test/qemu:flight_probe_test`, five tests,
  2026-10-31): tracefs mounts from the test, an instance takes
  `trace_clock=counter` and `overwrite=0`, `trace_marker` writes come out in
  write order with strictly increasing counts on one CPU, `per_cpu/cpu0/stats`
  names `overrun`, `dropped events` and `commit overrun`, the `fuse` events
  exist in an instance, and the `vfs_rename` kprobe prints both names. Not
  verified: counts across several CPUs, `trace_marker` writes from dcfs's own
  process and mount namespace, and the xfs, jbd2 and btrfs events (their
  modules).

- Whether the xfs tracepoints appear under their own `events/xfs/` directory
  after `insmod`: the module's tracepoints register at load; read after loading.
- QEMU's virtio-blk cache mode and what A5 can say about the device cut.
- A kernel tracepoint seen only at v6.18, not v6.18.59: none; every
  citation above was re-read at v6.18.59 (`git diff v6.18 v6.18.59` per file
  for the twelve files under "The kernel that runs"; `sched.h`, `lock.h`,
  `block.h`, `jbd2.h`, `writeback.h`, `fuse_trace.h` and `rwsem.c` had an
  empty diff).
- Claims about kernel behavior that no source line above backs (the
  `trace_marker` write path under load, "tracepoints are static keys", the
  cost of `counter`) are unverified until measured or read.
- The A1 to A7 table is a list of what *could* be checked; none is built.
  A1's FORGET half and A7's interrupt half are marked not checkable.
