---
id: rule-evidence-from-captures
kind: local
mechanized: none
audience: [author, orchestrator, style-review]
strength: rule
section: evidence-from-captures
order: 10
layout: block
slice: [evidence]
title: Quoted evidence comes from a committed capture
index: process
index_order: 145
index_text: Command output quoted in a committed document is a byte-exact excerpt of a capture file committed beside it, in a fence whose info string is capture=PATH, never retyped; a Bazel capture records whether each test ran or was cached (Main, 2026-11-06, F597); russ, 2026-11-27, row F1250: "One test capture per change" (Church's reading: of the captures that run Bazel tests, at most one failing capture per tests-only commit; none for a change with none, Main's ruling of 2026-12-01); no passing capture whose tests are all ones land's presubmit runs is committed (russ, 2026-12-02, row F1327: "Ok to dropping the committed passing capture"); that passing captures already committed stay is the Concierge's reading, and that a change may still commit one passing capture whose tests include one the presubmit does not run is Church's reading and Main's ruling (2026-12-03, row F1327); a run that backs another claim the change states (a diagnostic run, a mutation red), its header marked purpose: diagnostic, is not counted, and evidence is never deleted to satisfy the count (Main's reading and ruling, 2026-12-01, row F1332).
---

**Command output quoted in a committed document is copied, byte for byte,
from a capture file committed beside it, and never retyped** (Main,
2026-11-06, `docs/plan/followups/F597.tsv`: "removes evidence retyped or
fabricated findings"). This covers every Markdown file under `docs/`: output,
diffs, tracebacks, test summaries and timings. A report that is not committed
quotes its capture or names its path, and pastes nothing from memory.

- **The capture.** Made by `tee`, never by hand, save the marking of an old
  capture below; a capture helper is to come by row F1351, which was not on
  main on 2026-12-03.
  Its header records the command, the working directory, the exit status and
  the date. A Bazel test capture also keeps Bazel's own per-target lines in
  its body, which say whether a test ran or was served from the cache
  ("(cached) PASSED"); no header field says it.
- **Where it lives.** `docs/plan/notes/NAME/captures/` for a note
  `docs/plan/notes/NAME.md`; beside any other document in a `captures/`
  directory of its own.
- **The marker.** A fenced block whose info string is `capture=PATH`, PATH
  relative to the repository root. A fence marked `capture=PATH` needs no
  language; the marker declares the block as output. Its lines are one run of
  consecutive lines of that capture, unchanged; a second excerpt is a second
  block.
- **Unmarked output.** Quoted output with no marker is a review finding. The
  check reads only marked blocks, so it needs no baseline for older
  documents.
- **One test capture per change** (russ, 2026-11-27: "One test capture per
  change"; row F1250; Church's reading, 2026-11-27, not russ's words, from
  Main's statement of the proposal). A test capture is one whose
  `command:` runs Bazel tests (`bazel test` or `bazel coverage`, the
  commands whose captures keep Bazel's per-target lines, above). A change
  commits at most one failing test capture for each of its tests-only
  commits; not a capture per review round. Why: reviewed slices 3a. It
  commits no passing capture whose tests are all ones land's presubmit
  runs, the small and medium tests not tagged `manual`
  (`tools/agents/merge_lane.py:presubmit_tests`): that is russ's ruling
  (russ, 2026-12-02, relayed by the Concierge, row F1327:
  "Ok to dropping the committed passing capture", to the Concierge's
  proposal that land's presubmit already shows that the tip that lands
  passes, so a committed passing capture proves nothing land does not). A
  large, enormous or `manual` test, such as an xfstests batch, is not run
  by the presubmit, so the premise does not reach it: a change may commit
  one passing capture whose tests include such a test, as the clause
  allowed before row F1327, since nothing else shows that they passed
  (Church's reading and Main's ruling, 2026-12-03, row F1327). A capture
  run again after a split stands in for the one it replaces, which
  stays, in both counts ([reviewed
  slices](/docs/rules/process/reviewed-slices.md) 3a, row F1407). Of the
  tests-only
  commits, a slice's first
  ([reviewed slices](/docs/rules/process/reviewed-slices.md) 5a.1), each a
  fix round adds (3a), each a split adds (3a) may have its one failing
  capture; a change with no tests-only commit has none (Main's ruling of
  2026-12-01, row F1332: "after a split the count is simply one per
  tests-only commit ... If that makes max(1, N) unnecessary, drop it";
  that the runs below, which are not counted, cover every failing run the
  extra one allowed, so that the condition holds, is the author's reading,
  Church's, 2026-12-01). A change whose documents and commit messages
  neither quote nor name test output commits none.
  The limit is on captures of the change's own tests: a run that backs
  another claim the change states is evidence for that claim, committed
  as such, and not counted against it, and evidence is never deleted to
  satisfy the count (Main's reading and ruling, 2026-12-01, row F1332).
  Such runs are a diagnostic run behind a causal claim, such as a native
  run showing the same failure to blame a third party (Saltzer's fcntl18
  native run, the case row F1332 records), and a red run of a test
  strengthened against a recorded mutation (4a). Committed as such means
  its header, written by whatever makes the capture, marks it with header
  fields (Main's ruling of 2026-12-01, row F1332): the line
  `purpose: diagnostic`, and a line `backs: FILE`, where FILE is the
  tracked document that states the claim and cites the capture's path.
  The names are Main's example, which Hopper agreed fit the header; that
  `backs:` names a file, not a line, so that it never cites this
  repository by line, and that FILE cites the path were the author's
  reading (Church's), which Main confirmed on 2026-12-01 (row F1332: "Cite
  by path, and let the file cite the capture").
  A capture committed before these fields existed that backs another
  claim may be marked by hand: one commit on top adds the two header
  lines, changes no captured line, and its body names the files and says
  that exactly those two lines were added to each header. That is
  marking, not editing, and the one exception to a header written by
  whatever makes the capture (Main's ruling of 2026-12-03, row F1332).
  Step 4's gates show that the tip that lands passes (reviewed slices
  5a.4), so a change says the tests its presubmit runs pass and commits no
  capture of that run. Passing captures already committed stay: evidence
  is never deleted, and russ's words ruled nothing on them (the
  Concierge's reading, 2026-12-02, row F1327). A check that
  counts the test captures a change adds, by their headers' exit status,
  is row F1252 of `docs/plan/followups/`, which also refuses a test
  capture whose path no `capture=` marker, no other line of the tip and
  no commit message of the change names, skips a capture marked
  `purpose: diagnostic`, checks that the `backs:` file of every marked
  capture, one the change adds or one at its base that it marks, is
  tracked and cites the capture's path, and refuses a commit that changes
  or deletes a capture present at the change's base in any way but adding
  those two header lines; reviewers enforce the clause until it lands.

Why: Brooks's S1 worker retyped command output into its report. A quoted
diff was not the patch it applied and named a symbol that does not exist; a
traceback named another lane's output base; cached test results were shown
as fresh runs. A capture taken by a tool and quoted by marker can be
checked, and retyped text cannot. `evidence_from_captures` in
`tools/repo_shape.py` compares each marked block with the body of its
capture; reviewers enforce the rest: the unmarked-output clause and the
one-capture clause above.
