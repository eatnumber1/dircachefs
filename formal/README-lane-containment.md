# The lane-containment model

The model is `lane_containment.tla`; the design, the intent with
russ's words and costs, the requirements and the production path are in
[`docs/plan/notes/lane-containment-model-2026-10-30.md`](../docs/plan/notes/lane-containment-model-2026-10-30.md).
Problem P2 is now only that foremen do not step on each other (russ/Main,
2026-10-31): a lane can write only its own checkout (the main checkout and the
other lanes are not writable), it has a private `/tmp` and its own PID
namespace, and it shares the host's Bazel-gate slots. It is not network
containment and not a pinned image. This model is the first draft of that design
(`docs/rules/process/design-from-intent.md`): it was written, with its known
bugs, before any code changes. Its first version (2026-10-30) also held the
lane's image and code to a pinned set (`Hermetic`) and had a network and a
repository cache; the step S2-m trimmed it to what P2 is now.

Contents:

1. [What it models](#what-it-models)
2. [Properties](#properties)
3. [Configurations](#configurations)
4. [Known bugs](#known-bugs)
5. [Callers](#callers)
6. [What it does not cover](#what-it-does-not-cover)
7. [Trace validation](#trace-validation)

## What it models

One lane. A launcher builds a mount list from its configuration (`Declared`)
and starts bubblewrap: a monitor (`L`), an init (`I`, PID 1 of a new PID
namespace) and the payload, the worker (`W`). The worker executes and reads
files, writes files, spawns children and daemons (`S1`, `S2`), runs a nested
Bazel, takes a slot of the Bazel gate and runs a recorded check. The foreman
launches, takes a stop request, signals the launcher and records the lane done.
The launcher, the worker and the foreman can die at any step. Outside the
lane, the callers ("Callers" below) dispatch the jobs that start runs, and
the sandbox answers at the start of each run: a job whose lane is a lane
checkout runs, one whose lane is the main checkout is refused, exit 2.

Paths are atoms. A host directory a bind can name is a root with the files under
it. A path's backing is the last bind that covers it (mount order matters),
else the private `/tmp` (a tmpfs) for the names in `/tmp`, else the host's root,
which the lane sees read-only. The declared binds are (the foreman turn's
profile; a worker's has no spool binds, see "The agents' sandboxes" below):

| Bind | Mode | Why |
|---|---|---|
| the main checkout with its `.git` and the other lanes | ro | read-only, made BEFORE the lane's rw bind (`d_main`) |
| the lane's checkout | rw | the one tree a lane writes |
| `~/.cache/bazel` | rw | the output bases, one per workspace path |
| `~/.cache/bazel-disk-cache` | rw | the disk cache, at its normal path (`.bazelrc:35`) |
| `/tmp/opencode/dcfs-bazel-slots` | rw | the host's gate slots (`bazel_gate.py:47`), declared after the private `/tmp` so that it is not hidden (F309) |
| `~/.cache/bazelisk` | ro | the download Bazel's launcher uses |
| the spool's `incoming/` | rw | the foreman turn submits a runner request (`d_in`) |
| the spool's `answers/` | ro | it reads the runner's answer (`d_ans`) |
| the credential files | ro | passed in deliberately |

A character device is not one of these binds. The sandbox's `/dev` is
bubblewrap's minimal one, and a device the caller lists (the launcher's
`--devices`) is bound read-write at its own path, strictly: a listed device
that is missing is refused (`lane_sandbox_argv_test.cc`,
`NoDeviceIsBoundUnlessItIsListed`). The model has one, `/dev/kvm` (`KvmDevice`,
outside `Paths`: no file operation touches it), listed by the caller in
`Launch` (`mnt.devs`, `Listed`). The caller is foreman's `lane_sandbox_flags`,
for every dispatched worker and review: a QEMU guest test needs KVM (the rule
"Bazel with `/dev/kvm`", `docs/rules/process/bazel-kvm.md`). The regression of
S4, which made the sandbox the default without listing it, is the bug
`no_worker_kvm`.

The PID namespace's teardown is not one step: the monitor's death signals init,
init's exit signals every other task, and init is not finished until none is
left (`kernel/exit.c` `forget_original_parent`, `kernel/pid_namespace.c`
`zap_pid_ns_processes`). So init goes `alive`, `exiting`, `dead`.

| State | Meaning |
|---|---|
| `mnt` | `decl`: the configuration; `made`: the mounts, in order; `devs`: the character devices the caller listed |
| `pst`, `sess` | per process: `none`, `alive`, `exiting` or `dead`; session `lane` or `own` |
| `io` | `written` (host files written), `tmpc` (files made in the private `/tmp`), `checkW` (a check's host writes), `slots` (gate slots the lane's gate holds), `guest` (the result of the guest run: `none`, `ok`, `ENOENT`) |
| `chk` | the recorded check: phase, scratch directory, `evidence`, result |
| `fm` | the foreman: state, `sent`, the durable `stop` request, `asked`, crashes |
| `ops`, `last` | the worker's operations so far; the step just taken (output only) |
| `jb` | per caller: `idle`, `asked` (dispatched, the answer pending), `ran`, `refused` |

| Action | Stands for |
|---|---|
| `Launch` | `foreman launch`, `BuildBwrapArgv`, `Exec` |
| `Access("exec" or "read", p)` | the payload's `execve`, `open`; `ENOENT` only for a name in `/tmp` the lane has not made |
| `Write(by, p)` | a write by the worker, a nested Bazel, or a check |
| `GateSlot` | a nested Bazel gate taking a slot of the host's capacity (`bazel_gate.py`) |
| `Guest` | a QEMU guest test opening `/dev/kvm`: `ok` if the caller listed it, else `ENOENT`; it writes no file |
| `Spawn(par, c, s)` | `fork`, and `setsid` for a daemon |
| `CheckBegin(sd)`, `CheckEnd(r)` | `MakeScratch` and the record |
| `WorkerExits`, `Crash(p)` | the payload's exit; a crash of the launcher or the worker |
| `InitExits`, `NsZap(p)`, `InitReaped`, `MonitorExits` | bubblewrap and the kernel |
| `FmAsk`, `FmKillBegin`, `FmKillSend`, `FmDone` | the stop request, the foreman's record, `StopAll`'s signal, its wait |
| `FmCrash`, `FmRestart` | the run owner dying and the next start |
| `Dispatch(c)`, `JobAnswer(c)` | the caller's job, and the sandbox's answer at the run's start (`lane_sandbox_flags`): a lane checkout runs, the main checkout is refused, exit 2 |

The note's section 8 has the code each stands for. `exec` and `read` change no
state of the model (nothing is pinned, so there is nothing to record); they stay
for the result they observe, which is the trace vocabulary (a name in `/tmp`
that is not the host's gives `ENOENT`).

### The agents' sandboxes

Added 2026-11-06 for S7 and S8. The ruling and its reason (every agent is
sandboxed but Main's interactive session) are homed in the deploy note's
section 8b, not repeated here. An agent is a kind (`worker`, `review`,
`foreman`, `subforeman`) on a harness (`claude`, `opencode`, `agy`), and
`MainSession`, the maintainer's interactive session, the one exemption. Each
kind has its start path (`LaunchPath`): foreman's `start_child` starts a
worker or a review, `foreman_session.py` a foreman's turn, the host-side
dispatch a sub-foreman's turn, and Main runs in a terminal.

These are facts of the launch profiles, not actions, so no state and no trace
event is new. A kind's profile (`ProfileMade`) is the modelled lane's mounts
(`mnt.made`, once launched; a worker's and a review's without the two spool
binds) followed by its session binds:

| Kind | Session binds | Why |
|---|---|---|
| `worker`, `review` | none | it reports through its run's output |
| `foreman`, `subforeman` | Main's socket alone (`d_main_sock`, rw); the inbox (`d_inbox`, rw) | its one route to Main; its route to another foreman |

The launcher hides `/run`, `/run/user/UID` with it, under a tmpfs (F663), as it
hides `/tmp` and the home directory, so that the user systemd's and D-Bus's
sockets (`u_bus`), Main's session socket (`s_main`) and another session's
(`s_fm`, in `cc-socks/`) are reachable only through a bind. A read-only bind
does not stop `connect()`: the kernel checks the socket inode's permission, not
the mount's read-only flag. `unix_find_bsd` calls
`path_permission(&path, MAY_WRITE)` (`net/unix/af_unix.c:1225`, Linux
v7.3-rc7), which is `inode_permission` with no check of the mount's flag
(`include/linux/fs.h:2722`), and `sb_permission` gives `EROFS` only for a
regular file, a directory or a link on a read-only superblock
(`fs/namei.c:604`). So a socket is reachable through a bind of either mode
(`Reachable`).

## Properties

Invariants: `WritesOnlyDeclared`, `NoCrossWrite`, `ScratchOutsideEvidence`,
`KillEndsAll`, `GateCapacityShared`, `WorkerGuestPossible`,
`KvmWidensNoWritablePath` (and `TypeOK`):

- `WritesOnlyDeclared`: the lane writes only its checkout, the declared rw binds
  (the Bazel cache, the disk cache, the gate slots) and its private tmpfs.
- `NoCrossWrite`: nothing in the main checkout or another lane's tree is
  written.
- `ScratchOutsideEvidence`: a check's scratch never lands in a tree its evidence
  depends on (the F207 coverage run).
- `KillEndsAll`: when the kill completes and the foreman records the lane done,
  nothing the lane started is alive, a daemon in a session of its own included.
- `GateCapacityShared`: the host's gate capacity holds across the host's gates
  and the lane's (F309).
- `WorkerGuestPossible`: a guest run the worker starts is not refused for want
  of `/dev/kvm`.
- `KvmWidensNoWritablePath`: a modelling assumption, not a check: the listed
  device is outside `Paths` and `Guest` writes nothing, so it cannot fail. Its
  content is outside the model (`Write` ignores `mnt.devs`): the model checks
  that a guest run writes nothing (`WritesOnlyDeclared` and `NoCrossWrite`, with
  `guest` among the worker's operations in `MC_lane_containment.cfg` and
  `MC_lane_containment_all_ops.cfg`), and the code shows the rest: the
  launcher's strict `--dev-bind` of a character device
  (`lane_sandbox.cc:ResolveDevice`, `BuildBwrapArgv`) and the guest test's
  `EROFS` for main under foreman's flags
  (`lane_sandbox_guest_test.cc:ForemansFlagsMakeMainReadOnlyAndTheLaneWritable`).

The agents' invariants ("The agents' sandboxes" above), each checked once the
lane is launched (`Launched`): before the launch there are no mounts to check,
and an invariant over the constants alone would be an error of TLC, not a
violation with a trace.

- `NoUserSystemdFromSandbox`: no sandboxed agent reaches the user systemd's or
  D-Bus's sockets (S8).
- `AllAgentsSandboxedExceptMain`: every kind on every harness is sandboxed, and
  `MainSession` is not. It holds by definition with `Bug = "none"` (every start
  path wraps the agent); foreman's argv tests, one per harness, are the checks
  that do the work, for workers and reviews only: a foreman's or a sub-foreman's
  turn is not wrapped yet, so those rows have no such test until S7.
- `WorkersHaveNoSessionSocket`: a worker or a review reaches no session socket
  and cannot write an inbox.
- `ForemanOneRouteToMain`: the session sockets a foreman or a sub-foreman
  reaches are Main's, and only Main's.
- `ForemanToForemanInboxOnly`: a foreman reaches no other foreman's socket, and
  can write the inbox.

Liveness, with fairness (`LiveSpec`): `RanOrKilled`, `KilledThenDead`,
`EveryRequestAnswered` (the runner's) and `EveryDispatchedJobRuns` (the
callers', "Callers" below). The note's section 4 states the first two.
`EveryDispatchedJobRuns` holds by definition: with `Bug = "none"` the lane a
caller passes is the constant `"lane"`, the sandbox's answer is `"ran"` and
`WF(JobAnswer)` gives the property, so a pass proves nothing about the
callers. `trace_lane_sweep_main_lane_test`, which rejects a dispatch whose lane
is the main checkout, is the check that does the work; the known bug
`sweep_lane_main` fails the property. A foreman's turn and a sub-foreman's are
jobs of the callers `foreman_session`, `foreman_dispatch` and `subforeman`, so
the property says every dispatched turn runs.

Fairness: before a stop was asked for, the worker exits or the stop comes; the
kernel's steps and the foreman's are taken. Nothing makes the worker exit after
the stop request, so only the kill ends a worker that hangs. Crashes and the
worker's file operations have no fairness. The runner's steps and its restart
are taken, and so is the sandbox's answer to each caller's job. A caller's
dispatch has no fairness: a caller that stops dispatching asks for nothing, and
`EveryDispatchedJobRuns` needs only the answer's.

## Configurations

`WorkerOps` is the set of operations the worker, or a crash, may take; a bug and
its control use the same constants but `Bug`. A run's counts are from the test
logs of 2026-10-31 (the two large ones of 2026-11-05, with `guest` added to
their `WorkerOps`: 37,137 and 99,201 distinct states before), with the committed
coverage reports (`coverage/`) for them. All are in the small band but
`all_ops` and the callers' liveness, which are medium: TLC's "Finished in" is
the BUILD comment's. The callers' liveness and the agents' two rows are of
2026-11-06.

| Test | Constants | Result | Distinct states |
|---|---|---|---|
| `lane_containment_test` | file operations (two), the gate, a guest run and exit, crash; one foreman crash | no error | 44,177 (288,620 generated; 21 s) |
| `lane_containment_all_ops_test` | every operation but `submit`, spawn and a guest run too, one file operation | no error | 107,881 (624,499 generated; 41 s) |
| `lane_containment_runner_test` | submit, write; one runner crash; every invariant | no error | 7,641 (23,983 generated) |
| `lane_containment_runner_liveness_test` | submit; `LiveSpec`, `EveryRequestAnswered` | no error | see the test log |
| `lane_containment_callers_liveness_test` | the callers' dispatch (seven callers); `LiveSpec`, `EveryDispatchedJobRuns`; holds by definition (see Liveness above); medium, timeout moderate | no error | 19,683 (155,278 generated; 98 s) |
| `lane_containment_agents_test` | no worker operation; the agents' five invariants | no error | 9 |
| `lane_containment_reach_launched_test` | `Bug = "none"` | `ReachLaneLaunched` violated | 2 |
| `lane_containment_liveness_test` | spawn, exit, crash; `LiveSpec` | no error | 1,241 (4,997 generated) |
| `lane_containment_<bug>_control_test` | the bug's constants, `Bug = "none"` | no error | 3 to 492 |
| `lane_containment_reach_*_test` | `Bug = "none"` | the expected `Reach*` violation | 3 to 96 |

The model used to have 161,657 and 203,361 distinct states in the same two
runs; the records of what the worker used (`Hermetic`) and of the nested Bazel's
cache writes (`CacheShared`) were most of them, and they are gone. The `Reach*`
witnesses say the good path happens (a lane file is written, a nested Bazel's
write reaches the disk cache, a check writes its scratch, a stopped lane with a
daemon is recorded done, the gate takes the last free slot, a write to the main
checkout is refused with `EROFS`), so that a control does not pass for want of a
reachable good path (`docs/rules/process/fail-no-answer.md`). Three of them
(`main_write_refused`, `answers_write_refused`, `main_git_write_refused`) read
`last`, so their configurations have no `VIEW`. `reach_guest` says a guest run
with `/dev/kvm` happens.

## Known bugs

Each is a value of `Bug`; its test expects TLC's exact line, and its control
runs the same constants with `Bug = "none"`.

| `Bug` | Test | Violation | Shortest counterexample |
|---|---|---|---|
| `undeclared_rw_bind` | `known_bug_lane_containment_undeclared_rw_bind_test` | `Invariant WritesOnlyDeclared is violated` | launch; write through the undeclared bind |
| `write_main_checkout` | `..._write_main_checkout_test` | `Invariant NoCrossWrite is violated` | launch; write the main checkout through the parent-directory bind |
| `scratch_in_source` | `..._scratch_in_source_test` | `Invariant ScratchOutsideEvidence is violated` | launch; check begins with scratch in `tools/diff_coverage/input`; write there (F207) |
| `daemon_survives_kill` | `..._daemon_survives_kill_test` | `Invariant KillEndsAll is violated` | launch; spawn a daemon in its own session; stop asked; kill; done with the daemon alive (the 2026-10-07 orphans) |
| `watch_launcher_only` | `..._watch_launcher_only_test` | `Invariant KillEndsAll is violated` | launch; the launcher crashes; done recorded while init and the payload run (`StopAll` waits on the launcher's pidfd only) |
| `kill_lost_on_crash` | `..._kill_lost_on_crash_test` | `Temporal properties were violated.` | launch; spawn; stop asked; the foreman consumes it; crashes; restarts and never kills |
| `private_gate_slots` | `..._private_gate_slots_test` | `Invariant GateCapacityShared is violated` | launch without the slots bind; the lane's gate grants two slots while the host holds one of two (F309) |
| `no_worker_kvm` | `..._no_worker_kvm_test` | `Invariant WorkerGuestPossible is violated` | the caller lists no device; launch; the guest run gets `ENOENT` (S4's default sandbox, before foreman listed `/dev/kvm`) |

### The runner, the only writer of main

Added 2026-10-31 for the deployment of the containment
([`docs/plan/notes/lane-containment-deploy-2026-10-31.md`](../docs/plan/notes/lane-containment-deploy-2026-10-31.md),
sections 5 and 6): the sandbox has the main checkout, its `.git` and the other
lanes read-only (`d_main`, bound before the lane's rw bind), and reaches main
only through a spool: it writes a request into `incoming/` (`d_in`, rw) and
reads the answer from `answers/` (`d_ans`, ro). One host-side runner takes the
request, validates it, runs main's `merge_lane --check`, fetches the branch
into the runner's own checkout and runs the gates again there, and only then
writes main, once (the checked commits fetched into main, then the
fast-forward), or the keep-ref fetch; it writes the answer; it can crash once,
and on restart it answers every request it had taken from main's own state (it
completes a fast-forward, or a keep-ref's ref, whose objects are already in
main; a request that wrote nothing in main is refused, a `check` one included,
and the requester asks again). The model has one request (`rv`: `st`, `kind`,
`valid`, `chk`, `v`, `ans`, `wrote`, `fetched`, `gate`, `objw`, `recov`, `nc`,
`rn`, `mainBy`) and the actions `Submit`, `RunnerTake`, `RunnerRefuse`,
`RunnerCheck`, `RunnerFetch`, `RunnerGate`, `RunnerPublish`, `RunnerMerge`,
`RunnerKeepFetch`, `RunnerKeepRef`, `RunnerAnswer`, `RunnerCrash` and
`RunnerRestart`.
`RefusedRequestLeavesMainUnchanged` is strict: a refused request leaves the
main repository byte for byte as it was (`wrote`, `objw`: no object, no
`FETCH_HEAD`, no ref, no working-tree file), and a merge refused after its
fetch into the runner's checkout is a state the model reaches
(`ReachRefusedAfterFetch`). `merge_lane` as it is today fetches into main
before its gates, which is the known bug `fetch_into_main_first`; the design
runs it with `DCFS_MAIN_REPO` at the runner's checkout and adds a publish step
(the note's section 5.4). The orchestrator makes no commits to main and has no
actor. `submit` is enabled only when `WorkerOps` has `"submit"`, so the
configurations above do not change.

Invariants: `MainWrittenOnlyByRunner`, `MergeOnlyAfterCheck`,
`RefusedRequestLeavesMainUnchanged`, `AnswersWrittenOnlyByRunner`; liveness
`EveryRequestAnswered`. Tests: `lane_containment_runner_test` (every safety
invariant) and `lane_containment_runner_liveness_test`.

| `Bug` | Violation | Shortest counterexample |
|---|---|---|
| `main_rw_in_sandbox` | `MainWrittenOnlyByRunner` | launch with main bound rw; the worker writes main's tree or `.git` |
| `merge_without_check` | `MergeOnlyAfterCheck` | submit a merge; take; merge without `--check` |
| `refused_request_writes_main` | `RefusedRequestLeavesMainUnchanged` | submit; the runner fetches before it validates; refuses |
| `restart_refuses_merged` | `RefusedRequestLeavesMainUnchanged` | merge lands; the runner crashes; the restart answers refused without looking at main |
| `answers_writable` | `AnswersWrittenOnlyByRunner` | launch with `answers/` rw; the worker writes a verdict |
| `fetch_into_main_first` | `RefusedRequestLeavesMainUnchanged` (`MergeOnlyAfterCheck` breaks too, at the fetch, since main's objects are written before the gates) | merge_lane as it is: the branch is fetched into main, then a gate refuses |
| `restart_forgets_taken` | `EveryRequestAnswered` (temporal) | take; crash; restart drops the request |

Witnesses (`Bug = "none"`): `ReachMergeGranted`, `ReachRefusedUnchanged`,
`ReachAnsweredAfterCrash`, `ReachGrantedAfterRestart`, `ReachKeepRefGranted`,
`ReachRefusedAfterFetch`, `ReachRestartCompletedMerge`,
`ReachRestartCompletedKeepRef`, `ReachMainGitWriteRefused` and
`ReachAnswersWriteRefused`. The trace events `submit`, `runner_take`
(`valid`), `runner_refuse`, `runner_check` (`res`), `runner_fetch`,
`runner_gate` (`res`), `runner_publish`, `runner_merge`, `runner_keep_fetch`,
`runner_keep_ref`, `runner_answer` (`v`), `runner_crash` and `runner_restart`
are replayed by `trace_lane_runner_*_test`; they are SYNTHETIC until the
runner emits them. The `launch` event's `declared` and `made` now include
`d_main` (ro) before the lane and `d_in` (rw), `d_ans` (ro) after it.

`watch_launcher_only` is a claim about the code as read, not a test of it: the
note's section 9.

The launcher's refusal to start a lane when the slots directory is missing
(S2-l) has no known bug of its own: a launch that fails is not modelled
(`Launch`), and what the refusal prevents is the lane that does start without
the bind, which is `private_gate_slots` (its control is the lane with the bind).

Removed with the trim (the history keeps them, and so does the unmerged branch
`step-N-b` for the last): `host_binary` (`Hermetic`), `no_disk_cache_bind`
(`CacheShared`), and the network and repository-cache bugs of step N-b.

### The agents' sandboxes (S7, S8)

The control of each is `lane_containment_agents_test` (`Bug = "none"`, no
worker operation, every invariant of "The agents' sandboxes"), and
`lane_containment_reach_launched_test` says the launch it is checked after
happens. Each counterexample is two states: `Init`, then the launched state,
which holds the violation.

| `Bug` | Test | Violation | Shortest counterexample |
|---|---|---|---|
| `run_user_bound` | `known_bug_lane_containment_run_user_bound_test` | `Invariant NoUserSystemdFromSandbox is violated` | launch with `/run/user/UID` bound read-only: `connect()` to the user bus works through it |
| `run_user_not_hidden` | `..._run_user_not_hidden_test` | `Invariant NoUserSystemdFromSandbox is violated` | launch with no tmpfs over `/run/user/UID`, the launcher before F663 or after a change that drops its `--tmpfs /run`: the host's root shows the user bus |
| `agy_unwrapped` | `..._agy_unwrapped_test` | `Invariant AllAgentsSandboxedExceptMain is violated` | launch; an agent on agy is started bare, not through the launcher |
| `worker_socket` | `..._worker_socket_test` | `Invariant WorkersHaveNoSessionSocket is violated` | launch; a worker's profile binds Main's socket |
| `foreman_cc_socks` | `..._foreman_cc_socks_test` | `Invariant ForemanOneRouteToMain is violated` | launch; a foreman's profile binds the whole `cc-socks/` directory, so it reaches another session's socket too |

## Callers

Added 2026-11-04 for the slice "model callers" (russ: "If we didn't see the
issue with the sweep ahead of time it means we don't have it in our formal
model"): until then no action of the model stood for the jobs that start
runs, so nothing could say that the sweep's job, whose lane was the main
checkout, was refused by the sandbox and never ran. The callers are
environment actors outside the modelled lane: each dispatches a job, and the
sandbox answers at the start of the run (`foreman.py`
`lane_sandbox_flags`, a refusal before `setup_git_branch` touches the lane,
deploy note item 16): a job whose lane is a lane checkout runs; one whose
lane is the main checkout is refused, exit 2, nothing started
(`tools/agents/foreman_test.py`
`test_a_run_on_the_main_checkout_is_refused_and_leaves_it_alone`).

**The rule: every new caller of the sandbox is added to the model as part of
the change that adds it**: its kind in `Callers`, the lane its job passes
in `CallerLane`, and a row in the table below, in the same commit. A caller
the model does not name is the gap that hid the sweep.

| Kind | Stands for | The job | Lane in the model |
|---|---|---|---|
| `sweep` | `tools/agents/sweeps.py` `run_foreman` (step 25.69), whether a cron line or a hand run starts it | the sweep's `foreman --single --read-only` job | a lane checkout (`lanes/lane-sweeps`, `warm_lane`); before main's fix the main checkout (`config.repo`), the bug below |
| `cron` | a cron line's own job (russ's crontab: the dated wake of F38, and until F957 Lamport's check at :41 every 2 h; the sweeps' lines are the `sweep` caller's job) | the script the line runs | the lane the scheduled job serves |
| `wake` | the run-end wake (`foreman.py`'s `wake-orchestrator.sh` call; `followups.wake_new` from the dashboard's refresh) | the wake delivery | the lane the woken session runs in |
| `foreman_session` | `foreman_session.py`, a coordinator's turn, `cwd` the lane it saved | the turn | that lane |
| `collector` | the dashboard's collectors (`dashboard.py refresh`, by the `dcfs-dashboard-refresh.timer` and by foreman at a run's end) | the collect | the lane the collect serves |
| `foreman_dispatch` | the host-side dispatch (S7; the deploy note, "Risks: findings", item 5: a `dispatch` spool request): a sandboxed foreman's turn asks it to start a run | the run the foreman asked for | the lane the run serves |
| `subforeman` | a foreman's send to a sub-foreman (`docs/rules/process/sub-foremen.md`), through the host-side dispatch (S7) | the sub-foreman's turn | the sub-foreman's lane |

A caller dispatches again once its job ran or was refused (a cron line fires
again; a sweep refused today is scheduled again tomorrow), so a refusal that
never clears is a behavior of the model, not one dispatch. The job that ran
is one step: the run's own containment is the rest of the model (`Launch`
and the worker's actions), not the job record.

Known bug:

| `Bug` | Test | Violation | Shortest counterexample |
|---|---|---|---|
| `sweep_lane_main` | `known_bug_lane_containment_sweep_lane_main_test` (control: `lane_containment_callers_liveness_test`) | `EveryDispatchedJobRuns` (temporal) | the sweep dispatches; the sandbox refuses (exit 2, nothing started); the cron line dispatches again; refused again |

The callers' lanes are the design's (a job runs in the lane it serves), not a
measured map of today's processes: the refresh and the cron-started scripts run
host-side, unwrapped, today; the sweep's job ran in the main checkout before
main's fix (the bug, the regression of S4). A change that adds or rewires a
caller updates its row here in the same commit; where the change moves a job
into the sandbox, the model then says which lane it passes and whether the job
still runs.

## What it does not cover

Listed in the note's section 10. Plainly:

- **The network.** A lane has the host's network; nothing here says it fetches
  or does not.
- **The image.** There is no pinned image and no notion of which host files a
  lane may execute or read: a lane may use any host executable. A result that
  depends on what the host has is not a P2 property.
- **Real traces: not done.** No code emits the `DCFS-LANE` events (see below).
- Whether the launcher shows the host's HOME read-only or hides it under a
  tmpfs: either leaves the host's files unchanged, which is what the model
  checks; the model answers `EROFS`.
- The order of the `/tmp` tmpfs and the slots bind in the launcher's argv: the
  model's tmpfs is the backing under every bind. A bind made before the tmpfs
  and hidden by it shows as a lane without the bind (`private_gate_slots`) and
  is checked by the argv test of the launcher (S2-l).
- Where the socket bind goes relative to the tmpfs over `/run/user/UID`
  (S8): a bind made before the tmpfs and hidden by it leaves a foreman
  without its route to Main, as with the slots under `/tmp` above. The model's
  tmpfs is not a mount in the sequence, so it cannot show this; the launcher's
  argv test must.
- The agents' sandboxes are facts of their profiles. The model does not show
  that the code starts each kind on each harness through the launcher
  (foreman's argv tests do), nor these, which S7 and S8 must answer:
  - A host-side relay in place of Main's socket. A bind of the socket file
    pins its inode, so a Main that restarts and makes a new socket leaves the
    bind on the old one; a relay, or a bind of a directory that holds only
    Main's socket, does not have that problem.
  - Abstract-namespace unix sockets: a tmpfs does not hide them, only a network
    namespace does.
  - File descriptors and environment (`XDG_RUNTIME_DIR`,
    `DBUS_SESSION_BUS_ADDRESS`) the sandbox inherits from its starter.
  - Where the inbox lives and whose inboxes a foreman's profile binds: the
    model has one inbox, writable by every coordinator.
- What KVM does inside the guest, the environment, the host-side parts of
  `lane_acceptance`, the extractor's concurrency, a second running lane
  (another lane's gates are the host's holder), permissions (`EACCES`), a failed
  launch, and the parent of a spawned process (only the spawn event names it).

## Trace validation

**Real-trace emission is not done.** No code emits these events: not
`lane_acceptance`, not the launcher, not the foreman. The trace spec is tested
on SYNTHETIC, hand-written traces only, and this model is not covered by real
traces until the next code step emits them. The rule it falls under is
[model everything](../docs/rules/process/formal-model-everything.md); until the
emission and the test that checks it land, a claim that the code follows this
model is a claim about the model, not about the code.

`LaneContainmentTrace.tla` and `LaneContainmentTrace.cfg` check a trace against
`lane_containment.tla`. Each line selects one action of the model's `Next`, by
its `ev` and the `last'` observation the model writes for it; the spec adds no
action. The constants come from the model (`WorkerOps` all of `AllOps`; the
counters bounded by the trace's length), `Bug = "none"`, and every invariant is
checked in every state. There is no `VIEW`.
`formal/trace_validate.sh` reads `DCFS-LANE <trace> <json>` lines, one trace per
`<trace>`, with no begin line, and accepts a trace only if TLC's depth is its
number of lines plus one: every record consumed.

```sh
bazel test $(bazel query 'filter("^//formal:trace_lane_", //formal:all)')
```

Every step of the model is a line, the kernel's teardown included: an `exit`
line is `WorkerExits`, `InitExits`, `NsZap`, `InitReaped` or `MonitorExits`,
by its process and reason. The one exception is a pidfd's report of a death the
`kill` caused: the model ends the signalled processes in `FmKillSend`, so the
report is no model step. `T_KillReport` takes an `exit` line with `why` `kill`
for a process the last `kill` signalled and not yet reported, and leaves the
model's state as it is. An emitter writes one such line for every process in
`targets`; one for another process, or a second for the same, is rejected.

| `ev` | Action | Fields |
|---|---|---|
| `launch` | `Launch` | `declared`, `made`: lists of `[root, mode]`; the model's must be the same. Optional `devices`: the paths listed to `--devices`; when present they must be the model's (`Listed`) |
| `exec`, `read` | `Access` | `p`, `res` (`ok`, `ENOENT`) |
| `write` | `Write` | `by` (`worker`, `bazel`, `check`), `p`, `res` (`ok`, `EROFS`) |
| `gate_slot` | `GateSlot` | `res` (`ok`, `busy`) |
| `guest` | `Guest` | `res` (`ok`, `ENOENT`) |
| `spawn` | `Spawn` | `par`, `c`, `sess` (`lane`, `own`) |
| `exit` | `WorkerExits`, `InitExits`, `NsZap`, `InitReaped`, `MonitorExits`; with `why` `kill`, no action (`T_KillReport`) | `p`, `why` (`self`, `trigger`, `zap`, `reaped`, `monitor`, `kill`) |
| `crash` | `Crash` | `p` (`L`, `W`) |
| `stop_requested`, `kill_begin`, `done` | `FmAsk`, `FmKillBegin`, `FmDone` | none |
| `kill` | `FmKillSend` | `targets`: the processes signalled |
| `fm_crash`, `fm_restart` | `FmCrash`, `FmRestart` | none |
| `check_begin`, `check_result` | `CheckBegin`, `CheckEnd` | `scratch` (`sd_tmp`, `sd_lane`, `sd_cov`); `res` (`pass`, `fail`) |
| `submit` | `Submit` | `kind` (`check`, `merge`, `keep_ref`) |
| `runner_take` | `RunnerTake` | `valid` (boolean) |
| `runner_refuse`, `runner_fetch`, `runner_publish`, `runner_merge`, `runner_keep_fetch`, `runner_keep_ref`, `runner_crash`, `runner_restart` | `RunnerRefuse`, `RunnerFetch`, `RunnerPublish`, `RunnerMerge`, `RunnerKeepFetch`, `RunnerKeepRef`, `RunnerCrash`, `RunnerRestart` | none |
| `runner_check`, `runner_gate` | `RunnerCheck`, `RunnerGate` | `res` (`pass`, `fail`) |
| `runner_answer` | `RunnerAnswer` | `v` (`granted`, `refused`) |
| `dispatch` | `Dispatch` | `caller`, `lane` (the lane the caller passed) |
| `job_answer` | `JobAnswer` | `caller`, `res` (`ran`, `refused`) |

`EACCES` is not an outcome of the model (the note's section 7): a `write` with
it is rejected, and so is `ENOENT` (every host name exists, and a name in the
private `/tmp` is created by a write). The note's section 11 says how each check
of `lane_acceptance.cc` would emit these events.

`formal/trace_tests/testdata/lane_*.log` are SYNTHETIC, hand-written traces;
they sit in a `testdata/` directory so that the commit that adds them holds only
test files.

| Test | Shows |
|---|---|
| `trace_lane_clean_test` | valid: a host program, a cgroup read, a lane write, `EROFS` for a cgroup and a main-checkout write, the bazelisk bind, a `/tmp` name that is not the host's, the exit |
| `trace_lane_nested_bazel_test` | valid: a nested Bazel with the disk cache bound and its gate taking a slot; a check with its scratch in `/tmp` |
| `trace_lane_gate_slots_test` | valid: the host holds one of two slots, the lane's gate takes the other, the next request is `busy` |
| `trace_lane_guest_test` | valid: the caller lists `/dev/kvm`, the guest run is `ok`, then a lane write |
| `trace_lane_guest_no_kvm_test` | rejected at the `guest` that gets `ENOENT`: the design lists the device (the regression's trace) |
| `trace_lane_kill_daemon_test` | valid: a kill that ends a daemon in a session of its own, with the launcher's death reported after the `kill` line |
| `trace_lane_fm_crash_test` | valid: the foreman crashes after the kill's record, restarts and kills |
| `trace_lane_gate_double_ok_test` | rejected at the second `gate_slot` reported `ok` while the host holds one of two (the grants carry a `pid` the model ignores; the test names the second's) |
| `trace_lane_main_write_ok_test` | rejected at a `write` of the main checkout reported `ok`: main is a read-only bind (`d_main`) |
| `trace_lane_scratch_in_source_test` | rejected at the `check_begin` with its scratch in the evidence |
| `trace_lane_daemon_survives_test` | rejected at a `kill` that signals the lane's process group (`L`, `W`), not the monitor alone |
| `trace_lane_kill_report_missing_test` | rejected at the first line after a `kill` that is not a death report of a process the `kill` signalled (here the init's `exit`), as long as one is unreported |
| `trace_lane_kill_unsignalled_test` | rejected at the `exit` with `why` `kill` of a process the `kill` did not signal (the launcher's own report before it is accepted) |
| `trace_lane_write_main_checkout_test` | rejected at the `launch` whose lane bind is a parent directory |
| `trace_lane_undeclared_rw_bind_test` | rejected at the `launch` with a read-write bind that no declaration names |
| `trace_lane_watch_launcher_only_test` | rejected at the `done` recorded while init is alive |
| `trace_lane_unknown_event_test` | rejected at an unknown event |
| `trace_lane_malformed_test` | rejected at a `write` without its path |
| `trace_lane_runner_merge_test`, `..._refused_test`, `..._crash_test`, `..._gate_refused_test`, `..._publish_crash_test`, `..._keep_ref_test` | valid: a merge through the spool; a refused keep-ref; a crash after the merge's fast-forward; a merge refused by a gate in the runner's checkout with main untouched; a crash between the publish and the fast-forward, completed by the restart; a keep-ref with a crash between its fetch and its ref |
| `trace_lane_runner_merge_unchecked_test` | rejected at the `runner_publish` of a merge whose check never ran |
| `trace_lane_<bug>_flagged_test` (eight: `scratch_in_source`, `daemon_survives_kill`, `write_main_checkout`, `undeclared_rw_bind`, `watch_launcher_only`, `private_gate_slots`, `merge_without_check`, `fetch_into_main_first`) | the bug's own trace against the model of that bug (`trace_tests/testdata/lane_<bug>.cfg`, `--lane-cfg`): every line is explained and TLC names the invariant it breaks (`expect_validator_failure`). The rejections above are then for the bug, not for a mistake in the trace. `private_gate_slots` has no rejection test of its own: the correct model's rejection of its launch could not fail before the model changed, so only the flagged test runs its log |
| `trace_lane_callers_test` | valid: four jobs (`foreman_session`, `sweep`, `foreman_dispatch`, `subforeman`) dispatched in a lane and answered `ran` |
| `trace_lane_sweep_main_lane_test` | rejected at the `dispatch` whose `lane` is the main checkout: the design's caller table gives every caller a lane checkout (the model of the bug `sweep_lane_main` is what explains that trace) |

What a real emitter must keep, beyond the note's table:

- `launch` reports the mounts the sandbox really has (read from the
  sandbox's mount table or the argv), not a copy of the configuration, or
  `Made = Declared` is true by construction.
- A line for every step, the kernel's included: a process's death is a
  pidfd's report, with its reason (`why`) taken from the order of the
  deaths, not guessed.
- The wait of `done` is the foreman's: the line is written when it records
  the lane done, after the waits that decide it.
- A `write` line is the syscall's result; a write that fails with
  `EACCES` is not in the vocabulary and is rejected, not mapped to `EROFS`.
- A `gate_slot` line is the gate's answer to a request in the lane, with the
  host's holders as the gate counted them.

A `launch` line without a `devices` field is accepted, as if it listed the
device (`T_Launch`), so that older logs stay valid; once the traces are real
(recorded from the launcher), the field is required, since only a `guest` line
catches the regression otherwise.

What is not checked: that any code emits these events, the contents of files,
the ids and permissions (`identity`), and what KVM does inside the guest: the
model has the device's presence in the sandbox, not the guest's use of it.
