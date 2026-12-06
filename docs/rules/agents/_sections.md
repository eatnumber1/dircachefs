# Working on dcfs

Rules for anyone changing this repository, human or agent. `README.md`
explains what dcfs is; `docs/design.md` explains how it works; the plan
is `docs/plan/README.md` (one file per phase in `docs/plan/phases/`).
Rules marked "(from phase N)" take effect when that plan phase lands.
<!-- rules: rule-index -->

<!-- rules: rules-homed-once -->

## Always

- **Test first.** Every bug fix and every behavior change starts with a test
  that fails on the current code. Show the failure, then fix. Never weaken a
  test to make it faster or to make it pass.
  ([style 2](/docs/rules/style/test-first.md))
- **Tests run in QEMU guests**, unit tests included; only checks that need
  neither root nor the kernel run on the host.
  ([style 2](/docs/rules/style/tests-in-qemu.md))
- **Everything goes through Bazel**, run with access to `/dev/kvm`.
  ([style 3](/docs/rules/style/everything-through-bazel.md),
  [process](/docs/rules/process/bazel-kvm.md))
- **Root is required.** dcfs runs as root; there are no unprivileged
  fallbacks. ([design](/docs/rules/design/root-required.md))
- **Warnings are errors**, and clang-tidy's findings are errors.
  ([style 1.1](/docs/rules/style/warnings-are-errors.md))
- **Never lower the coverage baseline.** Only ever increase it (russ,
  2026-10-11). ([style 2](/docs/rules/style/never-lower-coverage.md))
- **Follow `docs/style.md`** and run `bazel test --config=fast //tools/...` on
  your own diff before you report.
  ([process](/docs/rules/process/agent-runs-style-checks.md))
- **Never push, publish or send anything outside the repository** unless the
  maintainer asks. ([process](/docs/rules/process/never-push.md))
- **Commit subjects start with the plan step**, e.g. `3.2: third_party/linux:
  build the pinned kernel with Bazel`, and the commit's final trailer
  block includes a Co-Authored-By trailer naming the model that wrote the
  commit.
  ([style 7](/docs/rules/style/commit-subject.md))
- **Delegate menial chunks through foreman**, by the `dcfs-foreman` skill
  (`.claude/skills/dcfs-foreman/SKILL.md`), on the model the role chain's
  `pick` gives, never a bare `agy -p`; a step report has a `Delegated:` line
  (reviewers: only if they delegated).
  ([process](/docs/rules/process/delegate-down.md))
- **Stop and report on a permission denial**; do not work around it.
  ([process](/docs/rules/process/stop-on-denial.md))

## Working in this repository

<!-- rules: repo-is-the-notebook -->
<!-- rules: lane-checkouts -->
- Run Bazel with access to `/dev/kvm` and `bazel shutdown` first when
  switching: see [process](/docs/rules/process/bazel-kvm.md).
<!-- rules: no-polling-loops -->
<!-- rules: no-pkill-self -->
<!-- rules: cd-into-lane -->
<!-- rules: read-the-docs -->
<!-- rules: end-of-work-checklists -->
<!-- rules: commit-to-main -->

## Read before you start

Read the indexes for your kind of task. Authors read the
[authors' guide](docs/rules/authors-guide.md), generated from the rule files
(every rule, by section; `docs/style.md` is the same text on one page). Each
kind of reviewer reads the generated index of its audience,
`docs/rules/reviewer-<audience>.md`, which lists only the rules no check
enforces ([the checked ones](docs/rules/mechanized.md) are in a table). The
topic indexes below it are generated too, from the rule files' front matter, and
hold the rules of `docs/design.md`, `docs/plan/process.md`,
`docs/plan/orchestrator.md`, `docs/licenses.md` and `AGENTS.md`. For a section
of Google's guides that a rule file links,
`bazel run //tools:google_stubs -- <guide>#<anchor>` prints the pinned text.

| Your task | Read |
|---|---|
| Every task | [the project's philosophy](docs/philosophy.md) |
| A change under `dcfs/`, `bench/` or `tools/` | [authors' guide](docs/rules/authors-guide.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| Writing, changing or running a test | [authors' guide](docs/rules/authors-guide.md), [tests](docs/rules/index-tests.md) |
| The write-through protocol, identity, recovery, cancellation or `formal/` | [authors' guide](docs/rules/authors-guide.md), [protocol](docs/rules/index-protocol.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| Docs, Bazel files, shell, Python or a commit message | [authors' guide](docs/rules/authors-guide.md) |
| Running commands on russ's machine (kvm, `bazel shutdown`, polling loops, `pkill -f`, `cd` into the lane, Docker is production) | [process](docs/rules/index-process.md) |
| Dispatching, reviewing, merging, plan or bookkeeping work | [process](docs/rules/index-process.md) |
| Coordinating an effort as a foreman (messages to Main and to other foremen) | [foreman](docs/rules/index-foreman.md), [process](docs/rules/index-process.md) |
| A style review (`dcfs-style-reviewer`) | [style review](docs/rules/reviewer-style-review.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| A review by `dcfs-reviewer` | [correctness](docs/rules/reviewer-correctness.md), [protocol review](docs/rules/reviewer-protocol.md), and the [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md), [protocol](docs/rules/index-protocol.md) and [process](docs/rules/index-process.md) |
| A fact check of a doc, a comment or a citation (a cheaper model, an extra pass beside the correctness review: [reviewed slices](docs/rules/process/reviewed-slices.md) 5a.2) | [fact check](docs/rules/reviewer-fact-check.md) |
| A rules review of a rule change (the model `rule-rules-review` names) | [rules review](docs/rules/reviewer-rules.md), [the rules-reviewer checklist](docs/rules/checklist-rules-reviewer.md) and the [process](docs/rules/index-process.md) index |

The topic indexes: [code](docs/rules/index-code.md),
[style](docs/rules/index-style.md), [tests](docs/rules/index-tests.md),
[protocol](docs/rules/index-protocol.md),
[process](docs/rules/index-process.md),
[foreman](docs/rules/index-foreman.md). `index-style.md` repeats the style
rules of the authors' guide, line by line, plus the one rule of
`docs/licenses.md`; nobody reads it for a task.
