# The lane-containment model

Step P2-L. The model is `lane_containment.tla`; the design, the intent with
russ's words and costs, the requirements and the production path are in
[`docs/plan/notes/lane-containment-model-2026-10-30.md`](../docs/plan/notes/lane-containment-model-2026-10-30.md).
Problem P2: a worker can change only its own lane, and the lane's image and
code are held to dcfs's bar. This model is the first draft of that design
(`docs/rules/process/design-from-intent.md`): it was written, with its known
bugs, before any code changes.

Contents:

1. [What it models](#what-it-models)
2. [Properties](#properties)
3. [Configurations](#configurations)
4. [Known bugs](#known-bugs)
5. [What it does not cover](#what-it-does-not-cover)
6. [Trace validation](#trace-validation)

## What it models

One lane. A launcher builds a mount list from its configuration (`Declared`)
and starts bubblewrap: a monitor (`L`), an init (`I`, PID 1 of a new PID
namespace) and the payload, the worker (`W`). The worker executes and reads
files, writes files, spawns children and daemons (`S1`, `S2`), runs a nested
Bazel and a recorded check. The foreman launches, takes a stop request, signals
the launcher and records the lane done. The launcher, the worker and the foreman
can die at any step.

Paths are atoms. A host directory a bind can name is a root with the files under
it. A path's backing is the last bind that covers it (mount order matters), else
the image, else the tmpfs areas (HOME, `/tmp`), else nothing (`ENOENT`).

The PID namespace's teardown is not one step: the monitor's death signals init,
init's exit signals every other task, and init is not finished until none is
left (`kernel/exit.c` `forget_original_parent`, `kernel/pid_namespace.c`
`zap_pid_ns_processes`). So init goes `alive`, `exiting`, `dead`.

| State | Meaning |
|---|---|
| `mnt` | `decl`: the configuration; `made`: the mounts, in order |
| `pst`, `sess` | per process: `none`, `alive`, `exiting` or `dead`; session `lane` or `own` |
| `io` | `used` (executed or read from outside the lane's tmpfs), `written` (host files), `tmpc` (files made in the tmpfs), `cacheW` (a nested Bazel's cache writes: path, backing, result), `checkW` (a check's host writes) |
| `chk` | the recorded check: phase, scratch directory, `evidence`, result |
| `fm` | the foreman: state, `sent`, the durable `stop` request, `asked`, crashes |
| `ops`, `last` | the worker's operations so far; the step just taken (output only) |

| Action | Stands for |
|---|---|
| `Launch` | `foreman launch`, `BuildBwrapArgv`, `Exec` |
| `Access("exec" or "read", p)` | the payload's `execve`, `open` |
| `Write(by, p)` | a write by the worker, a nested Bazel, or a check |
| `Spawn(par, c, s)` | `fork`, and `setsid` for a daemon |
| `CheckBegin(sd)`, `CheckEnd(r)` | `MakeScratch` and the record |
| `WorkerExits`, `Crash(p)` | the payload's exit; a crash of the launcher or the worker |
| `InitExits`, `NsZap(p)`, `InitReaped`, `MonitorExits` | bubblewrap and the kernel |
| `FmAsk`, `FmKillBegin`, `FmKillSend`, `FmDone` | the stop request, the foreman's record, `StopAll`'s signal, its wait |
| `FmCrash`, `FmRestart` | the run owner dying and the next start |

The note's section 8 has the code each stands for.

## Properties

Invariants: `Hermetic`, `WritesOnlyDeclared`, `NoCrossWrite`,
`ScratchOutsideEvidence`, `CacheShared`, `KillEndsAll` (and `TypeOK`).
Liveness, with fairness (`LiveSpec`): `RanOrKilled`, `KilledThenDead`. The
note's section 4 states each.

Fairness: before a stop was asked for, the worker exits or the stop comes; the
kernel's steps and the foreman's are taken. Nothing makes the worker exit after
the stop request, so only the kill ends a worker that hangs. Crashes and the
worker's file operations have no fairness.

## Configurations

`WorkerOps` is the set of operations the worker, or a crash, may take; a bug and
its control use the same constants but `Bug`. A run's counts are from the test
logs of 2026-10-30, with the committed coverage reports (`coverage/`) for the
two large ones.

| Test | Constants | Result | Distinct states |
|---|---|---|---|
| `lane_containment_test` | file operations (two) and exit, crash; one foreman crash | no error | 161,657 (766,973 generated; depth 15) |
| `lane_containment_all_ops_test` | every operation, spawn too, one file operation | no error | 203,361 (1,004,582 generated; depth 18) |
| `lane_containment_liveness_test` | spawn, exit, crash; `LiveSpec` | no error | 1,241 (4,997 generated) |
| `lane_containment_<bug>_control_test` | the bug's constants, `Bug = "none"` | no error | 211 to 2,381 |
| `lane_containment_reach_*_test` | `Bug = "none"` | the expected `Reach*` violation | a few states |

The two large runs together replace one run of every operation with two file
operations, which was 2,277,881 distinct states and 7 min 12 s: the product of
file operations and process states, too large for a test. The `Reach*`
witnesses say the good path happens (the image's bash is executed, a lane file
is written, a nested Bazel's cache write reaches the shared cache, a check
writes its scratch, a stopped lane with a daemon is recorded done), so that a
control does not pass for want of a reachable good path
(`docs/rules/process/fail-no-answer.md`).

## Known bugs

Each is a value of `Bug`; its test expects TLC's exact line, and its control
runs the same constants with `Bug = "none"`.

| `Bug` | Test | Violation | Shortest counterexample |
|---|---|---|---|
| `host_binary` | `known_bug_lane_containment_host_binary_test` | `Hermetic` | launch; exec of the bazelisk download (F289-N run 3) |
| `undeclared_rw_bind` | `..._undeclared_rw_bind_test` | `WritesOnlyDeclared` | launch; write through the undeclared bind |
| `write_main_checkout` | `..._write_main_checkout_test` | `NoCrossWrite` | launch; write the main checkout through the parent-directory bind |
| `scratch_in_source` | `..._scratch_in_source_test` | `ScratchOutsideEvidence` | launch; check begins with scratch in `tools/diff_coverage/input`; write there (F207) |
| `no_disk_cache_bind` | `..._no_disk_cache_bind_test` | `CacheShared` | launch; Bazel's disk cache write lands in the tmpfs (the launcher's `Config` today) |
| `daemon_survives_kill` | `..._daemon_survives_kill_test` | `KillEndsAll` | launch; spawn a daemon in its own session; stop asked; kill; done with the daemon alive (the 2026-10-07 orphans) |
| `watch_launcher_only` | `..._watch_launcher_only_test` | `KillEndsAll` | launch; the launcher crashes; done recorded while init and the payload run (`StopAll` waits on the launcher's pidfd only) |
| `kill_lost_on_crash` | `..._kill_lost_on_crash_test` | `Temporal properties were violated.` | launch; spawn; stop asked; the foreman consumes it; crashes; restarts and never kills |

`no_disk_cache_bind` and `watch_launcher_only` are claims about the code as
read, not tests of it: the note's section 9.

## What it does not cover

Listed in the note's section 10: real traces, `/dev/kvm`, credentials and the
environment, the host-side parts of `lane_acceptance`, the legacy no-rootfs
mode, the extractor's concurrency, a second running lane, permissions
(`EACCES`), a failed launch, and the parent of a spawned process (only the
spawn event names it).

## Trace validation

Not yet written (this file is extended when it is).
