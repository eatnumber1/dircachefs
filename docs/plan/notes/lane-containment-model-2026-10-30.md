# Lane containment: the model first (P2-L)

Status: the design note of step P2-L, written before the model
(`formal/lane_containment.tla`) and its trace spec
(`formal/LaneContainmentTrace.tla`). The model is the first draft of the
design ([design from the intent](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/design-from-intent.md),
[model everything](/docs/rules/process/formal-model-everything.md)); this note
states what it must show. Nothing here changes the launcher or the foreman.

**Trimmed by step S2-m (2026-10-31).** P2 is now only "foremen don't step on
each other" (russ/Main, 2026-10-31): a lane can write only its own checkout, the
main checkout and the other lanes are not writable, the lane has a private
`/tmp` and its own PID namespace, and it shares the host's Bazel-gate slots. Not
network containment, not a pinned image: the lane runs on the host's root
filesystem, read-only, with the lane checkout, `~/.cache/bazel`, the disk cache
`~/.cache/bazel-disk-cache` and the gate slots directory
(`/tmp/opencode/dcfs-bazel-slots`) read-write, `~/.cache/bazelisk` and the
credential files read-only. The launcher (S2-l) refuses to start a lane when
the slots directory is missing. The sections below say what
remains; what the trim removed is marked "(removed by S2-m)" or listed in
section 13, and the history keeps the first version.

Sources read: `AGENTS.md`, `AGENTS.local.md`; the two rules above,
`fail-no-answer.md` and `design-note-path.md`; `docs/plan/problems.md` (P2);
`lane-sandbox-2026-10-27.md`, `lane-rootfs-wiring-2026-10-28.md`,
`lane-acceptance-2026-10-28.md`, `rootfs-design-2026-10-28.md`;
`tools/agents/lane_sandbox.h` and `.cc` (the mounts, lines 346-417),
`lane_acceptance.h` and `.cc`, `foreman_owner.cc` (`StopAll`, lines 385-446);
`formal/README.md` ("Changing the model", "Trace validation"),
`lane_rootfs_sweep_lock.tla`, `LaneRootfsTrace.tla` and their BUILD wiring;
the Linux tree at `~/Sources/linux` (`kernel/pid_namespace.c`,
`kernel/exit.c`).

## 1. Intent, and the costs russ named

Problem P2 (`docs/plan/problems.md`): "Every agent runs in a lane it can't
escape, built from pinned inputs." Its intent, as this note first stated it: a
worker can change only its own lane, and the lane's image and code are held to
dcfs's bar. Since 2026-10-31 (russ/Main) the intent is the first half only:
foremen do not step on each other. The 2026-10-26 words below about a pinned
lane root and not relying on host tools are no longer P2; they stay as the
record of why the first model had `Hermetic`.

russ's words behind it (F207, `docs/plan/followups.tsv:190`):

- 2026-10-26: "that isolation would let us lock down the protocol between
  agents"; "It also needs to be hermetic to the repository. Not relying on host
  tools"; the lane root is pinned and "nothing comes from the host /usr";
  "credentials passed in deliberately"; "cgroup.kill for lane shutdown, so no
  orphans and no pattern-kill".
- The same entry: "the Bazel repository and disk caches are shared between
  lanes ... not copied per lane."
- 2026-10-30: "Make sure this issue with F207 is added to the formal model."
  The issue is the F207 coverage run, in which a check wrote its report into
  `tools/diff_coverage/input`, the tree the diff-coverage evidence reads.

The costs those words name, which the design may not pay:

1. A host tool in a lane: a result that depends on what the host has
   (F289-N run 3 used the bazelisk download in the host's `~/.cache`). Removed
   by S2-m: a lane may use any host executable.
2. A lane that can reach another lane or the main checkout (2026-10-05: a
   forgotten `cd` left a downloaded source tree in the main checkout;
   2026-10-06: Bazel run from the main checkout built the wrong tree).
3. A process that outlives its lane (2026-10-07: about 90 orphaned background
   loops; `AGENTS.md`, "Working in this repository").
4. Per-lane copies of the caches, or a cache write that is silently lost.
   Removed by S2-m as a property: the disk cache is a declared read-write bind,
   and a lane without it loses performance, not another lane's work.
5. Evidence that changes while it is produced: a recorded check whose result
   is about a tree the check itself edited.
6. (S2-m, F309) Two Bazel gates that exceed the host's capacity: a lane with a
   private `/tmp` counts its own slots, apart from the host's.

## 2. Requirements

Any solution meets, whatever its mechanism:

- R1 (removed by S2-m). What a worker executes or reads comes from the pinned
  image or from an input the launch configuration names. Now: nothing; the
  host's root is visible read-only.
- R2. A worker (and a check it runs) changes only its own lane's tree and the
  read-write binds the configuration names (the Bazel cache, the disk cache and
  the gate slots).
- R3. No lane writes the main checkout or another lane's tree.
- R4. A check's scratch is never in a tree its recorded result depends on.
- R5 (replaced by S2-m). Was: a nested Bazel's cache writes reach the shared
  cache. Now: the lane's Bazel gate counts its slots in the host's slots
  directory, so the host's capacity holds across the host's gates and the
  lane's (`GateCapacityShared`).
- R6. When the foreman reports a lane stopped, no process the lane started is
  alive, a daemon in a session of its own and a crashed launcher included.
- R7. Liveness (the intent, not the mechanism): a launched worker runs to
  completion or is killed; once a kill is asked for, every process of the lane
  dies, whatever crashes in between, the foreman included.

## 3. The production path, end to end

1. The inputs: the pinned bubblewrap and the launcher (`third_party/alpine`,
   `third_party/debian`). The Debian lane tar and its extraction
   (`lane_rootfs_extract`, with its own model `lane_rootfs_sweep_lock.tla`) were
   steps 1 and 2 of the first version; they are no longer part of P2 (S2-m): the
   lane runs on the host's root.
2. Configure: the foreman builds the launcher's `Config` (`lane_sandbox.h`):
   lane, Bazel cache, disk cache, gate slots directory, bazelisk, credentials,
   devices. Model: `Declared`, a sequence of (source, mode). (S2-l landed
   the disk cache, the slots directory and the bazelisk in `Config`, and the
   refusal when the slots directory is missing.)
3. Launch: `BuildBwrapArgv` (`lane_sandbox.cc:346-417`) turns the `Config` into
   mounts: the host root read-only, a `--tmpfs` `/tmp`, then the binds in order
   (the slots directory after the `/tmp` tmpfs, or it is hidden). `Exec`
   replaces the launcher by bubblewrap: a monitor (the launcher's PID), an init
   (PID 1 of a new PID namespace) and the payload. Model: `Launch`; `Made` is
   what the argv really mounts, in order, and a later mount over a path wins.
4. Run: the worker executes programs, reads inputs, writes files, starts child
   processes and daemons (`Exec`, `Read`, `Write`, `Spawn`); a nested Bazel
   writes the disk cache (`.bazelrc:35`) and its output base, and its gate
   (`bazel_gate.py`) takes a slot in the slots directory (`GateSlot`); a check
   (`lane_acceptance`, the diff-coverage check) writes its scratch and records a
   result (`CheckBegin`, `CheckEnd`).
5. End: the payload exits, or the foreman stops the lane (`StopAll`,
   `foreman_owner.cc:389`: SIGTERM to the child's process group, then a wait on
   the child's pidfd), or something crashes. Model: `WorkerExits`, `Crash`,
   `FmAsk`, `FmKillBegin`, `FmKillSend`, the kernel's steps (`InitExits`,
   `NsZap`, `InitReaped`, `MonitorExits`), `FmDone`.
6. Release: the foreman records the run stopped and the lane may be used
   again. Model: `FmDone`; `KillEndsAll` is what must hold there.

Each action below names its step.

## 4. The properties

Invariants (the names are the ones TLC prints):

| Name | States |
|---|---|
| `WritesOnlyDeclared` | every host file written is in the lane tree or under a declared read-write bind (the Bazel cache, the disk cache, the gate slots) |
| `NoCrossWrite` | nothing in `MainCheckout` or `OtherLaneTree` is ever written |
| `ScratchOutsideEvidence` | a check's writes are never in the files its evidence depends on (the F207 incident) |
| `KillEndsAll` | when the foreman has recorded the lane done, no process of the lane is alive |
| `GateCapacityShared` | the host's gate capacity holds across the host's gates and the lane's: the host holds `HostGateHeld` of `GateCapacity` and the lane's gate takes no more than the rest |
| `TypeOK` | the shape of the state |

Removed by S2-m: `Hermetic` (a lane may use any host executable, so there is no
pinned set to be inside of) and `CacheShared` (the disk cache is a declared
read-write bind; a lane without it loses performance, not another lane's work).

Liveness (temporal, checked with fairness):

- `RanOrKilled`: a launched lane's worker eventually dies. Fairness: either
  the worker exits or the stop request comes, and the kernel's and the
  foreman's steps are taken. The worker may hang for ever after the stop
  request: nothing but the kill ends it.
- `KilledThenDead`: once a stop was asked for, every process of the lane
  eventually dies. The foreman may crash (bounded) and restarts; no fairness
  makes the worker exit. This is "kill is not lost to a crash of foreman".

## 5. How it is checked

TLC, on the host (`tlc_test`), with the `View` that drops the output-only
`last`. Bounds are small: one lane, three to five processes, one foreman crash,
and two file operations (`MaxOps`) or, with spawn, one. The paths are atoms
(§7).

- `lane_containment_test`: the model, `Bug = "none"`, the file operations, exit
  and crash, every invariant. `lane_containment_all_ops_test`: the same with
  spawn too and one file operation (the two together replace one run of
  everything, which is too large). Each has a committed coverage report that
  fails the test if an action goes unreached
  ([fail-no-answer](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/fail-no-answer.md): a check that ran
  on nothing is no answer).
- `lane_containment_reach_*_test`: witnesses that the good path happens (a lane
  file is written, a nested Bazel's write reaches the disk cache, a check
  writes its scratch, a stopped lane with a daemon is recorded done, the gate
  takes the last free slot, a write to the main checkout is refused with
  `EROFS`); each expects TLC to violate an invariant that says it never does.
- `lane_containment_liveness_test`: the two temporal properties.
- One known bug per incident or gap (§6), each with `expect_violation` naming
  the exact TLC line, and a control with the same constants and
  `Bug = "none"`, which passes. The bug and its control restrict `WorkerOps` to
  the operations the bug needs, so that one invariant can fail and TLC's report
  is the same every run.

## 6. Incident history the model must replay

| Bug (`Bug =`) | Shape | Violates | Source |
|---|---|---|---|
| `scratch_in_source` | a check takes its scratch directory in `tools/diff_coverage/input`, and its report lands there | `ScratchOutsideEvidence` | F207 coverage run; russ 2026-10-30 |
| `daemon_survives_kill` | the lane is not in a PID namespace: the kill is a signal to a process group, and a daemon in a session of its own survives | `KillEndsAll` | 2026-10-07 orphans; `foreman.py`'s `Popen` path |
| `write_main_checkout` | the lane bind's source is a parent of the lane, a read-write bind that shows the main checkout and the other lanes | `NoCrossWrite` | 2026-10-05 and 2026-10-06 |
| `undeclared_rw_bind` | the launcher mounts a read-write bind that no declaration names | `WritesOnlyDeclared` | a bug class: argv and `Config` drift |
| `watch_launcher_only` | the foreman records the lane done when the launcher's pidfd fires, before the namespace is empty | `KillEndsAll` | `foreman_owner.cc:401-429` (finding, §9) |
| `kill_lost_on_crash` | the foreman consumes the stop request in memory and crashes before it kills | `KilledThenDead`, `RanOrKilled` | the intent liveness (R7) |
| `private_gate_slots` | the lane starts without the slots bind: its `/tmp` is its own tmpfs, so its gate counts slots apart from the host's and grants two while the host holds one of two | `GateCapacityShared` | F309 |

The launcher's refusal to start a lane when the slots directory is missing
(S2-l) has no known bug of its own. The refusal is a launch that fails, and a
failed launch is not modelled (§7; the comment of `Launch`): a lane that never
ran has no containment property. What the refusal prevents is the lane that does
start without the bind, which is `private_gate_slots`, and its control, the lane
with the bind, is what the launcher then always makes. The model cannot express
the refusal as a separate bug with the existing `private_gate_slots`, and does
not try.

Removed by S2-m: `host_binary` (F289-N run 3, `Hermetic`) and
`no_disk_cache_bind` (`CacheShared`; S2-l gave the launcher's `Config` the disk
cache field, so the launcher binds it).

## 7. What the model abstracts

- Paths are atoms. A host directory a bind can name is a `Root` with a set of
  files under it (`Under`). Nothing models a path string, a link or a
  `realpath`; the launcher's checks of those are `lane_sandbox_argv_test`'s.
- A bind is (source root, mode `ro` or `rw`). A path's backing is the last bind
  that covers it, else the private `/tmp` tmpfs for a name in `/tmp`, else the
  host's root, read-only (S2-m; the first version had an image, a HOME tmpfs and
  names that led nowhere). Mount order matters among the binds; the tmpfs is the
  backing under every bind, so a bind hidden by a later `/tmp` tmpfs is not
  expressible except as the bind's absence (`private_gate_slots`). Mount
  propagation does not matter. Whether HOME is the host's, read-only, or hidden
  under a tmpfs is not distinguished: the host's file is unchanged either way,
  which is what the properties ask, and the model answers `EROFS`.
- One modelled lane. Another lane's tree is files, and the main checkout is
  files; another running lane would repeat this lane's actions on other files.
  The interaction between lanes through the shared cache (corruption,
  contention) is not a P2 containment property and is not modelled. The gate is
  the exception: other lanes' gates, like the host's, are the holder of the
  host's slot (`HostGateHeld`), so the model has one holder outside the lane.
- A user, a group, an id map, permissions: not modelled. A write is `ok` or
  `EROFS` (a read-only bind or the host's read-only root). `EACCES` is a
  permission the model does not have; it belongs to the `identity` check.
- The kernel's PID-namespace steps are separate, non-atomic actions: the
  monitor's death signals init (`PR_SET_PDEATHSIG`, `kernel/exit.c:729`), init's
  exit signals every other task (`zap_pid_ns_processes`,
  `kernel/pid_namespace.c:192-245`), and it is not finished until it has waited
  for them (`kernel_wait4` until `ECHILD`, :241-245). So init is `exiting`
  while tasks are alive, and `dead` only when none is. The foreman can watch
  init only because `--json-status-fd` gives its `child-pid` (§9).
- A launch that fails (the launcher's refusal, exit 125, among them the S2-l
  refusal when the slots directory is missing; a setup failure) is not
  modelled: a lane that never ran has no containment property.
- The gate: `GateCapacity` is 2 (two full slots of `bazel_gate.py`'s `UNITS = 4`
  and `FULL = 2`) and the host's own holder is one. A lane's gate takes one slot
  and keeps it until the lane ends. Weights of light invocations, and slot
  release, are not modelled; the property is that a gate that does not see the
  host's holders exceeds the capacity.
- Bytes of files, file contents, hashes: the evidence is a set of files, and
  the model asks only whether a write lands in it.
- `/dev/kvm`, credentials and the environment are not modelled (§10).

## 8. Which code each action stands for

| Action | Stands for |
|---|---|
| `Launch` | `foreman launch` building the `Config`; `BuildBwrapArgv` and `Exec` (`lane_sandbox.cc:346-440`) |
| `Exec(p)`, `Read(p)` | the payload's `execve` and `open`; the acceptance checks that read or run a host file. They change no state of the model (S2-m) and observe `ok` or `ENOENT` |
| `Write(p, by)` | `by = "worker"`: any write; `"bazel"`: the nested Bazel's disk cache and output base writes; `"check"`: a check's scratch. Acceptance `cgroup` (`EROFS`), `identity` (a file `touch`ed in the lane), `writes` |
| `GateSlot` | the nested `bazel_gate.py` claiming a slot by locking a file in its slots directory (`_claim`, `LOCK_DIRECTORY`) |
| `Spawn(par, c, sess)` | `fork`, and `setsid` for a daemon; the `kill` check's daemon |
| `WorkerExits`, `Crash` | the payload's exit and a crash of the launcher or the payload; acceptance `exit`, `status` |
| `FmAsk`, `FmKillBegin`, `FmKillSend` | the stop request, the foreman's record of it, and `StopAll`'s signal (`foreman_owner.cc:389-399`); acceptance `kill` plays the foreman |
| `InitExits`, `NsZap`, `InitReaped`, `MonitorExits` | bubblewrap's init, `PR_SET_PDEATHSIG` and the PID namespace's teardown (`lane-sandbox-2026-10-27.md` §4) |
| `FmDone` | `StopAll`'s wait on the child's pidfd and its `stopped` and `release` records |
| `FmCrash`, `FmRestart` | the run owner dying and the next `foreman` start reading the run directory |
| `CheckBegin`, `CheckEnd` | `lane_acceptance`'s `MakeScratch` and its record (`lane_acceptance.cc`); the diff-coverage check |

## 9. What the model found or says about the code today

These are claims of the model against the code as read, not yet tests of the
code:

1. Found when the model was written, fixed by S2-l: `Config` had one cache
   field, and `BuildBwrapArgv` bound only that. The disk cache of `.bazelrc:35`
   (`~/.cache/bazel-disk-cache`) was not bound, so a nested Bazel's disk cache
   writes landed in the HOME tmpfs and were lost; and the gate slots directory
   (`/tmp/opencode/dcfs-bazel-slots`) was not bound either, so the lane's `/tmp`
   tmpfs hid it (F309, `private_gate_slots`). The first was a performance
   matter (S2-m removed `no_disk_cache_bind`); the second is
   `GateCapacityShared`. S2-l landed both binds (and the bazelisk bind), and the
   launcher refuses to start a lane when the slots directory is missing. The
   wiring note (§5) says
   "the shared Bazel disk cache is bound read-write ... (`--bazel_cache`)":
   that names the wrong directory.
2. `StopAll` waits on the launcher's pidfd only. After a SIGKILL or a crash of
   the monitor, init and the payload still run until the kernel has delivered
   `PR_SET_PDEATHSIG` and torn the namespace down. `watch_launcher_only` has
   the counterexample: the launcher crashes, the foreman records the lane done
   and releases it while the payload still runs. The window is possible, not
   measured. A fix would also watch init (its `child-pid` from
   `--json-status-fd`), whose exit waits for the namespace.
3. `BuildBwrapArgv` accepts any directory as the lane, as long as it is not
   HOME or above (`ResolveBoundDirectory`, `lane_sandbox.cc:130-144`; the
   header says so at `lane_sandbox.h:79-83`). Nothing in the launcher says
   that it is a lane: that is the foreman's configuration, and
   `write_main_checkout` is that configuration wrong.

## 10. Not covered

- Real traces: `lane_acceptance` and the foreman emit none yet. The trace spec
  is tested on SYNTHETIC traces only (§12).
- `/dev/kvm`, credential file contents, the environment and `--pass_env`.
- The network (S2-m): P2 is not network containment. The `network_fetch` bug of
  the unmerged step N-b is not in the model.
- The image (S2-m): P2 is not a pinned image. The first version's `Hermetic` is
  gone, and the repository-cache bind and `RepoRead` of step N-b are not in the
  model.
  The extractor and its concurrency are `lane_rootfs_sweep_lock.tla`'s.
- The host-side parts of `lane_acceptance` (its own scratch under `$TMPDIR`
  and its record file): it writes them as the user, outside any lane. Its
  scratch rule (`MakeScratch`) is modelled as the check's scratch rule inside
  the lane.
- The order of the `/tmp` tmpfs and the slots bind in the argv (§7), cgroups,
  and a second running lane beyond the gate's holder.
- File contents: whether a check's result is right.

## 11. The trace spec's events

`LaneContainmentTrace.tla` takes one JSON line per model action, in the order
the actions ran, and adds no action. A line has `ev`, and a trace is valid only
if some behavior of the model takes every line in order. The event names, the
action and the fields:

| `ev` | Action | Fields |
|---|---|---|
| `launch` | `Launch` | `declared`, `made`: lists of `[root, mode]` |
| `exec` | `Access` (`Exec`) | `p`, `res` (`ok`, `ENOENT`) |
| `read` | `Access` (`Read`) | `p`, `res` |
| `write` | `Write` | `by`, `p`, `res` (`ok`, `EROFS`) |
| `gate_slot` | `GateSlot` | `res` (`ok`, `busy`) |
| `spawn` | `Spawn` | `par`, `c`, `sess` (`lane`, `own`) |
| `exit` | `WorkerExits`, `NsZap`, `InitExits`, `InitReaped`, `MonitorExits`; with `why = kill`, no action | `p`, `why` (`self`, `zap`, `trigger`, `reaped`, `monitor`, `kill`) |
| `crash` | `Crash` | `p` |
| `stop_requested` | `FmAsk` | none |
| `kill_begin` | `FmKillBegin` | none |
| `kill` | `FmKillSend` | `targets` |
| `done` | `FmDone` | none |
| `fm_crash`, `fm_restart` | `FmCrash`, `FmRestart` | none |
| `check_begin` | `CheckBegin` | `scratch` |
| `check_result` | `CheckEnd` | `res` (`pass`, `fail`) |

How `lane_acceptance`'s checks would emit them, later: the checks that run a
host program (`shell`, `git`, `python`, `tar`, `loader`, `usr`): `launch`, then
`exec` or `read` with the host path, `ok`; a name in the host's `/tmp`: `exec`
with `res` `ENOENT` (the lane's `/tmp` is its own); `cgroup`: `write` `EROFS`;
the nested gate: `gate_slot` with the gate's answer; `identity` and `writes`:
`write` `ok` in the lane, and one `write` per host change the
`writes` listing finds; `exit`, `status`: `exit` with `why = self`; `kill`:
`spawn` (own session), `kill`, the `exit` events by pidfd, `done`. The model
ends the processes a `kill` signals in that one step (`FmKillSend`), and a pidfd
reports each death after it; that report, `exit` with `why = kill`, is the one
line that is no model action. The trace spec takes it for a process of the last
`kill`'s `targets` not yet reported and leaves the model's state as it is
(`T_KillReport`); an `exit` with `why = kill` for another process, or a second
for the same, is rejected (`lane_kill_unsignalled.log`).

## 12. Order of work and slices

1. This note and the red tests (the targets name a model that does not exist).
   Done.
2. The model and its configurations; the known bugs fail as named, the
   controls pass. Done: `formal/README-lane-containment.md` has the results.
3. The trace spec, `trace_validate.sh` kind `DCFS-LANE`, SYNTHETIC traces.
   Done; no code emits the events, so the model has no real trace.
4. The code. Landed in S2-l: the disk cache, bazelisk and gate slots fields in
   `Config` with their binds, and the refusal when the slots directory is
   missing (finding 1). Later: the foreman watching init (finding 2), and the
   emission of the trace events by `lane_acceptance` (F289-N / I3). Until the
   emission lands, this model is not covered by real traces.

## 13. The trim of step S2-m (2026-10-31)

What changed against the first version, and why (P2 as russ/Main stated it,
2026-10-31):

- Removed: `Hermetic` and the notion of a pinned image (`ImageFiles`,
  `io.used`); `host_binary`; `CacheShared`, `no_disk_cache_bind` and
  `io.cacheW`; the roots for `/etc`, the cgroup files and the host cache
  directory; the reach witness for the image. Their tests, configurations,
  known-bug files, SYNTHETIC traces and README text are deleted (the history
  keeps them).
- Added, from the unmerged step N-b for this part only: the `gate_slot` event,
  `GateSlot`, `GateCapacityShared`, the `private_gate_slots` known bug with its
  control and the gate-at-capacity witness, and the slots directory as a
  declared read-write bind. Not taken from N-b: the repository cache,
  `RepoRead`, `NetFetch`, `NoNetworkFetch`, `repo_cache_writable`.
- Added in S2-m: the host's read-only root as the backing of every name no bind
  and no `/tmp` covers (a write to the main checkout or another lane gets
  `EROFS`), and the witness that such a write is refused.
- Declared binds now: lane rw, Bazel cache rw, disk cache rw, slots directory
  rw, bazelisk ro, credentials ro.
- Result: 30,713 and 90,521 distinct states in the two large runs (161,657 and
  203,361 before), both under 30 s, so both tests are in the small class.
