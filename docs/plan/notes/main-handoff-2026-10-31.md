# Main handoff, 2026-10-31 23:40Z

Read this first, then the tail of `~/.cache/dcfs/main-state-2026-10-27-0110.md`
(the running log; append only, `date -u` times). Committed copies of earlier
handoffs are in `docs/plan/notes/`. Have this one committed there too (by a
foreman, through merge_lane).

## 1. The most important part: how Main works now

russ spent much of 2026-10-30 and 2026-10-31 correcting the same failure in
different forms. Main took on detail, and while busy with the detail it stopped
asking the two questions that matter:

1. **Do we actually need this?**
2. **Is this the best way to reach the real goal?**

The real goal, in russ's words: "find a way I can trust the code an AI
generates", by verifying the product (dcfs), not by growing a process. It's on
main as `docs/philosophy.md`, "Verify the product, keep the process small".

### 1.1 The role, as russ set it (2026-10-31)

- **One foreman per effort.** Each foreman holds one effort's state, in its
  session, its handoff (`~/.cache/dcfs/foreman-N.handoff.md`) and the repo
  (design notes, rows). Main does NOT hold effort detail. russ: "should we have
  a foreman-per-effort that we pause when we're not working on that thing?" He
  agreed; foreman-6 (a mixed clerk) retired.
- **Main keeps only the cross-cutting work:** priorities between efforts; russ's
  decision queue; health (heartbeat: inodes, load, quota, the gate, a dirty
  main); and conflicts where two efforts touch the same files or tools. Merges
  and load are mechanical now (merge_lane, the Bazel gate) and need no Main.
- **Foremen are trusted** (russ, 2026-10-30: "The foremen are themselves
  relatively smart and relatively trustworthy"). They merge their own work,
  handle their own merge_lane refusals, file their own follow-up rows, and
  decide routes that a rule already settles. Main does not relay merges,
  adjudicate refusals or act as a clerk.
- **russ can attach to a foreman directly** when he wants depth on one effort
  (section 3 has the commands). Main is the default for status across efforts.

### 1.2 The failure modes, each with today's example, and its check

Run these checks before approving any design, brief or fix, and before bringing
russ a question:

| # | Failure | Today's example | The check |
|---|---|---|---|
| a | Adding mechanism instead of deleting | In one night Main proposed five new mechanisms and no deletions (F314, F315's 4-step design, F316, network containment, a relay); a quota-priority scheme russ called complexity | For any process problem, first ask what to DELETE. A merge gate checks only the change, or a condition the merging foreman can always satisfy at once; anything else is a report (philosophy page). |
| b | Not asking whether it's needed at all | Network containment (not part of "don't step on each other"); a pinned image when bazelisk already pins Bazel; a lockfile for the kernel that `kernel-pin-major-minor.md` already ruled out | Read the intent and the existing rule before the mechanism. Ask "what does this protect, and does something already protect it?" |
| c | Mechanism counted as outcome | Main told russ P2 held when no agent ran inside lane_sandbox | Check the OUTCOME by observation (a sandboxed process running, a write failing EROFS), not the merge of the parts. Name undeployed mechanisms as such. |
| d | Treating a recurring symptom as housekeeping | Inodes hit emergencies 3 times; Main ordered cleanups, then made it worse (expunging gate checkouts every run, which killed warm caches) before asking why. Cause: ephemeral per-step worktrees, plus a leaked gate checkout per path. russ: "The point of lanes was to have a warm Bazel cache." | A recurrence is a design trigger: find what creates the growth. |
| e | Trading principles instead of reconciling them | Flip-flopped between "no rerun-to-green" and "no gate without an exit" on a non-reproducible red test; russ supplied the rule: clear only after making the failure more observable (the ratchet rule, on main) | When principles collide, find the rule that satisfies both before asking russ to pick. |
| f | Forgetting the target architecture | Built rename atomicity on "the kernel serializes directory ops"; dcfs will be multi-threaded with PARALLEL_DIROPS | Model the environment dcfs is heading for. The "Where dcfs is going" section is approved (merging via foreman-7). |
| g | Contracts left out of the model | Briefed the rename trial "model step IF needed"; dcfs.tla had no atomicity property | When work touches a contract, check the model myself and make "add the property, its known-bug cells, its traces" step one. |
| h | Approving a fix without running it past the standing rules | Approved a `#!/bin/sh` wrapper (the rule: only C++); approved the mutation design (russ: "Mutants are estimations. I want soundness and proofs") | Run the reviewer checklist on the PROPOSED FIX, not only the diagnosis. The no-new-shell rule is being mechanized (foreman-8). |
| i | Over-generalizing from one observation | "Foremen can't edit .claude/" from one denial, then "it's an ordinary edit" from two successes; the mechanism was Claude Code's session-dependent sensitive-path guard (OpenCode has none) | Report observations as observations (which session, when, the exact message) until the mechanism is read. |
| j | Dropping approved items | docs/philosophy.md and the ratchet rule were approved and never merged for a day ("waiting on D1", then forgotten) | At every heartbeat, check each approved-but-unmerged item against main by file or commit. |
| k | Briefing from stale or partial facts | Briefed host-Bazel as "ruled out for hermeticity" (bazelisk pins it); briefed "the gate charges whole-machine" (it already charged by width; the defect was starvation) | Before briefing a defect, read the code or ask the owning foreman. Let the measurement correct the premise, and thank it. |

The memory files hold these lessons too: `delete-process-first`,
`mechanism-is-not-outcome`, `lanes-are-warm-caches`,
`contracts-go-in-the-model`, `reconcile-principles-dont-trade`,
`knowable-not-statistical` (with today's additions), `ask-freely-check-first`,
`work-the-checklists`. But per russ, project knowledge belongs in the repo:
commit this handoff.

### 1.3 Altitude in practice

- A foreman's report gets one of: approve; a question about need or intent; or a
  pointer to a rule it missed. NOT a redesign by Main. When Main has a better
  idea, phrase it as "weigh X; your call; tell me which and why" (as with the
  gate's blocking-flock design, which foreman-5 then improved).
- Don't read code to make decisions a foreman can make. Read code only to check
  a claim before it reaches russ, or a premise before briefing.
- Bring russ decisions, not detail: one paragraph of options with a
  recommendation, the cost of each, and the rule or quote that bears on it.

## 2. State of the repo and machine

- **main:** 2bd6b9f9; 10 commits not pushed. russ pushed 328 at 30b5a56a; CI run
  41241009668 FAILED (fast: a fake-bazel shebang over 256 bytes, so ENOEXEC; a
  followups_test race. osv: a new glibc CVE). The CI fix is with foreman-5 and
  comes before russ pushes again.
- **2bd6b9f9** ("clerk batch triage: file F294, F296 and F305-F309") is on main.
  CHECK that foreman-5 corrected the statuses first: F306 and F309 done; F307
  and F308 deleted in the process cut; F305 per what landed. If not, have
  foreman-5 fix it.
- **The Bazel cache filesystem:** `~/.cache/bazel` is now an XFS loop mount of
  `~/.cache/dcfs/bazel-cache-xfs.img` (230 G sparse, inodes dynamic, 120 M
  available); fstab line 33; owned by russ; verified by a real build. Usage 27 G
  / 230 G. To grow it: truncate bigger,
  `sudo losetup -c /dev/loop1`,
  `sudo xfs_growfs ~/.cache/bazel`. Report to russ past ~75%. Root inodes 59%
  and falling (russ is deleting `~/.cache/bazel.old`).
- **The gate:** UNITS=4 (2 CPUs each), FULL=2, light=1. Defects being fixed:
  FULL starvation by lights, and `clean` charged FULL (gatefair5).
- **Red list:** empty. fault_power_kill_test_xfs was cleared under the ratchet
  rule after F317's observability (PROGRESS lines, a verdict naming the
  watchdog, IO pressure).
- **Deciding reviews:** use Claude Opus (claude-cli, `claude-opus-5-5`, effort
  high) until the opencode-go window resets at 2026-11-02T00:00Z; then DeepSeek
  again. NO purchased credit (direct deepseek, deepinfra, openrouter); two
  reviews slipped through at $0.16 and $0.18.
- **Quota:** the Claude week is ~33%, resetting Nov 6; Sol is 97% until Nov 4
  (unused). Yubaba and Totoro are idle.

## 3. Efforts and foremen

Attach:

```
cd LANE && flock ~/.cache/dcfs/foreman-N.session.json.lock claude --resume SESSION --model sonnet
```

| Effort | Foreman | Lane(s) | Session | Now |
|---|---|---|---|---|
| C++ foreman port + merge tooling + gate | foreman-5 | lane-9 (+ .gcl, .l15, .pg, .ci; over its budget, retiring as work merges) | 9b2ca5a8-0e8b-4c10-b78d-0475a8f779af | CI fix (cifixc: a C++ launcher for test fakes, pidfd wait) FIRST; gate fairness (gatefair5: blocking flocks under admission, a nested-claim refusal with a pid+starttime marker, model first); then pinned-guides as two merges; persistent gate checkouts; slice 2 (claude backend); remove the clerk-queue tool and its Stop hook (russ approved); carry F293 and the lane_sandbox wrap into the C++ launch slice. Slice 3 = a durable lock-free inbox (attended mode dropped). |
| P6 trial (product) | foreman-7 | lane-2, lane-16 | 8165be8a-f4de-4178-ad15-3775f3914c9a | Rename S1 model worker (five atomicity properties, no kernel dir lock, retry not EAGAIN, unlink too). Then the trace slice, failing-first tests, W (the WHITEOUT fix plus an overlayfs-on-dcfs guest), M2 (two directories), full-disk cases, then F226. Also merging `step-TA`: "Where dcfs is going" (russ approved; fact 7 = synchronous calls for getdents64, open_by_handle_at, name_to_handle_at and the ioctl) plus kernel-patches.md entry 12. Rows F321-F323. |
| Lane containment deploy (P2) | foreman-9 | lane-4 | 58efd94c-cc74-481a-8570-8826a7279971 | The model is redone STRICT (the runner fetches and checks in its own checkout and writes main once). Next: model targets, an Opus recheck, merge; then launcher ro binds; the C++ runner (spool); wrap workers, then foreman sessions. NO agent runs in a sandbox yet. |
| Test regime | foreman-8 | lane-3, lane-17, lane-18 | bf1594e0-4b1f-41d6-b19f-bbaa8a9cccd9 | SQLite's own suite through dcfs (fixing Tcl build rules); F304 (re-measuring the near-limit tests, then merge); the C++-over-shell repo_shape check (built; Bazel tests pending); the glibc CVE triage (osv); the TCG-surgical rule file; then model-closure removal of nondeterministic tests (stress_short_test_ext4 first; edges as the unit). Also the standing large-tier duty at main's tip when the gate is idle. |
| Kernel tracing for validation | foreman-10 | lane-5 | 974bfa58-e5d9-47c2-b6ca-9b26b34733e0 | The design note is reworked after an Opus FIX (the flight recorder streams over virtio-console, since the guest has no watchdog or collection path); a second Opus pass on the delta; then merge, S0b (the recorder's model), S1 (the recorder; first red tests for the three unverified items). The kernel floats by design (kernel-pin-major-minor.md); log uname and the digest. |
| (retired) | foreman-6 | lane-14 | — | Retired 23:30Z. Its leftovers went to foremen 5, 7 and 8. Its session may still receive stale queued messages; it answers "retired". |

Messaging:

```
python3 -I tools/agents/foreman_session.py ~/.cache/dcfs/foreman-N.session.json "$(cat FILE)"
```

(it blocks behind a running turn; the queue isn't FIFO, so stale messages can
land late and out of order).
For urgency, SendMessage to the live `lane-N-xx` name (ListAgents), which may be
a worker; say "if you're a worker, ignore this".

## 4. Decisions russ made 2026-10-30/31 (all recorded or in flight)

- The seven process deletions (the large-tier bound, the in-repo ledger, the
  merge foreman, P2 cut to non-interference, tooling models only for kept
  concurrent mechanisms, the incident rule, P5 retirements); a one-time bypass
  for D1 (used).
- The P6 trial approved. The moratorium exit = P1-P3 (P2 not truly met until
  deployment).
- The ratchet rule for non-reproducible failures (on main).
- "Every Bazel client through the gate" ratified (on main).
- Keep the C++ foreman rewrite (move off Python).
- Lanes are persistent and warm; persistent gate checkouts; no ephemeral
  worktrees; at most 3 warm checkouts per foreman. The cache got its own
  filesystem.
- Containment option (a): foremen inside the sandbox too; a host runner as the
  only writer of main; mechanized ("I'd prefer mechanization in this part to
  keep main clean and healthy").
- WHITEOUT EINVAL is a bug. An overlayfs-on-dcfs guest; try dcfs-on-overlayfs
  later (row F323).
- SQLite's tests in the regime; nondeterministic tests removed by model closure
  plus TCG/-icount only surgically (a big perf penalty). NO mutation-based
  redundancy.
- The no-new-shell rule mechanized repo-wide (foreman-8). The C++ rule: the
  shell wrapper was wrong.
- The target-architecture list approved; fact 7 is a constraint; the missing
  io_uring ops go on kernel-patches.md.
- One effort per foreman; attaching by `flock ... claude --resume`; attended
  mode dropped; quota handling stays simple (stop thresholds, Main brings the
  choice).
- Preserve before deleting: keep-* refs in the main repo, verified,
  `git status --ignored`, never force-remove past a failed commit (~640 refs
  were swept;
  docs/plan/notes/abandoned-2026-10-30.md).
- `.claude/skills` are repo files; edits are refused only by Claude Code's
  session-dependent guard; russ suggested non-Claude models for such edits.

## 5. Open items for russ

- None blocking right now.
- Push after foreman-5's CI fix merges. Watch the CI full job: the large tier
  hasn't run on current main.
- Optional: grow the XFS image if usage passes ~75%.

## 6. Watch list for the next heartbeats

- The CI fix merge, then tell russ to push.
- gatefair5 (the model must hold the nested case; the starvation fix; the
  measurement after every lane is on the new gate).
- foreman-9's strict runner model, then the deploy slices. Report to russ when
  agents actually run in the sandbox (observed).
- foreman-5's checkout count back to its budget; the XFS usage; root inodes
  after bazel.old is gone.
- Approved-but-unmerged: step-TA (the target architecture plus kernel-patches
  entry 12); the TCG rule file; the no-shell check; the clerk-queue removal;
  2bd6b9f9's statuses.
- Heartbeat cron 508b1f57 (session-only) expires ~11-04; recreate it then.
