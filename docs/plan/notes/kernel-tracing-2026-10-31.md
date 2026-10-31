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
and its dump never change a test's verdict, (b) a test whose verdict flips
because tracing shifted its schedule is a nondeterministic test found, and is
reported, not hidden ("It changes no verdict", below). R2: a failing or
timed-out test leaves the buffer in its outputs without the test's cooperation.
R3: kernel events and dcfs events are one stream with a defined total order. R4:
every kernel event a check relies on exists in the kernel that runs (6.18.59,
below), cited by file and line. R5: a missing or empty trace is "no answer",
never a pass (`fail-no-answer.md`).

**Property.** Modelled before the code that enforces it: see "Trace.tla over
one stream". The new model properties are listed there.

**Check.** Against the intent, not a count: a seeded stall (a test that hangs
on purpose) must produce a dump from which a person can say which side was
waiting for which.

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

### The pin floats without a lockfile change (a reproducibility gap)

Main asked whether the apk is pinned by version and hash. It is not.
`third_party/alpine/alpine.bzl` (module docstring) and
`third_party/alpine/README.md` ("The pin is the branch") say so: the pin is
`branch = "v3.24"`; "No package version appears in our tree", "Nothing is
recorded in MODULE.bazel.lock", and `alpine_package` "takes the branch's
current version of each named package". What is checked is authenticity (the
index's and each apk's RSA signature, the index's `C:` checksum, the data
hash), not identity: any build Alpine signs into the branch is accepted. What
a run took is in `resolved.json` inside Bazel's output base only.

So the kernel, QEMU and the filesystem tools can change between two runs of
the same commit with no change in the tree. Consequences, for this effort and
beyond:

- A trace or a failure cannot be tied to a kernel version after the fact,
  unless something records it: the tracepoints and lines cited above can move
  at any patch release (they did between v6.18 and v6.18.59).
- The old apk may be gone: Alpine's mirror carries the branch's current
  builds, so an earlier commit can usually not be rebuilt as it ran
  (not verified against the mirror's retention; check before relying on it).
- A flaky test and a changed kernel look alike.

This is russ's decision (2026-10-18: "pin to a major+minor, and let the patch
version float", quoted in `third_party/linux/README.md`), so the note proposes
and does not change it. Two proposals, the second smaller:

1. **Record, don't pin.** Every guest's dump (the flight recorder's outputs)
   and every test log begins with the kernel release (`uname -r`) and the
   `resolved.json` digest of the packages the guest used, so a failure names
   the kernel it ran on. It changes no verdict and needs no ruling change.
2. **Lock by version and hash.** A checked-in `third_party/alpine/lock.json`
   (package, version, the index's `C:` checksum and the data hash), written by
   a tool and read by `alpine_package`: the fetch fails when the index offers
   another version unless the lock is updated in a reviewed commit, and the
   fetched apks are kept in the remote or disk cache by hash so a rebuild does
   not depend on the mirror. It keeps russ's rule (major.minor, floating
   patch) by making each float *a commit* that a test run proves: the bump
   commit runs the large tier. That is a change to the 24.x step and a
   ruling, not part of this effort.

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
| `TRACER_SNAPSHOT` | **no** | no `snapshot` file: the dump is the live buffer, read after `tracing_on=0` |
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
  (`:3440`) are real functions: reachable by kprobe with `%pd` of their
  dentry arguments. The directory's inode lock is taken inline
  (`inode_lock` is a header function), so it has no probe; what is visible
  is `lock:contention_begin` (`kernel/locking/rwsem.c:1066` read, `:1153`
  write), which fires only when the lock was *contended*.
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
  `tracing_mark_write`. One `write(2)` becomes one `print` event, its text cut
  at 4096 bytes.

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
`trace_clock=counter`: the sequence number is the order, and a read is meant
to merge the per-CPU buffers by it (the read path is not read yet:
unverified). The cost: no wall time in the stamps (the recorder
also writes a `trace_marker` line with `CLOCK_MONOTONIC` every so often so a
person can place the stream in time), and one shared atomic per event
(contention; not yet measured).

## Tool choice

**In-tree ftrace/tracefs (recommended).** For: it is in the kernel the repo
already pins; no build, no module, no signing, no version coupling beyond
tracepoint names; `trace_marker` joins user and kernel events in one buffer
with one order (R3) at the price of a `write(2)`; kprobes with BTF reach
`lock_rename` and its arguments without a module; overwrite mode is the flight
recorder; the reader is a C++ program that reads
`/sys/kernel/tracing/trace`. Against: no snapshot, no function tracer, no
in-kernel filtering by histogram; the raw text format is verbose (a binary
`trace_pipe_raw` reader is possible and is the cheaper choice if size matters).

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
(`third_party/linux/BUILD.bazel:12`), `kernel_config_test.py`
checks `required_options.txt` against the apk's config, and the from-source
build (phase 3, about 690 s cold, host flex/bison/libelf/bc) is retired.

What a build would buy: `TRACER_SNAPSHOT` (a snapshot of the buffer at the
instant a trigger fires, e.g. when the watchdog trips, without stopping the
recorder), `BLK_DEV_IO_TRACE`, `FUNCTION_TRACER` and function_graph (the path
inside `lock_rename`'s callers), `HIST_TRIGGERS` (per-request aggregation in
the kernel), `USER_EVENTS`, `LOCKDEP` (lock_acquire events).

What it would cost: the cold build every cache miss; a patch-version
chase by hand (Alpine's patches and fixes stop arriving); a kernel that is
no longer the one dcfs users run (Alpine's config is close to a distribution
default: what the closure covers is "the software dcfs's behavior depends
on"; a custom kernel is a different kernel); `kernel_config_test` becomes a
config we own. Value check: every capability above is a convenience for the
recorder or reads inside the kernel; none is needed for R1 to R5. The dump
without a snapshot is `tracing_on=0` then a read, which is what the watchdog
can do (it fires when the test is already stalled). A built kernel stays an
option if a check needs `FUNCTION_TRACER` (a step that would trace
`lock_rename`'s callers) or `LOCKDEP`: that is the trigger to revisit, with
a separate design note. Recommendation: use what Alpine ships.

## The join: dcfs's events carry `unique`, nodeid and names

The kernel's two FUSE events carry `unique` but no nodeid or names. dcfs sees
the same `unique` in each request's `fuse_in_header`. Two facts from the
code and the library, both read:

- `dcfs/session_loop.cc` receives each message itself
  (`fuse_session_receive_buf`, `:69`, `:114`) and already parses the header
  (`OpcodeOf`, `:30-35`, `struct fuse_in_header`). So `unique` is at hand
  in `SessionLoop::ServeNext`, without a libfuse accessor.
- libfuse 3.18.2's public API has **no** `fuse_req_unique`:
  `include/fuse_lowlevel.h` at tag fuse-3.18.2 has no such function; `unique` is
  a private field (`lib/fuse_lowlevel.c:3540` `req->unique = in->unique`). The
  value must come from the raw header, in the loop, and travel to the request
  frame. `events::Request` (`dcfs/protocol_events.h:235`) has no `unique` today.

Design: the loop reads `unique` from the header and puts it in
`events::Request`; the recorder's request frame (`TraceRecorder::RequestBegin`)
carries it; and a new sink writes each protocol event to
`trace_marker` as `DCFS <unique> <dir> <json>`, the same record
`TraceRecorder::WriteLine` writes today (`DCFS-TRACE <trace> <dir> <json>`)
under the 4096-byte cut (the longest events, listings, are chunked or
cut with an explicit marker; a cut is a loud "no answer", not a silent
truncation). Joining on `unique` and `connection` gives one record per
request: queued (kernel `fuse_request_send`), read (dcfs's first event),
each protocol step with its nodeid and names, each backing syscall
(`syscalls:*`), the reply (dcfs), completed (`fuse_request_end`, with
`error`). It needs no kernel change.

Caveats, so the join is an equality and not a hope (read at v6.18.59,
`fs/fuse/dev.c`):

- `FORGET` and `BATCH_FORGET` have **no kernel event**: they are queued by
  `fuse_queue_forget` (`:430`), and their `unique` comes from
  `fuse_get_unique_locked` (`:1327`, `:1358`) with no `trace_fuse_request_send`
  (that is called only from the two `fuse_request_assign_unique*` functions,
  `:386`, `:396`). dcfs has no protocol-event frame for them either
  (`dcfs/fuse_ops.cc:124-125`: only the invariant checks' request frames name
  them), so the join has nothing on either side for them.
- A `FUSE_INTERRUPT` is sent with the target's `unique` OR'd with
  `FUSE_INT_REQ_BIT` (`:1277`), so it links to its target by
  masking one bit, and it too has no `fuse_request_send` event of its own.
- `unique` is not reused within a connection: `fuse_get_unique_locked`
  (`dev.c:308-312`) adds `FUSE_REQ_ID_STEP` to a per-queue counter, so
  (`connection`, `unique`) is a key (the 6.18.59 file, read directly).
- `connection` is the `dev_t` of the `/dev/fuse` mount, so with one mount per
  test the pair is a key.

## Where kernel events check the model's environment

The model `formal/dcfs.tla` assumes a kernel side. Each row below names the
assumption, the tracepoints that could check it in a real run, the
tracing-visible state, and what is *not* visible (so the closure says what it
can't, per `philosophy.md`).

| # | Model assumption | Checked by | Not visible |
|---|---|---|---|
| A1 | The VFS sends dcfs requests of the kinds and in the order the model's environment allows (a `LOOKUP` before an operation on the child; `RELEASE` after `OPEN`). `FORGET` has no kernel event, so it is **not checkable** with these events | `fuse_request_send`/`_end` (opcode, `unique`), joined with dcfs's frames | a request the kernel answers from its own dentry/attr cache never reaches FUSE (visible only as the absence of a send; the absence is checkable against the model's cache-timeout rule) |
| A2 | The kernel serializes operations in one directory (`KernelDirLock`, `formal/Trace.tla`'s `DCFS_TRACE_LOCK`) | `fuse_request_send` order per directory, and the *consequence*: two requests on one directory are never both between "read by dcfs" and "reply". `lock_rename` (kprobe) sees renames only, not lookups or readdirs | `KernelDirLock` (`formal/README.md`) is the parent's `i_rwsem` **plus** FUSE's per-directory mutex (`fs/fuse/fuse_i.h:197`, taken by `fuse_lock_inode`, used in `dir.c`), and neither the inline `inode_lock` nor that mutex has a tracepoint (`lock:contention_begin` shows only a *contended* rwsem). With one daemon thread the consequence holds trivially, so the check has force only once dcfs is multi-threaded; and with `FUSE_PARALLEL_DIROPS` requested the FUSE mutex is not taken at all, so `KernelDirLock` itself stops holding and the model's switch must be turned off for that configuration |
| A3 | A rename holds both parents and the victim across the request | `lock_rename` entry/return (kprobe, kretprobe) vs the request's frame span | the child's lock |
| A4 | Writeback: dirty data reaches the backing in an order the durability model allows; `FSYNC` completes only after the data is durable | `writeback_*`, `block_rq_issue`/`complete` with the `rwbs` FUA/flush flags, filesystem sync events (`jbd2_*`, `xfs_log_force`, `btrfs_sync_file`), against dcfs's `FSYNC` frame | the device's volatile cache (QEMU's virtio-blk cache mode decides what the flush means) |
| A5 | Crash consistency: after a power cut the backing shows, per operation, the old or the new state (the model's old-or-new assumption, `formal/README.md` "The backing filesystem's crash consistency") | ext4: `jbd2_end_commit` tid and `jbd2_commit_logging` give the last *committed* transaction at the cut, and `jbd2_handle_start` ties operations to a transaction; XFS: `xfs_log_force` and the log-item/AIL events; btrfs: `btrfs_transaction_commit`, `btrfs_sync_fs` | what the *device* held when power was cut (the guest cannot see the host's cut; the host can: QEMU's own trace backend, or the test harness's cut marker in the stream); recovery's replay (mount-time, a second boot's trace) |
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
3. New trace-level properties: *Matched* (every `fuse_request_send` of a
   request kind has a dcfs frame with the same `unique` and a matching
   `fuse_request_end`; *Matched* is scoped by an explicit opcode set, the
   ones the model has frames for, since `INIT`, `DESTROY`, `STATFS`, `ACCESS`,
   `FLUSH`, `READ`, `WRITE`, `RELEASE`, `RELEASEDIR` and the xattr reads send a
   `fuse_request_send` with no dcfs frame, and `FORGET`, `BATCH_FORGET` and
   `INTERRUPT` send none); *OrderedByLock* (A2: frames of one
   directory do not overlap, when the lock is claimed); *CommitBeforeAck*
   (A4/A5: an `FSYNC` reply follows the journal's commit of its transaction).
   Each is checked by TLC against the trace as the others are.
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
6. The projection is open. `Trace.tla` projects one directory. Kernel events
   that name a directory (`lock_rename` by `%pd`, a FUSE request by the node
   of its dcfs frame) attach to it; `sched_switch`, `block_*`, `jbd2_*` and
   `writeback_*` name no directory and carry no `unique`, so A4 and A5 are
   per-run properties of the whole stream, A2, A3 and A6 per-directory. Whether
   the unit is one directory, one request or one run is the question for
   foreman-8 (below), and the model step settles it.

The extension is a model change first, tested by a trace file written by hand
(no kernel), then the code (the sink and the reader), then the guest run.

## Flight recorder design

**Always on, in every guest.** `test/qemu/guest/init` will mount tracefs (today
it mounts proc, sysfs, devtmpfs and tmpfs, `guest/init:29-32`); a small C++
program (`guest/trace_recorder`, a Bazel `cc_binary`, in the guest's initramfs)
sets, after init's `insmod`s (a module's events exist only once it is loaded;
`fuse`, `jbd2`, `ext4`, `xfs` and `btrfs` are `=m`, and a test's `modules` list,
`test/qemu/qemu_test.bzl`, is loaded by init before the test body: read in the
README, not checked per test) and before the test body runs: `trace_clock` to
`counter`, `buffer_size_kb`, `overwrite=1` (the default), the events below,
`tracing_on=1`.

**Events** (the minimum that answers "what was stuck on what"): `fuse:*`,
`sched:sched_switch`, `sched:sched_wakeup`, `sched:sched_process_exit`,
`block:block_rq_issue`, `block:block_rq_complete`, `jbd2:jbd2_start_commit`,
`jbd2:jbd2_end_commit`, `jbd2:jbd2_commit_logging`, `xfs:xfs_log_force`
(when xfs is loaded), `btrfs:btrfs_transaction_commit`,
`btrfs:btrfs_sync_fs`, `writeback:writeback_write_inode`,
`lock:contention_begin`, `lock:contention_end`, and dcfs's `trace_marker`
stream. `sched_switch` is the loud one (every context switch): its rate
decides the buffer size and is the one measured first.

**Buffer.** Per CPU, `buffer_size_kb` large enough for the longest test's
last seconds: a number to set from the measurement (events per second per
CPU under the heaviest guest test, times the seconds the watchdog needs),
not guessed here. Overwrite mode keeps the newest: a failing test's
tail is what is wanted.

**Overhead, to measure** (not yet measured): the same test with the
recorder off and on, in a guest under KVM and under TCG: wall time, the
events per second, bytes lost to overwrite (`per_cpu/cpuN/stats`). Tracepoints
are static keys, so a disabled event costs a nop, an enabled one costs a
buffer reservation and a store; `counter` adds a shared atomic. The first
measurement picks the event set and the size; the number goes in this
note.

**The dump.** The guest's init holds the trace reader as a supervisor of
the test: on a nonzero exit, a signal, or the watchdog's timeout, it sets
`tracing_on=0`, copies `/sys/kernel/tracing/trace` (and `per_cpu/*/stats`)
to the guest's outputs directory, which the host side already collects into
`test.outputs` (`TEST_UNDECLARED_OUTPUTS_DIR`: the outputs path is the one
`test/qemu/scripts/run-qemu.sh` uses for the guest's other artifacts). A
passing test discards the buffer unless a flag says to keep it.
It reads *after* the verdict is fixed and writes only to the outputs: the
verdict is the test's exit status, taken before the dump runs, and a dump
that fails to write is reported next to the verdict, never in place of it
(R1; `fail-no-answer.md`: a missing dump is not "no problem found").

**Setup failure.** If the recorder cannot mount tracefs, set `trace_clock`
or enable an event, the test still runs and its verdict is unchanged; the
outputs carry a `recorder-setup-failed` file naming the step, and a failing
test's outputs then say "no trace", which is no answer, never "nothing found"
(R5). The recorder's own guest test (S1) fails on any setup failure, so the
failure is caught where it is tested, not in every test.

**It changes no verdict**: (a) the recorder only reads and writes outside
the test's filesystems; (b) tracing perturbs timing, so a test that was
passing by luck may fail with it on: that is a nondeterministic test being
found (R1 asks for no verdict change from the *recorder's code*, not from
the schedule it perturbs); the first proof is the large tier's result with
the recorder on equals the result with it off, and a test that flips is
reported, not hidden; (c) under TCG, QEMU's deterministic mode has virtual
time: instruction count, not wall clock, decides the order; the recorder's
instructions shift the schedule once, deterministically, the same on each
run.

## Timing perturbation

KVM runs real threads at wall speed, so tracing shifts interleavings; TCG
is deterministic. For the nondeterministic tests that matters in KVM, not in
TCG (the repo's closure aim removes the nondeterministic tests; foreman-8).
The plan is to measure both, report both, and never use the traced run's
timing as evidence of the untraced run's.

## Foreman-8's closure work

foreman-8 removes nondeterministic tests by mapping runs onto model states;
richer traces give richer states, so this effort is its *input*, not its
twin. The seam: foreman-8 owns the mapping from a run to model states and
the choice of tests; this effort owns the stream (what it contains, its
order, its dump). The coordination: foreman-8 states the model variables it
cannot yet observe (the kernel's queue of requests, the committed journal
transaction at a cut), and this note's table A1 to A7 says which tracepoint
supplies each. Open question to foreman-8: is the unit one *request* (so a
`unique`-joined record is its row) or one *directory* (`Trace.tla`'s
projection)? I propose to keep the directory projection and add the kernel
events as above.

## Production path and slices

The path, first input to last output: the guest boots; init mounts tracefs
and starts the recorder (S1); the test runs; dcfs writes its events to
`trace_marker` (S3, with `unique`: S2); the kernel's events join them; the
test ends or the watchdog fires; the supervisor stops the buffer and copies
it to outputs (S1); the host collects `test.outputs`; on a validation run,
the reader turns the stream into `$DCFS_TRACE` (S4) and TLC checks it (S5).

- **S0** (this note, no code): reviewed and accepted by Main.
- **S1 flight recorder**: the guest recorder and dump; step on the path: boot
  to outputs. Test first: a guest test whose child hangs, whose failing
  watchdog must leave a nonempty trace with a `fuse_request_send` in it; and a
  test that checks the recorder does not change a passing verdict.
- **S2 `unique` in `events::Request`**: from `SessionLoop::ServeNext`'s
  header read, through the recorder's frame; unit test with hand-built
  buffers (`dcfs/dir_cache_fs_test.cc` already builds `fuse_in_header`s).
- **S3 `trace_marker` sink**: `TraceRecorder::WriteLine` to tracefs; guest
  test: the markers appear in the buffer in `counter` order next to
  `fuse_request_send`.
- **S4 reader and kernel-event JSON**; **S5 `Trace.tla` extension**, with
  its model and known-bug cells first, then A2/A5's checks one row at a time.
- **S6 overhead**: the measurement, which settles S1's event set and size
  (so S6's number lands before S1's defaults do; S1 starts with a
  conservative set).

## Unverified, and open

- Overhead and buffer size: unmeasured.
- tracefs mount point and permissions in the guest's init; that
  `trace_marker` accepts writes from dcfs's unprivileged-looking mount
  namespace (dcfs runs as root: `root-required.md`) were not tried.
- Whether `%pd` on a kprobe argument works for `lock_rename`'s arguments at
  this exact build (`PROBE_EVENTS_BTF_ARGS` is on; the BTF of the apk's kernel
  must contain the function): try it in a guest first.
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
