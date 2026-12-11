---
id: rule-russ-gated-files
kind: local
mechanized: [//tools:gated_files_test, //tools:history_gate_test]
audience: [orchestrator]
strength: rule
section: russ-gated-files
order: 10
layout: block
title: Russ gated files
index: process
index_order: 110
index_text: Files that change only by russ's ruling (`tools/gated_files.txt`: the macro allowlist, the binary-blob list) do not merge without his words in a `Russ-approved:` line of the merge record, which the orchestrator copies from his answer and never writes before he gives it (russ approved 2026-10-19: "ok").
---

   4c. **Files that change only by russ's ruling** (russ approved 2026-10-19:
      "ok", to the orchestrator's proposal; step 25.62). A file whose own text
      or ratified rule says only russ may change it is listed in
      `tools/gated_files.txt`, with that rule, and a branch that changes one
      does not merge without his words in the merge record. Today:
      `tools/approved_macros.txt` (`rule-macros-discouraged`: a new macro
      needs his approval), `tools/approved_binaries.txt`
      (`rule-no-binary-blobs`: no binary blobs without his permission, russ,
      2026-10-21),
      `tools/repo_shape_absl_macros.txt` (its header: the list only grows if
      he rules a case in) and the list itself, which is gated whatever it
      lists, so a branch cannot take a file off it. The tool reads the file,
      not this paragraph (one line per path and rule, which a program parses
      without guessing at prose); if the two differ, the file is what is
      enforced and this paragraph is corrected. A file joins the list
      only when its own text or a rule already says only russ changes it;
      anything else is proposed to him first.
      The record is a line in a commit message of the range,
      `Russ-approved: PATH (russ, YYYY-MM-DD: "HIS WORDS")`, one per file, at
      the start of the line, with the date of his answer and what he wrote,
      quoted. A standing ruling counts when its words cover the change (the
      internal helpers of an approved macro, `rule-macros-discouraged`). The
      coverage baseline is not on the list: a raise merges without his words
      under the check of
      [the coverage baseline rule](/docs/rules/process/coverage-baseline.md),
      which the same tool makes. At merge the orchestrator runs, in the lane
      with the branch,
      `bazel run //tools:gated_files_tool -- --first=<the branch's first commit> --last=<its tip>`
      (`tools/agents/README.md`, "gated_files_tool"), over the whole branch
      (an approval may sit in a later slice than the change). Exit 0: no gated
      file changed, or each has its line, and the baseline is unchanged or
      raised to a cited run. Exit 3: the report names each gated file and the
      commit that changed it; the orchestrator does not merge, asks russ and
      quotes the file and the change, and when he answers adds the line with
      his words to the branch (`git commit --allow-empty`, subject
      `25.N: russ approved PATH`) and runs the tool again. A refusal that names
      the baseline is not his to answer: the branch lowers a value or raises
      one with no cited run, and its author fixes that. Any other exit is no
      verdict. The approval commit itself reaches `main`, since
      `tools/agents:land` fast-forwards over the branch's commits and never
      squashes them (`tools/agents/merge_lane.py:merge_lane`); this follows
      from [reviewed slices](/docs/rules/process/reviewed-slices.md) 4a as
      Main had it on 2026-11-28 (row F1253), which dropped the per-slice
      squash.
      The tool cannot tell his words from invented ones. So the line is the
      orchestrator's, copied from what russ wrote in this conversation, never
      paraphrased and never written before he answers; a worker or subagent
      never writes one, and a reviewer treats a line it cannot trace to his
      message as a finding.
