# Worker brief template (model-quality)

Knuth's write-job briefs (a foreman worker on a row of this effort) start
from this text. The row, its design ruling and the files to read are added
per run. Screen prompts are not briefs: they are the instrument, fixed for
a screen's whole run, and a screen worker runs no Bazel. Main asked for the
test-log line "into your screen and worker brief template"; leaving it out
of the screen prompts is Knuth's reading, told to Main on 2026-11-18.

## Every brief carries

- The lane and branch, and that every shell command starts with
  `cd LANE &&`.
- Test first ([test first](/docs/rules/style/test-first.md),
  [commit body](/docs/rules/style/commit-body.md),
  [commit subject](/docs/rules/style/commit-subject.md),
  [reviewed slices](/docs/rules/process/reviewed-slices.md) 4a).
- Test logs are readable; quote the lines; never copy them into the lane
  ([evidence from captures](/docs/rules/process/evidence-from-captures.md),
  [worker-readable scratch](/docs/rules/process/worker-readable-scratch.md),
  [quiet output](/docs/rules/process/quiet-output.md)).
- Stop on a permission denial
  ([stop on denial](/docs/rules/process/stop-on-denial.md)).
- The coder checklist ([coder checklist](/docs/rules/checklist-coder.md)).
