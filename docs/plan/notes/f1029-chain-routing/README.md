# Chain routing: F1029 and F1227

The role's pick owns backend, model and effort. A job launched with
`--role ROLE` runs the model that role's chain picks now; an explicit
`--model` that is not that pick is refused (exit 2, naming both), never
swapped silently; a job that names a Claude model with neither `--role`
nor `--pin-model` is refused. Comparing backend, model and effort
separately is what makes that checkable: an API route and an OpenCode
route can render the same text, and an OpenCode variant is not Claude's
separate effort flag.

## Inputs checked

`foreman_test.py:ChainRoutingTest` runs these inputs against local
chains, attached and detached for the conflicting-model cases, each
refused or run as named:

- API pick `api/claude-opus-5-5#high` behind a typed model that names
  `#high` and `--effort low`: refused before launch
  (test_an_inline_api_effort_cannot_hide_a_conflicting_flag). The same
  pick behind `--backend opencode`: refused
  (test_an_api_pick_cannot_hide_a_conflicting_backend).
- Pick `opencode-go/m#high` behind `--model opencode-go/m` and
  `--effort high`: refused, naming `--effort`; an OpenCode variant is
  part of `--model`, not Claude's effort flag. Dropping only `--effort`
  cannot reach this pick; the refusal directs the caller to the printed
  flags or to dropping both `--model` and `--effort`
  (test_an_opencode_variant_is_not_a_separate_effort_flag,
  test_a_variant_mismatch_needs_more_than_dropping_effort).
- A pick of a backend that takes no effort at all, behind any typed
  `--effort` (`opencode-go/kimi-k3`, with and without a `#variant`;
  `agy/gemini-3.8-flash-high`): refused, naming `--effort`; the pick
  named without an effort runs
  (test_an_effort_flag_cannot_reach_a_pick_without_one).
- `--backend api --role dcfs-protocol` with no model: resolves and runs
  (test_an_api_backend_without_a_model_resolves_the_role_first); a
  model-less launch whose backend is not the pick's also ends its
  deferred record (test_an_invalid_api_backend_ends_the_deferred_record).
- A deferred, role-only `--review-backend opencode` launch whose chain
  has since picked a worker of another backend: the routed child is
  refused, the record ends and the launcher wakes
  (test_a_review_backend_the_pick_lacks_ends_the_deferred_record).
- A `--` followed by `--backend`, `--model`, `--effort` or their `=`
  forms as the branch name: kept, with the prompt positional, attached
  and detached; detached, `--detached-run` stands before the separator
  and a `--detach` after it stays the branch
  (test_rerouting_keeps_flag_like_positionals_after_the_separator).
- `--routed-from` with original argv `[]` and no model: refused, and
  the record ends
  (test_a_routed_child_without_a_model_is_an_early_refusal). Malformed
  JSON, an object, a string and lists holding non-strings: refused the
  same way
  (test_a_routed_child_with_bad_original_argv_is_an_early_refusal).
- Typed `--compact-above 50` or `--no-compact` on a non-Claude model:
  refused without a role
  (test_typed_compact_flags_need_claude_without_a_role); a routed
  non-Claude pick drops them, an API pick keeps them
  (test_a_role_drops_claude_only_flags_of_a_pick_that_is_not_claude,
  test_a_role_with_an_api_pick_keeps_the_compact_flags).
- The printed API form `--model api/claude-opus-5-5 --effort high`
  with `--role dcfs-protocol`: runs as named
  (test_the_printed_api_launch_form_runs_the_pick).
- A routed child with `DCFS_ORIGINAL_ARGV`: the caller's environment
  stays unchanged, the worker's copy omits that variable, and deferred
  launch argv retains the validated original
  (test_the_original_argv_does_not_reach_the_run).
- A padded Claude model ` opus[1m] `: admission gets `max/opus`
  (`foreman_test.py:OpencodeBackendTest.`
  `test_the_model_is_asked_by_its_route_entry`).
- A model-less pick with no effort behind `--effort high`: the refusal
  names the backend that takes no effort flag, not an effort of None
  (test_a_role_refuses_a_conflicting_backend_or_effort).

`foreman.py:RouteResult` and `LaunchPlan` name the routing, resolved
`model_chain.Entry` and both argv forms instead of padding a positional
tuple with None. The former carries a refusal; the latter carries the exit code
when routing ends the launch. `main` uses the returned launch argv,
without parsing the child's original argv again.

`foreman.py:RolePick` and `RoutedChild` likewise use frozen named fields
for successful and refused results, checked by
`foreman_test.py:ChainRoutingTest` in
`test_role_pick_returns_named_fields_for_success_and_refusal`
and `test_routed_child_returns_named_fields_for_success_and_refusal`.

`model_chain.py foreman-args` prints `--role ROLE` for a known role and
refuses an unknown or empty one
(test_foreman_args_role_adds_the_role_flag,
test_foreman_args_role_must_be_a_known_role,
test_foreman_args_role_must_not_be_empty).

`admission_test.py:FundingMeasurementTest` in
`test_a_model_less_deferred_role_has_chain_funding_demand`
checks that the coordinator is funded for a model-less deferred role.
Its record has no model option before `--`, flag-like positionals after
it, and an API entry in `entries`.

`foreman_test.py:ChainRoutingTest` in
`test_a_claude_or_api_pick_without_effort_names_no_effort`
and
`test_a_typed_model_pick_without_effort_names_no_effort`
check that an effort-less Claude or API pick refuses a typed effort
without claiming the backend cannot take it. The padded Claude models in
`ChainRoutingTest.test_a_claude_model_with_neither_flag_is_refused`
still require a role or pin.

`foreman_test.py:ChainRoutingTest` in
`test_a_different_model_with_effort_names_the_model_mismatch`
and `test_an_inline_api_effort_names_the_model_mismatch` require the
typed route refusal when dropping `--effort` would not run the pick.
Only a matching model with a separate effort flag gets that advice.

`model_chain.py:flag_values` is the shared separator-aware parser for
admission demand, deferred roles and Go process accounting. It lives
outside admission so broken admission cannot prevent foreman from
loading or counting Go jobs, as checked by
`foreman_test.py:ChainRoutingTest` in
`test_import_and_go_accounting_do_not_load_admission`.

`admission_test.py:WaitingSetTest` in
`test_job_entries_ignores_flags_after_the_separator`
checks demand directly, including positional `--single` and `--read-only`.
`model_chain_test.py:RoutingConfigTest` in
`test_flag_values_stops_at_the_first_separator`
also checks a missing flag value immediately before `--`.
`model_chain.py:flag_present_empty` detects empty, missing and blank
values before `--`, as checked by `model_chain_test.py:RoutingConfigTest`
in `test_empty_flag_values_in_both_forms_before_the_separator`.
`deferred_launch.py:required_entries` keeps explicit reviewers and the
Claude review backend's fixed default pinned while a model-less role
re-picks, as checked by `deferred_launch_test.py:DeferredLaunchTest` in
`test_an_explicit_reviewer_matching_the_worker_still_must_be_listed` and
`test_a_claude_review_backend_pins_haiku_even_when_worker_matches`.

`foreman_test.py:OpencodeBackendTest` in
`test_a_repicked_deferred_role_updates_its_demand`
checks that a new pick replaces entries and pools, records the new entry's
source and clears the old tried state. The saved model-less argv can
re-pick next time.
This applies to a `--deferred-id` record, not a waiting-set reservation.
`foreman_test.py:OpencodeBackendTest.`
`test_a_reserved_role_restart_keeps_the_admitted_pick` changes the chain
after a role-only launch waits in admission. The `--reservation-id`
restart keeps the admitted route and the original deferred argv, because
the reservation pays for that route's pools, not the new pick's pools.
`foreman_test.py:ClaudeBackendTest.`
`test_a_waiting_api_role_keeps_the_api_route_in_its_restart` checks that
the saved backend, model and effort retain the API route, even after
API preparation has changed the worker's internal transport to Claude.
`OpencodeBackendTest.test_an_orchestrator_redeferral_keeps_its_review_demand`
checks that a later capacity gate retains the review entry and its pool.
`deferred_launch_test.py:DeferredLaunchTest` checks that re-deferral keeps
existing sources through chain removal and unreadable chains, including
unknown sources, and reads sources only for newly introduced entries.
`deferred_launch_test.py:DeferredLaunchTest` in
`test_a_model_less_role_can_repick_after_its_worker_leaves`
checks that removing that resolved worker from the chains does not cancel
the role's deferred record; explicit reviewers still must remain listed.
`DeferredLaunchTest.`
`test_a_claude_review_backend_pins_haiku_even_when_worker_matches`
checks that `--review-backend claude` pins its default `max/haiku`
reviewer even when the deferred worker was also `max/haiku`.

`admission_test.py:FundingMeasurementTest` in
`test_deferred_model_whitespace_does_not_split_funding_demand` and
`test_normalized_deferred_demand_finds_measured_worker_cost` checks that
padded deferred models share demand and measured worker costs with their
stripped spelling. A whitespace-only model contributes no demand; it
does not fall back to the record's resolved entry like an omitted model.

## Launch consumers

`foreman.py:role_pick_problem` names the typed model and the picked route
when they differ across backends, rather than blaming an untyped backend
flag. `foreman_test.py:ChainRoutingTest` covers this in
`test_cross_backend_models_are_named_without_inventing_a_backend` and
`test_raw_chain_names_misrouted_to_opencode_name_the_actual_route`.
`ChainRoutingTest.test_a_wrong_backend_cannot_hide_a_different_typed_model`
checks that a conflicting backend does not hide a different typed model;
`test_non_claude_effort_cannot_hide_a_different_model` checks the same
for unsupported effort on agy and OpenCode routes. Backend-only advice
is given only when dropping that flag would actually run the pick.
The same fixture checks padded worker and review models; `main` strips
both before routing, and `admission.py:job_entries` ignores a model made
only of whitespace
(`WaitingSetTest.test_a_whitespace_only_job_model_has_no_entries`
in `admission_test.py`). `foreman_test.py:OpencodeBackendTest` checks each
money guard for padded worker and review models in
`test_padded_openrouter_worker_and_review_hit_each_money_guard`.
An explicitly empty or whitespace-only `--review-model` is refused
before launch in both single and orchestrator modes
(`ChainRoutingTest.test_an_empty_review_model_is_refused_before_launch`);
admission records no demand for it
(`admission_test.py:WaitingSetTest.test_an_empty_review_model_has_no_entries`).

`model_chain.py:head_and_rest` supplies the shared argv split to foreman
and `deferred_launch.py:start_again`. Restart flags stand before `--`,
leaving its positional tail unchanged, as checked by
`deferred_launch_test.py:DeferredLaunchTest` in
`test_restart_flags_precede_the_saved_separator_and_positionals` and by
`foreman_test.py:ChainRoutingTest` in
`test_a_deferred_restart_preserves_positionals_after_the_separator`.
`foreman_test.py:ForemanTest` in
`test_restart_argv_keeps_reservation_and_detach_after_separator` pins both
reservation spellings and detach flags after `--` for
`foreman.py:restart_argv`, while removing those options before it.
The deferred fixture's
`test_a_model_less_orchestrator_repicks_its_default_reviewer` requires
both copies of default worker demand to re-pick after chain removal;
`test_an_explicit_reviewer_matching_the_worker_still_must_be_listed`
keeps an explicit review pin binding even when its entry is identical.

`model_chain.py:choose_backend` is the single resolver used by foreman
and admission, with the API prefix checked before other provider names.
Deferred-launch process accounting reaches it through
`admission.py:job_entries`; no deferred-launch backend copy is needed.
`admission_test.py:WaitingSetTest.test_api_jobs_use_the_shared_backend_resolver`
checks API entries, including padded names. Coordinator configuration
keeps its public foreman resolver alias, checked by
`foreman_session_test.py:InboxTest` in
`test_configure_resolves_padded_models_as_unpadded_models`.

`dashboard_test.py:ForemanArgvTest` covers every value flag absent from
the dashboard's set, in both separate and equals forms, and treats all
arguments after `--` as positional. `screen_driver_test.py:RouteGuardTest`
checks that pin reasons cannot become model or backend flags and that
model and backend options after `--` are ignored.

The Go-plan Haiku route is not a Claude-subscription launch, as checked
by `foreman_test.py:ChainRoutingTest` in
`test_go_haiku_is_not_a_claude_subscription_launch`.
The API section of the tools README states the role-or-pin requirement.
`model_chain.py:cmd_from_error` only prints availability classification
and marks: it prints no replacement launch, so needs no role-or-pin
hint. The dated launch records in
`docs/plan/efforts/tooling/briefs/foreman-5.md` remain historical records,
not current launch instructions.

## Evidence

The [reservation-restart red capture](captures/restart-pick-red.log)
measures production at `d02553a1a` with the tests from `c773a051e`.
The tests-only commits `d5f9bd576` and `c773a051e` add the regression and
correct its simulated Python command invocation, respectively. The child
runs the changed free-model pick under the old Go reservation, failing
the admitted-model assertion. `15c038689` saves the admitted route;
`5eadc6f93` separates routing state from launcher identity state without
changing the existing five-name invariant.

The [waiting-API red capture](captures/waiting-api-route-red.log) runs only
`foreman_test.py:ClaudeBackendTest.test_a_waiting_api_role_keeps_the_api_route_in_its_restart`
uncached on production at `5eadc6f93`, with the test file from `7e262d47c`.
It fails because the restart names the Max route rather than the API route.
The unchanged body of `7e262d47c` cites `restart-pick-red.log`, which measures
only the Go pick test; `waiting-api-route-red.log` measures the API test.

The original main base was `00f6f65fc26dab7e86ea38c10b32c0c07eeaaee5`;
[captures/README.md](captures/README.md) says which commit each capture
is of. The [red capture](captures/red.log), taken on the tests commit
over base production code, records eight failed targets.
The [normalized-demand tests, red](captures/normalized-demand-red.log),
taken at `a4c02bc9e`
with its parent's production code, records admission, foreman and
deferred-launch targets failing. It replaces the inaccessible
`.review/carbon-*.log` evidence cited in `a4c02bc9e`, `9f5e7d55f` and
`f788741dc`; those commit bodies remain unchanged.
The [restart-argv red capture](captures/restart-argv-red.log) runs the
tests-only commit `71150b9f6` on production at `26ab4610c^` (`8de1efad6`).
Both separator subcases fail because reservation and detach positionals
are lost; the target also reports the existing starter/reservation failure.
This supplies committed failing-first evidence for `26ab4610c` without
rewriting its body or treating its ignored `.review/` logs as evidence.
The [green capture](captures/green.log) is the sole retained passing test
capture: all ten routing targets, seven reservation/dashboard/priority/API
targets, repository shape and commit subjects run uncached together at
source tip `392277121`. The subsequent capture-only
commit records that run; it changes no production code or tests.
It covers the restart regression and the integration changes in
`26ab4610c` and `3af646809`, replacing the inaccessible `.review/rebased-*`
evidence cited by `3af646809` and `eff79e052`; their bodies stay unchanged.
It also covers the reservation-restart regression and fixes in
`15c038689`, `5eadc6f93` and `7e262d47c`, with the API test fixture
correction in `99c4efd08`. All 19 targets execute and pass, including
`foreman_session_test` and `admission_test` with their outage cases.
The [empty-flag red capture](captures/empty-flag-red.log) runs the test
from `0bbf52221` against production at `69af5bd92`, before
`model_chain.py:flag_present_empty` existed; the target fails on that
missing symbol. This supplies committed red evidence for the ignored
`.review/empty-flag-red.log` cited in the unchanged `0bbf52221` body.
The superseded `advice-test-first.log`, `final-targets.log` and
`fast-suite.log` are removed rather than retained beside the passing
capture. No current claim relies on those older passing runs.

The tests commit carries a `Weakens:` trailer for the sweep tests the
routing replaced and the refusal forms the reworked tests replaced;
`//tools:weakens_tool` accepts it in the
[capture](captures/weakens.log) over `0f59a8f51803..0bbf52221`.
The [test-first capture](captures/test_first.log) accepts the same range.

## Rebase onto current main

The 23 original commits were rebased, in order with unchanged messages,
onto pinned main `a6c444e0fd1048e3fbcc780f9380c57141d8f24a`.
The table covers only those 23 rebased commits. Historical captures use
pre-rebase hashes, including the original base `00f6f65fc`, and still
describe their original runs, not runs of rebased commits. Later commits
`26ab4610c`, `b5ebb6a4a`, `3af646809`, `eff79e052`, `71150b9f6` and the
subsequent evidence updates are new commits on top, not table entries.
In particular, `3af646809` and later cited commits use post-rebase hashes.

| Pre-rebase | Rebased |
|---|---|
| `0f59a8f51` | `f56d95568` |
| `138568172` | `6e6d73775` |
| `f6276f7ab` | `730640ad4` |
| `ea0830293` | `72bc42731` |
| `141b38115` | `8d83f0f06` |
| `5d488872a` | `50b6fba37` |
| `64a533858` | `2295ba5c5` |
| `30d2717b6` | `e2a5a9764` |
| `943f32935` | `71d948497` |
| `a4c02bc9e` | `528baa931` |
| `9f5e7d55f` | `fdc8a23a8` |
| `f788741dc` | `26420e02c` |
| `69af5bd92` | `1330933ec` |
| `0bbf52221` | `8e4e489b5` |
| `50a052cd1` | `7540d9700` |
| `dcdf2d520` | `0d233032f` |
| `d84cb2344` | `680a7ba7a` |
| `0f7e902d1` | `e4d38f4cd` |
| `be84cea47` | `547776810` |
| `89e12226f` | `1be5f7d59` |
| `75e246a0f` | `52b3840fd` |
| `fab8083be` | `b0bd5d5e0` |
| `c669d7e84` | `8de1efad6` |

## Coder checklist for the appended fixes

Answers to `docs/rules/checklist-coder.md`, for the changes after
`dcdf2d520`:

1. Yes for the restart regression: both new subcases fail on the parent
   production code in `captures/restart-argv-red.log`. Yes for the API fix:
   its test alone fails on unchanged `5eadc6f93` production in
   `captures/waiting-api-route-red.log`, using the test from `7e262d47c`.
   No failing-first
   run for the output-preserving advice refactor is claimed. No tests
   weakened. These kernel-independent tooling checks use the host
   exception; no crash windows are added.
2. Yes: repository rules and capture documentation read before use; no
   new tool or API introduced.
3. Yes: no statistical methods added.
4. Yes: no timers, sleeps or retry loops added.
5. Yes: documentation names production symbols, their tests and captures.
6. Yes: no numerical bound changed; counts come from captured summaries,
   and cited symbols and reachable commits were checked.
7. Yes: no backing operation or branch added; stale evidence wording and
   the unused case-dependent constant were removed.
8. No: no copied limit, needless branch or scratch-script dependency.
9. Yes: no code covered by `docs/abseil-utilities.md` was written, so
   nothing needed reading.
10. No guest coverage added: this is host-only tooling, with both advice
    callers covered by existing foreman tests and the stronger assertion;
    the coverage baseline is unchanged.
11. No committed fast-suite evidence is claimed. The sole passing evidence
    covers the 19 targets of `captures/green.log` at `392277121`.
12. Yes for subjects, rationale and model trailers; failing-first is not
    applicable to docs or the output-preserving refactor guarded above.
13. Yes: results are captured, with no new mutation or coverage claim and
    no proposed restriction change. The case-free phrase replaces character
    slicing so callers, rather than the shared constant, own sentence case.

The body of `0f7e902d1` says the first `repo_shape` run caught an overlong
line. That run is not captured and nothing depends on it.

Delegated: none; the brief names no delegation lane.

## Coder checklist for reservation restarts

Answers for the commits after `d02553a1a`:

1. Yes: the corrected regression fails on unchanged production, without
   weakening tests. These kernel-independent tooling tests use the host
   exception; no filesystem protocol or crash window changes.
2. Yes: repository rules, `bazel_gate.py` usage and the existing restart,
   routed-child and launch-schema implementations were read before use.
3. Yes: no statistics added.
4. Yes: no timers, sleeps or retries added.
5. Yes: documentation cites the reserved-role regression and production
   symbols; capture provenance is recorded beside the capture.
6. Yes: no bound changes. The three-element command prefix comes from
   `foreman.py:restart_argv`; the five launcher names remain unchanged.
7. Yes: no backing operation changes. A role waiting on admission reaches
   the new branch; the regression fails without it. Non-role waits keep
   their existing path, and deferred records keep typed argv.
8. No: no copied limit, unnecessary alternate path or scratch dependency.
9. Yes: no Abseil-covered code was written; the question is inapplicable.
10. No guest coverage added: these are host tooling tests, not guest code.
    The regression covers the new branch and validates the launch schema;
    existing tests cover ordinary waits. The baseline is unchanged.
11. No committed fast-suite evidence is claimed. The sole passing committed
    capture is `captures/green.log`, measuring all 19 selected targets
    uncached at `392277121`.
12. No for the first tests-only body's failing output: it precedes the
    capture, and a harness correction required another tests-only commit.
    History is immutable by instruction. The fix body quotes the corrected
    failing run; every new subject, rationale and model trailer is present.
13. Yes: the report names captured results and the alternative of refusing
    a changed pick. The launcher environment restriction was traced to
    `admission_reservations.py:check_launch` and its no-credentials test;
    only original argv is additionally allowed, as routing state.

Delegated: none; no delegation lane was authorized for this repair.

## Coder checklist for the prefix and evidence repair

Answers for the new commits after `738310573`, using
`docs/rules/checklist-coder.md`:

1. Yes: the API test alone fails on old production in
   `captures/waiting-api-route-red.log`. The prefix refactor preserves
   behavior and needs no new failing-first run. No assertions weakened;
   kernel-independent tooling uses the host exception, with no crash windows.
2. Yes: repository rules, `tools/agents/README.md`'s gate documentation and
   `docs/rules/process/evidence-from-captures.md` were read before use.
3. Yes: no statistical methods added.
4. Yes: no timer, sleep or retry loop added.
5. Yes: the evidence distinguishes the Go and API tests and their production
   revisions; unsupported historical suite claims were removed.
6. Yes: `foreman.py:RESTART_PREFIX_LEN` is derived from `RESTART_PREFIX`,
   which `restart_argv` uses to build the command. No copied numeric length
   remains in the restart-tail callers; target counts match the capture.
7. Yes: no backing operation or branch added; stale evidence text removed.
8. No: no copied limit, unnecessary branch or scratch-script dependency.
   The shared prefix was chosen over passing another argv through the caller
   because existing restart consumers already hold the complete command.
9. Yes: no Abseil-covered code written; the question is inapplicable.
10. No guest coverage added: these are host-only tooling tests. Existing
    assertions cover the refactor, including the API route and restart tail;
    the coverage baseline is unchanged.
11. Yes: the fast tools check passed locally (185 tests); its scratch log is
    not retained as another committed passing capture. `captures/green.log`
    is the sole passing capture: 19 targets uncached at `392277121`.
12. Yes: new subjects name the owning row, bodies explain what and why and
    carry the author trailer. The refactor is explicitly behavior-preserving;
    the API reproduction is captured without rewriting its old fix body.
13. Yes: results are captured, no restriction change or new coverage claim
    is proposed, and the design alternative is recorded above.

The direct `python3 -I tools/repo_shape.py` check also passes with
`--pinned-guides` pointing to the exact `MODULE.bazel` Google styleguide
archive downloaded and checksum-verified under `.review/`, following
`third_party/google_styleguide/README.md`. The bare invocation requires
that explicit guide path outside Bazel; `//tools:repo_shape_test` passes
in the green capture with Bazel supplying it.

Delegated: none; no delegation lane was authorized.
