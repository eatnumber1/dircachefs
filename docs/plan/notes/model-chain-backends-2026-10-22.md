# Model chains naming foreman backends (survey)

2026-10-22 (yubaba, queue job G). Survey of how
`tools/agents/model_chain.py` and the chain format could name a
foreman backend, and how the availability marks would apply to the
subscription weekly quotas. No code in this note.

## What model_chain.py knows today

- A chain entry is `provider/model#variant`
  (`MODEL_SPEC`, `model_chain.py:42`); the provider is the part
  before the first `/` (`provider_of`, `model_chain.py:325-326`).
- The roles are the eight in `ROLES` (`model_chain.py:24-33`);
  `pick` prints the first available entry
  (`cmd_pick`, `model_chain.py:425-451`), and the orchestrator
  passes line 1 as `model:` in the dispatch
  (`docs/plan/orchestrator.md:187-195`). Every entry today is
  therefore an OpenCode model name.
- Availability marks are keyed by provider, `provider/model` or the
  full spec, each with an `until` (a time, or null for until
  cleared) and a reason (`Availability`, `model_chain.py:329-402`;
  `parse_when`, `model_chain.py:145-163`). `from-error` marks from
  error text (`ERROR_PATTERNS`, `model_chain.py:54-108`;
  `cmd_from_error`, `model_chain.py:502-523`). The free-cap row
  marks the provider until midnight because the free models share
  one daily cap (`model_chain.py:55-67`).
- The chain file is each user's own, outside the repository
  (`chains_path`, `model_chain.py:166-173`); the example is
  `tools/agents/testdata/model_chains.example.toml`.
- `[providers]` maps a provider to `free`, `local` or `paid`
  (`PROVIDER_KINDS`, `model_chain.py:35`; the check,
  `model_chain.py:277-288`). The kind only gates `from-error`'s
  local check (`model_chain.py:517-519`) and `show`'s display
  (`model_chain.py:454-471`).

## What a foreman entry has to name

A foreman run is (route, model, effort):

- Route: the claude CLI or the agy CLI. `choose_backend`
  (`foreman.py:126-133`) decides by the model name
  (`CLAUDE_MODEL_ALIASES`, `foreman.py:43`, or a `claude-`
  prefix); `--backend claude` without `--single` is refused
  (`foreman.py:1300-1303`).
- Model: agy takes the model name (default
  `gemini-3.8-flash-medium`, `foreman.py:31`); claude takes an
  alias or a `claude-` name.
- Effort: `--effort` is claude only (`foreman.py:1267-1272`; the
  check, `foreman.py:1304-1305`). The agy level is inside the
  model name (`gemini-3.8-flash-medium`); the claude level is the
  `--effort` flag.
- The same underlying model can be reached two ways with two
  meters: the claude CLI spends the subscription
  (`tools/agents/README.md:392-393`: "a Claude subscription cannot
  be spent through the API; the `claude` CLI is how it is spent"),
  OpenCode spends paid API credits. The entry has to name the
  route, not only the model.

## Options for the entry format

Option A: a `foreman:` route prefix, as in
`foreman:claude/haiku#high` or
`foreman:agy/gemini-3.8-flash-high`.

- `MODEL_SPEC` (`model_chain.py:42`) allows no colon in the
  provider part; such an entry is rejected by the `_model_list`
  check (`model_chain.py:235-245`). The regex has to widen.
- `provider_of` (`model_chain.py:325-326`) would return
  `foreman:claude`; a mark on that key covers every claude entry
  (`blocking`, `model_chain.py:388-402`), and `[providers]` would
  list `foreman:claude` (`model_chain.py:277-288`).
- `pick` (`model_chain.py:425-451`) prints the entry unchanged;
  the translation to foreman flags happens in the orchestrator
  (`--backend claude`, `--model haiku`, `--effort high` from the
  `#variant`), and the flow "line 1 is the model to pass as
  `model:`" (`docs/plan/orchestrator.md:187-195`) gains a branch.
- The `#variant` slot: for claude it is the effort (low, medium,
  high, xhigh, max, `foreman.py:1267-1272`); for agy the level is
  already in the model name, so agy entries carry no variant.

Option B: the route as a plain provider name: `claude/haiku#high`,
`agy/gemini-3.8-flash-high`.

- No regex change: `claude` and `agy` match `PROVIDER_NAME`
  (`model_chain.py:43`) and `MODEL_SPEC` (`model_chain.py:42`).
- Ambiguity: an OpenCode provider can be named `claude` or `agy`
  too and reaches the same models through the paid API
  (`tools/agents/README.md:392-393`). A mark on `claude` would
  cover both routes, and `pick` could print an entry the
  maintainer meant for the other route. The route has to be
  unambiguous in the key.

Option C: a separate `[foreman]` table or a new command.

- `parse_chains` rejects a top-level table that is not
  `providers` or a role (`model_chain.py:257-266`).
- `pick`'s contract is one model per line
  (`model_chain.py:425-451`; `docs/plan/orchestrator.md:187-195`);
  a parallel table would need a second `pick` or a new output line,
  and the orchestrator would read two streams.

## Availability marks for the subscription weekly quota

The meters:

- claude: `claude_usage.py` drives an interactive `claude` in a
  pseudo-terminal and prints the `/usage` panel
  (`claude_usage.py:1-17`); foreman reads "Current week (all
  models) N% used" (`claude_weekly_remaining_pct`,
  `foreman.py:520-531`). The figures are approximate: local
  sessions only, not the account (`claude_usage.py:5-7`). The
  test fixture shows a reset line, "ResetsOct23,1am
  (America/Los_Angeles)" (`foreman_test.py:1161-1165`); the real
  panel's reset line is UNVERIFIED (I did not run claude).
- agy: `agy -p /usage`, filtered to the "Gemini Models" lines
  (`read_usage`, `foreman.py:438-456`); the weekly cell is a
  tab-separated percent (`weekly_remaining_pct`,
  `foreman.py:459-467`). The fixture shows a fourth column with an
  ISO timestamp (`foreman_test.py:47-52`); the real meter's
  columns beyond the percent are UNVERIFIED.
- Both readings are saved to `usage.before` and `usage.after`
  (`foreman.py:1109-1111`, `foreman.py:1117-1120`).

The mark mechanics today fit the shape: a weekly quota is one pool
per account per route (claude: "all models"; agy: the Gemini
pool), so the mark belongs on the route's provider key, as the
free cap's mark belongs on its provider (`model_chain.py:55-67`).

Options:

1. Manual: the orchestrator reads the meter (or foreman's
   refusal) and runs `exhausted ROUTE` with `--until RESET`
   and `--reason "weekly quota N% left"` (`cmd_exhausted`,
   `model_chain.py:474-489`). No change in `model_chain.py`. The
   reset time has to come from the meter output, which foreman
   saves (`foreman.py:1109-1111`); for agy the filter keeps the
   whole line (`foreman.py:453-455`), so a timestamp column
   survives if the real meter has one (UNVERIFIED).
2. A `from-error` pattern for foreman's refusal text: "weekly
   pool has N% left, under --min-weekly-pct"
   (`foreman.py:481-485`) and "Claude weekly quota has N% left"
   (`foreman.py:548-553`). The refusal says nothing about the
   reset, so `until` would be a guess: `parse_when`
   (`model_chain.py:145-163`) has no week unit, and `+7d` is
   wrong when the reset is not seven days away; `cleared` keeps
   the mark until someone runs `clear` after the next meter read.
3. A new subcommand that runs the meter and marks until the parsed
   reset: agy's ISO timestamp column, if the real meter has it
   (UNVERIFIED); the claude panel's "Resets Oct 23, 1am
   (America/Los_Angeles)" has no year and a named timezone, so
   parsing it is fragile (the fixture,
   `foreman_test.py:1161-1165`).

The kind question: `PROVIDER_KINDS` is `free`, `local`, `paid`
(`model_chain.py:35`). A weekly quota is a new limit shape
(weekly, not daily, not credits). Adding a kind (`weekly` or
`subscription`) changes the `[providers]` check
(`model_chain.py:277-288`) and the example's comment
(`model_chains.example.toml:9-10`); it would let `from-error`
treat a weekly provider like the free one (mark the provider on
the cap) and let `show` display it. Keeping `paid` works too: the
kind only gates the local check (`model_chain.py:517-519`) and
the display.

## Effects on existing tests

- `model_chain_test.py` (528 lines):
  `test_bad_model_spec_names_line` (`:263`) pins the spec
  rejection a `foreman:` prefix would loosen;
  `test_unknown_provider_kind_names_line` (`:296`) pins the kind
  check a new kind would widen;
  `test_example_file_has_a_chain_for_every_role` (`:348`) reads
  the example file, which would gain foreman entries;
  `test_show_lists_every_role_with_availability` (`:230`) pins
  the `show` format a kind or prefix change touches; the pick
  tests (`:82-163`) and the from-error tests (`:438-527`) pin the
  behaviors a new pattern or subcommand extends.
- `foreman_test.py`: `test_backend_is_chosen_by_model_name`
  (`:1293-1302`) pins `choose_backend`, which a `foreman:`-
  prefixed name would have to handle; the quota tests
  (`:772-845` agy, `:1422-1481` claude) pin the meter parsing a
  new subcommand would reuse.
- `claude_usage_test.py` (68 lines): the panel extraction
  (`:42-67`) a reset-time parser would build on.
- `docs/plan/orchestrator.md`, "Model chains" (`:147-206`): the
  pick flow (`:187-195`) and the from-error paragraph
  (`:197-206`) would need a sentence for foreman entries and for
  the weekly mark; the example toml's header comment
  (`model_chains.example.toml:1-10`) too.
