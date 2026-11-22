---
id: rule-scheduling-principles
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: scheduling-principles
order: 10
layout: block
title: Scheduling principles
index: process
index_order: 638
index_text: On russ's goals P1 and P2 of 2026-11-14 (row F941), one order of work items, russ's ranking, is to give out every scarce resource, with no priority classes (russ, 2026-11-20, relayed by Main, row F1190: "Is priority classes worth keeping? Or should we just have work priority?", then "I agree"), F941's lists and classes staying in the code until rows F948 and F1100 build the order; priority passes backward through prerequisites and along a change's path to landing; the pool's physical limit and the money gates are hard; the scheduler's controls are never scheduled, a re-rank changes only the ranking file, and emergency work has a break-glass path reviewed after the fact; work is to be posted by role and placed by a starter, not launched on a model the foreman picks, after F1100's own slices (russ, 2026-11-21: "Ok to your design target, but don't put it in front of F1100"; row F1203), and until the starter lands a foreman launches mechanical, clerk and survey chunks on their chain role's pick (Main's interim, 2026-11-21, row F1203); Main's principles, row F1190.
---

The base is russ's goals of 2026-11-14, as row F941 records them (relayed
in Main 370): "P1 no quota expires unused while fit work was queued, across
pool dependencies and every window length including zero; a pool that will
not be fully spent admits fit work regardless of priority. P2 where quota
is scarce, spend follows russ's work order and priority passes backward
through prerequisites, including coordinator turns unlocking expiring
worker quota". Main's rulings of 2026-11-14 (Main 361 to 379, in row
F941) stand with them: no reserved share, aging or chosen wait constants,
and a reserve only where it emerges from a dependency. The numbered
principles below serve P1 and P2.

russ, 2026-11-20, asking for them (relayed in Main 826): "Help me develop a
cogent design for pacing. What's our goals here? Something like 'work has
priorities, and important work gets quota and Bazel time before less
important'. ... I think that once we write down these principles, these
incoherent decisions we've been making go away." He answered Main's
questions (relayed in Main 826): "2. We can delete pacing if it's
unnecessary by the deletion date. I don't need a knob like this." and "3. A
change's path to landing includes fix rounds if it needs fix rounds.
Otherwise it's not a 'path to landing'." He first kept priority classes,
then dropped them for work priority alone (relayed in Main 829): "Is
priority classes worth keeping? Or should we just have work priority?",
and, to Main's proposal of one order, "I agree". The principles are Main's
words, 2026-11-20 (Main 826 to 833), with russ's answers applied; russ's
words are quoted where they are his. Citations of Main's relays follow
[cite relays by row](/docs/rules/process/cite-relays-by-row.md); the
message numbers left in older sentences name a message in one inbox only.

1. **One order of work items.** Every scarce resource goes to the work
   items in one order: russ's ranking (P2: "spend follows russ's work
   order"), ties broken by age, an unranked item last. P1 and P2 name
   quota, and russ's request names "quota and Bazel time"; that the one
   order also gives out lanes and review seats is Main's reading (Main
   826). There are to be no priority classes: rows F948 and F1100 replace
   F941's lists and classes with the one order, decided, modelled in
   `formal/admission_waiting_set.tla`, and not built in the code yet
   (the ranking file of 10 is not on main), and until they land the lists
   and classes in admission's code are the order. An outage is russ or Main
   putting an item at the top of the order, and F998's standing exemption
   for an open outage row stays.
2. **Priority belongs to the work item** (its row or change), not to the
   launcher or the role. Whoever launches a job for an item, the job has
   the item's priority. Quota-control work and every other prerequisite
   take the highest priority of what they unblock (P2: "priority passes
   backward through prerequisites"). Row F948 builds this.
3. **A change's path to landing inherits the change's priority**: its
   review rounds, every reviewer on it (deciding and other-family alike),
   its fix rounds when it needs them, its gate runs and its land (russ: "A
   change's path to landing includes fix rounds if it needs fix rounds.
   Otherwise it's not a 'path to landing'."). That is inheritance, not a
   class: landing a low-priority change does not outrank starting a
   higher-priority item. The other-family second review is on the path
   now, not only once row F1100 lands (russ, 2026-11-20, relayed in Main
   826, choosing that option: "Yes, apply now").
4. **Work conservation.** A pool's quota never expires unspent while
   admissible work waits. This is P1: free and paid pools are one kind,
   with the window a parameter down to zero (russ, 2026-11-20, row F1156:
   "Holding Erlang while quota expires unspent is a waste"; [spend
   perishable quota](/docs/rules/process/spend-perishable-quota.md)). That
   gate slots and lanes likewise never sit idle while admissible work
   waits is Main's reading (Main 826).
5. **Scarcity picks the pool.** Among pools whose models are screened for
   the role, the one whose capacity expires soonest unused comes first;
   Max last when another fits (Main 826).
6. **Quota never lowers the bar**: scarcity delays work, never skips a
   required review or check ([one quality
   bar](/docs/rules/process/one-quality-bar.md)). The emergency path of 11
   moves the review to after landing and never drops it.
7. **Events, not timers**: a waiting job is reconsidered when something
   changes ([no timers](/docs/rules/style/no-timers.md)).
8. **The pool's physical limit and the money gates are hard limits** no
   priority overrides (russ, 2026-11-08, on a DeepSeek top-up, relayed in
   Main 827: "No top-up. Our subscriptions provide plenty of quota over
   time. We have to live within it."). The planning target is not one of
   them. An emergency launch by foreman (11) skips only foreman's call
   into admission, so for it the limits are the ones enforced outside
   admission: the providers' own quota enforcement, the money gates of
   `tools/agents/api_proxy.py`, and every refusal of `foreman.py`'s own,
   which it still passes, among them the OpenRouter and DeepSeek balance
   gates and OpenRouter's price cap, the paid-API refusal, the quota
   meters, the opencode-go job cap and reserve, and the Workers AI neuron
   guard (`cloudflare_refusal`). A coordinator turn does not skip
   admission: `foreman_session.py` admits it through
   `admission.py check`, where the outage branch of `admission.admit`
   applies (row F998).
9. **The scheduler's controls are never scheduled** (russ, 2026-11-20,
   relayed in Main 830: "Make sure that there's no deadlock (such as being
   unable to submit a work priority change because of work priority being
   poorly ordered)."). Changing the order (re-ranking an item, or opening
   an outage), cancelling a waiting job and admission's own decide step
   are to take effect without passing admission, the gate or a land.
   Two of these hold today: Main lands an outage row directly (russ,
   2026-11-16: "Main (and Main alone) may land a rows-only change directly
   when it opens an outage."; rows F1000 and F1025;
   `admission.row_is_open_outage` reads it), and
   `deferred_launch.py cancel` cancels a deferred launch. Admission's
   decide step is built (`admission.decide`, the model's `WalkStep`).
   The model already checks the liveness the order needs: an item ranked
   first is eventually admitted unless a physical limit or money gate
   holds it (`formal/admission_waiting_set.tla:TopServed`). The rest is
   decided but not built: the order as a file Main or russ edit directly,
   a direct re-rank needing no review once the checks of 10 are on main
   (row F1197), admission's reading of the order on its next event (rows
   F948 and F1100), and that liveness checked against the code. Until
   then the order is F941's lists in
   `tools/agents/config/priority_classes.toml`, and a
   re-rank is an edit of that file landed through `tools/agents:land`; 10
   says how Main raises work the order itself holds back meanwhile.
10. **A direct re-rank changes only the ranking**, mechanically enforced
    (russ, 2026-11-20, relayed in Main 831: "Either re-ranks need to not
    change the work item itself (just its ranking), mechanically enforced,
    or I want reviews after the fact."; Main chose the mechanical one, Main
    831). All of what follows is decided but not built yet; Hopper builds
    it, test first, in row F1197. The order is to be its own file,
    `docs/plan/ranking.tsv`, holding only row ids (`F<n>`) in order,
    separate from every row. A plan step that is ranked gets an open row
    that points to the step (its phase file and step id) without restating
    it, so the step's text keeps one home (Main, 2026-11-20: one id kind,
    as assigned work is a row). One tool makes a re-rank commit on a
    branch in its user's lane and merges it into main with
    `git merge --ff-only`, the form of [the main checkout is never
    dirty](/docs/rules/process/main-checkout-never-dirty.md); it refuses
    a diff touching anything else or a line that is not the bare id of an
    existing open row. No branch edits the file: land refuses a branch
    whose diff touches it, so a reviewed branch's patch never holds the
    ranking and a re-rank on main does not change it or its verdicts
    (russ, 2026-11-20, relayed in Main 833, asking: "Will a single file
    like ranking.tsv invalidate reviewed branches when things get removed
    from it?"; Main 833). Closing a row does not edit the file: readers
    ignore the ids of closed rows, and the tool prunes them on its next
    commit, so `tools/repo_shape.py` refuses a malformed line (not a bare
    id) but not the id of a closed row. The one other writer of the file
    is principle 11's break-glass binary, whose commit also adds an
    emergency row and does not go through land; neither the tool's
    refusals, land's refusal nor `tools/repo_shape.py`'s line check may
    refuse it. A new row is unranked, last until Main ranks it. A re-rank
    by the tool then cannot change a work item, so it needs no review. Row
    F1197 includes a test that a branch reviewed before a re-rank and a
    prune on main still lands with its verdicts carried (Main 831 and
    833). Until that tool and its checks are on main, a re-rank is
    reviewed before it lands, through land like any change. Where the
    order itself holds back the work a re-rank would raise (the deadlock
    russ named, Main 830), Main opens an ordinary outage row for that
    work, not an emergency row of 11, so it never takes 11's path: Main
    lands it directly (rows F1000 and F1025 cover that rows-only change,
    not an edit of `priority_classes.toml`), and admission admits the work
    it claims without the priority check (row F998). Using an outage row
    for this is Main's reading (2026-11-20, in a message with no number),
    not russ's words. The row exempts only what F998 exempts today: jobs
    that claim it skip the pace line, the credit's pace line and the
    priority refusal, with the budget checked against `OUTAGE_CEILING`
    (`admission.admit`). Every change that work makes still goes through
    land's review gate, since landing before review waits for row F1199.
    Main tells russ of each use, as for 11 (Main, 2026-11-20, in a message
    with no number), so each use of this escape reaches russ.
    Which order admission reads in the meantime is principle 1's: F941's
    lists until rows F948 and F1100 land.
11. **Emergency work has a break-glass path** (russ, 2026-11-20, relayed
    in Main 832: "Oh we also need a way to get emergency work (e.g. an
    outage) onto the list while bypassing the normal gates (such as if the
    pacing tooling deadlocks)"). Main's reading (Main 832), not russ's
    words, unless quoted: the binary depends on none of the code it
    bypasses; foreman's check shares modules with admission, a known
    limit the bullet on that check states; and land's exception sits in
    the gate it relaxes (row F1199). Further:
    - An emergency row is an outage row whose trigger starts
      `OUTAGE EMERGENCY` (Main, 2026-11-21, in a message with no number,
      superseding Main's earlier ruling that it needs no marker of its
      own). `admission.row_is_open_outage` reads it as an outage row (row
      F998), so F998's exemptions hold for it. Main alone lands it
      directly: a rows-only commit under russ's words in rows F1000 and
      F1025, and, once `docs/plan/ranking.tsv` is on main, the binary's
      commit of the row and its ranking, which is Main's reading of russ's
      Main 832 request, not his F1000 words; both are exceptions to
      [commit to main](/docs/rules/agents/commit-to-main.md), which has
      every other change land through `tools/agents:land`. Only that
      prefix takes foreman's break-glass check and land's exception
      below; an ordinary outage row keeps F998's behaviour and never takes
      this path. A C++ binary (russ, 2026-11-21, relayed by Main in a
      message with no number, choosing "C++ tool") adds the row, with
      that prefix, and ranks it first (it prepends the row's id to
      `docs/plan/ranking.tsv` only when main already holds that file,
      which row F1197 adds; until then an outage row is itself the top of
      the order, as 1 says), and names a branch in an open emergency
      row's status, with git alone. It commits each change on a branch in
      its user's lane and merges it into main with `git merge --ff-only`,
      the form of [the main checkout is never
      dirty](/docs/rules/process/main-checkout-never-dirty.md), and
      refuses a dirty main checkout, so main stays clean and foreman's
      check of main and land do not refuse the emergency work that
      follows. It shares no module with admission, the gate, land, review
      or `tools/repo_shape.py`. An emergency needs the binary built
      beforehand. Where the built binary is kept and how it runs when
      Bazel is the broken thing are not decided yet; row F1198 does not
      close until this rule names both. An emergency row covers a job
      whose live work claim names it (`admission.outage_row` reads such
      claims), a direct `foreman.py` call that names it with the flag of
      the next bullet, and a change whose branch the row's status names
      (`open: branch NAME`, NAME being the token after "branch " up to
      the first space); it covers no other job or change.
    - Foreman checks for an open emergency row covering the item before
      its call into admission (`admission_refusal`) and, if there is one,
      skips that call; every refusal of its own (8) still runs, and the
      launch is recorded in the ledger. The check reads the row from the
      run's work claims or, for a direct `foreman.py` call, from a flag
      that row F1198 adds (Main, 2026-11-21, in a message with no
      number): today only `foreman_session.py` sets the work claims a run
      carries (`DCFS_WORK_CLAIMS`, from `tell.py --outage`). The check
      lives in `foreman.py`. Its shared set is the modules `admission.py`
      imports, directly or through other modules, that `foreman.py` also
      reaches with `admission.py` cut out of the import graph, counting
      imports inside functions: 20 on 2026-11-21, which row F1198 lists,
      among them `admission_policy`, `deferred_launch`, `followups`,
      `model_chain`, `priority_class` and `tell`. A defect in a shared
      module reaches this path too, a known limit. The set is what the
      import graph gives, not a list kept by hand: row F1198's test
      computes it from the import statements and pins it.
      `admission.py` is cut out because an emergency launch never loads
      it: modules `foreman.py` uses import it inside functions, among
      them `model_chain.py`'s `default_admission_view`, `read_pools` and
      `pool_names` and `deferred_launch.py`'s `_admission`, and an
      emergency launch calls none of those nor anything else that imports
      `admission.py`, in its own process or in one it starts, since
      break-glass exists for when admission itself is broken (Main,
      2026-11-21, in a message with no number). That this holds up to the
      agent's start, and not at the run's end, is the reading, not Main's
      words. The Go reserve's `cost_model.py reserve`, which `foreman.py`
      starts before an `opencode-go/` launch, loads `admission.py` today
      through `dashboard.py`'s import at its top; row F1198 moves that
      import into `read_measure_inputs` and `write_cost_measurements`,
      the two functions that use it, and tests that an emergency launch,
      a non-deciding `opencode-go/` launch among them, starts with
      `admission.py` unimportable. The run's end is outside this: there
      `foreman.finish` starts `dashboard.py refresh`, whose
      `read_measure_inputs` and `write_cost_measurements` always call
      into `admission.py` (`Env.from_environ` sets their sessions
      directory from `HOME`) and fail with it broken, and
      `refresh_dashboard` only reports that failure, so the run's result
      stands. `finish` then wakes the launcher: under a foreman session
      (`DCFS_DISPATCHER_STATE` set) it runs `foreman_session.py` with
      `--deciding`, which queues the notice, and that session's turn waits
      for admission. With `DCFS_DISPATCHER` alone it runs
      `wake_orchestrator.py`, which for a `claude` or `agy` route whose
      foreman session state it finds also hands the notice to
      `foreman_session.py` with `--deciding`, whose turn waits for
      admission; its other routes, and russ's wake script (the switch
      route), ask none. Row F1198 tests the run's end too. The skip
      covers foreman's launches only: a coordinator turn still passes
      admission's outage branch (`foreman_session.admission_refusal`
      calls `admission.py check`; row F998). The check is a fix to the
      frozen `foreman.py`, as [freeze
      foreman.py](/docs/rules/process/foreman-py-freeze.md) records.
    - An emergency launch may use only a pool whose limit something
      outside admission enforces: a subscription, a free tier, a local
      model (the `local` provider kind of `model_chain.PROVIDER_KINDS`,
      which costs nothing and is limited by its own machine), the `api/`
      route through `api_proxy.py`, or a paid `openrouter/` or `deepseek/`
      model behind `foreman.py`'s own balance gates (OpenRouter's balance
      floor and daily cap, DeepSeek's balance check). A static list in the
      emergency check names those routes and refuses every other.
      Admission's concurrency limits and its limit of [one screen per
      unchained pool](/docs/rules/process/one-screen-per-unchained-pool.md)
      do not apply to it; that is acceptable because Main tells russ of
      every use. A model still runs only in a role it is screened for (5).
    - Landing before the reviews while an open emergency row covers the
      change is [one review bar](/docs/rules/process/one-review-bar.md)'s
      exception. Main tells russ of each use, and closing the row ends the
      bypass.
    - None of the code of this is built yet; the model is (next bullet).
      Fagan builds the tool and foreman's check, test first, in row
      F1198, and Hopper the land path in row F1199, each landing as soon
      as it is ready (russ, 2026-11-21, relayed by Main, choosing "Land
      break-glass as soon as ready"; that the escape is most useful
      before risky work lands is Main's reason, given with that relay,
      after russ's earlier one, 2026-11-20, relayed by Main in a message
      with no number: "as that lets us escape if any of the rest of the
      work goes awry").
    - The model already checks that an emergency item stays live with
      admission's decide step disabled
      (`formal/admission_waiting_set.tla:EmergencyServed`, on main).
12. **Work is posted by role, not placed on a model by its foreman**
    (russ, 2026-11-21, on Main's design target: "Ok to your design
    target, but don't put it in front of F1100"; row F1203). russ asked
    it with free and local pools such as Yubaba idle while paid pools ran
    ahead: "What systematically will fix this problem?" (2026-11-21, row
    F1203). Today a job runs only where a foreman launches it, on a model
    the foreman picks, so idle capacity is used only when a foreman
    happens to launch onto it: F971's idle-pool notice
    (`deferred_launch.idle_pools`) reaches only launches a pool already
    refused, never work no foreman has launched. The target, Main's
    (2026-11-21, row F1203), not russ's words: foremen post role-tagged
    work items to admission's waiting set instead of launching them on a
    chosen model; a starter pulls: when a pool has capacity that would
    otherwise expire, it takes the highest-priority waiting item that a
    model screened for that role on that pool can do, and starts it (4
    and 5; P1: "a pool that will not be fully spent admits fit work
    regardless of priority"); a pool's fitness comes from the screens;
    and a hang guard frees a slot a hung worker holds. The work comes
    after F1100's own slices, never ahead of them. Row F1204 (Erlang)
    builds the posting and the starter's placing; row F1029's routing
    (Lamport) is the launch side, a launch by role that the starter
    places; row F1177 (Knuth) is the hang guard. None of it is built yet.
    No check of 12 is planned. Until F1204's starter lands, a foreman (a
    coordinating session; a worker's delegation follows
    [delegate down](/docs/rules/process/delegate-down.md) until row F1223
    lands) launches mechanical, clerk and survey chunks by their chain
    role, not by naming a model: it launches with the foreman flags that
    `bazel run //tools/agents:model_chain -- foreman-args ENTRY` prints
    for the ENTRY that `bazel run //tools/agents:model_chain -- pick ROLE`
    prints on its first line, with ROLE `dcfs-mechanical`, `clerk` or
    `survey` (`model_chain.ROLES`), so that the chain's pick, not the
    foreman, chooses the model; when `pick` exits 3 the chain is
    exhausted, and the foreman stops and reports instead of naming a
    model. Launches of other roles are unchanged, and the change that
    lands F1204's starter ends this interim (Main's interim, 2026-11-21,
    row F1203, not russ's words). The chain's pick decides the model;
    [delegate down](/docs/rules/process/delegate-down.md) decides what
    goes through foreman, and row F1223 aligns its "to Gemini" with the
    chains.

**Pacing gets no new knob beyond `pace_week_pools`** (russ, 2026-11-20,
relayed in Main 826: "I don't need a knob like this"). [Pace week
pools](/docs/rules/process/pace-week-pools-until-planning.md) describes
the pace line as today's code has it, until its deletion date; on that
date row F985 has Main ask russ, and the pace line is deleted only on
russ's yes (russ, 2026-11-20: "Off is mine", applied to the date in Main's
reading, row F985; and, relayed in Main 826: "We can delete pacing if it's
unnecessary by the deletion date"). The aim of these principles is that
it is unnecessary by then. Until then, and deleted with it, one stopgap
(Main 877, 878 and 898) is built in `admission.week_pace_exempt` (landed
337b6cc35..5f69c47a1): the pace line exempts a deciding review of any
class, as on a change's path to landing, which `--deciding` names until
row F948 names work items; a coordinator's deciding turn keeps the
exemption of class 1 or of no class, and [pace week
pools](/docs/rules/process/pace-week-pools-until-planning.md) cites
those messages' words.
The work of an open outage row is outside the pace line and may pass the
planning target up to `OUTAGE_CEILING` (row F998; `admission.admit`);
that exemption is not part of the stopgap, and neither is an emergency
row's path (11).

Why (Main, 2026-11-20): one order for every resource replaces decisions
made case by case: the split between deciding and second reviews in
pacing, claims typed on every launch, `--deciding-review` as a pacing
exemption, outages opened only to escape pacing waste, a hand-ordered
"lands first", and hand routing to underused pools.

`mechanized:` is for the whole rule, so it stays `none` until each of
principles 1 to 12 has a check; each row that adds a check names it in a
sentence here when it lands. Admission's model,
`formal/admission_waiting_set.tla`, already states the one order and its
inheritance, 1 to 3 (`PriorityOrder`, `RankFromWork`,
`InheritsBetterClass`), the liveness of 9 (`TopServed`) and that of 11
(`EmergencyServed`). Row F1100 (Erlang) puts the order and 9's liveness
into admission's code, and row F948 makes the priority follow the work
item there, as 2 asks; row F1197 (Hopper) builds 10, and rows F1198
(Fagan) and F1199 (Hopper) build 11, whose liveness holds outside
admission. The model's TLC tests check 1 to 3 and the liveness of 9 and
11 against the model, not the code, so `mechanized:` stays `none`.

When one of those rows, one of rows F1204, F1029 and F1177 (12), or row
F985 (the pace line's deletion), lands, the same change makes this rule
(its `index_text` included), and the rules it links that describe the
same thing, true again: every sentence that names the row as not built,
or that the row's change makes false, is rewritten or dropped in that
change, which is reviewed like any other against the code it lands
(Main, 2026-11-20, row F1224, not russ's words;
[docs are code](/docs/rules/process/docs-are-code.md)); russ's quoted
words stay, as the record of what he decided. A sentence that names
several rows is rewritten as each lands, to name those still open; when
the last lands, it is rewritten to say what is now built, or dropped if
nothing in it remains true. Rows F1197, F1198, F1199, F1204, F1029,
F1177 and F985 name the parts they touch; Erlang, who owns rows F948 and
F1100, adds that line to each before it lands (Main, 2026-11-20, row
F1224).
