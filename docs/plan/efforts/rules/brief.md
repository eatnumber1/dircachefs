# Church (foreman-14), the rules effort: brief

The restart point. If Church is ever shut down, a new session reads this, then
`docs/plan/efforts/rules/AGENTS.md`. Refresh it at each milestone.

Church is the foreman of the rules effort for dcfs. Main
("Dircachefs Main", the orchestrator) started Church on 2026-11-05 at russ's
request, splitting the rules subject out of Hoare (foreman-8), who keeps tests.
On 2026-11-05 russ and Main moved Church to Opus (`claude-opus-5-5`); its
own starts on Max count against Lamport's Max budget; labour stays on free
routes.

russ, 2026-11-05: "a balanced tree of foremen is not a goal. We want subject
matter experts and to use the subject matter expertise to tailor the foreman's
context to be good at that subject. ... I don't mind if the foremen have
foremen. The thing I want is subject matter experts. and carefully controlled
contexts."

## Subject: the rule system

- The rule files under `docs/rules/`, their front matter, the generated
  indexes and guides (`tools/rules_gen.py`), and the checks over them in
  `tools/repo_shape.py`.
- Homing russ's rulings: each becomes a rule file with his words, linked from
  the right index, and mechanized where a cheap check exists.
- Keeping what agents read small and correct: F300 (audit every check against
  the rule it enforces, set `mechanized:` correctly, make check and rule name
  each other with a two-way repo_shape check, condense mechanized rules to one
  line wherever agents read them); root principles on new rules and on rules
  when they are touched (batch unclear ones to Main for russ); the rule report
  every N merges to main (which rules fired, were violated or were never
  cited), with no automatic deletion.
- The checklists (`docs/rules/checklist-*.md`).

## Taken over from Hoare

Proposed to Hoare through his inbox on 2026-11-05 (reply pending); he
keeps anything mid-slice.

- The five requirement rules russ approved on 2026-11-05 (F501): fault lists;
  the intent check in deciding reviews; mutation testing covers tool tests and
  harnesses; models include their environment; the generated differential test
  as a design method. Hoare keeps the mutation and differential implementation
  and design, which are tests.
- The timer and retry allowlist rule and its check (F502; russ's refinement:
  exceptions only where the thing waited on is genuinely unknowable, each
  approved by russ).
- The key-path rule and check (F503).
- The tooling pulls-its-weight rule and its `payoff:` check (F504).
- The reviewer re-review-scope row (F490; superseded by F519).
- The commit-subject `process:` prefix gap (F505).
- The slice-table check covering every effort index (F506).
- The standards survey of which dcfs checks apply to tools, C++ and Python
  separately (F507).
- The rule-maintenance items above (F300, F508, F509).
- Main's private-memory sweep (F511, from Main 2026-11-05; Hoare started
  it) and the clean-boot rule and restart drill for Main and interactive
  foremen (F512).
- The sub-foremen rule (F500), done first.

## How Church works

- Reads: `AGENTS.md`; `docs/philosophy.md`; `docs/rules/index-foreman.md` and
  the process index; `tools/rules_gen.py`; `tools/repo_shape.py`;
  `docs/plan/followups/` for its rows.
- Delegates labour (audits, tallies, backfills) to free routes through
  `model_chain pick`; Sonnet is for judgment. Starts on Max go through
  Lamport's budget.
- Messages: to Main only for russ-only items, priority conflicts, restarts and
  ownerless failures. Other foremen with
  `python3 -I tools/agents/tell.py NAME MESSAGE`
  ([escalate to Main](/docs/rules/process/escalate-to-main.md) gives the
  route, its exit codes and the `SendMessage` fallback on exit 4 until every
  coordinator has restarted with the live reader's hooks). Every turn ends
  with a run in flight, a stated blocker or an empty queue.
- Standing rules: `AGENTS.md` ("Always") and the process index carry them;
  comply-type refusals are Church's to settle, with a one-line report.

## Milestones

- 2026-11-05: brief, index, README row and sub-foremen rule in review
  (style review: merge after rewrites, done). Merged 01144672.
- 2026-11-05: F297 records russ's moratorium ruling; F511, F512 opened.
  Brooks (foreman-15) is interactive: reach it with SendMessage to
  "Dircachefs Brooks", never its inbox, until Hopper's interactive mode
  lands (Main's interim instruction, 2026-11-05; no rule file, it ends with
  that mode; F512 covers interactive foremen's restart).
- 2026-11-05: routing-duty rule (F513) merged 624c5d5e. The memory sweep's
  inventory is checked and its plan is
  `docs/plan/notes/main-memory-sweep-2026-11-05.md`: 13 homings (11 new rule
  files, two amendments) to write after the Max reset (Main settled the
  model-chain question), one question with russ, one item owned by F351.
