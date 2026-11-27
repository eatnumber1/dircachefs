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
index_text: Command output quoted in a committed document is a byte-exact excerpt of a capture file committed beside it, in a fence whose info string is capture=PATH, never retyped; a Bazel capture records whether each test ran or was cached (Main, 2026-11-06, F597); russ, 2026-11-27, row F1250: "One test capture per change" (Church's reading: of the captures that run Bazel tests, at most one failing capture per tests-only commit, one if the change has none, and one passing capture at the landing tip).
---

**Command output quoted in a committed document is copied, byte for byte,
from a capture file committed beside it, and never retyped** (Main,
2026-11-06, `docs/plan/followups/F597.tsv`: "removes evidence retyped or
fabricated findings"). This covers every Markdown file under `docs/`: output,
diffs, tracebacks, test summaries and timings. A report that is not committed
quotes its capture or names its path, and pastes nothing from memory.

- **The capture.** Made by `tee` or by the capture helper, never by hand.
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
  commits (one if it has none), and at most one passing test capture, made
  at the tip that lands; not a capture per review round. A slice's
  tests-only first commit
  ([reviewed slices](/docs/rules/process/reviewed-slices.md) 5a.1) and
  each one a fix round adds on top (3a) has its one failing capture; a
  change with no tests-only commit that still quotes a failing run (a test
  strengthened against a recorded mutation, 4a, or a note that reproduces
  a failure) has one. A change that quotes no test output commits none. A
  passing capture made at an earlier tip is deleted, or replaced by the
  landing tip's run; a block that quoted it is deleted with it, since a
  marker must name a committed capture. Why: reviewed slices 3a. A check
  that counts the test captures a change adds, by their headers' exit
  status, is row F1252 of `docs/plan/followups/`; that the passing run was
  made at the landing tip is not in the header and stays with reviewers,
  as does the rest until the check lands.

Why: Brooks's S1 worker retyped command output into its report. A quoted
diff was not the patch it applied and named a symbol that does not exist; a
traceback named another lane's output base; cached test results were shown
as fresh runs. A capture taken by a tool and quoted by marker can be
checked, and retyped text cannot. `evidence_from_captures` in
`tools/repo_shape.py` compares each marked block with the body of its
capture; reviewers enforce the rest: the unmarked-output clause and the
one-capture clause above.
