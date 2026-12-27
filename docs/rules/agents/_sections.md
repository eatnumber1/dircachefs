# Working on agents' habits

The root `AGENTS.md` is the process page. This file holds the rule files of
`docs/rules/agents/`, which no guide page includes.

<!-- rules: no-polling-loops -->
<!-- rules: no-pkill-self -->
<!-- rules: cd-into-lane -->
<!-- rules: read-the-docs -->

## Read before you start

Read the indexes for your kind of task. Authors read the
[authors' guide](docs/rules/authors-guide.md), generated from the rule files
(every rule, by section; `docs/style.md` is the same text on one page). Each
kind of reviewer reads the generated index of its audience,
`docs/rules/reviewer-<audience>.md`, which lists only the rules no check
enforces ([the checked ones](docs/rules/mechanized.md) are in a table). The
topic indexes below it are generated too, from the rule files' front matter, and
hold the rules of `docs/design.md`, `docs/plan/process.md`,
`docs/licenses.md` and `AGENTS.md`. For a section
of Google's guides that a rule file links,
`tools/bazel run //tools:google_section -- <guide>#<anchor>` prints the pinned
text.

| Your task | Read |
|---|---|
| Every task | [the project's philosophy](docs/philosophy.md) |
| A change under `dcfs/`, `bench/` or `tools/` | [authors' guide](docs/rules/authors-guide.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| Writing, changing or running a test | [authors' guide](docs/rules/authors-guide.md), [tests](docs/rules/index-tests.md) |
| The write-through protocol, identity, recovery, cancellation or `formal/` | [authors' guide](docs/rules/authors-guide.md), [protocol](docs/rules/index-protocol.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| Docs, Bazel files, shell, Python or a commit message | [authors' guide](docs/rules/authors-guide.md) |
| Running commands on russ's machine (kvm, `bazel shutdown`, polling loops, `pkill -f`, `cd` into the lane, Docker is production) | [process](docs/rules/index-process.md) |
| A style review (`dcfs-style-reviewer`) | [style review](docs/rules/reviewer-style-review.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| A review by `dcfs-reviewer` | [correctness](docs/rules/reviewer-correctness.md), [protocol review](docs/rules/reviewer-protocol.md), and the [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md), [protocol](docs/rules/index-protocol.md) and [process](docs/rules/index-process.md) |
| A fact check of a doc, a comment or a citation (a cheaper model, an extra pass beside the correctness review) | [fact check](docs/rules/reviewer-fact-check.md) |

The topic indexes: [code](docs/rules/index-code.md),
[style](docs/rules/index-style.md), [tests](docs/rules/index-tests.md),
[protocol](docs/rules/index-protocol.md),
[process](docs/rules/index-process.md). `index-style.md` repeats the style
rules of the authors' guide, line by line, plus the one rule of
`docs/licenses.md`; nobody reads it for a task.
