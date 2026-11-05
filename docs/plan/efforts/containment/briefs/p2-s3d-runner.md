# p2-s3d-runner.md

Verbatim copy of a live brief.

```text
You are the worker for step P2-S3d: the CORE of the lane-containment merge runner (its state
machine over the spool, with the real commands behind an interface). Lane:
$REPO/lanes/lane-7, branch p2-spool-runner (from main). Start EVERY shell command
with `cd $REPO/lanes/lane-7 || exit 1;`; never mix `&&` and `;` across a cd.
Foreground commands. Never push.
SHELL RULES: your Bash tool may refuse (and end your run on) grep/cat/head/ls pipelines, commands
naming ~/.cache/bazel or bazel-*, process listings, `pgrep -f`, or `bazel ... | tail` in a chain.
Use Read, Grep, Glob. Evidence at test time: `python3 -I tools/agents/bazel_gate.py bazel test --test_output=errors TARGET >| .review/NAME.log 2>&1`. Every Bazel command through
`python3 -I tools/agents/bazel_gate.py bazel ...`. No new shell scripts, no new Python. Commit after
each step: subjects `agents: spool: ...` (72 columns, body lines 72), trailer
[Sensitive or blind-key reference omitted.]

Read first: AGENTS.md, docs/rules/index-code.md, docs/rules/index-tests.md, docs/rules/index-protocol.md,
docs/plan/notes/lane-containment-deploy-2026-10-31.md sections 5, 6, 8a (the design: the runner is
DUMB (russ): validate, run main's merge_lane --check, merge, publish, answer; it runs no presubmit and
no test; a tip that is not a fast-forward of main is refused when the request is taken),
formal/lane_containment.tla (the section "The runner": RunnerTake, RunnerRefuse, RunnerCheck,
RunnerFetch, RunnerGate, RunnerPublish, RunnerMerge, RunnerKeepFetch, RunnerKeepRef, RunnerAnswer,
RunnerCrash, RunnerRestart, Completes; the invariants MainWrittenOnlyByRunner, MergeOnlyAfterCheck,
RefusedRequestLeavesMainUnchanged, AnswersWrittenOnlyByRunner, EveryRequestAnswered) and
formal/README-lane-containment.md "The runner, the only writer of main", the merged libraries
tools/agents/atomic_file.{h,cc}, spool_protocol.{h,cc} (ParseRequest, CheckAgainstRepos, RepoView,
CheckIdMatchesStem, AnswerJson) and tests (copy their style: tests are `qemu_cc_test`s).

WHAT: `//tools/agents:spool_runner` (spool_runner.h/.cc, namespace dcfs::spool). The COMMANDS are an
interface the tests fake; the real implementation (git, bazel) is a LATER step, do not write it:
  class Operations : public RepoView {   // RepoView's three questions plus:
    virtual bool IsFastForward(const SpoolRequest&) = 0;            // lane tip descends from main's tip (read only)
    virtual Outcome MergeLaneCheck(const SpoolRequest&) = 0;       // merge_lane --check in the runner's checkout
    virtual Outcome MergeLaneMerge(const SpoolRequest&) = 0;       // merge_lane in the runner's checkout (fetch, gates, ff THERE; writes nothing in main)
    virtual absl::Status PublishObjects(const SpoolRequest&) = 0;  // fetch the checked commits from the runner's checkout into main (objects only)
    virtual absl::Status FastForwardMain(const SpoolRequest&) = 0; // fast-forward main's ref and tree
    virtual absl::Status KeepFetch(const SpoolRequest&) = 0;       // fetch the lane's branch into main (objects)
    virtual absl::Status KeepRef(const SpoolRequest&) = 0;         // create refs/heads/keep-NAME (create-only)
    virtual bool MainHasObjects(const SpoolRequest&) = 0;          // restart: are the checked commits in main already
    virtual bool MainAtCommit(const SpoolRequest&) = 0;            // restart: has the fast-forward happened
    virtual bool MainHasKeepRef(const SpoolRequest&) = 0;
  };  struct Outcome { bool ok; std::string tail; };
  class Runner(spool_dir, Operations&): `absl::Status RecoverAndRun()` is the loop body in small
  steps the tests call: `Recover()` (startup: answers every work/ record that has no answers/ file,
  see below), `absl::StatusOr<bool> RunOne()` (takes the smallest-named file of incoming/, ignoring
  names starting with '.', handles it completely, returns false when incoming/ is empty).
  The loop that WAITS (inotify on incoming/) is a later step; RunOne is what you build.
  RunOne per request, in this order, each stage recorded DURABLY first (WriteFileAtomically of
  work/ID.json = {"id", "stage"} with stages taken, checked, fetched(= merge_lane merged in the
  runner's checkout), published, merged, keep_fetched, answered) and the answer written (atomically,
  answers/ID.json, AnswerJson) and the incoming file removed LAST, after the answer is durable:
   1. read incoming/NAME.json; ParseRequest; CheckIdMatchesStem(request, NAME); CheckAgainstRepos.
      Any failure: answer refused with the reason (a request that does not even parse is answered
      under the file's stem as id if the stem IsValidId, else the file is moved to work/bad-<stem>
      and no answer can name it). Nothing else happens (RefusedRequestLeavesMainUnchanged).
   2. kind check: IsFastForward else refuse "tip is not a fast-forward of main: rebase"; then
      MergeLaneCheck: granted with its tail, or refused with its tail.
   3. kind merge: IsFastForward (else refuse at once, naming that rebase is needed); MergeLaneCheck
      (fail: refuse); MergeLaneMerge (fail: refuse; main is untouched); then PublishObjects
      (record published) then FastForwardMain (record merged): any error here is an answer
      refused with the error, saying what state main is in; then answer granted.
   4. kind keep_ref: KeepFetch (record keep_fetched), KeepRef; answer granted.
  Recover(): for each work/ID.json without answers/ID.json, decide from main's OWN state
  (never from memory): merge kind: if MainAtCommit -> answer granted (record merged); else if
  stage published or MainHasObjects after stage >= fetched... use exactly the model's rule
  (`Completes`: objects are in main and the ref is not -> run FastForwardMain, then grant);
  else refuse "the runner restarted; main is unchanged; submit again". keep_ref: MainHasKeepRef ->
  granted; MainHasObjects (KeepFetch done) -> run KeepRef then grant; else refuse. check kind:
  refuse "the runner restarted; ask again" (a check writes nothing). Recover never re-runs
  MergeLaneCheck/MergeLaneMerge. An unreadable work record is moved to work/bad-<stem>, logged in
  the status returned, never guessed.
TEST FIRST: commit the tests and BUILD targets alone first (a red run captured under .review/),
then the code. Tests (qemu_cc_test, spool dir under /tmp in the guest, a FakeOperations recording
its calls in order and able to fail each call): a granted check; a refused check; each refusal of
step 1 (bad JSON, id != stem, lane not a clone, branch missing, keep ref exists) with ZERO calls
of the writing operations; not a fast-forward (no MergeLane* call); the whole merge in the model's
order (calls: IsFastForward, MergeLaneCheck, MergeLaneMerge, PublishObjects, FastForwardMain,
answer written after, incoming removed after the answer); a failing MergeLaneCheck / MergeLaneMerge
/ PublishObjects / FastForwardMain each answers refused and leaves the later calls unmade;
keep_ref's two steps; the order of two requests (smallest name first); a `.tmp` hidden file is
ignored; and CRASH tests: stop RunOne after each stage (a FakeOperations hook that returns a
status "crash" from the Nth write, or a Runner option `stop_after_stage`) then Recover() with a
fresh Runner: after published-before-merged the fast-forward is completed and the answer is
granted (the model's Completes); after merged-before-answered the answer is granted; nothing
recorded -> refused; an answered request is not answered twice. Table-drive the stages. COVERAGE:
the diff-coverage check fails any changed line or branch with no hit: every branch, each error
return, each `= default`, override and virtual destructor (destroy through the base) needs a test or
a justified row in docs/coverage.md "Exempt changed lines". Style checks: named constants (no magic
numbers), non-const locals, include what you use, direct deps in BUILD.
When done run `python3 -I tools/agents/bazel_gate.py bazel test //tools/agents:spool_runner_test //tools/agents:spool_protocol_test //tools:format_test //tools:style_checks_test //tools:repo_shape_test --test_output=errors`
(`bazel run //tools:format` if format_test fails; style_checks_test lists its findings in the test
log: read it). Keep logs under .review/. Finish with `Delegated:` (none unless you delegated), the
commits, the evidence file names, and JOB-COMPLETE.
```
