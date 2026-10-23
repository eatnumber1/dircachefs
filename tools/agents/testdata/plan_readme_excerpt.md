## Milestones (russ, 2026-10-17: "Agreed with your milestones")

| | Milestone | Steps | Done when |
|---|---|---|---|
| M0 | Gates | 5.18 (done 2026-10-19, 37c2990a..9957121c), 25.48 and 25.49 items 2-4 (done 2026-10-19), 25.56 (done 2026-10-19, afe0b169..5420d7c4), 25.58 (done 2026-10-19, 57bb615e..99fdde5c), 25.63, 25.64 (done 2026-10-20, ef722783), 25.67 (after 25.63 and 25.64; clerk batch 56), 25.27-0 and 25.27a to d (C++ only, covering macros; moved earlier 2026-10-19), 25.68 (25.68a merged 2026-10-20, 1764c63f), 25.68b (clerk batch 57), 25.72 to 25.74 and 25.77 to 25.79 (clerk batch 58), 25.81 (after the Fri 2026-10-23 reset, after 25.79; clerk batch 59), 25.69, 25.70 (after 25.27; clerk batch 56), 25.71 (Thu 2026-10-22 evening; clerk batch 56), 25.62, 25.60, 25.80 (after the Fri 2026-10-23 reset, before 25.41; clerk batch 59), 25.57 (the door moves to `backing::`, russ 2026-10-19; before 25.41), 25.52 and 25.53 (done 2026-10-19), 25.54 (done 2026-10-19, 05008e7f), 25.59, 25.55, 25.50 (done 2026-10-19), 25.51, 25.45 items 4-6, 12.27 items 1-3, 25.39a/b, 24.2, 25.45 item 1 (kernel-citation checker, after 24.2), 25.61, 25.47 (three review passes, scoped style check), 25.44, 12.25 | diff coverage and mutation run on changed code as Bazel targets, the kernel-citation checker and the model unit tests pass on main, a review brief names the three passes, and 24.2's minimum-kernel tier is green |
| M1 | Gaps proved, then closed | 25.28b, 22.5, 17.2e (done), 12.24, then in this order: 12.16a, 25.10a/b/c, 12.19, 12.21, 12.20a/b, 17.2f and 17.2g, 25.28d, 25.28f, 25.28c, 26.40a/b/c, 22.7a to e, 25.28e (after 25.28d), 26.39, 23.19, 25.65 (not soon, russ 2026-10-19) | every user-visible promise in the README has a test and, where it is the protocol, a model property; the expected-red configs are all retired into the model (none left on main) |
| M2 | CI you can trust | 26.41 and 26.43 (load-agnostic to zero, russ 2026-10-18; holds 26.36's follow-ups and the write_test_ext4 budget; split by item), 25.41 (approved 2026-10-19) and the type chain: 25.42, 25.35, 25.36, 25.37, 25.38 (module by module, about 800 lines per round), 25.39c/d, 25.46a/b/c, 12.26, 12.27 rest, 12.16b, 7.6b, 25.33b, the shell ports (boot.sh first), the 5.x hygiene steps, 17.5, 25.40 (support FUSE_STATX, russ 2026-10-17), 26.42 (warn about FUSE request timeouts at start, russ 2026-10-18) | main stays green through a week of normal merges with no budget re-measure |
| M2.5 | In-memory cache (the database on tmpfs) | 27.1, 27.2 | the guest suites pass with the cache on tmpfs, restart and reboot behave as documented, and the kernel-cache interplay is measured and decided |
| M3 | Daily driver on russ's file server | 15.12 (done), 23.13a/b/c (stubs for submounts and btrfs subvolumes present at start: required, russ 2026-10-17; 23.13b has no other dependency), 26.38, a runbook | two weeks serving the media pool unattended, with the disks' sleep time shown (needs 25.28c and 25.28f); record spin-ups and backing lookups per workload (per-name lookups need 22.7) |
| M4 | Release candidate | 16, 18, 14.10b (moved here), the xfstests target, the coverage target, man page and README, packaging | a fresh machine installs, mounts and survives the README's documented failures from the docs alone |
| M5 | Ship | 19 (soak), 21.2 (real hardware); red CI then gates merges | the soak and the hardware checks pass |

M0 comes first (about a week; it needs nothing from the feature steps).
M1 and M2 then run in parallel in two lanes (P: protocol and model; T:
tooling and tests); M3 starts as M1's protocol steps land (23.13b can run in
## Queue (russ, 2026-10-19: "Yes I approve proposal 2 as a whole.")

This supersedes the 2026-10-11 queue (russ: "I agree with you. Change the
schedule."; its trial, budget, slowness and atomicity items are done or moved
below). New phases stay frozen. russ added: foreman single mode and delegating
down come first, "since we'll want to use that to save tokens thereafter";
25.27 is maximalist and C++ only. 25.48 and 25.49 are done (2026-10-19);
25.52 is done (2026-10-19, 81299351..d82f8168); 25.53 is done (2026-10-19,
75f49e8b..4d25bdb5); 25.54 is done (2026-10-19, 05008e7f); 25.57 is next
(25.55 is folded into 25.57), then 25.45 items 4-6; 25.50 is done
(2026-10-19, cef83075..626595ad). Each entry: step, why here,
prerequisites. Two lanes: P is protocol and model, T is tooling and
tests; "red" is an expected-failing proof, "green" the step that closes it.
Reviews follow `process.md` `rule-reviewed-slices`.

M0, gates (about a week, lane T; nothing here needs a feature):

0. 5.18 virtio-scsi for the systemd guest's disks (russ, 2026-10-19: "I
   agree. Add virtio-scsi."): done 2026-10-19 (37c2990a..9957121c; CI
   coverage green). 5.19 (`run-qemu.sh` `[:` error, orchestrator's proposal)
   is done in phase 5 (c5162181, 2026-10-19).
1. 25.48 foreman single mode: cheaper labour from the first day; no
   prerequisite. Done 2026-10-19 (fa037f4a..1565b72d).
2. 25.49 items 2-4: done 2026-10-19 (1887e3ea..fe4f9953): subagents
   delegate down and a measured claim.
2a. 25.52 mechanical test-first evidence (orchestrator's proposal, 2026-10-19,
    not russ's words): the merge tool checks that each slice's tests fail at
    its first commit and pass at its last; after 25.49 items 2-4. Done
    2026-10-19 (81299351..d82f8168).
2b. 25.53 one run-a-program helper (orchestrator's proposal, 2026-10-19, not
    russ's words): `dcfs/fsck.cc` and `tools/process_runner` share one
    fork, exec, read-all and wait helper that returns Status, removing the
    duplicate 25.52's review found; the reinvented-helper class the backlog
    analysis named as the main leak. After 25.52 merges. Done 2026-10-19
    (75f49e8b..4d25bdb5).
2c. 25.54 dashboard upload survives a denied asset (orchestrator's proposal,
    2026-10-19, not russ's words): a denial stops further uploads, but the
    datasets whose assets succeeded are still batch-written and marked
    uploaded, and the denied ones are reported. Done 2026-10-19 (05008e7f,
    by Gemini via foreman; orchestrator review, no findings).
2c1. 25.59 `plan.json` in `dashboard_lanes.py`'s `DATASETS` (orchestrator's
    proposal, 2026-10-19, not russ's words): the step-order dataset never
    reached the dashboard. After 25.54's position; none. Queued.
2d. 25.55 non-backing fds read door-free (orchestrator's proposal, 2026-10-19,
    not russ's words): the 25.53 review's question. Folded into 25.57
    (2f); do not start it on its own.
2e. 25.56 refusal tests for `qemu_test.bzl` (orchestrator's proposal,
    2026-10-19, not russ's words): each `fail(...)` gets an analysis test,
    found by the 5.18 review. Done 2026-10-19 (afe0b169..5420d7c4).
2f. 25.57 the door moves to `backing::` (russ, 2026-10-19; supersedes 25.55):
    the door-guarded wrappers become CamelCase `backing::` functions in
    `dcfs/backing.h`, the thin `syscalls::` wrappers own the man-page names
    (`read_own` becomes `read`), and the enforcement is retargeted with a
    shrink-only allowlist for dcfs's own fds. Before 25.41. Not started.
2e1. 25.58 (done 2026-10-19, 57bb615e..99fdde5c) CamelCase function names
    enforced (orchestrator's proposal, 2026-10-19, not russ's words):
    `readability-identifier-naming` gets the
    options `docs/style.md` `rule-function-names` needs, the syscall-wrapper
    exception is mechanical, and existing violations are fixed or
    shrink-only allowlisted. Before 25.57, so its renames land under
    enforcement. Merged.
2e2. 25.60 `test_first_tool` counts matcher fixtures as tests (orchestrator's
