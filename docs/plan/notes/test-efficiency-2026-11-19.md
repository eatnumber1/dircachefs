# Test efficiency, round 1 (F1119, 2026-11-19)

russ, 2026-11-19, asked whether we run the right tests at the right
time, whether we duplicate work, and whether the slow test times can
shrink without lowering test quality (F1119). This is round 1. The
constraint holds throughout: no test is weakened, skipped or loosened
for speed. Moving work to postsubmit is an option russ named: round 1
proposes no move and did not assess any candidate; round 2 does, and
each candidate goes to russ with its risk stated. Where a number is
missing, the note says "not measured" and why; round 1 learned that the
records kept today cannot answer some of the questions (finding 1).

Method: the survey was three read-only workers (gpt-6.1-sol, dispatched by
Hoare, the foreman of the tests effort) that surveyed the stages, the slowest
targets and the cache records. They could read files but not run commands, so
their reports were partial. I (Claude Sonnet 5.5, Hoare's session, the model
that wrote this note and its commit) took every measured number below from
Bazel's output, git and the files named, each with the literal command its
capture starts with (the presubmit capture is a land-log excerpt: its header's
command is the sed that cut it, its first line the land's own command, which ran
2026-11-18 UTC), run on 2026-11-19; findings 1, 3 and 7 come from reading
`bazel_gate.py`, `merge_lane.py`, the rule files and the survey, not from a
captured command. Times are Pacific unless a log says UTC. TLC's own progress
and start and finish stamps appear to be UTC, inferred from one progress line 53
s before a harness timeout line labelled UTC (finding 6), not confirmed (the
stamps of `test.log` show no zone). If so, the `large_test` start of 05:48:06 on
2026-11-04 in finding 5 is UTC, 2026-11-03 in Pacific time. The ranking of
finding 4 comes from the script below, which reads each lane's `bazel-testlogs`;
its capture ran it from lane-36, taking the script out of this note's committed
text on the branch:

```python
import glob, os, re, time
best = {}
for lane in glob.glob("/home/russ/Sources/dircachefs/lanes/lane-*"
                      "/bazel-testlogs"):
    root = os.path.realpath(lane)
    if not os.path.isdir(root):
        continue
    for dp, dn, fn in os.walk(root):
        if "test.xml" not in fn:
            continue
        p = os.path.join(dp, "test.xml")
        try:
            st = os.stat(p)
            s = open(p, errors="replace").read(3000)
        except OSError:
            continue
        m = re.findall(r'<testcase[^>]* time="([0-9.]+)"', s)
        t = max([float(x) for x in m] or [0])
        tgt = dp[len(root):]
        fail = "<error" in s or "<failure" in s
        if tgt not in best or st.st_mtime > best[tgt][0]:
            best[tgt] = (st.st_mtime, t, lane.split("/")[-2], fail)
print(len(best), "targets with test.xml (latest per target, across lanes)")
print("sum of latest wall seconds: %.0f" % sum(v[1] for v in best.values()))
for k, v in sorted(best.items(), key=lambda kv: -kv[1][1])[:14]:
    day = time.strftime("%Y-%m-%d", time.localtime(v[0]))
    print("%7.0f s  %s  %s %s%s" % (
        v[1], day, v[2], k, " FAIL" if v[3] else ""))
```

The capture of finding 4 runs exactly this block, taken out of this file, and
pipes its output through head. Hopper's F1080 owns the land and merge path and
Dijkstra's F1084 owns gate scheduling; their areas are marked below and nothing
of theirs is redone. Where F1084's row is: when the F1119 row was written it was
on the unlanded branch `p2-f1084-model`; it is on main since
(7edd737a1) and in this branch's base.

## Findings, ranked

### 1. The records cannot say which targets run again, or what it costs

Each presubmit leaves one record per tree (a file named by the tree
hash), and a second run of the same tree replaces the first. The raw
build event file is deleted when the gate ends
(`tools/agents/bazel_gate.py`, a temporary directory removed at the end,
read by the survey worker). So the repeated-run count per tree, the
per-target execution count and the seconds of rework are not measured.
These were the questions russ asked first.

Cost: unmeasured, which blocks every other ranking below from being
more than a table of last runs.

Proposed change: one append-only record per invocation (tree, invocation id,
lane, enqueue, start and end times, admission wait apart from Bazel time, and
each target's status, cached or executed, with seconds). Risk to test quality:
none; it changes no selection, caching or verdict. Row F1121 is folded into
F1084 (Main msg 370/372) and stays open for what F1084's row lacks (the tree,
the invocation id, per-target seconds, O_APPEND under flock, and that a
failed write must not fail the run); the record is built in F1084's gate
record (one gate record, not two), Hoare building it test first with
Dijkstra reviewing.

### 2. One presubmit was almost all cache hits

An excerpt of the land log kept in lane-3 for the presubmit that wrote the
record named in its last line (the tree, and so the run, is tied by that line).
It is a land-log excerpt, not a Bazel test capture: its header's command is the
sed that cut it, its first line the land's own command (which ran 2026-11-18
UTC, `captures/date.txt`); it has no per-target lines, only the summary lines
and the record line. The land's `--ui_event_filters` only add events (every
entry has a `+`), so they are not the cause; lane-3's `user.bazelrc` sets
`test --test_summary=terse`, which lists only failed and flaky tests, and no
test failed. (I read that file now, not as it was when the log was written.)

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/presubmit_log.txt
$ python3 -I /home/russ/Sources/dircachefs/lanes/lane-3.gate/tools/agents/bazel_gate.py bazel test --config=presubmit //... --ui_event_filters=+info,+stdout,+stderr,+fail --test_output=errors
INFO: Invocation ID: 94254a8a-219c-43f4-9aac-31517f1c8464
INFO: Analyzed 3063 targets (11 packages loaded, 17856 targets configured, 36 aspect applications).
INFO: Found 1249 targets and 1814 test targets...
INFO: Elapsed time: 101.739s, Critical Path: 41.33s
INFO: 1347 processes: 13268 action cache hit, 1250 disk cache hit, 635 internal, 19 linux-sandbox, 2 local.
INFO: Build completed successfully, 1347 total actions

Executed 13 out of 1814 tests: 1811 tests pass and 3 were skipped.
There were tests whose specified size is too big. Use the --test_verbose_timeout_warnings command line option to see which ones these are.
INFO: Build Event Protocol files produced successfully.
bazel_gate: premerge record written: /home/russ/.cache/dcfs-dashboard/premerge/e202178d2ee70f76860ca4631b29503120542bd2.json (tree e202178d2ee7, 1776 listed, 1776 results (medium 0 executed 335 cached, small 13 executed 1428 cached))
```

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/date.txt
17:    "tree": "e202178d2ee70f76860ca4631b29503120542bd2",
21:  "date": "2026-11-18T03:54:34Z",
37:  "tree": "e202178d2ee70f76860ca4631b29503120542bd2"
```

The log has no per-target lines (see the cause above), so the counts rest on
two lines, not on captured per-target statuses: the summary line "Executed 13
out of 1814 tests" (1814 test targets, 13 executed) and the record line. The
record's counts, from the last line of the log capture
above ("bazel_gate: premerge record written"): 1776 results, of which 1763 (99.3
%) were cached and 13 ran (small tests); the elapsed time was 101.739 s, the
critical path 41.33 s. The log reports 1814 test targets and 13 executed; the 38
between that and the record's 1776 are not reconciled here (not measured: I did
not read how the record selects them). The log records no date of its own and no
load; the record's date, from the capture above, is 2026-11-18T03:54:34Z. That
13 ran suggests this tree differed from an earlier tested tree; whether it was a
changed tree or a regate is not recorded. This is one sample and says nothing
about a presubmit after a bigger change. No Hopper figure is cited: the F1080
row only plans its measurement. No change proposed.

### 3. Land's merge runs no tests, and the rule text asks for large ones

Read in `tools/agents/merge_lane.py` (it consumes the presubmit and coverage
records and runs no test) and in the check and merge logs (they build merge_lane
and run Python only). `docs/plan/process.md` and
`docs/rules/process/broken-main-blocks-merges.md` still say a step's directly
affected tests, large ones included, run at merge (russ, 2026-10-26: "Yes I
agree", to Main's proposal; the incident was `//tools/agents:foreman_test`, a
host-only unit test then sized large that a `foreman.py` change could merge
without running, found 2026-10-26 on step 25.193; it has been sized medium since
F304, 2026-10-31, so presubmit runs it now).

The history check the F1122 row calls for, read (no capture; the log entry is
the 2026-10-30 "D1 (foreman-5)" bullet of `docs/plan/log.md`, which has "limit
16"): russ's order of 2026-10-30 deleted the large-tier merge bound
(`docs/plan/log.md`, D1: "the large-tier merge bound is deleted (russ,
2026-10-30)", merged as 748efc5d, the log's eight-character form; in
full 748efc5d84824cf3f2705a976e04466c9ed67e2f). What was deleted is a
bound on how many code merges could pass since main's last full large-tier pass
(MAX_UNVERIFIED, "limit 16"). F295 (merge_lane refusing a large-tier pass with
no large test, F297's exit item 2) is recorded as: "superseded by D1: merged
under F298 (52f028f65), then its consumer was deleted with the large-tier merge
bound and tools/agents/large_tier.py (748efc5d8, process cut 2026-10-30); not
rebuilt (Main, 2026-11-04); the ongoing detection is the nightly act run
(F412)". F412 is open. No record I found takes out the per-step run of directly
affected large tests that the rule's "At merge" sentence asks for; deleting the
bound is no evidence either way. The question for Main or russ was whether that
sentence still holds now that the bound is gone. Main ruled on 2026-11-19, on
russ's own words (D1, and `docs/rules/process/red-ci-until-ship.md`, 2026-10-17:
"No. Until we ship, a red CI is not a problem."), that the code stands and the
rule text is stale: the rule files are reworded (branch `f1122-merge-large`,
lane-125), and the rules review checks that D1 covers the 2026-10-26 words; if
it does not, the question returns to Main for russ.

### 4. The slowest targets are mostly TLC model checks

Latest result per target across the lanes' test logs, 2026-11-19 (3295
targets; the sum of their wall times is a sum of last runs from
different days and loads, not a run time):

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/slowest.txt
3295 targets with test.xml (latest per target, across lanes)
sum of latest wall seconds: 84062
   2706 s  2026-11-18  lane-7 /formal/large_test
   2073 s  2026-11-19  lane-7 /formal/nolock_test
   1996 s  2026-11-18  lane-7 /formal/rename2_nolock_test
   1993 s  2026-11-17  lane-1 /formal/atime_view_noview_w1_test
   1720 s  2026-11-18  lane-7 /formal/rename2_test
   1489 s  2026-11-18  lane-7 /formal/small_coverage_test
    958 s  2026-11-18  lane-7 /formal/interrupt_nolock_test
    939 s  2026-11-17  lane-1 /formal/atime_view_noview_w4_test
    900 s  2026-11-19  lane-120 /formal/atime_held_h_p_c_lc_strictatime_lazy_ext4_opens_to_relatime_test FAIL
    900 s  2026-11-19  lane-120 /formal/atime_held_h_p_c_lc_strictatime_ext4_opens_to_relatime_toggled_test FAIL
    900 s  2026-11-18  lane-16 /formal/atime_held_h_a_c_lc_value_strictatime_ext4_opens_coveredback_test FAIL
    900 s  2026-11-18  lane-16 /formal/atime_held_h_a_c_lc_future_strictatime_ext4_opens_coveredback_test FAIL
    894 s  2026-11-17  lane-1 /formal/atime_view_onlyfsnap_w1_test
    775 s  2026-11-17  lane-1 /formal/atime_view_fsnaprawseq_w1_test
```

All 14 of the slowest are `//formal` targets, so no QEMU test is among them
(where the QEMU targets rank below them is not measured here). Why they are slow
was read in `formal/BUILD.bazel`: each runs TLC over a model configuration.
Targets not on main: four of the list are `atime_held_*` targets that stopped at
900 s (two in lane-16's unlanded branch, finding 6; two in lane-120, FAIL at 900
s per the scan, exit not read, whose branch I did not check); the others in the
list were not checked against main in this round (not measured), so a ranked
target may exist on a lane's branch only. Presubmit tier: a target sized small
or medium runs in every `--config=presubmit` miss (`.bazelrc` filters
`small,medium`). `//formal:foreman_inbox_crash_test` is medium with timeout long
and is outside the top 14 above; its latest run in lane-36 took 738 s
(`captures/inbox.txt`, file dated 2026-11-19T03:13:48), so a cache miss of it
costs about that (one run, load not recorded) on each land whose change reaches
it; `large_test` and `nolock_test` are large (timeout eternal) and are not in
presubmit. Which of the 14 ranked targets are small or medium was not determined
this round. Not measured: CPU against wall (the logs carry TLC progress, not
user and system times). Whether a model can be split or sharded without changing
the property it checks is a protocol question, not proposed here.

### 5. One target took 24 minutes on one day and 45 on another

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/large.txt
lane-7/bazel-testlogs/formal/large_test/test.log:36:Starting... (2026-11-18 15:22:17)
lane-7/bazel-testlogs/formal/large_test/test.log:95:Finished in 45min 05s at (2026-11-18 16:07:21)
lane-3/bazel-testlogs/formal/large_test/test.log:18:Starting... (2026-11-04 05:48:06)
lane-3/bazel-testlogs/formal/large_test/test.log:54:Finished in 24min 00s at (2026-11-04 06:12:05)
testcase name="formal/large_test.sh" status="run" duration="2706" time="2706"
```

Same target, two lanes, 14 days apart: 24 min 00 s and 45 min 05 s (the log's
own figures; the 2706 s of finding 4 is the test.xml time of the same run, one
second more than the log's 45 min 05 s = 2705 s). `formal/BUILD.bazel` has a
comment above the target:

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/largecomment.txt
1035-# Larger bounds. Timeout: 10,239,570 distinct states since step 12.7b's
1036-# reply ghost (9,164,576 before it); the CI runner took 634 s for
1037-# 7,238,097 (about 88 us per state), so about 900 s for the states alone,
1038-# and ReplyObservable, checked on every one of its 65.6M transitions, more
1039-# than doubles that (64 min alone at load 9-12 on russ's machine against
1040-# 27 min without it at load 11): about 2,000 s, past "long"'s 900 s.
```

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/csrc.txt
e3be792f5 2026-10-08T11:12:28-07:00 12.7b: large_test's comment and README: ReplyObservable doubles its time (
60f08134d 2026-10-08T11:12:28-07:00 12.7b: state counts of MC_large and MC_nolock with the reply ghost
```

As written, the comment sets an expectation: about 2,000 s, past the "long"
limit of 900 s, and a pair of figures taken at similar load (64 min with the
reply check alone at load 9-12, 27 min without it at load 11). Its latest
change, by the line history of the comment in the capture above (taken in
lane-3), is e3be792f5, 2026-10-08 (step 12.7b), before both runs, so it does not
explain 24 against 45 minutes. Row F1123 starts from it: find whether the model
grew between the two runs or the machine was loaded; the logs do not record the
load of either run (not measured). Change nothing in the target first.

### 6. Two targets of a lane's branch stop at 900 s with TLC still working

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/atime_value.txt
39:Progress(14) at 2026-11-19 05:36:05: 8,024,191 states generated (329,672 s/min), 954,098 distinct states found (36,335 ds/min), 458,131 states left on queue.
40:-- Test timed out at 2026-11-19 05:36:58 UTC --
duration="900" time="900"><error message="exited with error code 142"
```

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/atime_future.txt
38:Progress(12) at 2026-11-19 05:27:06: 6,531,062 states generated (504,305 s/min), 984,377 distinct states found (68,698 ds/min), 562,916 states left on queue.
39:-- Test timed out at 2026-11-19 05:27:59 UTC --
duration="900" time="900"><error message="exited with error code 142"
```

Both `atime_held_h_a_c_lc_*_strictatime_ext4_opens_coveredback_test` targets
(value and future) ended at 900 s with exit code 142, at 05:36:58 and 05:27:59
UTC on 2026-11-19. The last progress line of each, captured above (value: 458131
states left on the queue; future: 562916), shows TLC still working when the
limit cut the run, so it was not a hang. These targets are not on main (main's
`formal/atime_matrix.bzl` names `atime_<design>_<cell>` with other limits): they
are in lane-16, on the unlanded branch `step-25.28g-design`; the row F1084 text
names Brooks's 25.28g design, so I take Brooks to be the owner (to confirm). Row
F1124 is rescoped: tell that branch's owner. The F1032 class
(`docs/rules/style/load-agnostic-tests.md`) covers main's `//formal` sweep and
is not joined to this.

### 7. Duplicates on one tree, from the code

From the survey, checked against the workflow and the mutation script:
CI fast and CI presubmit both select the eligible small targets
(`.github/workflows/ci.yml`), and the scheduled TLA mutation runs a
fast phase and then a presubmit phase over the same applied mutant
(`tools/mutation/mutate.py`). Neither is shown to cost a measured
amount: the records of finding 1 would say. CI coverage, the sanitizers
and noisy mode run the same labels in changed configurations, which is
different work, not a duplicate. No change proposed until finding 1 is
fixed.

## Recurrence: N for "every N lands"

russ's ruling (2026-11-19, relayed by Main): the study recurs every N
lands, event-driven, no clock (F957). Measured land rate:

```capture=docs/plan/notes/test-efficiency-2026-11-19/captures/lands.txt
newest 2026-11-18T17:20:34-08:00
120 commits with any Reviewed-By trailer; oldest 2026-11-12T00:54:14-08:00
newest 2026-11-18T17:20:34-08:00
109 commits with an Opus Reviewed-By trailer; oldest 2026-11-12T00:54:14-08:00
2026-11-19T05:26:30-08:00
```

Two counts of commits on origin/main, counted from lane-3 at the capture time
(the remote-tracking ref as of that lane's last fetch), since 2026-11-12T00:00
(the capture's first lines): 120 carry a Reviewed-By trailer of any model and
109 an Opus one. A land probably leaves one such tip; that, and that a land can
carry an earlier branch commit's own record-backed trailer
(`tools/agents/land.py`, step 2), are not measured here, so a commit is taken as
about one land. Over the span from the oldest to the newest of them
(2026-11-12T00:54 to 2026-11-18T17:20, 6.68 days) that is 18.0 and 16.3 a day;
over the window from the `--since` bound to the capture time (2026-11-19T05:26,
7.23 days, the capture's last line) it is 16.6 and 15.1 a day, so the rate
depends on where the window ends. N awaits russ's ruling (he set no number, and
none is measured): for scale, 100 lands would take 5.6 to 6.6 days at this
rate. N goes in config, not code. Row F1125 builds the
trigger test first, with Hopper (land is his) and Hamming reviewing.

## Rows

| Row | Change | Risk to test quality |
|---|---|---|
| F1121 | Per-invocation record, folded into F1084; open for five items | None |
| F1122 | Reword the large-test text of the merge rule | None |
| F1123 | Why large_test took 24 then 45 minutes | None |
| F1124 | Tell the owner of lane-16's 900 s targets | None |
| F1125 | Every-N-lands trigger, N in config | None |

Round 2 measures what finding 1's record then holds, per target, and
assesses the candidates for postsubmit.
