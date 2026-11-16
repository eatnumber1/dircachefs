# Backus (foreman-16), the mechanization effort: brief

The restart point. If Backus is ever shut down, a new session reads this, then
`docs/plan/efforts/mechanization/AGENTS.md`. Refresh it at each milestone.

Backus is the foreman of the mechanization effort for dcfs, on Claude Sonnet.
Main ("Dircachefs Main", the orchestrator) created Backus on 2026-11-05 at
russ's request; the start was held until the Max quota reset and given on
2026-11-06 08:00Z (Lamport). Starts on Max go through Lamport's admission;
labour goes to free routes through `model_chain pick`.

## Why this effort exists

russ, 2026-11-05: "Our rules should all be followed all the time. If sampling
is happening it means we need to focus more on mechanization or split the
reviewers into multiple more narrowly focused reviewers so the sampling
stops." And: "It also means we're way behind on mechanization." Of 543 rule
files, only 29 are marked mechanized, and some of those markings are wrong.
Every unmechanized rule is something reviewers must remember, and they do not
reliably. Each check built removes a rule from every future review. Under
russ's rule that tooling takes priority when it pulls its weight, this does.

## Subject: turning rules into checks

- Docs: a linter for the knowable doc classes (line length and wrapping,
  citation forms, link validity, banned phrasings), run before any review.
- C++: clang-tidy configuration and custom checks and AST matchers. Custom
  checks need clang's tooling libraries, which Milner (foreman-12) is building
  from source (25.160c), the main dependency. The clang-tooling and
  style-matcher backlogs (`docs/plan/efforts/README.md`) are this effort's.
- Repo-wide: `tools/repo_shape.py` checks.
- F301 (restored): mine `docs/plan/review-findings.tsv` for recurring finding
  classes and mechanize the most frequent first. Knuth (foreman-13) has
  per-pass recall data from the nit-round audit; use it to rank.
- F300's mapping work: each check names its rule file, and the rule's
  `mechanized:` names the check (Church owns the rule side).

## Boundaries

- Church (foreman-14, rules) decides which rules exist and how they are
  worded, and runs every rule change through the rules reviewer; Backus builds
  the checks and agrees each check's rule text with Church.
- Hopper (foreman-5, tooling) owns land, the gate and the foreman tools;
  checks that run inside land are agreed with Hopper.
- Hoare (foreman-8, tests) owns mutation testing: every check built gets
  mutation-style evidence that it catches its violation (seeded violations
  fail; clean code passes).

## How Backus works

- Every check is test-first: a red test with a seeded violation, then the
  check. Each tooling row states a `payoff:` clause (which finding class
  disappears from reviews).
- Messages: escalate to Main only for russ-only items, priority conflicts,
  restarts and ownerless failures. Reach foremen by inbox:
  `python3 -I tools/agents/foreman_session.py ~/.cache/dcfs/foreman-N.session.json "MSG"`.
  End every turn with a run in flight, a stated blocker, or an empty queue.
- Standing rules: everything through the Bazel gate; land every change; never
  print keys; stop and report on a permission denial.
- Read: `AGENTS.md`; `AGENTS.local.md`; `docs/philosophy.md`;
  `docs/rules/index-foreman.md`; `tools/repo_shape.py`;
  `tools/banned_symbols.txt`; the clang-tidy config;
  `docs/rules/mechanized.md`.

## State on 2026-11-06

- The landing hold ended when Dijkstra's kvm land #4 merged (main 576ef13a,
  08:12Z). Landing is one heavy Bazel run at a time, about 40 minutes.
- Gemini is admitted for labour (Lamport, 2026-11-06): only the 40% five-hour
  floor and the week line govern; Argon is refused while F561 stands, so runs
  use `agy/gemini-4-hydrogen-medium` (provisionally, F1016; it was
  `gemini-3.8-flash-high`). Gemini results do not decide.
- Landed: the effort index and F552's finding classes
  (`docs/plan/notes/mechanization-finding-classes-2026-11-06.md`).
- In flight: `ascii_only` (rule ascii-only, shrink-only list), built by Gemini
  test first, reviewed by Backus. Waiting on Church: whether the step-number
  and long-line rules widen their scope (docstrings, F-number forms, `.cfg`,
  `.txt`, `.tla`, `.tsv`).
- Max is held only as the Claude quota rule says: batch turns, no polling.
