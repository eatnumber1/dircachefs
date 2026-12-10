# Rule mechanization: inventory and plan

Written by: Claude Opus 5.5 (Dircachefs Mechanization), 2026-12-10, from six
read-only passes over `docs/rules/` at main b44f043ad, one per slice of the
files. Scope, russ's words (2026-12-10): "turn the advice in docs/rules/ into
build-failing checks, or propose alternative mechanizations or rephrasings. Do
not delete rules without approval from me".

`inventory.tsv` has one row for each of the 609 rule files: its class, the
surviving check that enforces it, the proposed check, the risk of the check
failing good code, and a note. The readers checked each named `mechanized:`
check against the tree; no row has been built or run yet.

| Class | Files | Meaning |
|---|---|---|
| checked | 75 | a surviving check enforces the rule as written |
| partial | 105 | a check enforces part; the row says what the rest needs |
| checkable | 141 | a build-failing check could enforce it as written |
| reword | 30 | checkable once rephrased; the row gives the rephrasing |
| advice | 118 | needs judgement no check can make |
| background | 41 | states no requirement |
| moot | 99 | governs only the process dropped on 2026-12-10 |

232 of the 609 are the pinned Google guide sections; 90 of them are
checkable, mostly Python and shell rows of little value while Python is frozen
and the shell list only shrinks.

## Gaps the reset opened

Four protections on AGENTS.md's page lost their enforcement with the land
tool, which was their only caller; the tools themselves survive:

- Test first: `//tools:test_first_tool`.
- The coverage baseline never drops: `//tools:gated_files_tool` refused a
  lowered `dcfs/coverage_baseline.txt`. CI's `coverage_gate.sh` still fails
  on a drop below the baseline, not on a lowered baseline.
- No test is weakened: `//tools:weakens_tool`.
- The approved lists (`approved_macros.txt`, `approved_binaries.txt`) are
  checked against the tree, but edits to the lists are unguarded.

## Plan, in order

1. History gate (russ agreed for coverage and weakening, 2026-12-10). A
   check that compares a change with main cannot be a hermetic Bazel test,
   which sees one tree. One script runs the three tools above over
   `main..tip`, from a `reference-transaction` hook in the main checkout
   (refusing to move `main`) and from a CI job over the pushed range. Every
   tree-only part goes in Bazel tests instead.
2. Approved settings list (russ agreed, 2026-12-10). A test lists the
   `ABSL_FLAG` definitions, `dcfs.*` mount options and `getenv` reads in the
   shipped binary's dependencies and fails on any not in the list.
3. Host tests reach no kernel layer (russ agreed, 2026-12-10). A Bazel
   query test that a test which is not a QEMU test depends on none of
   `//dcfs:syscalls`, `//dcfs:backing_syscalls` or the fuse library, with an
   approved list for exceptions. This follows AGENTS.md's "in QEMU guests
   where they need root or the kernel", not the old "unit tests included".
4. Checks written but not gating: move `repo_shape:waiting_loops` from
   `PENDING_CHECKS` into `CHECKS` with a list of current sites that only
   shrinks; make the report-only matchers `pointer_without_nullability`,
   `status_dropped`, `status_uninitialized` and `door_twin_call` fail.
5. Product invariants: `BackingDoor()` returns kInternal while the database
   has an open transaction or live statement (no-txn-across-syscall); a test
   that no first-party `#define` or `struct` copies a name from the pinned
   UAPI headers (no-uapi-copies); `ABSL_FLAG` only in `main.cc` and
   `*_main.cc` (flags-in-main-only; `dcfs/mount_dcfs_test.cc` breaks it today).
6. C++ build checks: Bazel's `parse_headers` for self-contained headers; a
   header-guard scan matching each path; `-Wexit-time-destructors` and
   `-Wglobal-constructors` outside tests.
7. Front matter: about 20 rules say `mechanized: none` though a check
   enforces them, and about 12 name a check that is gone or report-only. The
   rows say which; correcting the field is a rephrasing, not a deletion.

## russ's decisions, 2026-12-10

- `style/shell-script-length.md` is deleted ("Drop the shell-script-length
  rule. We should not be adding new Python.").
- The guest kernel moves to 6.12, the minimum supported kernel, after the
  switch to Debian ("After we switch to Debian, we can move the testing to
  6.12"); the check that the guest runs the minimum waits for that.
- Both TODO forms are allowed for now, `TODO(user):` and
  `TODO: <bug link> - <text>` ("Allow both TODO comment formats for now").
  No change is needed: the pinned clang-tidy 22.1.8's
  google-readability-todo accepts both under either of its `Style` values
  (`Hyphen`, the default, and `Parentheses`) and flags only a TODO with
  neither a name nor a link; tried on a probe file, 2026-12-10.
- Approved: the history gate for coverage and weakening, the approved
  settings list and the host-test kernel-layer check (plan items 1 to 3).

## Open for russ

- The 99 moot rows: kept, as the scope says. Some still protect the machine
  (lane clones, worker scratch, permission gates); their rows say so.
