# Working on dcfs

Rules for anyone changing this repository, human or agent. `README.md`
explains what dcfs is; `docs/design.md` explains how it works; the plan
is `docs/plan/README.md` (one file per phase in `docs/plan/phases/`).
Rules marked "(from phase N)" take effect when that plan phase lands.
<a id="rule-rule-index"></a>
Every ratified rule has one line, with russ's words, the date and a link to its
reasoning, in one of the topic indexes under `docs/rules/` (russ, 2026-10-18:
"make AGENTS.md the complete index", then "multiple 'roles'": AGENTS.md says
which index to read in which case). This file holds only what every task needs.
`tools/repo_shape.py` fails when a rule marked in `AGENTS.md`,
`docs/design.md`, `docs/licenses.md`, `docs/plan/process.md`,
`CLAUDE.md`, `OPENCODE.md` or `docs/plan/orchestrator.md` is in no index, or an
index links to a marker that is gone. To add a rule: write it and its reasoning
where it belongs, put an anchor `<a id="rule-NAME"></a>` on it, and add a
line to the one index it belongs to. A style rule is instead one file,
`docs/rules/style/NAME.md`, with front matter (`tools/rules_gen.py` lists the
keys); `bazel run //tools:rules_gen -- --write` writes `docs/style.md` and the
generated indexes from the rule files, and `tools/repo_shape.py` fails on a
rule file without front matter, a `mechanized:` naming no real check, a rule
in no index and a generated file that is stale.

<a id="rule-rules-homed-once"></a>
A rule is homed once. `.claude/agents/*.md` name the indexes each role always
reads and restate no rule; they, `.claude/skills/**/*.md` and `CLAUDE.md` carry
no "russ, 20NN-" attribution beyond the role-only ones counted in
`tools/repo_shape_attributions.txt`: move the rule to its home with a marker
and point to it.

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
  [process](/docs/plan/process.md#rule-bazel-kvm))
- **Root is required.** dcfs runs as root; there are no unprivileged
  fallbacks. ([design](/docs/design.md#rule-root-required))
- **Warnings are errors**, and clang-tidy's findings are errors.
  ([style 1.1](/docs/rules/style/warnings-are-errors.md))
- **Never lower the coverage baseline.** Only ever increase it (russ,
  2026-10-11). ([style 2](/docs/rules/style/never-lower-coverage.md))
- **Follow `docs/style.md`** and run `bazel test --config=fast //tools/...` on
  your own diff before you report.
  ([process](/docs/plan/process.md#rule-agent-runs-style-checks))
- **Never push, publish or send anything outside the repository** unless the
  maintainer asks. ([process](/docs/plan/process.md#rule-never-push))
- **Commit subjects start with the plan step**, e.g. `3.2: third_party/linux:
  build the pinned kernel with Bazel`, and end with a Co-Authored-By trailer
  naming the model that wrote the commit.
  ([style 7](/docs/rules/style/commit-subject.md))
- **Delegate menial chunks to Gemini through foreman**, by the
  `dcfs-foreman` skill (`.claude/skills/dcfs-foreman/SKILL.md`), never a bare
  `agy -p`; a step report has a `Delegated:` line (reviewers: only if they
  delegated).
  ([process](/docs/plan/process.md#rule-delegate-down))
- **Stop and report on a permission denial**; do not work around it.
  ([process](/docs/plan/process.md#rule-stop-on-denial))

## Working in this repository

- <a id="rule-repo-is-the-notebook"></a>
  Do the work in this repository: plan, notes and logs go under
  `docs/plan/`, not in session scratch space or personal memory.
- <a id="rule-lane-checkouts"></a>
  Lane checkouts for agents: `~/Sources/dircachefs/lanes/lane-N`
  (N = 1 to 8, gitignored; `docs/plan/process.md`). Do not use the agent
  tool's worktree isolation; use the lanes.
- Run Bazel with access to `/dev/kvm` and `bazel shutdown` first when
  switching: see [process](/docs/plan/process.md#rule-bazel-kvm).
- <a id="rule-no-polling-loops"></a>
  Polling loops are only banned in checked-in code. Agents may use polling
  loops while working on a change (russ's words). What stays forbidden is
  leaving an orphaned background loop: one that outlives its run, or whose
  pattern matches its own command line (`while pgrep -f ...; do sleep`,
  `until grep -q MARKER log; do sleep`), since the marker never arrives once
  the run it waits for dies. About 90 such orphans were found on 2026-10-07.
- <a id="rule-no-pkill-self"></a>
  Never `pkill -f` / `pgrep -f` with a pattern that also appears in your
  own command line: it matches (and kills) your own shell. Prefer
  `pgrep -f '^bazel\(name\)'` anchored patterns or kill by PID.
- <a id="rule-cd-into-lane"></a>
  Agents' shells start in the main checkout. An agent must `cd` into its
  lane at the start of every command; a forgotten `cd` once left a
  downloaded fakeroot source tree in the main checkout (2026-10-05). A Bazel
  command run from the main checkout starts a server there and builds the
  wrong tree (2026-10-06).
- <a id="rule-read-the-docs"></a>
  Read the docs before using a new thing: a tool, a CLI flag, an API, a
  service or a library you have not used here before (russ, 2026-10-23:
  "let's make it standing practice to 'read the docs' before starting to
  use a new thing"). Cite what you read where you use it, and learn by
  trying only what the docs leave open.
- <a id="rule-commit-to-main"></a>
  Commit to `main` at sensible points without asking (russ, 2026-10-05);
  subagents commit on their step branches. Never push.

## Read before you start

Read the indexes for your kind of task.

| Your task | Read |
|---|---|
| A change under `dcfs/`, `bench/` or `tools/` | [code](docs/rules/index-code.md), [style](docs/rules/index-style.md), [tests](docs/rules/index-tests.md) |
| Writing, changing or running a test | [tests](docs/rules/index-tests.md), [style](docs/rules/index-style.md) |
| The write-through protocol, identity, recovery, cancellation or `formal/` | [protocol](docs/rules/index-protocol.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| Docs, Bazel files, shell, Python or a commit message | [style](docs/rules/index-style.md) |
| Running commands on russ's machine (kvm, `bazel shutdown`, polling loops, `pkill -f`, zsh noclobber, `cd` into the lane, Docker is production) | [process](docs/rules/index-process.md) |
| Dispatching, reviewing, merging, plan or bookkeeping work | [process](docs/rules/index-process.md) |
| A style review (`dcfs-style-reviewer`) | [style](docs/rules/index-style.md), [code](docs/rules/index-code.md), [tests](docs/rules/index-tests.md) |
| A review by `dcfs-reviewer` | all five |

The indexes: [code](docs/rules/index-code.md),
[style](docs/rules/index-style.md), [tests](docs/rules/index-tests.md),
[protocol](docs/rules/index-protocol.md),
[process](docs/rules/index-process.md).
