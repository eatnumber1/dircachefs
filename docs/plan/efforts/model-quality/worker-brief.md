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
- Test first: a tests-only commit with a "Failing first:" section, then the
  change ([test first](/docs/rules/style/test-first.md),
  [commit body](/docs/rules/style/commit-body.md)); subjects start with
  the row and stay within 72 columns
  ([commit subject](/docs/rules/style/commit-subject.md)).
- Test logs are readable; quote the lines; never copy them into the lane.
  To keep a log, capture the run with a redirection at test time into
  `.review/`
  ([evidence from captures](/docs/rules/process/evidence-from-captures.md),
  [worker-readable scratch](/docs/rules/process/worker-readable-scratch.md));
  how to read one is in [quiet output](/docs/rules/process/quiet-output.md).
  Two F1009 workers stopped on 2026-11-17 when a guard refused their `cp`
  of a log out of `bazel-testlogs`; Main asked, the same day, to put that
  line "into your screen and worker brief template once, not per run".
- Stop on a permission denial and report it
  ([stop on denial](/docs/rules/process/stop-on-denial.md)).
- Run the coder checklist before the report
  ([coder checklist](/docs/rules/checklist-coder.md)).
