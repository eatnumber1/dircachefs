# p2-s4-wrap.md

Verbatim copy of a live brief.

```text
You are the author of slice 4 (row F348) of lane-containment deployment: wrap foreman.py's
`start_child` and foreman_session.py's turn launch in the `lane_sandbox` launcher. Lane
$REPO/lanes/lane-7, branch p2-sandbox-wrap (fresh from origin/main). Start every
shell command with `cd $REPO/lanes/lane-7 || exit 1;`. Never push.
SHELL RULES: your Bash tool refuses (and a refusal ends your run) grep/cat/head/ls pipelines, anything
naming ~/.cache/bazel or bazel-*, `pgrep -f`, process listings. Use Read, Grep, Glob; to keep a test log use
`bazel test --test_output=errors TARGET >| .review/NAME.log 2>&1` and Read it. Every Bazel command
through `python3 -I tools/agents/bazel_gate.py bazel ...`. No new shell scripts.
Read first: AGENTS.md, docs/rules/index-process.md, index-code.md, index-tests.md, index-protocol.md;
the design note docs/plan/notes/lane-containment-deploy-2026-10-31.md (esp. sections 1-5, 8 "slice 4"
and the Risks list under it, 8a); formal/lane_containment.tla + README (the model: main read-only to
workers, writes only through the spool runner); tools/agents/lane_sandbox.{h,cc},
lane_sandbox_main.cc (flags --ro_dirs, --rw_dirs, credentials, gate slots); tools/agents/foreman.py
(start_child and every caller), foreman_session.py (the turn launch); the merged runner and client
design (spool_runner, spool_protocol) for how foreman reaches main (merge_lane and keep-ref requests
go through `spool_request`, the C++ client, slice 5; do not build the client here).
Goal (russ 2026-10-31, "Go ahead with (a). I'd prefer mechanization in this part to keep main clean and
healthy"): every foreman.py-dispatched worker/review runs inside lane_sandbox (lane rw; main and other
lanes read-only; private /tmp; own PID namespace; gate slots, ~/.cache/bazel and the disk cache rw;
bazelisk ro; the CLI's config/session dirs and the run's --out dir rw; network shared); foreman_session
turns run inside it with main AND main's .git read-only. DCFS_IN_LANE_SANDBOX marks a process already
inside (no nested wrap).
Order: (1) the risks first, by experiment and docs: nested bubblewrap, Bazel in the user namespace, and
per CLI (claude, opencode, agy) the dirs each writes: read each CLI's docs, run `--help` and one turn
under a read-only HOME, read the failing path; write the findings into the design note section 8
(80 columns). (2) `foreman_test` red first: every start_child caller's argv starts with the launcher;
the foreman_session turn likewise; a worker write to main fails (EROFS) in a guest test where the
launcher is available (look at lane_sandbox_launcher_test.cc for how guest tests run it). (3) the code.
Guard parity (russ 2026-11-01: feature parity across claude, opencode, agy) means the wrap is the same
for all three backends. Commit test first (red commit, then code), subjects `agents: ...` (72 columns),
[Sensitive or blind-key reference omitted.]
`bazel run //tools:style_check -- FILES`, `bazel test --config=fast //tools/...` green, the coder
checklist docs/rules/checklist-coder.md, and diff coverage (the land presubmit enforces it). If the
work is too large for one pass, finish a coherent first slice (e.g. foreman.py start_child first) and
say what remains. Report: commits, red evidence, risk findings, what remains.
```
