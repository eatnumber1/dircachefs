# containment handoff

Owner: Dijkstra.

Snapshot imported for cold boot on 2026-11-04. Historical
instructions below yield to the current effort index and
repository rules. Local runtime files remain a cache.

```text
# foreman-9 handoff (P2 lane containment + guard parity), 2026-11-01 evening, for a fresh small-context session
Role: sub-orchestrator for Main ("Dircachefs Main"); messages via SendMessage; batch messages, no replies to FYIs. Checkouts: lane-4 and lane-7 only; name the lane on every command (`cd $REPO/lanes/lane-N || exit 1;`). Read AGENTS.md rules first.
## Rules learned (do not relearn)
- Test first (tests-only commit first, red run captured); tests are qemu_cc_test (host-only cc_test has NO coverage record -> diff-coverage fails). Every changed line AND branch needs a hit or a row in docs/coverage.md "Exempt changed lines" (fsync failure, impossible loop exits, serialization error, `= default` destructor: test deletion through the base). Style: named constants (no magic numbers), non-const locals, include what you use, direct deps in BUILD (style_checks_test lists findings; read the .tidy.txt under bazel-out/.../_style/NAME_bin/... with the Read/Grep tool, never Bash on ~/.cache/bazel), 80-col markdown with no code span split across lines, `bazel run //tools:format` for format_test, `modernize-deprecated-headers` needs `// NOLINTNEXTLINE(...)` directly above a C header include.
- Bazel only via `python3 -I tools/agents/bazel_gate.py bazel ...`; no `| tail` in a && chain; never Bash-read ~/.cache/bazel or bazel-* (use Read/Grep tools).
- No new shell scripts (russ), no new Python process code; no Agent-tool subagents; commit subject prefixes: `agents:`/`notes:` etc. (hook accepts), 72 columns incl. body lines, Co-Authored-By trailer.
- Routing (foreman-11/Main): `python3 -I tools/agents/model_chain.py pick CHAIN` (take the first line that is not "non-deciding"/"pick:") then `foreman.py ... $(model_chain.py foreman-args ENTRY)`. Free first (nvidia GLM [429s/timeouts seen: tell foreman-11 the error line], opencode free, Yubaba (1 slot), agy Gemini 3.8 flash (up to 8 parallel), agy Argon, Max last). Opus on Max only for protocol/model/concurrency/guard deciding reviews. Reviews: free reviewer (`--review-backend opencode --review-model opencode/glm-5.3-flash-free`).
- OpenCode workers cannot read files outside the lane: copy reports into <lane>/.review/ and cite the copy.
- Review rule (russ): deciding findings that are only nits/docs -> merge on the fixes with no new round; a fix that changes code, a test or the model -> a (smaller) new round.
- Background commands do NOT wake me; foreman.py run completions and messages do. MERGE NOW (foreman-5, main 04d99f08): from your lane with the branch checked out and rebased on origin/main run `python3 -I tools/agents/bazel_gate.py bazel run //tools/agents:land -- --lane N --branch BRANCH` (steps: ancestor+clean, gated presubmit .review/land-presubmit.log, merge_lane --check, merge; stops at the first failure 'land: step K (NAME) failed: WHY'; never rebases; rerun after a rebase). Use it in a background Bash call. The old plain && line, for reference: Merge by ONE plain && background Bash call: `cd $REPO/lanes/LANE || exit 1 && python3 -I tools/agents/bazel_gate.py bazel test --config=presubmit //... >| .review/presubmit_X.log 2>&1 && ... bazel run //tools/agents:merge_lane -- --check --lane N --branch B >| .review/mcheck_X.log 2>&1 && ... merge_lane -- --lane N --branch B >| .review/merge_X.log 2>&1`; read the logs next turn; if main moved the check refuses -> `git fetch origin && git rebase origin/main` and rerun (cached). Presubmit diff-coverage failure text is in presubmit log lines 9+.
- Dispatch recipe: `python3 -I tools/agents/foreman.py STEP LANE BRANCH PROMPT --detach [--single --read-only] [--deciding-review] [--continue-branch] FLAGS --out $LOCAL_CACHE/foreman-runs/NAME`; briefs in $LOCAL_CACHE/foreman-prompts/.
## Merged to main (all done)
containment model+dashboard; claude usage-panel fixes (+ slow panel fix, F328 filed); launcher --ro_dirs/--rw_dirs; 3a atomic_file; guard parity design+research+probe goldens+rule file (docs/rules/process/guards-for-every-cli.md) [F349 work done]; 3b spool_protocol (7fabecf5..b57bf226).
BEFORE dispatching any review of a worker's branch: run `bazel test --config=fast //tools/...` (gated) on that tree yourself; failures go back to the worker, no review (Main).
## In flight (foreman runs; results in $LOCAL_CACHE/foreman-runs/NAME)
- P2-S3c (lane-4, branch p2-spool-client, Yubaba): spool_client + spool_request command + RequestJson/ParseAnswer in spool_protocol. Brief $LOCAL_CACHE/foreman-prompts/p2-s3c-client.md.
- P2-S3d (lane-7, branch p2-spool-runner, agy flash): runner core (Operations interface, RunOne, Recover per the TLA `Completes` rule). Brief p2-s3d-runner.md.
For each when it finishes: check git log/status of the lane, run its tests (spool_*_test, format_test, style_checks_test, repo_shape_test), free review fixes; then Opus deciding review via pick dcfs-reviewer (runner = concurrency/model step; client = smaller, maybe free style reviewer), fix, merge line.
## Queue (design: docs/plan/notes/lane-containment-deploy-2026-10-31.md sections 5,6,8,8a; guard design guard-parity-design-2026-11-01.md)
1. 3d-2: real Operations (git/bazel commands via fork/exec; runner checkout lanes/runner; publish = git fetch + merge --ff-only; checks main clean, no untracked in the way) + the waiting loop (inotify on incoming/), runner main + service unit + DCFS_LANE_TRACE events + tools/repo_shape_models.txt row + guest acceptance with real merge_lane --check on a scratch repo (3e). Followup row F347.
2. Slice 4 (F348): wrap foreman.py start_child + foreman_session send in lane_sandbox_launcher (--ro_dirs main, --rw_dirs out/CLI dirs), DCFS_IN_LANE_SANDBOX, red tests per start_child caller; risks: nested bwrap, Bazel in userns, per-CLI dirs.
3. Guard parity code (F350), order per design section 7: slice 1 = Layer 2 adapters (bash_guard normalize for OpenCode plugin + agy hook, fail-closed, goldens in tools/agents/testdata/guard_probe_*) + denial stops (foreman opencode_denials prefix; agy detector); gate.tla model slice (launcher claim) BEFORE Layer 1 C++ launchers (bazel/bazelisk, pgrep/pkill, git) after slice 4; lane refusal for .opencode/plugins/ and .agents/hooks.json.
4. F165 (bash_guard: refuse git stash drop/pop without stash@{N}; ; after state-changing git), F142 (foreman.py opencode web tools for read-only jobs: FIX only, freeze rule), F206 (formal model of lane/agent orchestration tooling after the bazel_gate deadlock; extends formal/lane_containment.tla), F328 (claude_usage clean() in-place rewrites).
## Rows
Followups F347 (slice 3 runner), F348 (slice 4), F349 (guard note; work merged: close row when it exists in followups.tsv), F350 (guard impl), F328: allocated via `dashboard_lanes.py f-number allocate` (clerk items queued; rows land at next drain). F142, F165, F206 assigned to me in the file. Close each row when its work merges.
## Owed to Main (one batched message)
guard-parity merged; 3b merged; NVIDIA GLM 429 error line for foreman-11: "opencode error provider.rate-limit: Provider request failed with HTTP 429" on nvidia/z-ai/glm-5.3-flash (P2-S3b-fix2); nvidia transport timeouts earlier.
## Scratch
$LOCAL_CACHE/foreman-9-tools/ (capture_usage.py, note patches); probes under $LOCAL_CACHE/probes/. keep-refs: none needed (branches are on main now).
2026-11-02: P2-S3d worker finished (lane-7 p2-spool-runner: tests red + state machine, history ok; its OpenCode free reviewer failed "provider.free-limit: Free usage limit reached" -> tell foreman-11 the error line in the next batch). I ran --config=fast //tools/... on the rebased tree: 130 pass. First review dispatched on agy flash: P2-S3d-review (foreman-runs/P2-S3d-review). Next: fix findings, then Opus deciding review (pick dcfs-reviewer; concurrency/model step), then `land`.
```
