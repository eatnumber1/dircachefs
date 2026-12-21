# A pure core checked by trace validation: a design study

Written by: Sonnet 5.5 (2026-12-21), a worker for Product

Status: design study for row F2004, no code changed, for russ to approve
before any code moves. Read at main `e47eccd7d`. Nothing was built or run:
every count below comes from `grep`, `wc` and the files named beside it,
and a number that is not from this tree says where it is from.

**Read this first: the test classification is by name, not by reading.**
I did not read the assertions of the guest scripts or of the unit cases.
Every classification and every deletion in section 4 and section 5 rests on
a test's name, `docs/design.md`'s test table and the file's header comment.
Each deletion is therefore a candidate that needs an assertion-level audit
in its own slice, and a `Weakens:` line that names the subsuming check and
one of the conditions of `AGENTS.md` item 4.

The ask (russ, 2026-12-21, F2004, relayed): a pure core with no system
calls whose every transition is one TLA+ action, checked by trace validation
of every guest test's trace, so that guest tests shrink to the shell and the
pinned kernel facts; and, for each slice, which tests it lets us delete,
listed per test.

## 0. The answer in brief

**The idea in three sentences.** Make the protocol a function
`Step(state, input) -> (state', effects)` over explicit values, with no
syscall, no SQLite call and no clock inside it. Its inputs are decoded FUSE
requests and the results of effects it asked for; its effects are backing
calls, cache operations, replies and notifications, which a thin shell
executes and feeds back. Each `Step` between two effects is one model
action, so the recorder's events come from the core's own transitions, and
the core can be run against the spec both on recorded traces and on every
transition of the spec's bounded state graph.

**Two corrections to the premise, found while reading.**

1. Trace validation is not limited to two traces today.
   `formal/README.md:trace-validation`
   and the build files show directory traces against `dcfs.tla` from the
   forged-request harness (`dcfs/BUILD.bazel`, the `tla_trace_test` over
   `TRACE_GROUP_FILTERS`, sharded) and from four guest scripts
   (`test/qemu/BUILD.bazel:TRACED_GUEST_SCRIPTS`: `crash`, `power`,
   `rename`, `create`); and file traces against `reval.tla`, nodeid traces
   against `lifetime.tla` and identity traces against `ident.tla`, from the
   harness only (`formal/README.md:trace-validation-of-files`,
   `formal/README.md:trace-validation-of-nodeids`,
   `formal/README.md:trace-validation-of-identities`: "the guests' recorder
   does not"). If russ meant "only the identity and lifetime traces reach
   the nodeid models", that is right; if he meant the whole of trace
   validation, it is wider. I did not run any of it.
2. rattle (section 1) is a verified-programming-language project; I found
   no pure-core or effect-interface design in its README or threat model.
   The study stands on the description in the request, not on rattle. Its
   README does say that contracts "can say which system calls a function
   makes" and lists unifying that with an effect system as an open
   question (section 1.1).

**Recommended structure.** (a), sans-I/O: the core returns effect values and
the shell executes them. It is the one in which a transition is a function
call on a value, so a model state can be mapped to a core state and one
step compared with one action (section 1.5). Ports behind interfaces, (b),
leave the state of a request in flight on the C++ stack, where it cannot be
named. That is the whole argument; the ruling against a `Backing` class
(`docs/rules/style/no-backing-class.md`) is no support for it (section
1.5). The same core can be driven synchronously today and by io_uring
coroutines later.

**The check.** Per-trace validation, which exists, proves only that each
recorded run is a behaviour of the spec. The strongest practical addition is
a bounded exhaustive simulation check, generated from TLC's state graph:
for every reachable model state, every enabled action, apply the core to the
state's concretisation and require the result to abstract to a successor
(section 3). It is exact for the bound, deterministic, and feasible for the
small models first (`lifetime.tla`, `reval.tla`), costly for `dcfs.tla`.

**First slice.** The nodeid lifetime table (`lookups_`, `removed_`,
`written_`, held descriptors, `Forget`, `ForgetMulti`, `Destroy`), against
`lifetime.tla`: a small state (the members named, which
`Bookkeeping` already exposes as a read-only view over the maps,
`dcfs/protocol_events.h:Bookkeeping`, and the small `Lifetime` struct in
the same file), a step enum that already exists
(`dcfs/protocol_events.h:LifetimeStep`), a function that is close to a
transition already (`dcfs/dir_cache_fs.cc:DropLookups`: no syscall or
clock, but it mutates its argument and logs), a model whose TLC run is
about 40 s (`formal/README.md:running-it`). It needs a slice 0 first: the
guests' recorder
writing the nodeid traces (section 5).

**Decided by russ (2026-12-21), see section 7.** Trace our own suites
(create, rename, crash, power, write, setattr, removed, lifecycle) and
leave the external ones (xfstests, pjdfstest, sibylfs) untraced as shell
and kernel checks; slice 7's deletions are his call, when reached; a fake
executor must be injected at construction (a constructor argument or a
template parameter), never through a test-only setter or flag. Pending his
confirmation, Product recommends: slice 0 first, then slice 1, then a
go/no-go on three numbers stated in advance (section 5); and no new model
state for attribute values: the model already has stamps, the traces carry
none (question 6). Both are now decided by russ ("Your recommendation").

**What gets deleted, and what cannot.** Deletable, each under the
subsumed-check rule (`AGENTS.md`, "What protects the product", item 4):
protocol-state unit tests that assert "after request X the cache holds Y"
where the family's exhaustive check exists; the runtime invariant checker's
per-syscall checks and the `--wrap` of every libc call that exist to catch a
syscall inside a transaction, because the effect alphabet cannot express it;
the hand-placed event call sites (101 in non-test code) and the event table.
All of these are candidates, classified by name (see the note above). The
runtime invariant checker, the `--wrap` machinery and the death tests are
"the last check of its kind" under that rule, so their deletion (slice 7)
is russ's decision, not Main's. Not deletable by this: any guest test
whose verdict is a kernel fact, the real I/O, SQLite's durability, a
user-visible value that the traces do not carry (attribute values: the
model has stamps, the traces none), the concrete field mapping, or a cost
row. Of the roughly 495 targets in `test/qemu/BUILD.bazel` I
find none that this deletes outright; the guests that could lose
assertions are `create_test`, `rename_test`, `crash_test`, `power_test`
and `removed_test` (section 4.1), the others keep all of theirs. The
honest headline is that the saving is in the 20,000-line unit suite and in
the testonly machinery, not in the guests.

**The biggest risks, and one published negative result.** (1) Two copies
of the protocol, one in TLA+ and one in C++, kept in step only by checks
that can themselves be wrong (the state mapping); (2) the refactor's size:
45 request handlers in a 5,121-line file whose longest ones (Rename:
`dcfs/dir_cache_fs.cc:DirCacheFS::Rename`) have ten or more effect points
each, with the exact-I/O rows (`test/qemu/guest/cancel.expected`) required
not to move; (3) the model's gaps: every step the model lacks ends a trace
today (nine cut categories,
`formal/README.md:the-projection-and-why-it-is-sound`),
so "every guest test's trace" is only as wide as
the model, and the work to widen it (links, cross-directory rename, syscall
failures) and to make the traces carry attribute stamps is larger than the
refactor.

The negative result. Davis, Hirschhorn and Schvimer, "eXtreme Modelling in
Practice" (PVLDB 13(9), 2020, arXiv:2006.00915), report two case studies at
MongoDB, and the one that resembles this proposal failed: "We found MBTC to
be impractical for testing that the Server conformed to a highly abstract
specification" (MBTC is their model-based trace-checking: the
implementation's traces checked against a TLA+ spec, which is what
`Trace.tla` does); the other, test-case generation from the model for
Realm Sync ("MBTCG was highly successful for Realm Sync, however"), drove
an implementation from the model's states. The abstract (read at the arXiv
page, 2026-12-21; I did not read the paper's body, so what follows is my
inference) says they analyse why one succeeded and the other failed. How
dcfs differs, as far as I can tell: its spec is not highly abstract (it
was written to the code's phases, "the model describes what the code does
today", the opening of `formal/README.md:the-dcfs-protocol-model-tla`); the
same team writes both and the recorder
rule fixes where each event goes; and trace validation already runs here
on the harness and four guests. How it may not differ: the cuts show the
spec is narrower than the code, and the "every guest test" widening pushes
toward the larger, more abstract-looking mismatch the paper blames.
Slice 0 and slice 6 are where this would show, and they come before any
code moves.

## 1. The idea in this codebase's terms

### 1.1 What rattle embodies

`github.com/anthropics/rattle` (read 2026-12-21, its README and
`rattle/docs/THREAT_MODEL.md`) is a research preview, not maintained: a
Rust-like, dependently typed language (Rattle) with its proof system
(AnTT) and an x86 and Linux model, aiming at end-to-end verification
down to the executable's bytes. Functions carry `requires` and `ensures`
clauses that become proof obligations on its MIR; each backend must prove
it preserves the semantics. For input and output it has no effect system
that I could find: its threat model says a contract about I/O "describes a
program's system calls rather than what ends up on disk", and that the
Linux model matches the real kernel by testing, not proof.

What carries over to dcfs is only the shape of the residual gap: a verified
or validated core still stands on an unproved model of the kernel, which is
what dcfs's kernel-facts tests pin. What does not carry over: proof of the
implementation (it would need dcfs rewritten in that language). Links:
`https://github.com/anthropics/rattle`,
`https://github.com/anthropics/rattle/blob/main/rattle/docs/THREAT_MODEL.md`.
rattle's README lists, among its open questions, "Effects: Contracts can
say which system calls a function makes and whether it may panic or fail to
terminate, but each statement has its own mechanism. Can we unify these
with an effect system in the surface language?" So it has contracts about
system calls and no effect system yet; it offers no sans-I/O structure.

Prior art for the method itself: Cirstea, Kuppe, Loillier and Merz,
"Validating traces of distributed programs against TLA+ specifications"
(SEFM 2024, arXiv:2404.16075; its subjects were Java programs instrumented
through an API; authors, venue and subjects are from the fact-check, I did
not read the paper; `formal/README.md:trace-validation` cites it too), and
Davis, Hirschhorn and Schvimer, "eXtreme Modelling in Practice" (PVLDB
13(9), 2020,
arXiv:2006.00915), whose two case studies are in section 0: trace-checking
the MongoDB Server against a highly abstract spec was impractical, and
generating test cases from the model for Realm Sync succeeded.

### 1.2 The core and the shell

- **State.** Four parts. (i) The in-memory sets, today the members of
  `DirCacheFS`: `lookups_`, `backing_files_`, `open_files_`, `written_`
  (`dcfs/written_files.h:WrittenFiles`), `open_for_write_`,
  `unmarked_holds_`, `removed_`, plus `Context::dead_held`
  (`dcfs/context.h:Context`) and the fill guards (`FillGuards`, read by
  `dcfs/metadata_cache.h:CanFill` and `dcfs/metadata_cache.h:Mutation`'s
  `Owns`). (ii) For each request in flight, an explicit
  continuation value (its phase and what it has read): today this is the C++
  stack. (iii) The cache's content as the core sees it: not the SQLite file
  but the answers to the cache operations it issued (section 1.3). (iv) The
  backing's answers, likewise only as results delivered to it. The core owns
  (i) and (ii) and sees (iii) and (iv) only through inputs.
- **Input alphabet.** A decoded request (`//dcfs:fuse_wire`'s typed
  requests: the planned shape of libfuse's removal,
  `docs/plan/notes/own-fuse-protocol-2026-12-19.md:0-the-answer-in-brief`,
  "Seven slices"); the result of the effect the core last asked for (a
  statx, an openat's
  descriptor or errno, a cache operation's rows or its commit or failure, a
  syncfs's result); an interrupt arriving; the start, the clean stop and
  signals.
- **Output alphabet.** Effects: a backing call (a typed value naming one
  `//dcfs:syscalls` wrapper and its arguments, with `BackingFd` once
  `docs/plan/notes/backing-descriptor-type-2026-12-17.md` lands), a cache
  operation (a typed value, section 1.3), a reply (the typed reply of the
  wire module), a notification, and "done with this request".
- **The shell.** `dcfs/session_loop.cc` (reads requests, writes replies),
  the executors of syscall and cache effects, the mount (`dcfs/main.cc`,
  1,101 lines), and signals. It holds no protocol decision: its only
  decisions are which ready request to step next and how to run an effect.
  It is also where real errno values, real SQLite durability and the
  kernel's behaviour live, and so where the kernel-facts tests stay.

### 1.3 Granularity: is a core transition a model action?

Today's models cut a request into phases at exactly the points where the
code makes a syscall or opens a transaction, and the recorder's rule says
so: "a call comes right after the code the model's step stands for, with no
backing syscall (under coroutines: no suspension point) in between"
(`formal/README.md:events`, the paragraph before the table). Phase 1 is one
transaction, so is phase 3 (row F1513, `formal/README.md:action-coverage`,
its attrchange row), the syscall is one step, and a
fill's read and its commit are two. That is precisely the granularity of a
sans-I/O step: from receiving one result to issuing the next effect. So the
answer is yes: one `Step` between two effects is one action, and the events
the recorder writes are the effects the core issues plus the state after.

Three places where it is not one to one, each to be settled in the model,
not hidden (the trace projection also lacks attribute stamps, question 6
of section 7):

- **`PopulateRead` is one model step over many syscalls** (the listing and a
  probe of every name, `formal/README.md:the-projection-and-why-it-is-sound`,
  the `PopulateRead` bullet), reordered by the
  recorder to where the snapshot was taken. A core would issue a batch
  effect ("read this directory and probe these names") whose result arrives
  as one input; the step is one action by construction, and the premise that
  the reads are atomic stays what it is today: a validation that fails if a
  concurrent request changed a name the reads saw.
- **SQLite.** Recommended: SQLite stays in the shell, and the cache is
  reached through typed cache operations, one effect each (names
  illustrative: a dentry read, a phase 1 commit, a fill record), a
  transaction being one effect with a commit result. `dcfs/metadata_cache.h`
  is a starting point, not that vocabulary yet: it has free functions over
  `Context &` (`LinkDentry`, `UnlinkDentry`, `RenameDentry`, `MarkUnknown`,
  `EndHold`, `UpdateAttr`; `dcfs/metadata_cache.cc` is 2,286 lines, the SQL
  in `dcfs/sql_statements.h` 678), but the handlers' phase 1 and phase 3
  transactions are lambdas in `ctx_.db.Transaction(...)` (for example
  phase 3 of `dcfs/dir_cache_fs.cc:DirCacheFS::Rename`), so the typed
  operations would have to be made
  from them. The alternative, SQLite's content in the core's state, makes
  the core a second implementation of the cache and needs the cache's own
  equivalence proved; it is only worth it for the exhaustive check, where a
  small in-memory reference cache implementing the same operation alphabet
  stands in, and `dcfs/metadata_cache_test.cc` (3,429 lines) becomes the
  differential test that the reference and SQLite agree (whether that
  reference is a test-only knob is question 8 of section 7).
- **Steps with no suspension point inside but several model actions**
  (`T_GetattrWhole`, `ArriveAs`,
  `formal/README.md:the-projection-and-why-it-is-sound`) stay
  composite in the trace spec, as they are.

### 1.4 What "every transition is one action" demands of the specs

It demands that a core step name its action and that the spec's action have
no hidden sub-steps the code does not have. Today's cut list
(`formal/README.md:the-projection-and-why-it-is-sound`, the table of
categories) is the measure: a step the model lacks is a
cut, and a cut ends the trace. To validate every guest test's trace the
model must gain: cross-directory rename in `Trace.tla` (the model has it
since P6-S7; the trace spec follows one directory), hard links
(`link`), syscall failures other than `EEXIST` and `ENOENT` (`failed`),
`RENAME_WHITEOUT`, out-of-band changes (excluded by russ's assumption of
exclusive access: they stay out, and the tests that make them stay as shell
tests), boundary stubs and subvolumes (`subvol_pins.tla` is a separate
model), and `overlapping-listings`. Each is a model change first, in its own
commit, per the rule. The spec's granularity does not need to shrink; the
state space grows with each (`formal/README.md:findings-of-trace-validation`,
"Recovery forgets more": `MC_small.cfg` reached 687,731 distinct states at
one earlier widening; I did not re-measure).

### 1.5 (a) sans-I/O or (b) ports behind interfaces

**(b), ports.** The core calls abstract interfaces for the backing and the
cache, and tests put a deterministic fake behind them. This is closer to
what exists: `Context` already carries `db` and `events` and the backing
functions take `Context &` (`dcfs/context.h:Context`), and the unit harness
forges `FuseRequest`s over a real backing (`dcfs/BUILD.bazel:dir_cache_fs_test`,
`wrapped_qemu_cc_test`, an ext4 disk in a guest). Its cost: a request in
flight is a C++ stack, so a model state cannot be mapped to "the core in the
middle of a rename", only to a core at rest; the one thing `Step` as a
function gives, a state to start from, is lost.

The ruling `docs/rules/style/no-backing-class.md` (orchestrator, 2026-10-11)
is not an argument for (a) over (b), and I do not use it as one. It keeps
the backing layer as free functions over `Context &` because the backing
calls are already in one place, the seams exist (the `-Wl,--wrap` fakes and
the `ProtocolEvents` observer: "a virtual `Backing` would be a second
mechanism for the same thing"), and the hot path gains nothing from
dispatch; it is about a virtual `Backing` class, not ports in general. It
ends: "Revisit when coroutines put per-request state into the backing
layer ... those are the conditions under which an injected object earns its
place." Coroutines are planned, and slice 7 deletes the very seams the rule
names as its reason. So (b) is not ruled out by it, and the case for (a)
rests only on the in-flight request being an explicit value.

**Design constraint on the executor (russ, 2026-12-21).** A deterministic
fake backing or an in-memory reference cache is fine if it is injected
through a seam, "a constructor argument", and a test-only knob if it is set
through "a `TEST_set_foo` method". So the executor is chosen where the
core's shell is constructed: a constructor argument or a template
parameter at the construction site. No setter, no flag, no method that
exists for tests. Production constructs the real executor in `main.cc`; a
test constructs the shell with the fake.

**(a), sans-I/O.** Every suspension point is an explicit effect, every
continuation an explicit value. A transition is a pure call; "one
transition = one action" is checkable on a recorded trace (the effect and
the state after are the event) and on a state graph (a model state with a
request in phase 2 maps to a core state with that continuation).

**Which makes it checkable, and why.** (a). Checking a transition against an
action needs the core's state before and after the transition as values.
Under (b) the state in the middle of a request is not a value.

**Coroutines.** The planned change (rows F1552, F333;
`docs/design.md:rules-that-hold-now-so-that-coroutines-need-no-redesign`)
makes the daemon `co_await` each backing call. The core of (a) is
not a coroutine: a coroutine frame is opaque and cannot be mapped from a
model state. The coroutine layer is the shell: one coroutine per request
loops `effect = core.Step(...); result = co_await Execute(effect)`. Today
the same loop runs synchronously. This also keeps thread-sanitizer's
prerequisite meaningful: the core has no threads or shared memory to race on
beyond its one state value, whose single owner is the shell's loop.

A middle path that costs less and keeps the handlers readable: write each
request family as straight-line code over a small effect-yielding generator
inside the core, check it only by recording (per-trace), and write the
explicit state machine only for the families chosen for the exhaustive check.
I do not recommend it as the end state: the recorded events would still be
hand-placed.

## 2. What exists and how far it is

### 2.1 Decisions that already make no syscall

Few functions are pure in the strict sense. What I found, each with what it
touches:

- `dcfs/backing.cc:DecideReleaseRecord` (used by `FillReleasedAttrs` and
  by the start's late close of a held inode): from a snapshot and a statx
  to `ReleaseRecord{fill, recorded, clean}`. No backing syscall or clock,
  but it reads the guards in `Context` (`CanFill`), reads the cache
  (`HeldCopy`) and may log. It is the only function in `dcfs/` named
  `Decide*`; no header declares one (`dcfs/dir_cache_fs.h:DirCacheFS` has
  the word in a comment only).
- `dcfs/metadata_cache.h:CanFill` (takes `const Context &`) and
  `dcfs/metadata_cache.h:Mutation`'s `Owns`: read the guard state, change
  nothing.
- `dcfs/backing.cc:FindsTheCopy` and `dcfs/metadata_cache.h:StatxTimesAreTimes`:
  pure functions of their arguments.
- `dcfs/dir_cache_fs.cc:DropLookups`: no syscall or clock, but it mutates
  its `lookups` argument and calls `LOG(ERROR)` on the undercount path; not
  pure.
- `dcfs/written_files.h:WrittenFiles`: a class with mutating methods
  (`Take`), a state holder, not a function.
- The wire module: `dcfs/fuse_wire.{h,cc}` (551 and 819 lines) is a decoder
  and encoder with no syscall, with a golden test against libfuse
  (`dcfs/fuse_wire_golden_test.cc`); I did not check it for logging or
  mutation.

### 2.2 Three handlers, with the interleaving

**Lookup** (`dcfs/dir_cache_fs.cc:DirCacheFS::Lookup`). A routing decision
(stub, ".", "..", ordinary name) then `LookupOrPopulate` (cache read,
probe, population: effects behind one call), `NoteMountpoint` (a cache
write, for a name in the root), `EntryFor` (more cache reads and a statx),
`ReplyEntry` (the reply and `++lookups_`, with the `LifetimeChanged` event
right after), and `remaking_placeholder_`, a member set before the entry is
made and cleaned up by an `absl::Cleanup`. The decisions (which branch,
whether to
remember a placeholder) and the effects are in one function with the
effects hidden behind helper calls, so the interleaving is not visible at
the handler; it is visible only in the helpers' bodies.

**Writable Open and Release** (`dcfs/dir_cache_fs.cc:DirCacheFS::Release`;
I read about its first 130 lines). Straight-line bookkeeping on
`open_files_` and `backing_files_` (the lookup, the `RET_CHECK`s and the
refcount updates: pure map updates), `EndWriting` (a guard touch),
`ReconcileHold` (a cache write, called when a reader keeps the file held
and again for the last writer's release), then either the hold's end or
`FillReleasedAttrs` (a statx through the held descriptor, then
`DecideReleaseRecord`, then a transaction, in `dcfs/backing.cc`), then
`unmarked_holds_` and `open_files_held_` bookkeeping depending on whether
that cache write succeeded, then `ReadAttrsFromFd`. Here the decisions are
plentiful and the error branches are where they live: each failure of a
cache write changes the in-memory sets (`open_files_held_.insert(id)` in
both the failed hold end and the failed record). In a core these are
the transitions "result of EndHold = failure" and "result = success" of one
state.

**Rename** (`dcfs/dir_cache_fs.cc:DirCacheFS::Rename`). Flag validation
(pure), stub refusal (pure), two `RequireAttr` cache reads, a credentials
read from `/proc` (a backing-side effect), two resolves (`LookupOrPopulate`)
with the model event `NameResolved` between them, phase 1 (`BeginRename`),
an interruption point, `HoldForRemoval` (an fd), the syscall bracketed by
`MutationSyscallStarting` and `MutationSyscall`, then the failure branch
(`ReresolveAfterFailure`) or phase 3: reads (`ReadAttrs`, a statx each,
four of them), one transaction whose body branches on `mutation.Owns`
three times, `mutation.End()`, `SettleRemoval`, `NoteLifetime`,
`DropKernelAttrs` (a kernel notification) and the reply. About twelve
effect points
and an equal number of pure decisions between them; the model's actions
are exactly the stretches between effects. It is the case that shows the
shape of the work: one explicit state machine of about twelve states for
rename alone.

### 2.3 What the existing trace validations cover

Against the README's action coverage table
(`formal/README.md:action-coverage`), `dcfs.tla`'s `Next`
(`formal/dcfs_steps.tla:Next`) has about thirty action families. Taken in
valid traces: all but three listed as never taken (`UnlinkFailed`,
`RenameFailed`, `RenameFailed2`, which only an out-of-band change can
reach, same section). Not named in the coverage
table, so not shown covered by it: `FRead`, `FPWrite`, `AtimeExpiry`,
`Prune`, `KernelWriteback`, `DeadWrite`, `DeadRead`, `DeadEnd`, `DeadGone`,
`Remount`, `FRetire`, `FRelink`, `FRelinkFails`, `BackingStop`,
`CrashRecovering`, `CrashStopping` (some are listed in the events table,
e.g. `BackingStop`; whether a trace takes them I did not establish). The
atime and held-file actions (`dcfs_atime.tla`, 681 lines) are in the model
but the traces' projection is directory-level: a file's attributes are
"outside the model" (`formal/README.md:the-projection-and-why-it-is-sound`).

As a fraction of the code's events: `dcfs/protocol_events.h:ProtocolEvents`
declares 68 hooks (69 virtual lines with its destructor; the file's other
19 are `dcfs/protocol_events.h:Bookkeeping`'s accessors), called from 101
sites in non-test code: `backing.cc` (48), `dir_cache_fs.cc` (34),
`fuse_ops.cc` (11), `metadata_cache.cc` (6), `main.cc` (1) and
`interruption_point.cc` (1) (`grep -c "events->"`). About fifty events
(rows of the table in `formal/README.md:events`) are mapped to a model
action; the rest are invariant-checker hooks and cost counters.

### 2.4 Why the others are not validated

- The guests' recorder writes directory traces only; the file, nodeid and
  identity traces need the recorder "made with" `files`, `lifetimes` or
  `identities`, which only the harness's `StartTrace()` turns on
  (`formal/README.md:trace-validation-of-files`, `-of-nodeids`,
  `-of-identities`). That is a recorder switch, not a model gap (slice 0).
- The model lacks steps: the nine cut categories
  (`formal/README.md:the-projection-and-why-it-is-sound`). Each guest
  script lists the cuts it may end at
  (`test/qemu/BUILD.bazel:TRACED_GUEST_SCRIPTS`); `crash.sh` ends its
  root trace at its
  first cross-directory rename, `rename.sh` and `create.sh` at their first
  link. So even the four validated scripts are validated up to a cut.
- Most guest tests do not run on the traced daemon at all: only the four
  above use `:initramfs_traced`. The others would need it, and their
  traces to be short enough for TLC: `trace_rename_test` takes 121 s whole
  (the comment above `TRACED_GUEST_SCRIPTS` in `test/qemu/BUILD.bazel`,
  run of 2026-10-31); I found no per-event TLC cost, only that the longest
  harness trace took 21 s
  (`formal/README.md:the-projection-and-why-it-is-sound`,
  "Soundness"). An xfstests shard or pjdfstest makes orders of
  magnitude more events; I could not establish whether TLC copes.
- Values: the models carry attribute values as abstract stamps (question
  6, section 7), but the traces carry none: "Attribute values (the
  model's stamp) ... are not compared"
  (`formal/README.md:the-projection-and-why-it-is-sound`, "What a trace
  observes and what it leaves free"), so validation cannot check the
  value invariants the model already has.

## 3. The refinement claim and how it would be checked

### 3.1 What per-trace validation proves

For one recorded run: there is a behaviour of the spec (restricted to what
the trace observes) whose steps match the events and whose cached state
equals the recorded `db` after each, and (via `Trace.cfg`) the spec's state
invariants and `ReplyObservable` hold along it. It proves nothing about an
execution that was not recorded, nor about a branch no test took (the
README's list of never-taken actions is that gap made visible). It also
proves nothing about what the events do not observe (section 2.4, values;
the kernel's own state; real durability).

It does not square with "sound methods over sampling" on its own: the tests
choose the executions, even though they are deterministic and nothing is
randomised. It is a deterministic check of chosen scenarios, and it is as
good as the scenarios. russ's preference is met only by something that
quantifies over all inputs in a bounded domain.

### 3.2 What would close the gap

**(i) Exhaustive simulation against the spec's bounded state graph.** A
sans-I/O core is a total, deterministic function, so the check is exact for
a bound:

1. TLC enumerates `MC` for a configuration and writes each transition
   `(s, action, args, s')` (TLC's dump of the state graph, or a trace spec
   that serialises states with the CommunityModules `Json` module the
   validator already uses, `formal/README.md:trace-validation`, the list
   of pieces).
2. A generated harness maps each `s` to core states with a concretisation
   `gamma(s)`, applies the input that the action stands for, and requires the
   core's result to abstract (`alpha`) to some member of the action's
   successor set. The model is nondeterministic where the core is not (a
   recovery that may forget more, `RecoverForgetting`), so the test is
   membership, not equality. It also checks the converse for refusals: where
   the model's action is not enabled, the core must not accept the input
   (the "a step the model forbids" half).
3. `alpha` is the projection the recorder already writes as the `db` field
   (`formal/README.md:what-a-trace-is`); the exhaustive check and the recorded
   check then share it, and a wrong `alpha` fails both on real runs.

Feasibility, honestly. For `lifetime.tla` (811 lines, TLC 40 s,
`formal/README.md:running-it`) and `reval.tla` (504 lines, 20 s) the state is a
handful of counters and flags per nodeid, `gamma` is a constructor of a few
fields, and the check is practical. For `dcfs.tla` the model state is one
directory with names, objects, procs in flight and guards; `gamma` must build
a cache content, in-flight continuations and guard clocks. The model's
abstractions are the difficulty: objects are `o1, o2` where the code has
inode keys; attributes are stamps; the clock is a counter. `gamma` is
one-to-many (any inode numbers, any extra in-memory entries unseen by the
model), so it must be a chosen canonical form, and the claim proved is
"for the canonical concretisations", with a separate argument that the core
treats the unobserved fields uniformly (a property test over the core alone:
changing an unobserved field never changes an observed one; deterministic
because it is an enumeration, not random). The state counts are those of
TLC's own runs (the real model at small bounds took about 7 min,
`formal/README.md:running-it`); the simulation applies each action to each state
once, so it costs about one extra pass, without TLC's fingerprinting, plus
the core's own time. I did not measure it. I rate it plausible for the
single-directory protocol and not worth attempting for `atime_matrix` and
`kcache.tla` (the kernel's caches are not core state at all).

What it still leaves: the model's own assumptions (the kernel facts, the
backing's atomicity), the concretisation's canonical form, the shell's
executors (that a statx effect really is a statx), and any unmodelled field.

**(ii) Deriving the core from the spec.** Not recommended. The spec uses
`CHOOSE`, existential choices, and set-valued state; a derived core would
either be a different, executable subset of TLA+ (a second language) or
need a nondeterminism resolver. The reverse direction is cheap and worth
having: generate the event schema, the `Trace.tla` input records and the
README's event table from one description of the core's effect and
transition types, so the 50-row hand-maintained table
(`formal/README.md:events`) cannot drift. That is a types-over-comments
gain, not a proof.

**(iii) A proof assistant.** Out of reach for this code: C++20 with
Abseil, SQLite and the kernel as parts of one system ("closure over all
software"), no formal C++ semantics in the repository, and the proof would
still rest on the model of the kernel. rattle shows the price: it needs the
program rewritten in its language, and its own Linux model is validated by
testing.

**Recommendation.** Do (i) in two tiers: for the three small models first
(`lifetime`, `reval`, then `ident`'s resolve step), where the check is exact
and cheap; for `dcfs.tla`, keep per-trace validation as the check and add
the exhaustive simulation only for the phases where `gamma` is small (a
mutation's phases 1 to 3 of one directory, `MC_small`'s bounds). Keep
per-trace validation everywhere, including the guests: it is what ties the
core to the real kernel's request streams, which no model enumeration can.

## 4. What it would let us delete, per test

How to read this. "Class" is what the check is: **core** (the protocol's
logic, replaceable by trace validation or exhaustive checking), **kernel**
(a pinned fact about Linux: stays), **shell** (mount, signals, real I/O
errors, SQLite durability: stays), **cost** (an exact I/O or statement
count: stays, but see the note under 4.3). A deletion needs a `Weakens:`
line naming the subsuming check and one of the three conditions of
`AGENTS.md` item 4; I give the condition each would use. "Unsure" marks
where I did not read the assertions.

### 4.1 Guest tests (`test/qemu/BUILD.bazel`, scripts in `test/qemu/guest/`)

Nothing here is deleted outright, for a reason that holds throughout: a
guest test's verdict is made of (a) what the real kernel sent, (b) a value
the user sees, (c) a count of reads, and (d) real I/O; trace validation of
the same run checks none of these, and each is outside the model's alphabet.
What changes is that assertions of the shape "the cached state after the
operation equals the backing's" duplicate what the validated trace's
invariants check, for the families whose traces validate.

| Test | Checks today | Class | Verdict | Condition and slice |
|---|---|---|---|---|
| `create_test` (`create.sh`, 370 lines) | mkdir, create, mknod, symlink, link and errors; whole-tree listing agrees; zero sectors read | core + cost + kernel | shrink (candidate): its listing-equals-backing assertions may go once the traced run has no cut before them | construction: `trace_create_test` already runs this script; needs the `link` cut gone (slice 6); audit first |
| `rename_test` (`rename.sh`, 501) | every rename variant, row lifetime of an unlinked open file, negative entries, completeness, zero reads, restart | core + cost | shrink (candidate): the restart-persistence and completeness assertions | measurement; `trace_rename_test` already traced; cuts `cross-directory-rename`, `link`, `dir-itself` must go first (slice 6); audit first |
| `rename_diff_test`, `rename_observer_test`, `rename_crash_test` | differential and concurrent-observer oracles of the model's `RenameObservedAtomic` against the real kernel | kernel + shell | keep | they are the model's premise tests, not duplicates of it |
| `crash_test`, `power_test` (`crash.sh` 311, `power.sh` 260) | SIGKILL with writes in flight; undo mutations on the backing, restart, recover | core + shell | shrink (candidate): keep the daemon-kill and the backing-undo, drop the post-restart "matches backing" assertions that the model's `CrashSafe` on the trace covers | measurement (deliberate break: `skip_mark_attrs_unknown`); slice 5 (recovery and restart). Unsure; audit first |
| `setattr_test` (425) | chmod, chown, truncate, utimes land and are then served from cache with zero reads | core (values) + cost + kernel | keep for now; candidate to shrink once the recorder stamps events (question 6): "which value is served after which sequence" becomes a trace-validated property; "the kernel's cache does X" stays a kernel fact; "field X is copied to field X" stays one unit test | the model has stamps (`formal/dcfs_base.tla:BStates`, `formal/dcfs.tla:FileOK`), the traces none; audit first |
| `atime_test` (214) | the access time a stat reports equals the backing's, in each situation | core (values) + kernel | keep for now; the same split as `setattr_test` | the atime stamp `fs` and the passthrough reads are in the model (`formal/dcfs.tla:FileExact`), but the stamps in the trace are the open part (question 6); audit first |
| `write_test` (757), `passthrough_test`, `copy_test` | writes through passthrough, shared mappings, ioctls, xattrs | kernel + shell | keep | real data path |
| `handles_test`, `nfs_test`, `fds_never_paths_test`, `removed_test` | handles, NFS, no path used where a descriptor should, removed directories | kernel + core | keep, except one candidate: `removed_test`'s "no FORGET exceeds dcfs's lookup count" assertion (`docs/design.md:end-to-end-suites-and-what-each-proves`, the `removed_test` row) | construction, once slice 0 puts `removed_test` on the traced daemon with nodeid traces (`removed_test` is not in `test/qemu/BUILD.bazel:TRACED_GUEST_SCRIPTS` today): `T_LifeForget` rejects a FORGET the kernel did not hold lookups for (`formal/README.md:trace-validation-of-nodeids`). Unsure which line it is; audit first |
| `lifecycle_test`, `mount_dcfs_test`, `crashed_daemon_test`, `deployment_test` | options, mount helpers, umount, daemon locks | shell | keep | |
| `subvolume_test` (1,010 lines) | btrfs stubs, identity across restart and wipe | kernel + core (identity) | keep | `subvol_pins.tla` is a separate, untraced model |
| `credentials_test`, `setid_diff_*`, `caller_capabilities_test` | caller identity and setid semantics against native | kernel | keep | oracle is the native filesystem |
| `names_test`, `names_random_test` | byte names, handles, listing | core + kernel | keep `names_test`; question `names_random_test` | it is 1,000 seeded random names: a sampling check, deterministic by seed. A candidate for replacement by enumeration of the names' hazard classes (a design decision for russ, section 7) |
| `readdir_boundary_test`, `release_leak_test` | a 6,000-entry listing across replies; no descriptor leaks after failed cache writes | shell | keep | real descriptors |
| `cancel_test`, `cancel_inventory_test`, `syscall_traces`, `request_counts` | exact I/O and statement counts; budgets | cost | keep | see 4.3 |
| `fault_*`, `enospc_*`, `fault_ace_*`, `sqlite_durability*` | real disk failures, power cuts, ENOSPC, SQLite durability | shell | keep | the core takes failures as inputs; the real ones are the shell's |
| `kernel_facts_*` (about 25 targets) | pinned kernel behaviour | kernel | keep, by definition | |
| `pjdfstest_test`, `sibylfs_*`, `xfstests_*`, `ltp_locks_*`, `cthon04_*`, `pynfs_*` | external conformance suites | kernel + shell | keep | the oracle is native behaviour (behave like the backing); these are what make the model's premise checkable |
| `stress_*`, `time_travel_*`, `deadlock_*` | concurrency, harness infrastructure | shell | keep | |

So the guests: five are candidates to shrink (`create`, `rename`, `crash`,
`power`, `removed`), each after an assertion-level audit; none is deleted,
and the rest keep all of theirs. If
russ's goal is "guest tests shrink to the shell and the pinned kernel
facts", then what is left to shrink is the assertions of core-logic shape
inside those scripts, which is small in line count (the scripts are 200 to
800 lines each, most of it setup and the shell's own assertions).

### 4.2 The unit suites

`dcfs/dir_cache_fs_test.cc`: 22,402 lines and 622 cases
(`grep -c "^TEST_F\|^TEST("`): 571 `TEST_F` in 17 fixtures
(`DirCacheFSTest` 347, `AtimeTest` 67, `DirCacheFSDeathTest` 39,
`ClockTest` 36, `DeadConnectionTest` 19, `CacheDisagreementsTest` 17,
`NoRefusalTest` 12, `SweepTest` 6 and nine smaller) and 51 plain `TEST(` in
eight further suites (`CrashSitesTest` 36, `CrashTraceTest` 6 and others;
two `TEST_P` are not counted). It runs forged requests over a real ext4
backing in a QEMU guest (`dcfs/BUILD.bazel:dir_cache_fs_test`). About 50 of
its cases
call `StartTrace()` and so are already validated (`grep -c "StartTrace("`
finds 58 lines, one of them the definition). The counts below are by
test-name keyword on `grep "^TEST_F(Fixture, NameWithKeyword"`,
overlapping and approximate; I read names, not bodies, so every verdict is
a candidate that needs an assertion-level audit in its slice.

| Group (names containing) | Approx. cases | Checks today | Class | Verdict |
|---|---|---|---|---|
| `Forget`, `Release`, `Open`, `Held`, `Write` (lifetime and holds) | 33, 29, 56, 37, 29 (overlap) | counts, held descriptors, retirement of rows | core, with real fds | delete the cases whose assertions are all about the in-memory sets and the rows they decide, after slices 1 and 2; keep the ones asserting a real descriptor closed or a leak |
| `Create`, `Link`, `Tmpfile`, `Unlink`, `Rename`, `Mkdir`, `Setattr` | 28, 26, 8, 17, 18, 4, 11 | phase-1/phase-3 records, error paths | core | delete those that are already `StartTrace` scenarios and whose only assertion is the model's, after slice 4; `Link` and `Setattr` stay until the model has links and values |
| `Lookup`, `Readdir`, `Getattr` | 19, 17, 7 | population and completeness | core | delete after slice 3, except `ReaddirWorkTest` (cost) |
| `Sync`, `Recover`, `Crash` | 35, 5, 8 | sync points, recovery | core | slice 5; `CrashSitesTest` stays (a sweep) |
| `Interrupt` | 17 | interruption points | core | `InterruptSweepTest` is already a sweep over every point: it becomes the exhaustive check; keep until then |
| `Fails`, `FaultSitesTest`, `FailedRestoreTest` | 37 + sweeps | a failed syscall or cache write at each site | core + shell | the failure at each effect is an input to the core: replaced by the exhaustive check's enumeration of results; keep the link-time-wrapped versions until the shell's mapping of errno is tested alone |
| `Stub`, `Placeholder`, `Subvol`, `Identity`, `Handle`, `Estale` | 22, 5, 3, 6, 9, 9 | btrfs stubs, identity | core (not in `dcfs.tla`) | keep; `ident.tla` slice 7 |
| `DirCacheFSDeathTest` (39), `NoPhase1RefusalDeathTest` (4) | 43 | the invariant checker's death tests | core (structural) | delete with the invariant checker's per-syscall checks at the last slice (4.3) |
| `SlopeTest`, `TransactionCountTest`, `ReaddirWorkTest` | separate targets | counts of transactions and work | cost | move to count effect values; do not delete |

In every row above, "delete" means: a candidate, after an assertion-level
audit, in the slice named, and its `Weakens:` line names as the subsuming
check that family's exhaustive simulation test (slice 1: against
`lifetime.tla`; slice 2: `reval.tla`; slices 3 to 5: the `dcfs.tla`
simulation over that slice's actions, which section 3 rates as not yet
shown feasible) plus the family's trace validation. Where the exhaustive
check for a family turns out infeasible, the cases stay and only the
hand-placed events go.

Nothing is deleted at once. The sequence is: a family is migrated; its
exhaustive check lands; one deliberate break per family that the old unit
cases catch is shown to be caught by the new check too (the trace-fault
targets, `dcfs/BUILD.bazel:DIR_CACHE_FS_FAULTS`, nine faults:
`skip_mark_unknown`, `syscall_before_phase1`, `phase3_before_syscall`,
`rename_phase3_before_syscall`, `snapshot_after_syncfs`,
`create_syscall_before_phase1`, `swallow_syscall_error`,
`interruption_point_ignored`, `interruption_point_ignored_population`, are
that evidence for the protocol's order); then the old cases go, in a commit
that names the check in its `Weakens:` line. That meets "tested one way":
no period where both are required, because the old cases are deleted in the
commit that makes the new check required.

Other unit suites: `dcfs/metadata_cache_test.cc` (3,429 lines) stays (it is
the cache operation's own test, and with SQLite behind the effect
alphabet it becomes the reference-versus-SQLite differential);
`dcfs/backing_test.cc` (2,276) and `backing_fault_test.cc` (1,240) test the
shell's syscalls and stay; `dcfs/fuse_wire_test.cc` (1,364) stays;
`dcfs/session_loop_test.cc` stays.

### 4.3 The testonly machinery

- `dcfs/testonly/invariant_checker.cc` (1,420 lines), `Bookkeeping`
  (`dcfs/protocol_events.h:Bookkeeping`), the death tests, and the
  `-Wl,--wrap` of every libc call that backing code makes
  (`docs/design.md:runtime-invariant-checks`) check that no syscall is made
  with a
  transaction open and similar rules. In the effect alphabet a syscall
  cannot be issued from inside a transaction effect, so for migrated
  families the checks hold by construction (same code, same inputs, always:
  a type, not a test). They go at the last slice, when no handler is left
  unmigrated.
- `dcfs/protocol_events.h` (899 lines, 68 hooks), the 101 call sites, and
  the event table of `formal/README.md:events`. The recorder
  (`dcfs/testonly/trace_recorder.cc`, 2,214 lines) shrinks to the
  projection and its checks of what no event observed.
- `formal/known_bug_tests.txt`: 261 lines, of which 209 are
  `unmapped:` rows (shrink-only, `bars:1 prefix=unmapped:`) and 26 map a
  known bug to a test. This is an addition, not a deletion: a known bug the
  exhaustive check catches by mutating the core is a real row.
- Cost rows: `cancel.expected` and `cancel_inventory.expected` hold exact
  counts for four builds. They test I/O the daemon makes, so they stay,
  but once effects are values the count can be asserted on the effect
  stream in the core's own test, cheaper and exact, and the guest
  assertions then only confirm the shell's executors add nothing.

## 5. The slices

Each lands green and is worth having alone. Sizes are rough, by lines
changed, and mine.

Order (decided by russ, 2026-12-21; section 7, question 1): slice 0, then
slice 1, then the gate below, then slices 2 to 5; slice 0b (the stamps,
question 6) follows slice 0 and may run beside slice 1. Slice 6 is
not done wholesale first: it is driven by the cuts slice 0 reports, model
first, one cut category at a time.

**The gate between slice 1 and slice 2** (the go/no-go; three numbers,
stated before the work, so they cannot be fitted after it):

1. The share of guest trace events that validate without a cut, per
   traced suite, measured by slice 0 (and where each cut falls).
2. The size and run time of slice 1's state mapping (`gamma`, `alpha`) and
   its bounded exhaustive check against `lifetime.tla`.
3. The exact I/O rows (`cancel.expected`, `cancel_inventory.expected`, four
   builds) unmoved by slice 1.

The thresholds are russ's to set; the note proposes none, because I have no
measurement to base one on.

### Slice 0b: the recorder stamps events (its own slice, right after 0)

Its own slice rather than part of slice 0, to keep slice 0 small: slice 0
only switches recorders on and moves one guest test onto the traced
daemon, and it measures; the stamps change what every event carries and
what `formal/Trace.tla` compares, which needs its own design (below) and
its own check, and would otherwise hold slice 0's measurement hostage.
Decided (question 6): no new model state. What moves: the recorder
(`dcfs/testonly/trace_recorder.cc`) puts a stamp on the fill, record and
reply events, and `formal/Trace.tla` compares it with the model's `f` and
`fAttr` (`formal/dcfs.tla:FileOK`, `FileExact`). The stamp's source is the
open point my check of the specs found: dcfs's own mutations are not the
only changes `f` counts (it also advances at `FRead`, `FPWrite`,
`DeadWrite`, `DeadRead`, which dcfs does not see), so numbering dcfs's own
mutations per object would disagree with `f` after any hold. The slice
should take the identity of the statx a fill read (a fingerprint of its
time and size fields) as the stamp, mapped to model stamps as `okey` maps
objects, with order only where dcfs made the change; if that does not
hold, it reports where. The concrete field mapping (size to size, mtime
nanoseconds to mtime nanoseconds) is separately one unit test with a
distinct value in every field, outside the model. Deleted afterwards
(candidates after the audit): the value-sequence assertions of
`setattr_test` and `atime_test` (section 4.1). Could break: trace size,
and TLC time per trace.

### Slice 0: the guests write every trace

What moves: `dcfs/testonly/main_recorder.cc` switches on `files`,
`lifetimes` and `identities` for the traced daemon; the four traced scripts
validate against `reval`, `lifetime` and `ident` too
(`formal/README.md:trace-validation-of-nodeids` and
`formal/README.md:trace-validation-of-identities` name these as the gaps).
It moves no product code, and it measures the risk the MongoDB paper names:
how much of each suite's trace validates, and where each cut falls. The
suites to trace are ours: create, rename, crash, power, write, setattr,
removed and lifecycle (question 3); the external suites stay untraced.
Model gains nothing; the first guest runs
may find what the harness cannot (a real kernel's FORGET counts, `LOOKUP(".")`
reconnections, NFS handles). Validated afterwards: three more trace kinds in
four guests, and `removed_test` moved onto the traced daemon (it is not in
`TRACED_GUEST_SCRIPTS` today; whether its C++ test body can run there I did
not check). Deleted (candidate, needs the audit): `removed_test`'s
FORGET-count assertion (section 4.1), under construction, its subsuming
check being the nodeid trace's `T_LifeForget` on that guest run. Could
break: TLC time (the hand logs took 213 s in 2026-10,
`formal/README.md:the-projection-and-why-it-is-sound`, "Soundness"; measure
first), and a new daemon process must know which nodeids' traces the
killed one had begun (`formal/README.md:trace-validation-of-nodeids`, "The
gaps").
Size: small. Interaction: none with libfuse removal; recorder code is in
testonly.

### Slice 1: the lifetime table (first slice of the core)

What moves: `lookups_`, `removed_`, `written_`, `WrittenFiles`, and the
decisions of `Forget`, `ForgetMulti`, `Destroy`, the lookup counting after
each reply (`NoteLifetime` has 12 call sites in `dcfs/dir_cache_fs.cc`)
become a
value `LifetimeTable` with `Step(LifetimeInput) -> LifetimeEffects`, where
effects are "retire this row", "close this held descriptor", "drop this
removed record". The executor of those effects is the first one: it is a
constructor argument (or a template parameter) of the shell that drives
the table, the production one built in `main.cc` and a deterministic one
built by the exhaustive check, with no setter or flag (section 1.5). The
inputs are the model's `T_Life*` steps. Model gains:
nothing (it has them). Validated afterwards: the traces as before, now with
events produced by the table's own steps, and the exhaustive simulation
against `lifetime.tla` for its configurations. Deleted: the forged-request
unit cases whose assertions are only about these sets
(`NonFinalForgetKeepsTheHeldDescriptor`,
`RemovedFileIsServedUntilItsLastForget`,
`ForgetMultiTakesOffEachEntrysCount`,
`RenameOverAnOpenFileRetiresItAtTheLastRelease`,
`DestroyLetsGoOfEveryNodeid`, `TmpfileRowGoesAtTheStartAfterACrash`,
`ARelinkOfAReopenedRemovedObjectIsTraced`, each a scenario written to drive
the trace: `formal/README.md:trace-validation-of-nodeids`), once the
exhaustive check passes
and the known-bug rows of `lifetime.tla` are mapped to it; plus the
`Forget`-named cases that only check counts (about 15 of 33; unsure). All
candidates: named by title, to be audited; the subsuming check is the
exhaustive simulation against `lifetime.tla` plus its trace validation. Could
break: the held-descriptor limit (`Bookkeeping::HeldFdLimit`) is a memory
bound the model does not carry; the table's effects must not change the
order of descriptor closes (cost rows). Size: about 800 lines moved, 400 new.
Interaction: independent of libfuse slices d to g, because its inputs are
`InodeId` and counts, which slice b already made dcfs's own types (git log:
"F440 slice b"; slices a to c are done, d is in progress: its first
commits are in the log). It does not touch the `BackingFd` plan: the held
descriptors are effect arguments.

### Slice 2: open and release holds (`reval` and the atime hold)

What moves: `backing_files_`, `open_files_`, `open_for_write_`,
`unmarked_holds_`, `ReconcileHold`'s rule, `DecideReleaseRecord`'s caller
(the three-way branch in `dcfs/dir_cache_fs.cc:DirCacheFS::Release`), as a
table with
effects (`OpenBacking`, `CloseBacking`, `RegisterPassthrough`,
`EndHold`, `RecordReleased`), the failure of each effect as an input.
Model gains: nothing for the sets; the atime model's `HeldFill` and
`HeldFillMark` are already there (see the comments in
`dcfs/backing.cc:FillReleasedAttrs`). Validated: file
traces (`reval`) in guests (slice 0) and the exhaustive check against
`reval.tla`. Deleted: the `Release`, `Open`, `Held` unit cases that assert
only the in-memory counts and the `open_files_held_` insert-on-failure rule
(section 4.2), as candidates after the audit; the subsuming check is the
exhaustive simulation against `reval.tla` plus its trace validation, named
in a `Weakens:` line per case. Could break: the exact I/O rows for
`cancel` if an effect reorders a close; the passthrough registration is an
`ioctl` (`dcfs/ioctl_fuse_backing_open.h`) and stays in the shell. Size:
about 1,200 lines. Interaction: the `BackingFd` slice should land first or
together, because it fixes what a descriptor in an effect is.

### Slice 3: read requests (Getattr, Lookup, Readdir)

What moves: `LookupOrPopulate`, `PopulateDirectory`, `ListCached`,
`FreshAttr` as continuation-valued state machines; the cache operation
alphabet from `metadata_cache.h` (section 1.3). The first slice that
needs the cache effect alphabet and the in-memory reference cache, injected
as a constructor argument or template parameter of the cache executor
(section 1.5), never set through a test-only method. Model
gains: nothing for the steps; a decision on the batch effect for
`PopulateRead` (section 1.3). Validated: everything `dcfs.tla` traces
already cover for reads; exhaustive simulation over `MC_small`'s read
actions. Deleted: `Lookup`, `Readdir`, `Getattr` cases that only assert
population or completeness; not `ReaddirWorkTest`. Could break: the cost
rows (a read-only warm path must stay at zero backing calls and the same
statement count), because an effect value per cache read is an allocation
the exact-count tests do not see but the benches might. Size: large, about
2,500 lines. Interaction: wants own-FUSE slice d (decode and dispatch) to
have switched, so that the request is already a typed value. Slice d is in
progress (its first commits are fuse_wire's request goldens and two
decoding decisions); until its switch the core's input would be
`FuseRequest`.

### Slice 4: mutations (create, unlink, rename, a directory's attribute change)

What moves: the three phases as explicit continuations: `BeginMutation`,
the syscall effect, phase 3's reads and its one transaction, `Mutation::End`.
Rename is the stress case (section 2.2). Model gains: the failure outcomes
(`failed` cut: a syscall error of any errno class), as one action "a
syscall fails with errno e, nothing changed", which
`formal/README.md:findings-of-trace-validation` ("Syscall failures")
already proposes. Validated: the harness and the
four guests with the `failed` cut gone. Deleted: the `Create`, `Unlink`,
`Rename`, `Mkdir` cases that restate the three phases, and the `Fails`
cases that inject no link-time fault (the link-time-wrapped ones stay,
section 4.2); `Link` and `Setattr` cases stay, because the model has
no links and no attribute values. Candidates after the audit, subsuming
check as in section 4.2. Also the hand-placed events of the mutation family
(about 30 call sites). Could break: the interleaving of the interruption
point before a rename's syscall, the rename's re-resolve
(`dcfs/dir_cache_fs.cc:DirCacheFS::ReresolveAfterFailure`). Size: about 3,000
lines. Interaction: needs slice 3's cache effects.

### Slice 5: sync points, startup, recovery and shutdown

What moves: `SyncBacking`, `StartRun`, `Startup`'s probe, `FinishRun`,
`RecoverDirty`'s decision. Model gains: none for the steps. Deleted
(candidates after the audit): `Sync`, `Recover`, `Crash` unit cases not
driven by `CrashSitesTest`, and the post-restart "matches backing"
assertions of `crash_test` and `power_test` (section 4.1), with the
`dcfs.tla` simulation and the traced runs as the subsuming check. Size:
about 1,500 lines. Interaction: `main.cc` (own-FUSE slices e and f: read
loop, INIT, signals, the mount; not started) restructures the same
startup; do after them, or it conflicts in `main.cc`.

### Slice 6: widen the model to what the guests do

A model-first slice (the rule orders the model before the code), driven by
the cuts slice 0 reports, one cut category at a time, not done wholesale:
hard links, cross-directory rename in `Trace.tla`, `RENAME_WHITEOUT`,
boundary stubs, overlapping listings, and the stamps on trace events
(question 6; a recorder change, no new model state). After it each of the
four traced scripts' cut lists
shrinks (`test/qemu/BUILD.bazel:TRACED_GUEST_SCRIPTS`), and more guest
scripts can run traced. Deleted (candidates after the audit): the listing
and completeness assertions of 4.1's `create` and `rename` rows, subsumed
by their traces without the cuts. Size: model-only, several commits; TLC
time grows.

### Slice 7: delete the observers

The invariant checker's per-syscall checks, the `--wrap` machinery for
"transaction open at a syscall", the death tests, the hook interface and its
101 call sites, and the event table. Only when every handler is migrated.
The checker, the `--wrap` machinery and the death tests are the last check
of their kind, so russ decides this slice's deletions (`AGENTS.md` item 4),
not Main. Interaction: the coroutine change then starts from a core and a
shell, with
no hook interface to carry over.

Order and dependence: 0, 1, 2 are independent of the libfuse work and of
each other beyond slice 0; 3 to 5 interact with libfuse slices d to g and
with `BackingFd`; 6 can run in parallel at any time; 7 is last.

## 6. Costs and risks

- **Size.** `dcfs/dir_cache_fs.cc` is 5,121 lines with 137 `DirCacheFS::`
  definitions, 45 of them request handlers taking a `FuseRequest &`
  (`grep -c`), and `dir_cache_fs.h` 1,327 lines. The migration touches
  the equivalent of the whole file and part of `backing.cc` (4,124),
  `metadata_cache.cc` (2,286) and `main.cc` (1,101). Slices 1 to 5 sum to
  about 9,400 lines moved (1,200, 1,200, 2,500, 3,000, 1,500), before
  slices 0, 6 and 7, which is optimistic: explicit continuations
  lengthen straight-line code, and I have sized from the three handlers I
  read.
- **Performance.** An effect value per syscall and per cache operation costs
  an allocation unless effects are small tagged values returned by value
  (`std::variant` of fixed-size structs; names, which are bytes, need a
  `std::string` or a view into a buffer the shell owns). The exact-I/O
  tests count statements and backing calls, not CPU, so they will not see
  it; the benches (`bench_*`) will. The rule is that the count of backing
  calls and statements does not move: slice 3's gate is the four-build
  `cancel*.expected` rows, measured, not estimated.
- **State-space growth.** Matching code granularity needs only the splits
  already in the model; the growth comes from slice 6's widening. TLC's time
  in the gate: the harness's three shards took 302, 164 and 299 s of TLC
  time, the hand logs 213 s, the longest single trace 21 s (run of
  2026-10-10, `formal/README.md:the-projection-and-why-it-is-sound`,
  "Soundness"); the guest scripts take 43 to 121 s whole
  (`test/qemu/BUILD.bazel:TRACED_GUEST_SCRIPTS`). Validating "every guest
  test" has no number: I did not find the per-event cost, and the larger
  conformance suites may produce traces TLC cannot check in a gate. That
  is the first thing slice 0 should measure.
- **Two copies.** The core duplicates the model in C++ (a state, an action
  for each step). Mitigations in order of strength: the exhaustive check
  (a divergence fails for every reachable state, not for a sampled run);
  generating the event schema and the trace spec's input from the core's
  types (section 3.2 ii); `alpha` shared with the recorder. What remains is
  `alpha` and `gamma` themselves, which are unchecked glue; a deliberate
  break of the core must fail the check, as the fault builds of
  `dcfs/BUILD.bazel:DIR_CACHE_FS_FAULTS` do for the recorded one.
- **The unit suite in transition.** Nothing is required twice: each
  family's old cases are deleted in the commit that makes its check
  required (section 4.2). Until the last slice the invariant checker stays
  for the unmigrated handlers, and the hand-placed events with it; a
  migrated family's events come from the core, so a handler can be
  half-migrated without the recorder noticing, as the recorder's check
  "no other directory changed"
  (`formal/README.md:the-projection-and-why-it-is-sound`, "Soundness")
  covers a missed event.
- **Rules touched.** No timers: the core has no clock input (the guards
  are counters, `formal/README.md:the-projection-and-why-it-is-sound`).
  No retry loops: an effect's failure is an input and the core decides;
  nothing loops. No intentional crashes: a total core returns a failure
  effect, never aborts (the 30 `RET_CHECK` in `dcfs/dir_cache_fs.cc`
  become transitions to "broken invariant: reply EIO and log"; a decision
  for russ, 7.4). No test-only knob: the effect alphabet is the production
  interface; a deterministic fake backing and an in-memory reference cache
  are different executors of the same effects, injected at the shell's
  construction (russ's ruling, question 8). Syscalls through
  `//dcfs:syscalls`: unchanged; only the executors call
  them.

## 7. Open questions for russ

1. **Is slice 1 (the lifetime table) the right first slice, or does he
   want a request family (Getattr or Lookup) first?** Recommendation:
   lifetime first. Its state is a few maps and counters, a 40 s model, and
   no cache effect alphabet to invent; a request family first would force
   the cache effect alphabet and the reference cache before anything is
   proved. Given the MongoDB result (section 0), also decide whether slice 0
   and the widening of slice 6 should run first as a go or no-go.
   **Decided (russ, 2026-12-21: "Your recommendation"), on Product's
   recommendation:** slice 0
   first (the guests' recorder writes the file, nodeid and identity
   traces, and `removed_test` joins the traced set): it moves no product
   code and it measures the risk the MongoDB paper names, how much of each
   of our suites' traces validates and where each cut falls. Then slice 1
   (the lifetime table) as the first core slice with the bounded exhaustive
   check, because it measures the state-mapping cost on the smallest model.
   Then a go/no-go on three numbers stated in advance (section 5, "The gate
   between slice 1 and slice 2"): the share of guest trace events validated
   without a cut, the size and run time of slice 1's mapping and exhaustive
   check, and the exact rows unmoved. Slice 6 is not done wholesale first:
   it is driven by the cuts slice 0 reports, model first, one cut category
   at a time. The thresholds of the three numbers are still russ's to set.
2. **Exhaustive simulation for `dcfs.tla`, or only for the small models?**
   Recommendation: small models first; decide on `dcfs.tla` after slice 1's
   `gamma` is written, since its cost is the state mapping and slice 1
   measures that.
3. **How wide must "every guest test's trace" be?** The guests that run
   external suites (xfstests, pjdfstest, sibylfs) may produce traces too
   long for TLC and hit steps the model will never have (out-of-band
   changes are excluded by his assumption of exclusive access, but those
   suites make them). Recommendation: trace the suites that are ours
   (`create`, `rename`, `crash`, `power`, `write`, `setattr`, `removed`,
   `lifecycle`) and leave the external ones untraced, with each external
   suite named as a shell and kernel check.
   **Decided (russ, 2026-12-21):** the recommendation is accepted. Trace
   the suites that are ours (create, rename, crash, power, write, setattr,
   removed, lifecycle); xfstests, pjdfstest and sibylfs stay untraced, each
   named as a shell and kernel check.
4. **A broken invariant in the core: a transition to an error reply, or the
   `RET_CHECK` it is today?** Recommendation: a transition (no crash,
   total); it also makes the exhaustive check total.
5. **May `names_random_test` (1,000 seeded random names) be replaced by an
   enumeration of the hazard classes?** It is deterministic by seed but
   still sampling. Recommendation: yes, outside this study's slices, as its
   own row.
6. **Attribute values: the question as first written was partly wrong.**
   The models already carry attribute values as abstract stamps. The
   backing's `f` and `fs` are `0..MaxStamp` (`formal/dcfs_base.tla:BStates`:
   `f`, the version of F's attributes; `fs`, a ghost lower bound), the
   cache's `fAttr` is a stamp too, and the invariants over them exist:
   `formal/dcfs.tla:FileOK` (the cached stamp lies between the backing's
   `fs` and `f` while the row is valid) and `formal/dcfs.tla:FileExact`
   (a valid cached stamp equals `f`, when the daemon is up, nothing is
   held and no power loss left the row behind). `formal/kcache.tla:Versions` and
   `Values` do the same for the kernel's and dcfs's copies of the fields
   "T" and "P". What is missing is in the traces: they carry no stamp, so
   validation cannot check those value invariants ("Attribute values (the
   model's stamp) ... are not compared",
   `formal/README.md:the-projection-and-why-it-is-sound`). The question is
   therefore whether the recorder stamps events.
   **Decided (russ, 2026-12-21: "Your recommendation"), in the terms
   below, with one correction from my check of the specs:** no new model
   state; the recorder stamps events. Because access is exclusive, every
   change to an object's attributes that `f` counts at a setattr,
   write-through or other mutation is one dcfs performs itself (`formal/dcfs.tla:EffectAtSyscall`),
   so the recorder can number those per object and put the stamp on the
   fill, record and reply events. Passthrough writes and mapping stores,
   which the daemon does not see, are the cases the model covers by
   "unknown while written or held" and get no stamp. Separately, outside
   the model: the concrete mapping (the backing's size reaches the reply's
   size field, mtime's nanoseconds reach mtime's nanoseconds) is one
   conversion in code, checked by a small unit test with a distinct value
   in every field; that is the field-mapping bug class, which no abstract
   stamp sees.
   **My check of that reading against the specs** (partly confirmed; the
   decision above stands, with the stamp's source corrected here): the
   stamps mean what Product says for the invariants' form. One part does
   not hold as stated: `f` also advances at the kernel's reads and
   passthrough writes and at a dead mount's (the comment above
   `formal/dcfs.tla:EffectAtSyscall` names `FRead`, `FPWrite`, `DeadWrite`
   and `DeadRead`), none of which dcfs sees. So a recorder that numbers
   only dcfs's own mutations would disagree with `f` after any hold, and
   only equality and order that the trace can observe are checkable. I
   suggest the recorder's stamp be the identity of the statx a fill read
   (a fingerprint of its time and size fields, mapped to model stamps the
   way `Trace.tla`'s `okey` maps objects), with order only where dcfs
   itself made the change. Whether ctime is fine-grained and monotonic
   enough to order stamps on every filesystem, I did not establish.
   What this lets `setattr_test` and `atime_test` lose and keep: "which
   value is served after which sequence" becomes a trace-validated
   property (a candidate shrink, after the audit); "the kernel's cache
   does X" stays a kernel fact; "field X is copied to field X" stays one
   unit test.
7. **Order against the libfuse removal.** Recommendation: slices 0 to 2
   now, in parallel with F440's slices d to g (a to c are done, d is in
   progress); slices 3 to 5 after slice d's switch, so the core's input is
   the typed request.
8. **Is a deterministic fake backing and an in-memory reference cache a
   real seam or a test-only knob?** russ's rule is that a seam a test needs
   is a real feature and nothing exists only in tests. The argument that it
   is a real executor: the effect alphabet is the production interface and
   the production shell is one executor of it; a second executor that
   answers from memory is the same kind of thing as the coroutine shell
   (another executor of the same effects), and no production branch tests a
   flag. The argument against: the reference cache and the fake exist only
   in test builds, and the reference cache is a second implementation of the
   cache. Recommendation: allow it, as a library in the core's own package
   that the exhaustive check and the in-memory simulation use, with
   `metadata_cache_test.cc` as the differential against SQLite; refuse it
   if russ reads the rule as forbidding any code only tests link.
   **Decided (russ, 2026-12-21):** "It depends on how it's constructed. If
   the injection of the fake happens via a seam (e.g. a constructor
   argument), then it's fine. If you're using e.g. a `TEST_set_foo` method,
   then it's a test-only knob." So the executor is injected where the
   core's shell is constructed (a constructor argument or a template
   parameter chosen at the construction site), with no setter, flag or
   method that exists for tests; this is a design constraint (section 1.5)
   and is stated in the slices that introduce an executor (slices 1 and 3).
9. **Slice 7's deletions are russ's call.** The invariant checker, the
   `--wrap` machinery and the death tests are the last check of their kind
   (`AGENTS.md` item 4), so Main cannot judge them. Recommendation: decide
   it when slice 7 is reached, with the per-family evidence of slices 1 to 6
   in hand, not now.
   **Decided (russ, 2026-12-21):** "Agreed."

## 8. What I could not establish

- TLC's cost per event on a long trace, so the gate time for tracing every
  guest test.
- Whether the guests' traced daemon could write all four trace kinds
  without changing `main_recorder.cc` beyond the switch (I did not read it
  past line 27).
- Which assertions of each guest script and each unit case are core-logic
  and which are values or kernel facts: I classified by name and by the
  design table. Every deletion needs the assertion-level audit in its own
  slice.
- The state counts of today's `MC_small`, and so the simulation's cost.
- Whether rattle has design documents beyond its README and threat model
  (`rattle/docs/GUIDE.md`, `RELATED_WORK.md` were not read).
- F440's state: slices a to c are done and d is in progress, per the
  coordinator's check of main; my own read of the git log saw only a and b.
- Why MongoDB's trace-checking failed, beyond the abstract's one sentence;
  I did not read the paper's body.
