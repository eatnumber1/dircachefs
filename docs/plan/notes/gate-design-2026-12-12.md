# The history gate without the queue: a design for review

Written by: Claude Fable 5.2 (Dircachefs Main), 2026-12-12, at main
5aa6e566e. Asked for by russ (2026-12-12): "Please make a design for the
gate that product, mechanization, you, and me all can review, that we can
align on which will remove as much bottlenecking on it as possible."

Status: approved by russ, 2026-12-12 (to Main: "I approve the design").
Product and Mechanization reviewed it and their findings are folded in,
marked with their names; russ answered questions 1 to 3 with yes (to
Mechanization, relayed to Main) and question 9 to Main; his words are at
the questions. Nothing in it is built except where it says "in flight",
and the exclusive landing turn holds until the step that drops it lands
in `AGENTS.md`.

## What the gate protects (unchanged by this design)

Every protection of `AGENTS.md` stays, checked as strictly as today:

- a change of behaviour comes with tests that fail before it;
- the tests pass before the change reaches main;
- a weakened expectation carries `Weakens:`, a gated file `Russ-approved:`,
  the coverage baseline never drops, every commit names its co-author;
- the tree-wide checks pass at the tip;
- main moves only by a fast-forward over a range the gate passed.

No verdict rests on a time bound. Clocks appear below only to report where
a run's time went.

## What is slow today, measured

How long sessions held the landing turn, from the "landing" message to
main's reflog entry (this session's transcript and `git reflog main`,
Pacific time):

| Who, when | Range | Turn held |
|---|---|---|
| Product, 12-12 04:19 | eleven commits, `dcfs/` | 154 min |
| Mechanization, 12-12 11:30 | three commits, xfstests shards | 88 min |
| Main, 12-11 21:09 | four commits, harness | 63 min |
| Mechanization, 12-11 23:52 | seven commits | 39 min |
| Main, 12-12 04:00 | one commit, one refusal fixed | 18 min |
| Main, 12-11 23:29 | one commit, BUILD file only | 11 min |
| Product, 12-12 00:39 | one commit, BUILD file only | 6 min |
| Mechanization, 12-12 03:55 | two commits | 4 min |

Product's turn that began 12-12 12:58 was still open at 15:20. While a turn
is held, the other two sessions start no gate. A turn is not all gate
cost: Mechanization's 88 minutes held two runs with no verdict, from its
own test's segfault in the red stage.

What a run costs (Mechanization, row F1487, at a0c375188, 1488 tests,
`--config=remote`):

| Change | Tests executed | Wall time |
|---|---|---|
| none (second run) | 12 | 12 min |
| a comment in `dcfs/errno.cc` | 15 | 3 min |
| a comment in `test/qemu/guest/boot.sh` | 248 | 32 min |
| cold-ish | 411 | 39 min |

The gate log has no timestamps, so there is no breakdown by stage. In my
own logs the fixed parts are small: the three tools build at BASE in under
10 s when warm, and the tree checks at the tip take 60 to 76 s.

## Why it queues

Four causes, in the order this design removes them.

1. **The cost grows with the number of commits.** Each code commit is split
   and judged alone: two graph queries, a red stage, a green stage.
2. **A pass names exactly `BASE..TIP`.** When main moves, every pass in
   progress or finished elsewhere is void, and the whole range is judged
   again from nothing. That is the only reason for the exclusive turn: a
   gate started while another session lands is wasted work.
3. **A failing test is never cached.** Bazel caches passes, not failures
   (`--cache_test_results`), so the red stage runs again on every rerun.
4. **Small changes rerun many tests, and no change still costs 12
   minutes.** Every guest image holds every guest script (row F1479), and
   the 12-minute floor is almost all something other than test execution.

5. **Refusals arrive one per run, the cheapest last** (Product). The
   first refusal ends the gate, and the tree checks, which take a minute,
   run after the tests. Product's journal-data stack was refused three
   times on 12-12, each after a full cycle: a test in the wrong commit, an
   intermittent hang, and `repo_shape` at the tip after about forty
   minutes of tests.

Two further costs sit outside the gate and are in the last section.

## The design

### 1. One judgement for the range (in flight, Mechanization)

Branch `gate-stack-level`, lane 29, in its fix round. The range is judged
once:

- BEFORE: the range's new and changed test files, as TIP has them, laid
  over BASE's code; the tests that own them must fail there.
- AFTER: one whole-tree `bazel test --keep_going` at TIP plus the tree
  checks. A cached pass counts.

The cost no longer depends on the number of commits, and AFTER becomes
mostly cache hits. This design builds on it and changes nothing in it.

### 2. A verdict is keyed by what it read, not by `BASE..TIP`

This is the central change. A pass is made of four facts; each is recorded
under a key made of the inputs that decide it, so a rebase that changes
none of those inputs finds the fact already established.

| Fact | Decided by | Key and store |
|---|---|---|
| AFTER: a test passes | the test's inputs | Bazel's action key; its cache (today) |
| BEFORE: a test fails | the test's inputs | Bazel's action key; see below |
| Trailers, weakens, gated files, subjects | the commits' diffs and messages, on the new base | recomputed, seconds |
| Tree checks | the whole tree at TIP | rerun, about a minute |

For BEFORE, two ways to get a failure cached under Bazel's own key:

- (a) run the red stage under a wrapper (`--run_under`) that exits 0
  whenever the test ran to a verdict, pass or fail, and recorded it. To
  Bazel the status then means only "this ran", so it caches the result,
  keyed by every input of the test; the gate reads red or green from the
  recorded result, as it does today from `test.xml`. No new store.
- (b) the gate keeps its own record of red verdicts, keyed by the test
  action's digest.

(a) is agreed; Mechanization withdrew (b). The wrapper does not invert
the status (Mechanization): a red xfstests target has most of its 23
shards green, and an inverting wrapper would make each green shard a
failure that is never cached.

Its soundness rests on one thing, to be tested before anything else is
built: `--run_under` is part of the test action's key, so a result of
BEFORE can never be served to AFTER (Mechanization believes it and has not
tested it).

Holes to close before a cached red counts, each with its own test:

- **Evidence for tests with no XML of their own.** A guest shell test is
  an `sh_test`: Bazel writes its `test.xml` after the process exits, from
  the exit status the wrapper has already inverted, so it would say
  "pass" and name no failed case. The wrapper records its own evidence,
  the failing verdict line, as a test output the gate reads, for every
  kind of test without native XML.
- **A red is an assertion failing, nothing else** (Product,
  Mechanization). A hang (`HANG-SUSPECTED`), a timeout, a test killed by a
  signal, a boot oops, a lost executor or a crash of the runner makes the
  wrapper exit non-zero: not cached, not counted, no verdict.
  This is stricter than today, where a red from the intermittent
  power-cut hang (row F1476) satisfies "fails first" for any change that
  touches that test's inputs. For guest tests `run-qemu.sh`'s result line
  already tells FAIL from HANG-SUSPECTED from no verdict.

- **Where the cached red lives** (Mechanization). `test_first_tool`
  removes a target's old `test.xml` before the run, so that a result found
  afterwards is that run's. The red is therefore served by the remote or
  disk cache, not the local action cache, and a `no-remote-exec` or
  `no-cache` test gets nothing from this section: it runs red again on
  every rerun.

A test that does not compile against BASE's code needs no design
(Mechanization): today a build failure whose errors name one of the
range's test files is the accepted red, and any other build failure is no
verdict. Failed actions are never cached, so it compiles again on each
rerun, which is cheap.

One exception to the cache (Mechanization): a target named by
`Fixes-test:` runs uncached in AFTER. That trailer is for a test the range
does not change, often an intermittent one, where a cached pass is one
lucky earlier run and the argument below does not hold. A cached red is
fine for it: red needs showing once.

The soundness argument is the one russ accepted for "cached passes count":
a test's verdict is a function of its declared inputs. An undeclared input
is a defect in the test. Nothing checks for one: row F1487 measured it
once, and a local guest test reads the host's kernel and `/dev/kvm`, which
no key holds. That is the risk russ accepted for cached passes
(Mechanization).

russ's answer to question 1 (2026-12-12, to Mechanization, relayed to
Main): "Yes a cached failing result counts. We should trust the Bazel
cache, and also make sure that all inputs/outputs represent the full set
needed in order to trust the Bazel cache". The second sentence is row
F1494 (Mechanization): a build-failing check that a test's declared
inputs are everything it reads, with the known holes named: local guest
tests reading the host's kernel and `/dev/kvm`, the twelve never-cached
tool checks, tests reading unlisted files.

The range checks are recomputed on every run, so a rebase onto a main that
changed a gated file decides `Russ-approved:` again (Product).

With this, rebasing a passed range over commits that touch none of its
tests' inputs costs the fixed part only. The fixed part includes AFTER's
no-change floor, 12 minutes today (section 7): until that is cut, a rerun
is never cheaper than that (Mechanization). Rebasing over commits that do
touch them reruns exactly the tests whose inputs changed, which is the
work soundness needs and no more.

### 3. No exclusive turn: only the fast-forward is serialised

The "landing" announcement and "start no gate until my tip line" go away.

- A session gates in its lane whenever its branch is ready, against main
  as it is then.
- When the gate passes and main has not moved, it fast-forwards and sends
  the tip line, which stays: it tells the others to rebase. Git's lock on
  the ref and the hook already serialise the fast-forward.
- When main has moved, it rebases and runs the gate again. By section 2
  that costs the fixed part plus the tests the other landing really
  affected.
- Local guest tests are already kept from running over each other by the
  admission tool, so nothing else needs a lock. A remote run with local
  tests reserves a full slot (2 of 4 units) for the whole invocation, so
  two runs fit and the machine has carried that; a third session's whole
  run waits behind the tool. That is the old queue in a smaller form
  (Mechanization): three at once needs the slot held only while local
  tests run.

This step comes late in the order of work (Mechanization). With a
12-minute floor and three sessions, each landing voids the others' passes
and each rerun costs at least the floor; "next: TIP" would then be the
turn again under another name. So the floor is cut first, and chained
records (section 4) land first, so that a session gates on the announced
tip instead of rerunning.

Before the turn is dropped, measure what running at once costs (Product):

- Two or three whole-tree runs load the remote executors together.
  Product had five kills on 12-12 with guests starved by the executor
  (guest wall 3,540 s, host CPU about half; row F1478). If running at
  once raises that rate, cheap reruns become more reruns. The trial is
  two whole-tree runs from two lanes at once, compared with one.
- The lanes share one machine for local guest tests and one loop-mounted
  file system for Bazel's output bases. The admission tool counts slots;
  what it does about disk space when three lanes build at once is not
  answered yet. BuildBuddy's capacity under two cold whole-tree runs at
  once is unmeasured too (Mechanization).

To keep a long gate from being overtaken forever: a session whose pass was
voided by another landing sends "next: TIP". The others still gate, but
fast-forward only after its tip line, and may stack on its tip meanwhile
(section 4). A claim is one landing; it is not a turn.

### 4. Passes compose; sessions may stack

The hook accepts a chain of records: main may move from OLD to NEW when
passes exist for `OLD..X1`, `X1..X2`, ... `Xn..NEW`. Each link's BEFORE was
judged on its own base and each link's tree was green, so the chain is a
sequence of landings that each passed, done in one step.

So a session may gate with BASE set to another session's announced tip
while that one is still being judged. If the one ahead is refused, those
behind rebase onto main and rerun, which section 2 makes cheap. This also
makes "land another session's ready branch in your turn" need no combined
re-gate.

### 5. Every refusal in one run, the cheap checks first (Product)

- The range checks and the tree checks run first, before BEFORE and AFTER:
  they take about a minute and need no test to have run.
- The gate goes on past a refusal wherever the later stage can still be
  judged, and reports every refusal at the end. A refused range is still
  refused; it is refused once, with the whole list.
- BEFORE names every test that did not fail first, not the first one.
  AFTER already runs with `--keep_going`.

With this Product's three cycles of 12-12 would have been one.

### 6. The gate says where its time went

One line per stage with its wall time: tools built, range checks, BEFORE,
AFTER, tree checks, and for BEFORE and AFTER the count of tests executed
against served from cache. For a test that was killed it prints
`run-qemu.sh`'s wall-against-CPU line, so a starved guest shows (Product).
The log is then the measurement for the next round. This reports time; no
verdict reads it.

### 7. Cut the 12-minute floor and the fan-out

- The no-change floor is not Bazel's time; it is the wait for a machine
  slot. Measured by Main, 2026-12-12, in lane 68 at 5aa6e566e,
  `bazel test --config=remote --keep_going //...` through the wrapper,
  twice with no change between:

  | Run | Before Bazel started | Bazel's elapsed time | Tests executed |
  |---|---|---|---|
  | first (warm) | about 12 min | 121 s | 13 of 1505 |
  | second, wrapper's trace on | 2103 s | 62 s | 12 of 1505 |

  The trace of the second run shows the whole wait: all four units of
  `tools/agents/bazel_gate.py` were held by other sessions' runs, and the
  run waited for two of them. A remote run whose selection holds a
  `no-remote-exec` test reserves a full slot (two of four units) for the
  whole invocation, though in a no-change run every local test is served
  from cache and nothing runs here. So two whole-tree runs fill the
  machine and every other one queues behind them: the landing queue
  again, inside the wrapper. Of Bazel's own minute, most is the tree
  checks that are never cached (`repo_shape_test` 83 s in the first run's
  critical path).
- What cuts it, without touching the wrapper (Mechanization, built in the
  gate with step 2): AFTER as two invocations. First the remote part,
  `--test_tag_filters=-no-remote-exec`, about 1450 tests, which the
  wrapper counts as an unmetered remote run: it takes no slot and starts
  at once. Then the local part, the `no-remote-exec` tests alone, which
  reserves a slot only for as long as those tests take: about a minute
  when the cache serves them. Until it lands, a session running the whole
  tree by hand can split it the same way.
- What the split leaves: the local part still waits when two long local
  runs hold both slots. Only reserving units for local tests that really
  execute removes that, which is a change to
  `tools/agents/bazel_gate.py`, frozen by `AGENTS.md`. It goes to russ
  only if a measurement of the split shows it is not enough (row F1496).
- Narrow what each guest image holds to init, the test's script and what
  it sources (row F1479, Product; not started, behind the intermittent
  rows). Measured by Product at 5aa6e566e: of 85 guest scripts, `lib.sh`
  is sourced by 62, `fault_lib.sh` by 13, `boot.sh` by one plus init. A
  change to one test's script then reruns that test and its variants, not
  248; a change to `fault_lib.sh` about 13 and their variants; a change
  to init, `lib.sh` or `boot.sh` still reruns nearly everything, rightly.
  Cutting that means splitting `lib.sh`, a second step.
- Keep moving `no-remote-exec` tests to remote executors. 36 mentions
  remain in `test/qemu/BUILD.bazel`.

## What changes in a protection

One thing, already accepted by russ in the stack-level gate, stated here in
this note's own words (Product): "a change of behaviour starts with a test
that fails" becomes a property of the range. A stack with two behaviour
changes passes when the range's tests fail on BASE, even if one of the two
has no test of its own; today each code commit is held to it. The one read
of the diff is then all that sees an untested second change. To help that
reader, a code commit that changes no behaviour keeps saying so
(`No-behaviour-change:`), so the commits the range's tests must cover are
named (question 9).

`Local-tests-deferred:` leaves the `no-remote-exec` tests out of the gate.
With no turn, the session that lands a deferred range runs them on main
right after its tip line and fixes a red one first; without that sentence
in `AGENTS.md` they stop being run at all (Product).

## What this does not fix

- **Intermittent tests on main** (rows F1476, F1477). Under a whole-tree
  AFTER each one can refuse any session's run. The rule stands: a red test
  on main is fixed first. No retry is proposed.
- **Real test time for real changes.** A `dcfs/` change that reaches
  hundreds of guest tests runs them. Sections 2 and 6 make sure it runs
  them once, not once per rebase or per commit.

## Order of work

Owners are by subject: the gate's own files are Mechanization's, the
measurements of test runs are Main's, the guest images and the
intermittent rows are Product's.

1. Land the stack-level gate (Mechanization, in flight).
2. Cheap checks first and every refusal in one run (section 5), with the
   stage timings (section 6): small, and they pay on the next landing
   (Mechanization).
3. Fix the intermittent tests on main (rows F1476, F1477): under a
   whole-tree AFTER they block everyone (Product).
4. Cut the no-change floor (section 7): measured, it is the wait for a
   machine slot. The cut is AFTER in two invocations, built with step 2
   (Mechanization); Main measures it afterwards (row F1496).
5. The check that declared inputs are everything a test reads (row
   F1494, Mechanization), which the trust in the cache rests on.
6. Cached red verdicts (section 2): first the test that BEFORE's results
   cannot reach AFTER, then the holes.
7. Chained records in the hook (section 4).
8. Measure two runs at once (Main, row F1497), then drop the exclusive
   turn (section 3): a change to `AGENTS.md` and to how the three
   sessions message each other.
9. The fan-out (section 7).

`tools/history_gate.sh`, the test-first tool and `AGENTS.md` are not in
`tools/gated_files.txt`, so a step needs a `Russ-approved:` trailer only
where it touches a file that is, such as `.bazelrc` (Mechanization).

## Rulings after the approval

Relayed to Main by Mechanization, 2026-12-12; russ's words are quoted as
Mechanization sent them. They change the order of work above where they
differ from it.

- "Yes. The stack-level gate can land ahead of Product's stack." Product
  reruns under it; a gate of Product's already running lands normally if
  it passes first.
- "I agree to your 4 requests.", to these of Mechanization's:
  1. A docs-only range judged by the tree checks alone: withdrawn by
     Mechanization on Main's objection (after the split of section 7 such
     a range is all cache hits) and not built.
  2. The exclusive turn is dropped once the stack-level gate and the
     two-invocation AFTER are on main, with "next: TIP" kept. Chained
     records follow it, and Main's trial of two runs at once (row F1497)
     is a measurement afterwards, not a condition.
  3. The intermittent tests of rows F1476 and F1477 are quarantined until
     fixed, on two conditions put to russ with the request: their fix
     keeps its priority, and they still run on main after each landing,
     reported and refusing nothing. Product makes the commit, with a
     `Weakens:` trailer that names the rows.
  4. Until the split lands, a session running the whole tree splits it by
     hand: the remote part with `--test_tag_filters=-no-remote-exec`, then
     the `no-remote-exec` tests alone.

## The landing lane (on main, 76357976f)

On 2026-12-12 Main's docs-only landing took 55 minutes, about ten seconds
of it work: every Bazel command of the gate, the three tool builds
included, waited in `tools/agents/bazel_gate.py` for units that
exploratory test runs held. The exclusive turn did not help, since it
orders landings among themselves and not against test runs. The wrapper's
old land class could not be used: it is given only to the exact command
`bazel test --config=presubmit //...` (Mechanization).

russ, to Main: "Ok, this is unacceptable. I want this fixed. Now. You are
exempt from rules, and can bypass the gate." The fix landed without the
gate, with that said in its record and its commit message:

- `tools/history_gate.sh` exports `DCFS_BAZEL_GATE_LANDING=1`;
- with it set, the wrapper holds one lock, `landing`, in place of units,
  so a gate's commands wait only for another landing;
- the caps stay those of the command's weight, so the cost is one
  landing's local load on top of the four units.

The variable is for the gate. Section 7's split of AFTER and
`--config=remote` on the tool builds are still worth building, to lower
that load, but a landing no longer needs them to get through.

## Questions for the reviewers

For russ:

1. Does a cached red verdict count, on the same argument as a cached pass?
   Answered: yes, with the inputs check of row F1494 (section 2).
2. Is dropping the exclusive turn (section 3) acceptable once reruns are
   cheap, with "next: TIP" as the only ordering left? Answered: "Yes
   dropping the exclusive landing turn is acceptable."
3. May the hook accept a chain of passes (section 4)? Answered: "Yes the
   hook can accept a chain of passed ranges".

For Mechanization (answered 2026-12-12, folded into sections 2 and 3):

4. (a) or (b) for the red cache? (a), not inverting.
5. Is the admission tool enough for two whole-tree runs at once? For two,
   yes; not for three. Still open: space on the output-base file system.
6. Which fix-round items on `gate-stack-level` does this make harder?
   One: `Fixes-test:` targets must run uncached in AFTER, now an
   exception in section 2.

For Product (answered 2026-12-12):

7. Does anything in your landings need the exclusive turn for a reason
   other than a wasted gate? No: a stack that must land whole is one
   range.
8. How far does row F1479 cut the 248-test fan-out, and when? See
   section 7; not started, no date.

For russ and Mechanization:

9. Under the stack-level gate, does a code commit that changes no
   behaviour still carry `No-behaviour-change:`, so that the reader knows
   which commits the range's tests cover? Answered by russ, to Main ("I'll
   take your recommendation"): keep it, optional in a mixed range, never a
   new check. The stack-level gate already reads it per commit: BEFORE is
   skipped only when every code commit carries it, and a waived commit's
   tests do not count toward BEFORE (Mechanization).

For everyone: what here weakens a protection? Say which one and how.
