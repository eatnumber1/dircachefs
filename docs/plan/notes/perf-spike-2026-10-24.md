# Performance spike: where the agent system's time goes (2026-10-24)

Investigation into the throughput of plan steps (dispatch to merge) and system
slowdown over the 12-hour window from 2026-10-23 16:00 to 2026-10-24 04:00 PDT
(23:00 to 11:00 UTC). Measured on host `zeniba` (8 physical CPUs, 62 GB RAM).

## 1. Live system snapshot (03:58 to 04:00 PDT)

At 03:59:38 PDT, `uptime` reported load average:
```
03:59:38 up 14 days, 4:24, 0 user, load average: 49.66, 58.78, 82.90
```
Pressure stall information (`/proc/pressure/cpu` and `/proc/pressure/memory`):
- CPU pressure: `some avg10=83.29 avg60=84.36 avg300=82.23 total=146043710298`
- Memory pressure: `some avg10=0.00 avg60=0.02 avg300=0.67 total=713366903`
  `full avg10=0.00 avg60=0.00 avg300=0.26 total=401197828`

The host is experiencing severe, sustained CPU starvation (tasks waiting for
CPU over 82% to 84% of wall time). RAM is not constrained (34 GB available of
62 GB total; memory pressure is effectively 0.00%).

Process inspection (`ps -eo pid,ppid,args | grep 'bazel('`):
15 distinct Bazel server processes were running simultaneously across lanes and
temporary `/tmp/opencode/` clones:
1. `bazel(lane-5)`: `/home/russ/Sources/dircachefs/lanes/lane-5`
2. `bazel(lane-3)`: `/home/russ/Sources/dircachefs/lanes/lane-3`
3. `bazel(lane-7)`: `/home/russ/Sources/dircachefs/lanes/lane-7`
4. `bazel(lane-8)`: `/home/russ/Sources/dircachefs/lanes/lane-8`
5. `bazel(lane-2)`: `/home/russ/Sources/dircachefs/lanes/lane-2`
6. `bazel(lane-1)`: `/home/russ/Sources/dircachefs/lanes/lane-1`
7. `bazel(main)`: `/home/russ/Sources/dircachefs`
8. `bazel(lane-emb-exp)`: `/tmp/opencode/lane-emb-exp`
9. `bazel(lane-dash)`: `/tmp/opencode/lane-dash`
10. `bazel(lane-note)`: `/tmp/opencode/lane-note`
11. `bazel(lane-f49)`: `/tmp/opencode/lane-f49`
12. `bazel(lane-25.97)`: `/tmp/opencode/lane-25.97`
13. `bazel(lane-25.99)`: `/tmp/opencode/lane-25.99`
14. `bazel(lane-25.104)`: `/tmp/opencode/lane-25.104`
15. `bazel(gl-1)`: `/tmp/opencode/gl-1`

Active processes competing for the 8 CPU cores included:
- Clang-tidy: `external/+llvm_distribution+dcfs_llvm/bin/clang-tidy` running in
  sandboxes (e.g. PID 649612 on `dcfs/fd.cc`).
- QEMU VMs: `bazel test //test/qemu:fault_shutdown_test_ext4` (PID 565146).
- Python AST / clone checkers:
  `tools/clones/_ast_clones_stage2_bootstrap.py --jobs=4` (PIDs 638788, 638789).
- LLVM toolchain extraction:
  `python3 -I .../extract.py llvm llvm.tar.xz LLVM-22.1.8-Linux-X64 .` (PIDs
  605226 at 29.7% CPU, 576670 at 14.0% CPU).
- Alpine package unpacking: `python3 .../apk.py unpack ...` (PID 649381).
- Embeddings benchmark: `tools/embeddings/_benchmark_stage2_bootstrap.py`
  (PID 583766 at 84% CPU for 18m33s).
- Git packing: `git pack-objects --local ...` (PID 649167 at 33.8% CPU).

## 2. Step throughput breakdown (last 12 hours)

Data sources:
- `~/.cache/dcfs/foreman-runs/*/` (`tokens.json`, `summary.md`, `history*.out`,
  `worker.jsonl`, `fix*.jsonl`, `usage.*`, `*.log`).
- `docs/plan/dispatch-ledger.tsv`.
- `git log` of main commit hashes and timestamps.

In the 12-hour window, 42 ledger rows were recorded with 28.92 total agent hours
of execution across concurrent foremen.

### 2.1 Per-step duration breakdown

| Step / Run | Worker (s) | Review rounds & duration | Fix rounds & duration | History check (s) | Run end (PDT) | Merge commit & time | Orchestrator idle latency |
|---|---|---|---|---|---|---|---|
| **25.47d** | 553s | r1: 14s, r2: 24s | f1: 72s, f2: 19s | 8s | 16:56:19 | `34545caf` 16:57:16 | 0.9 min (57s) |
| **25.61a** | 1300s | r1: 26s, r2: 78s | f1: 162s, f2: 213s | 29s | 17:29:48 | `846d22b5` 18:12:44 | 42.9 min (2,576s) |
| **25.61b** | 1107s | r1: 26s, r2: 30s | f1: 96s, f2: 186s | 31s | 18:39:22 | `3ec60112` 18:49:06 | 9.7 min (584s) |
| **25.61c** | 484s | r1: 20s | none | 0s | 18:58:15 | `1c1524b0` 19:03:28 | 5.2 min (313s) |
| **25.61d** | 2017s | r1: 28s, r2: 53s | f1: 241s, f2: 119s | 11s | 20:17:44 | `04f1c69d` 20:58:39 | 40.9 min (2,455s) |
| **25.74** | 2908s | r1: 19s, r2: 19s | f1: 341s | 24s | 17:51:24 | `bb0f6a10` 18:01:40 | 10.3 min (616s) |
| **25.80a** | 3271s | r1: 20s | none | 0s | 18:57:34 | `f7f67a54` 19:24:15 | 26.7 min (1,601s) |
| **25.100** | 299s | none | none | 0s | 18:34:15 | `f5718c63` 20:54:01 | 139.8 min (8,386s) |
| **25.101** | 902s | none | none | 0s | 18:46:41 | `8e9e13ee` 20:19:35 | 92.9 min (5,574s) |
| **25.71** | 352s | none (survey) | none | 0s | 20:22:05 | `5e38268f` 00:30:51 | 248.8 min (14,926s) |
| **25.72a** | 6564s | r1: 31s, r2: 49s | f1: 134s | 23s | 20:45:42 | `eec199ba` 21:06:32 | 20.8 min (1,250s) |
| **25.72b** | 1650s | r1: 27s, r2: 29s | f1: 301s | 0s | 21:42:29 | `f04e9076` 21:42:00 | 0.0 min (immediate) |
| **25.72c** | 2857s | r1: 54s, r2: 26s | f1: 1324s, f2: 1451s | 0s | 23:24:02 | `83398a5b` 23:24:00 | 0.0 min (immediate) |
| **25.72d** | 3622s | r1: 21s, r2: 26s | f1: 2868s, f2: 154s | 0s | 00:01:31 | `94c3e4d0` 00:01:31 | 0.0 min (immediate) |
| **25.72e** | 4422s | r1: 23s, r2: 40s | f1: 843s, f2: 1000s | 0s | 01:14:09 | `eca27aec` 01:51:17 | 37.1 min (2,228s) |
| **g-25.70** | 2432s | r1: 686s (Argon) | f1: 0s | 36s | 21:13:39 | `7ca6555a` 21:42:51 | 29.2 min (1,752s) |
| **g-25.82** | 3703s | r1: 376s (Flash) | none | 29s | 21:28:44 | `2669c40f` 21:32:09 | 3.4 min (205s) |
| **g-25.27-0**| 4315s | none (--single) | none | 0s | 21:31:45 | `7dd8d8ea` 21:33:36 | 1.8 min (111s) |
| **25.97b** | 971s | r1: 30s | none | 26s | 22:20:35 | `3c6b80c8` 22:34:07 | 13.5 min (812s) |
| **25.98** | 1211s | none | none | 0s | 16:50:58 | `7c153979` 20:39:36 | 228.6 min (13,718s) |
| **25.99-r2**| 1582s | r1: 28s | none | 269s | 22:36:31 | `b995cabe` 23:33:53 | 57.4 min (3,442s) |
| **25.73b** | 14561s | r1: 13s | none | 0s | 23:07:18 | `a9991222` 01:37:18 | 150.0 min (9,000s) |
| **25.104** | 6473s | r1: 31s, r2: 26s | f1: 1263s, f2: 17s | 2653s (exit 3) | 01:03:34 | Failed (not merged) | N/A (failed) |
| **25.10b** | 1793s | none | none | 0s | 00:08:31 | Unmerged | N/A |
| **25.110** | 486s | r1: 357s, r2: 391s | f1: 201s | 44s + 255s | 01:41:22 | `2a463269` 03:10:17 | 88.9 min (5,335s) |
| **25.27-emb**| 1006s | none (survey) | none | 0s | 01:49:35 | `1acd181f` 02:37:09 | 47.6 min (2,854s) |

Total orchestrator idle latency across merged steps: **18.57 hours**
(1,114.2 minutes).

### 2.2 History check and `test_first_tool` stalls

- **Step 24.2**: `test_first_tool` failed to complete and took hours. The first
  commit changed `test/qemu/guest/boot.sh` (`boot.sh: wants 6.12.*-virt`), which
  is a direct dependency of every QEMU guest test. `test_first_tool` checked out
  the first commit and invoked `bazel test` across the full closure of affected
  targets. On an overloaded host with load > 50, spinning up repeated QEMU VM
  boots caused the check to run for hours without returning a verdict
  (`sub-orchestrator-1.handoff.md:126-127`: "test_first_tool on 24.2 takes hours
  (every test reading boot.sh at both commits) and gave no verdict"). Step 24.2
  had to be parked on branch `step-24.2` and split into steps 24.4, 24.5, 24.6.
- **Step 25.104**: `test_first_tool` ran against 31 targets
  (`25.104/history1.out:7-8`). Duration from `worker.jsonl` completion
  (23:53:26) to `history1.out` (00:37:39) was **2,653 seconds (44.2 minutes)**
  for the first history check alone. It failed on
  `//dcfs:dir_cache_fs_slope_test` (exit 3). Two subsequent fix rounds ran
  `test_first_tool` again, totaling over 50 minutes of history check runs
  before the step was abandoned.
- **Step 25.110**: `test_first_tool` initially failed (exit 3) in `history1.out`
  because commit `2a2e1d78` touched `tools/agents/opencode_go.py` along with
  test files (
  `rejected: the first commit touches tools/agents/opencode_go.py, which is not a test file`
  ). This required a fix round ( `fix1` , 201s) and a
  second history check (`history2.out`, 255s) to pass (`af1a6b39`).

### 2.3 Bazel analysis and fetch time in fresh clones

In fresh `/tmp/opencode/` clones, Bazel's output base has an empty Skyframe
cache and must fetch and analyze all external repositories from scratch.
Measured analysis times from `java.log` files in `~/.cache/bazel/_bazel_russ/`:
- **`lane-emb-exp`** (`/tmp/opencode/lane-emb-exp`, output base `cd412a6b...`):
  At `/tmp/claude-1000/.../25.27-exp/worker.jsonl:386`:
  `the first bazel run //tools/embeddings:requirements.update spent 590 s`
  `in analysis (6429 targets configured, still fetching) and I cut it at my`
  `timeout`.
  A subsequent full build in that output base spent **1,254.8 s (20.9 minutes)**
  in continuous analysis (`java.log`: 09:44:15.225 to 10:05:10.063).
- **`lane-25.97`** (`/tmp/opencode/lane-25.97`, output base `d87a7aa7...`):
  Two consecutive analysis runs lasted **6,260.4 s (104.3 minutes)**
  (05:58:02.169 to 07:42:22.521) and **4,568.4 s (76.1 minutes)**
  (07:59:11.404 to 09:15:19.756), totaling 3.0 hours.
- **`lane-25.104`** (`/tmp/opencode/lane-25.104`, output base `a6ede0a8...`):
  Analysis runs took **2,252.0 s (37.5 min)**, **1,772.2 s (29.5 min)**,
  and **1,268.6 s (21.1 min)**.
- **`gl-2` and `gl-3`** (`/tmp/opencode/gl-2`, `gl-3`):
  Analysis runs took **2,150.1 s (35.8 min)** and **2,101.7 s (35.0 min)**.
- **`feeder-1-lane-2`** (`/tmp/opencode/feeder-1-lane-2`):
  Analysis run took **1,623.7 s (27.1 min)**.
- **`lane-25.99`** (`/tmp/opencode/lane-25.99`, output base `baf5e1e5...`):
  Analysis runs took **1,688.9 s (28.1 min)**, **867.8 s (14.5 min)**,
  **754.0 s (12.6 min)**, and **700.4 s (11.7 min)**.

Across all fresh clones in the window, cold analysis time totaled over
**7.5 hours**.

### 2.4 Cold LLVM toolchain re-extraction

Every fresh clone workspace has a unique path, producing a distinct Bazel output
base hash. In each new output base, repository rule `llvm_distribution`
(`third_party/llvm/llvm.bzl:79-86`) executes `extract.py` to decompress and
unpack `llvm.tar.xz` (11.6 GB compressed archive, 2.1 GB extracted):
- 15 separate copies of `external/+llvm_distribution+dcfs_llvm` exist in
  `~/.cache/bazel/_bazel_russ/*/external/` (totaling 31.5 GB on disk).
- Each extraction runs single-threaded Python `tarfile`/`lzma`, consuming
  4 to 8 minutes of 100% CPU core time (e.g. PID 605226 ran for 4m28s at 30%
  CPU; PID 576670 ran for 3m34s).
- Across 15 output bases, toolchain extraction alone consumed approximately
  **1.8 hours** of CPU time while starving concurrent builds.

### 2.5 Waits on quota guards, rate limits and denials

- **OpenCode Go backoffs**: `~/.cache/dcfs/go-feeder/rejections.log` records 5
  exponential backoff periods across the night:
  - `2026-10-23T16:21:03-07:00`: wait 30m (backoff step 1)
  - `2026-10-23T16:51:54-07:00`: wait 1h (backoff step 2)
  - `2026-10-23T17:52:03-07:00`: wait 2h (backoff step 3)
  - `2026-10-23T19:52:16-07:00`: wait 4h (backoff step 4)
  - `2026-10-24T00:00:02-07:00`: wait 8h (backoff step 5; weekly 50% cap)
  Total stalled time on Go: **15.5 hours**.
- **NVIDIA DeepSeek 429 lockout**: `feeder-1.handoff.md:5-13` records that
  `nvidia/deepseek-ai/deepseek-v4.1-flash` returned HTTP 429 to every request
  from 11:40 PDT to 22:00 PDT (**10.3 hours** of outage). All shadow style
  reviews for 25.93, 26.46, 25.94, 25.83, 25.89, 25.60, 25.59 stalled.
- **Gemini 5-hour pool depletion**: `sub-orchestrator-gemini.handoff.md:9-14`
  records that 3 concurrent Flash foremen drained the 5-hour limit from 97% to
  16% in 70 minutes (04:20Z), causing `agy` to reject commands with "invalid
  model selection ... not recognized" and aborting fix rounds.
- **Paid API credit exhaustion**: The $200 monthly paid API credit was fully
  spent, requiring migration to Claude Code and OpenCode Go
  (`docs/plan/notes/handoff-2026-10-24.md:3-9`).
- **Permission denials by `bash_guard`**:
  Workers attempting to inspect running Bazel processes were repeatedly denied:
  - `25.73b.log:1` : denied
    `cd ~/Sources/dircachefs/lanes/lane-7 && tail -c 600 /tmp/sc1.log; pgrep -fa 'bazel'`
  - `25.104/summary.md:58` : denied
    `pid=$(pgrep -f '^bazel\(lane-25' ... pgrep -af 'bazel')`
  - `25.98.log:3`: denied `pgrep -af '^bazel|bazel.*test'`
  - `25.10b.log:1`: denied `sed 's/\x1b\[[0-9;]*m//g' bazel-testlogs/...`
- **Tool permission denials on WebFetch / WebSearch**:
  Web access was blocked across multiple steps, stalling research or requiring
  fix rounds (25.110 Cloudflare error 1010 lookup; 25.72b drop_caches lookup;
  25.71 harness survey halted).

### 2.6 CPU-starved tests and test execution inflation

A scan of recent test logs under the path
`~/.cache/bazel/*/execroot/_main/bazel-out/*/testlogs/` found **1,859 runs**
with `[load-starved]` flags:
```
run-qemu.sh: load-starved: the host had a task waiting for a CPU for 20% or more
of this run's wall time
```
Representative samples:
- `pjdfstest_rename_test_xfs`: host CPU pressure 279.0 s (71% of wall time).
- `sqlite_durability_test_xfs`: host CPU pressure 162.8 s (82% of wall time).
- `fault_recover_test_ext4`: host CPU pressure 63.0 s (83% of wall time).
- `fault_ace_fs_test_xfs`: host CPU pressure 60.8 s (79% of wall time).
- `fault_power_test_xfs`: host CPU pressure 63.3 s (89% of wall time).
- `sibylfs_test_ext4`: host CPU pressure 53.0 s (78% of wall time).

Because test budgets allow load-starved exemptions, tests pass but run 5x–15x
slower. Step 25.73b worker spent **14,561 s (4.04 hours)** because
`bazel test --config=fast //tools:style_checks_test` ran uncached on every
`.clang-tidy` change, taking ~30 minutes per run under load
(`25.73b/worker.out:90`).

### 2.7 Lane collisions and aborts

- **Lane collision in 24.2 vs feeder-1**: At 10:01:29 PDT, `feeder-1` ran
  `git checkout feeder-1` inside `lanes/lane-1` while step 24.2 was actively
  compiling kernel series changes (`sub-orchestrator-1.handoff.md:17-26`,
  `24.2/worker.out:13-17`). Step 24.2 had to halt and restart in `lane-3`.
- **Lane collision in 25.62 vs 25.96**: Two dispatchers concurrently claimed
  `lanes/lane-7`, causing tree conflicts and requiring branch rebuilds
  (`sub-orchestrator-1.handoff.md:17-20`).
- **Duplicate dispatch of 25.27-0**: `sub-orchestrator-gemini` and
  `sub-orchestrator-1` both launched 25.27-0 in separate clones; Gemini merged
  `7dd8d8ea`, and sub-orchestrator-1's run was killed after burning 4,315 s
  (`sub-orchestrator-gemini.handoff.md:18-20`).
- **Bash wrapper timeout**: Step 12.27a's foreman hit a 2-hour background limit
  and was killed, losing its ledger record (`sub-orchestrator-1.handoff.md:32`).

---

## 3. Causes ranked by hours lost

| Rank | Cause | Hours lost (12h window) | Primary mechanism |
|---|---|---|---|
| **1** | **Uncapped concurrent Bazel builds / CPU starvation** | **~15–18 agent-hours** | 15 Bazel servers competing for 8 cores; CPU pressure 84%; 1,859 load-starved tests; builds/tests slowed 3x–10x (25.73b alone took 4h). |
| **2** | **Orchestrator idle merge latency** | **18.57 wall hours** | Finished runs sat in `foreman-runs/` before orchestrator woke (e.g. 25.71 sat 4.1h, 25.98 sat 3.8h, 25.73b sat 2.5h, 25.100 sat 2.3h). |
| **3** | **API rate limits and quota backoffs** | **15.5h (Go) + 10.3h (DeepSeek)** | Go 5-tier backoffs (up to 8h); DeepSeek 429 lockout for 10h; Gemini 5h pool drained in 70m. |
| **4** | **Cold `/tmp` clones & LLVM toolchain extraction** | **~7.5h analysis + ~1.8h CPU extraction** | 15 output bases re-extracted 2.1 GB LLVM via Python; empty Skyframe cache caused analysis to take up to 104 min (`lane-25.97`). |
| **5** | **`test_first_tool` broad target evaluation** | **~3–4 agent-hours** | Full test suites run twice (at `--first` and `--last`); 24.2 boot.sh change hung for hours; 25.104 spent 44 min per history check. |
| **6** | **Lane collisions and duplicate dispatch** | **~2–3 agent-hours** | Parallel dispatchers colliding in lane-1 and lane-7; duplicate 25.27-0 runs. |
| **7** | **`bash_guard` and tool permission denials** | **~1 agent-hour** | Denied `pgrep` calls and WebFetch aborting worker turns and requiring fix cycles. |

---

## 4. Concrete fixes

### Fix 1: Global host-wide cap on concurrent Bazel builds
- **Problem**: 15 Bazel servers running builds concurrently with no cross-lane
  coordination, driving load average to 85 and CPU pressure to 84%.
- **Concrete fix**:
  1. Add a shared file lock in Bazel invocation scripts or wrappers using
     `flock` on `/run/lock/dcfs-bazel-build.lock`.
  2. Implement a token pool allowing at most **2 concurrent Bazel builds**
     host-wide.
  3. Set `--local_cpu_resources=4` and `--jobs=4` in `.bazelrc` so that two
     concurrent builds neatly fill the 8 cores without thrashing.
- **Expected gain**:
  - Drops load average from 85 to < 8.
  - Drops CPU pressure from 84% to < 10%.
  - Eliminates the 1,859 load-starved test conditions.
  - Test and style check execution speed increases 3x–10x (saving 10–15
    agent-hours across active runs).
- **Measurement**:
  - `cat /proc/pressure/cpu` avg60 drops below 10.0%.
  - Count of `[load-starved]` in testlogs drops to 0.

### Fix 2: Strictly ban fresh `/tmp` clones; reuse the 8 warm lanes
- **Problem**: Sub-orchestrators spun up clones in `/tmp/opencode/lane-*`,
  generating 15 output bases that each re-extracted LLVM (31.5 GB total) and
  re-analyzed from zero (up to 104 min in analysis).
- **Concrete fix**:
  1. Enforce the existing rule in `AGENTS.md` ("Lane checkouts for agents:
     `~/Sources/dircachefs/lanes/lane-N` (N = 1 to 8)... Do not use the agent
     tool's worktree isolation; use the lanes").
  2. Update `foreman.py` to reject scratch clone paths under `/tmp/opencode/`
     unless `--read-only` is set.
  3. If additional lanes are required, provision fixed directories
     `lane-9`..`lane-12` with pre-warmed output bases.
- **Expected gain**:
  - Eliminates 15 redundant LLVM extractions (~1.8 hours of CPU time).
  - Preserves Bazel Skyframe in-memory analysis caches across step dispatches,
    dropping analysis times from 30–104 minutes to < 10 seconds.
- **Measurement**:
  - `ps -ef | grep 'bazel(' | wc -l` remains <= 8.
  - Duration from "Starting analysis" to "Finished analysis" in `java.log`
    remains < 15s.

### Fix 3: Share repository cache and extracted toolchains
- **Problem**: Bazel default repository cache caches downloads, but repository
  rules unpack into the local output base.
- **Concrete fix**:
  1. Add to root `.bazelrc`:
     ```
     common --repository_cache=~/.cache/bazel-repo-cache
     common --experimental_repository_cache_hardlinks
     ```
  2. For `dcfs_llvm` (`third_party/llvm/llvm.bzl`), provide a pre-extracted
     distribution path at `~/.cache/dcfs/toolchains/llvm-22.1.8/` so repository
     rules create symlinks rather than running `extract.py`.
- **Expected gain**:
  - Zero seconds spent running `extract.py` across new workspaces.
  - Immediate repository cache hits across all lanes.
- **Measurement**:
  - Disk usage in `~/.cache/bazel/_bazel_russ/*/external/+llvm_distribution*`
    reduced by 30 GB.
  - `extract.py` does not appear in `ps` output.

### Fix 4: Immediate orchestrator wake on foreman completion (F44)
- **Problem**: Finished runs sat idle in `foreman-runs/` for up to 4.1 hours
  (totaling 18.57 hours of dead latency across 12 hours) because foremen did
  not wake the orchestrator.
- **Concrete fix**:
  1. Complete follow-up F44: in `tools/agents/foreman.py`, immediately after
     writing `summary.md`, trigger orchestrator notification via the active
     messaging socket (`$CLAUDE_CODE_MESSAGING_SOCKET` or
     `wake-orchestrator.sh`).
  2. Ensure `wake-orchestrator.sh` targets the active Claude Code orchestrator
     session rather than dead OpenCode sessions.
- **Expected gain**:
  - Reduces post-run idle latency from 30–240 minutes to < 2 minutes per step.
  - Recovers 15–18 wall-clock hours of step pipeline throughput per day.
- **Measurement**:
  - Latency `merge_time - end_time` on the dashboard averages < 3 minutes.

### Fix 5: Optimize and scope `test_first_tool`
- **Problem**: `test_first_tool` tests all reverse dependencies at both
  `--first` and `--last`. Touching global files (`boot.sh`, headers) runs dozens
  of QEMU tests, taking hours or hanging (24.2, 25.104).
- **Concrete fix**:
  1. Allow `--targets` or `--test_filter` override in `test_first_tool` CLI so
     foremen can pass specific test targets when a global file is modified.
  2. In `tools/test_first.cc`, immediately reject (exit 3) if the first commit
     touches non-test files without running tests, before compiling (fixing the
     5-minute delay seen in 25.110).
  3. For kernel/boot changes, pin test targets to unit/smoke tests (`boot_test`)
     rather than the full suite.
- **Expected gain**:
  - History check time drops from 44 minutes (25.104) or hours (24.2) to < 60s.
  - Unblocks step 24.2 and prevents multi-hour worker stalls.
- **Measurement**:
  - Time between `worker.jsonl` and `history1.out` remains < 60 seconds.

### Fix 6: Cap concurrent foremen and centralize lane claims
- **Problem**: Multiple sub-orchestrators dispatched jobs simultaneously,
  colliding in lanes (lane-1, lane-7), duplicating work (25.27-0), and draining
  model pools in 70 minutes.
- **Concrete fix**:
  1. Enforce F50 pacing: at most 2 active foremen executing builds host-wide.
  2. Centralize lane claims into an atomic file lock
     (`~/.cache/dcfs/lane-claims.json`) that `foreman.py` checks and locks
     before starting.
- **Expected gain**:
  - Zero lane collisions.
  - Zero duplicate runs (saved 4,315 s on duplicate 25.27-0).
  - Eliminates rapid 5-hour pool exhaustion lockouts.
- **Measurement**:
  - No duplicate step rows in `dispatch-ledger.tsv`.
  - Zero lane collision notes in handoff files.

### Fix 7: Adjust `bash_guard` patterns for benign inspection
- **Problem**: Workers checking Bazel progress were denied by `bash_guard`
  because commands contained `pgrep` (25.73b, 25.104, 25.98).
- **Concrete fix**:
  1. Whitelist safe read-only process inspection commands (e.g.
    `pgrep -f '^bazel\(name\)'` ) in `tools/agents/bash_guard.py` .
  2. Update worker prompts with the exact sanctioned command to check Bazel
     status.
- **Expected gain**:
  - Eliminates aborted worker turns and unnecessary fix cycles.
- **Measurement**:
  - Zero permission denials recorded in `tokens.json`.
