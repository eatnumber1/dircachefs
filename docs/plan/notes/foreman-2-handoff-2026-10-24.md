# foreman-2 handoff, 2026-10-24 evening

foreman-2 (sub-orchestrator 2, Opus on Max) winds down at the orchestrator's
request with russ's approval; its queue goes to foreman-3. Every lane below is
a clone of `~/Sources/dircachefs` under `/tmp/opencode/`; fetch the branch
named into a repository lane (`git fetch /tmp/opencode/LANE BRANCH`). The
foreman prompts are `~/.cache/dcfs/foreman-prompts/so2-*.md` and the runs
`~/.cache/dcfs/foreman-runs/<name>/` (`summary.md`, `report.md`).

Two working rules learned today:

- An opencode foreman must be started from inside its lane until 25.134's fix
  is in every caller's foreman (it is on main: 77008bcf..0d22e6ab).
- A write run of the opencode backend cannot read outside its lane: put its
  inputs in the prompt.

## Still running

| run | lane, branch | run directory |
|---|---|---|
| 25.132 fix round (Sol) | `lane-25.99`, `step-25.132-fix` (uncommitted edits in progress) | `~/.cache/dcfs/foreman-runs/25.132-fix/` |
| 25.133 fix round (Sol) | `lane-25.127`, `step-25.133-fix` (uncommitted edits in progress) | `~/.cache/dcfs/foreman-runs/25.133-fix/` |

Each writes `summary.md` in its run directory when it ends. Neither has been
reviewed after its fix round.

## Queue

### 25.132 (F70): unsupported xattr names answer as the backing

- State: code done and checked, deciding review asked for fixes; fix round
  running (above).
- Branches in `lane-25.99`: `step-25.132` (c59b0535, the first worker: tests
  and code in one commit), `step-25.132-fin` (8fc220e4 the same commit
  rebased, 9a043f17 test formatting), `step-25.132-fix` (the running round
  picks those two and fixes F1 and F2). The history has no tests-only first
  commit: the merge needs a recorded mutation instead (process 4a's ruling).
- Review (Sol, `25.132-review/report.md`):
  - F1, suspected: `dcfs/dir_cache_fs.cc:2755-2767` takes any ENODATA as
    proof a name prefix has a handler and applies it to every inode; a FIFO
    answering ENODATA for `user.` could make a regular file answer ENODATA
    where the backing answers EINVAL. Test the mixed sequence first.
  - F2: `docs/rules/design/_sections.md:1779-1780` says one backing get per
    distinct absent name; untrue once the bounded name set saturates
    (`dcfs/dir_cache_fs_test.cc:8351-8354`).
- Left: the fix round's result, a review of it by another family than Sol,
  `bazel test --config=fast //dcfs/... //tools/...`, merge.

### 25.133 (F86): foreman matches each reply to its message

- State: code done, test_first ACCEPTED (3c942f7d..de2eb6ca), foreman_test
  green (342) once 25.162 landed; deciding review asked for fixes; fix round
  running.
- Branches in `lane-25.127`: `step-25.133` (5365a071, cebf077d: the first
  worker), `step-25.133-fin` (3c942f7d tests, de2eb6ca code, 2ab4c6a9
  README), `step-25.133-fix` (the running round).
- Review (Sol, `25.133-review/report.md`):
  - R1: `tools/agents/foreman.py:1664-1677` (`close`, called at ~3290-3301)
    reads events after the last matching result as text; an unsolicited turn
    at shutdown reaches neither a `.jsonl` nor the unsolicited record.
  - R2: `tools/agents/foreman_test.py:3138-3144`, the merged-UUID test's fake
    gives only the expected answer, so taking the next result also passes.
- Left: the fix round's result, a Claude-family review (the code is Claude's
  and Sol's), merge.

### 25.105 (F15): every branch covered, slice 1

- State: done and fixed after the foreman's review; needs its deciding
  review, then merge. The prompt for it is written:
  `~/.cache/dcfs/foreman-prompts/so2-25.105-review.md` (Sol read-only).
- Branch `step-25.105` in `lane-25.104`, e1de39c6..6fbcb30e (cb5f0623 tests,
  98a39ae1 code, 557f06f8, 6bb1208b, f9c4fb54, 44e63ed9 tests, 67d9389a,
  f7c1edb5 seed, 6fbcb30e). test_first accepted 44e63ed9..67d9389a; run it on
  cb5f0623..98a39ae1 at merge.
- The seed (788 rows, 1112 untaken lines and branches, 33 files) comes from
  a full coverage run of f9c4fb54, 4 h 6 min under load (sha256
  6c162d21...615af0):
  `~/.cache/dcfs/coverage-25.105/coverage-f9c4fb54.lcov`.
  The CI step now gates (no `continue-on-error`); it has not run on a CI
  runner. No untaken poisoning branch was found. Coverage rose to lines
  97.70, branches 85.08 against the baseline 97.27/83.97: raising
  `dcfs/coverage_baseline.txt` is russ's (gated).
- Left: deciding review, merge, then F16 (burn the seed down by subsystem).

### 25.131 (F71): third-party macros exempt from const_local_value

- State: started under the narrow spec; the plan entry was widened (fe452cec,
  russ: "the const_local_value check should exempt code that comes in from
  third-party macros entirely").
- Branch `step-25.131` in `lane-25.97`: 9b0ae231 (fixtures for VLOG's own
  local), 05f15b7e (the narrow `absl_log_internal_verbose_level` exclusion).
  Both predate the widening.
- Left: replace the name exclusion with the general one (spelling location
  inside a macro defined outside the tree), a fixture showing a local an
  in-tree macro declares is still reported, the allowlist rows it frees (a
  whole-tree `//tools:style_checks_test` run: more than 30 minutes at load
  about 38; run it at lower load), `NoteXattrRace` in `dcfs/dir_cache_fs.cc`
  back to `VLOG(1)`, review, merge. Prompt to adapt:
  `so2-25.131.md`.

### F90: from-error does not classify ChatGPT Plus's limit

- State: open, not started. "opencode error provider.quota: The usage limit
  has been reached" exits 4; foreman-2 marked `openai/gpt-6.1-sol` by hand
  until 2026-10-24T23:24:24Z. Classify it and mark until the window's reset
  (`codex_meter.py`), test first.

### 25.72f (from sub-orch-gemini)

- State: not started by foreman-2. Branch `step-25.72f-g` in
  `/tmp/opencode/gl-2`, 24 commits over 128d7a9d, the last (ea84de24) WIP and
  untested; a bundle at `~/.cache/dcfs/gemini-runs/step-25.72f-g.bundle`; its
  handoff `docs/plan/notes/sub-orchestrator-gemini-handoff-2026-10-24.md`.
- ea84de24 edits `dcfs/escape.cc`, which the F30 burn-down has since changed
  on main (fe119805): expect a conflict there; keep main's escape.cc.
- Left: replay onto a fresh branch (foreman resets the branch it is given,
  F111), rebase, module tests and the full tools tier, review, merge.

### F30: the magic-number burn-down (25.97c's process)

- State: three files merged, decided per file (the measurement:
  `docs/plan/notes/site-decider-2026-10-24.md`): `dcfs/instance_lock.cc`
  ab46ffc3, `dcfs/mount_dcfs.cc` 9af23705, `dcfs/escape.cc` fe119805.
- How each file goes: a read-only decision run lists every site's name and
  cited source (prompt `so2-25.97c-file.md`, sites from
  `tools/agents/site_edit.py sites FILE` after the build its README names), a
  write run verifies and applies them and removes the file's allowlist rows
  (prompt `so2-25.72-file.md`; inline the decision report and any man page,
  since the run cannot read outside its lane), a review by another family
  checks each source (`so2-25.72-review-mount_dcfs.md` is the shape), merge.
  No tests-only commit (no behaviour change); `--no-history-check`.
- Left: the other files in `tools/style_checks_allow.txt`'s
  `cppcoreguidelines-avoid-magic-numbers` rows (largest:
  `dcfs/dir_cache_fs_test.cc` 208, `file_handle_test.cc` 46,
  `device_id.cc` 39, `metadata_cache_test.cc` 35, `device_id_test.cc` 34).
  The orchestrator ruled it is not held by russ's refactoring-tool hold.

### 25.103 (F2): no char * outside the libc calls

- State: slice 1 merged 6a06fd74 (the `char_pointer_string` matcher, on, 99
  allowlist rows, 183 sites). The sweep slices wait for 25.147 (russ: "Let's
  do this refactoring tool work before we do any more large-scale
  refactors."). Nothing in a lane.

### F86: see 25.133. F70: see 25.132. F71: see 25.131.

### F55: foreman's default run directory

- State: open, not started. `DEFAULT_FOREMAN_BASE` in
  `tools/agents/foreman.py` is a dead session's scratchpad; default to
  `~/.cache/dcfs/foreman-runs`, test first.

### Other open rows of foreman-2's

- F32: 25.108 merged (01564b5f..f5cd4c31); 25.107 (survivors answered
  before merge) not started.
- F88: `//tools:banned_symbols_test` and `//tools:repo_shape_test` time out
  at their 60 s limit under load about 30; not started.
- F16: after 25.105.

## Merged by foreman-2 today

25.97b, 25.99, 25.99c, 25.104, 25.10b, 25.103 slice 1, 25.124 (F8), 25.125
(F47), 25.97c slice 1, 25.127 (F44), 25.130 (F58), 25.109 (F33), 25.108,
25.134 (F89, F113), and the three 25.72 files above. The handoff log with
each hash is `~/.cache/dcfs/sub-orchestrator-2.handoff.md`.
