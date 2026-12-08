#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Land reviewed branches through an exact-tree merge queue (F1080).

    python3 -I lanes/lane-N.gate/tools/agents/land.py --lane N --branch BRANCH

Main's gate checkout supplies land, bazel_gate.py, premerge.py and merge_lane.
A lane copy hands over before admission (F474). --dry-run runs only ancestor
checks and changes nothing. Admission retains the existing ancestor/refusal
and review steps, including followup numbers, retained findings, patch-id
verdict carry and backed Reviewed-By trailers.

Enqueue records the reviewed commit. One runner tests the FIFO head as one
linear tree on origin/main, through main's bazel_gate.py and the batch's
--config=presubmit. Integration never rewrites author branches. A singleton
on the exact base runs presubmit in its warm author checkout: that writes
`.review/premerge_failure.json` and refreshes the adjacent `.gate` checkout.
Check and merge run under the land lock, never the presubmit. A moved base
invalidates the result; another StartTest integrates on the new base outside
the lock. Main's merge_lane rechecks every member's source and integrated
review, red-main refusal, combined-tree premerge evidence, commit subjects,
clean main and repo shape before git merge --ff-only.

The actions and controls are formal/merge_queue.tla; the integration design
is docs/plan/notes/merge-queue-design-2026-11-21.md. Dashboard queue state and
commit-keyed receipts survive runner restarts; a pending-land journal closes
the crash window between fast-forward and consuming the queue prefix.
Each failed step names its reason and the last 20 lines of its .review log.
Durations are observations only: no timer, polling or infrastructure retry.
"""

import argparse
import contextlib
import fcntl
import json
import os
import shutil
import subprocess
import sys
import time

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import followups  # noqa: E402
import merge_queue  # noqa: E402
import premerge  # noqa: E402
import review_findings  # noqa: E402
import review_verdict  # noqa: E402

# The sources of main's land this process runs on (F474): land.py and every
# module of the gate checkout's tools/agents that it loads; SelfFilesTest in
# land_test.py walks the imports and is the authority on the list.
SELF_FILES = ("land.py", "review_verdict.py", "dashboard_lanes.py",
              "premerge.py", "followups.py", "priority_class.py", "tell.py",
              "slice_score.py", "review_findings.py", "main_inbox.py",
              "inbox.py", "liveness_scan.py", "admission_policy.py",
              "admission_reservations.py", "api_credit.py", "merge_queue.py",
              "api_audit.py", "console_balance.py")


def read_sources(directory):
    """The bytes of SELF_FILES in `directory` (None for one that is not
    there): what a process started on, to compare with what the gate
    checkout holds after it moves."""
    sources = {}
    for name in SELF_FILES:
        try:
            with open(os.path.join(directory, name), "rb") as f:
                sources[name] = f.read()
        except OSError:
            sources[name] = None
    return sources


STARTED_WITH = read_sources(os.path.dirname(os.path.abspath(__file__)))

# The steps' logs, in the lane: both streams of a step's commands, truncated
# at the step's first command and appended after, which is what the shell's
# `>|` (write, clobbering) and `2>&1` do for the one-command steps.
LOG_DIR = ".review"
STEP_LOG = os.path.join(LOG_DIR, "land-%s.log")
# The tail a failed step prints: the land spec's "the last 20 lines of that
# step's log".
TAIL_LINES = 20
# The advice a refusal names when the branch is not on main: the regate
# rebases it by itself, so this is for a regate that failed.
REBASE_ADVICE = "rebase onto origin/main in the lane and run land again"
# Main's land.py changed under this process: it hands over to main's land.
HAND_OVER = "main's land.py changed: hand over to main's land"
# The lock that lands take, one at a time, in the directory of the lanes.
LAND_LOCK = ".land.lock"
# Like merge_lane.RED_RECORD, shared state belongs to the host dashboard,
# not a checkout which an author's rebase or a gate refresh can replace.
QUEUE_RECORD = "merge_queue.json"
# BatchSize of formal/MC_merge_queue.cfg. No fill timer or user setting:
# take up to the modelled size from the currently available FIFO head.
QUEUE_BATCH_SIZE = 3
# One standalone clone with its own .gate under merge_queue.runner.lock, so
# every batch shares one warm Bazel output_base (bazel-kvm.md,
# warm-lanes-only.md).
QUEUE_TREE = "lane-200"
QUEUE_BRANCH = "merge-queue-tested"
ANCESTOR = "ancestor"
REVIEW = "review"
PRESUBMIT = "presubmit"
CHECK = "check"
MERGE = "merge"


def read_queue(env, batch_size):
    """The queue's state as its file holds it.

    Its caller holds the dashboard lock. A missing file is Init; corrupt
    or unreadable state is no answer.
    Loading does not perform Restart: ordinary Enqueue callers must not
    discard another runner's current test or its split level.
    """
    try:
        with open(env.path(QUEUE_RECORD), encoding="utf-8") as source:
            record = json.load(source)
    except FileNotFoundError:
        return merge_queue.QueueState(batch_size)
    state = merge_queue.QueueState.from_record(record)
    if state.batch_size != batch_size:
        raise ValueError("persisted merge queue batch size differs")
    return state


@contextlib.contextmanager
def queue_transaction(env, batch_size):
    """Read, modify and write admissions under the dashboard lock.

    The state is read_queue's.
    """
    with dashboard_lanes.lock(env):
        state = read_queue(env, batch_size)
        yield state
        premerge.write_json(env.path(QUEUE_RECORD), state.record())


def queue_outcome_path(env, member):
    """Commit-keyed receipts let waiting invocations observe another runner."""
    if not review_verdict.OBJECT_ID.fullmatch(member["tip"]):
        raise ValueError("queue receipt requires a full commit id")
    return env.path(os.path.join("merge_queue_results",
                                 member["tip"] + ".json"))


def queue_outcome(env, member, outcome=None):
    """Write a bounded completion receipt, or read one (None if expired).

    Admission invalidations and the runner serialize writes/pruning using a
    separate results lock, never acquiring the dashboard lock inside it.
    Retain one maximum completed batch, the journal's maximum member count:
    QUEUE_BATCH_SIZE derives from formal/MC_merge_queue.cfg, not a new cap.
    """
    path = queue_outcome_path(env, member)
    if outcome is not None:
        with dashboard_lanes.lock(env, "merge_queue.results.lock"):
            write_queue_outcome(path, outcome)
        return outcome
    try:
        with open(path, encoding="utf-8") as source:
            return json.load(source)
    except FileNotFoundError:
        return None


def move_queue_outcome(env, member, renamed):
    """Moves the receipt of `member` to `renamed`, its commit's new id.

    The log beside the receipt (NAME.log) moves with it, and a receipt
    that names that log names it where it now is. It is a move and no
    second receipt, which would take another of the few places
    write_queue_outcome keeps. A member with no receipt has none after."""
    old, new = (os.path.splitext(queue_outcome_path(env, each))[0]
                for each in (member, renamed))
    with dashboard_lanes.lock(env, "merge_queue.results.lock"):
        try:
            with open(old + ".json", encoding="utf-8") as source:
                outcome = json.load(source)
        except FileNotFoundError:
            return
        if outcome.get("log") == old + ".log":
            outcome["log"] = new + ".log"
        # The new receipt first: whatever step fails after it, the move
        # the other way finds a receipt to move, and until it is written
        # the old one stands beside its log.
        premerge.write_json(new + ".json", outcome)
        if os.path.exists(old + ".log"):
            os.replace(old + ".log", new + ".log")
        os.unlink(old + ".json")


def clear_failed_outcome(env, member):
    """Forget a failure receipt of this commit when it is admitted again, so
    that an old refusal is not read back as the answer to the new
    admission. A receipt that landed is kept."""
    path = queue_outcome_path(env, member)
    with dashboard_lanes.lock(env, "merge_queue.results.lock"):
        try:
            with open(path, encoding="utf-8") as source:
                if json.load(source).get("ok"):
                    return
            os.unlink(path)
        except FileNotFoundError:
            pass


def write_queue_outcome(path, outcome):
    """Write and bound receipts while the caller holds the results lock."""
    premerge.write_json(path, outcome)
    directory = os.path.dirname(path)
    receipts = [os.path.join(directory, name)
                for name in os.listdir(directory) if name.endswith(".json")]
    receipts.sort(key=lambda name: (os.stat(name).st_mtime_ns, name))
    expired = [name for name in receipts if name != path][
        :max(0, len(receipts) - QUEUE_BATCH_SIZE)]
    for old in expired:
        os.unlink(old)
        try:
            # The receipt's log sits beside it: NAME.json, NAME.log.
            os.unlink(os.path.splitext(old)[0] + ".log")
        except FileNotFoundError:
            pass


def queued_tips(env, members, log, refusals=None):
    """Capture actual branch refs, not a remembered HEAD or a branch name.

    With `refusals` (a dict), a member that is dirty, off its branch or
    without its branch ref gets the tip None and its reason in `refusals`:
    Invalidate evicts it and the clean members behind it still land
    (formal/merge_queue.tla:GoodLands). Without it, the first one raises.
    """
    tips = {}
    for member in members:
        source = os.path.join(env.lanes_root, "lane-" + member["lane"])
        why = None
        if git_out(1, ANCESTOR, source, log, "status", "--porcelain"):
            why = "queued member: the tree is not clean: " + member["branch"]
        else:
            on = run_git(source, log, "a", "symbolic-ref", "--short", "HEAD")
            if on.returncode != 0 or on.stdout.strip() != member["branch"]:
                why = "queued member branch changed: " + member["branch"]
        if why is None:
            result = run_git(source, log, "a", "rev-parse", "--verify",
                             "refs/heads/" + member["branch"])
            if result.returncode != 0:
                why = "cannot resolve queued branch " + member["branch"]
            else:
                tips[member["lane"]] = result.stdout.strip()
        if why is not None:
            if refusals is None:
                raise StepFailed(1, ANCESTOR, why, log)
            refusals[member["lane"]] = why
            tips[member["lane"]] = None
    return tips


@contextlib.contextmanager
def lane_objects(*lane_dirs):
    """Let git in the batch clone read each member lane's objects.

    GIT_ALTERNATE_OBJECT_DIRECTORIES (git(1), "Git Environment Variables")
    names object directories git searches and never writes; a review
    record may name a pre-rebase commit that only the member's lane holds.
    Same as merge_lane.objects_of, which land.py does not import (it runs on
    SELF_FILES); the caller's value is restored afterwards.
    """
    paths = []
    for lane_dir in lane_dirs:
        done = subprocess.run(
            ["git", "-C", lane_dir, "rev-parse", "--path-format=absolute",
             "--git-path", "objects"], capture_output=True, text=True,
            check=False)
        if done.returncode != 0:
            raise OSError("cannot find the objects of %s: %s"
                          % (lane_dir, done.stderr.strip()))
        paths.append(done.stdout.strip())
    name = "GIT_ALTERNATE_OBJECT_DIRECTORIES"
    saved = os.environ.get(name)
    os.environ[name] = os.pathsep.join(([saved] if saved else []) + paths)
    try:
        yield
    finally:
        if saved is None:
            del os.environ[name]
        else:
            os.environ[name] = saved


def integrate_queue_member(env, workspace, member, base, parent, log):
    """StartTest constructs one member and attributes deterministic refusals."""
    source = os.path.join(env.lanes_root, "lane-" + member["lane"])
    git_out(3, PRESUBMIT, workspace, log, "fetch", "--quiet",
            source, "refs/heads/" + member["branch"])
    fetched = git_out(3, PRESUBMIT, workspace, log,
                      "rev-parse", "FETCH_HEAD").strip()
    if fetched != member["tip"]:
        raise StepFailed(3, PRESUBMIT, "queued member changed: "
                         + member["branch"], log)
    old_base = git_out(3, PRESUBMIT, workspace, log, "merge-base",
                       base, member["tip"]).strip()
    git_out(3, PRESUBMIT, workspace, log, "checkout", "--quiet",
            "--detach", member["tip"])
    result = run_git(workspace, log, "a", "rebase", "--quiet",
                     "--onto", parent, old_base)
    if result.returncode != 0:
        # git-ls-files(1) --unmerged reports unresolved index stages. A rebase
        # exit alone also covers infrastructure faults (e.g. index.lock),
        # which are not evidence for Reject or an author construction refusal.
        conflicted = git_out(3, PRESUBMIT, workspace, log,
                             "ls-files", "--unmerged", "-z")
        aborted = run_git(workspace, log, "a", "rebase", "--abort")
        if not conflicted or aborted.returncode != 0:
            why = result.stderr.strip() or status_why(result.returncode)
            raise StepFailed(3, PRESUBMIT, "git rebase failed: " + why, log)
        raise MemberRefused(member, "batch rebase conflicted: "
                            + member["branch"], log)
    tip, tree = git_out(3, PRESUBMIT, workspace, log, "rev-parse",
                        "HEAD", "HEAD^{tree}").split()
    old_tree = git_out(3, PRESUBMIT, workspace, log, "rev-parse",
                       member["tip"] + "^{tree}").strip()
    if tree != old_tree:
        try:
            with lane_objects(source):
                entries = review_verdict.rebased_entries(
                    workspace, env.dashboard_dir, tip, member["tip"], parent,
                    premerge.utc_now(), tables=base)
            for entry in entries:
                review_verdict.write_entry(env.dashboard_dir, entry)
        except review_verdict.RecordError as error:
            raise MemberRefused(member, str(error), log, 2, REVIEW) from error
        except OSError as error:
            raise StepFailed(2, REVIEW, str(error), log) from error
    try:
        with lane_objects(source):
            check_earlier_trailers(2, REVIEW, workspace, log,
                                   env.dashboard_dir, main=parent)
    except StepFailed as error:
        raise MemberRefused(member, error.why, log, error.number,
                            error.name) from error
    # `parent`, not the clone's origin/main: that ref can be newer than the
    # base this batch was built on, and no member deletes what it lacks.
    problem = followups_ids_problem(1, ANCESTOR, workspace, log, env, parent)
    if problem is None:
        problem = findings_problem(1, ANCESTOR, workspace, log, parent)
    if problem is not None:
        raise MemberRefused(member, problem, log, 1, ANCESTOR)
    return dict(member, integrated=tip, parent=parent)


def prepare_queue_tree(owner, workspace, base, log):
    """Make the reserved lane-200 a clean standalone clone detached at `base`.

    It is a clone of origin with its own `.gate` (refresh_gate makes that
    worktree of its own repository), never a worktree of whichever lane
    drained first: git here never touches another lane's repository, and
    a later owner finds the same tree and gate.
    """
    if os.path.isdir(workspace):
        # The persistent tree keeps one warm output_base; make it clean.
        run_git(workspace, log, "a", "rebase", "--abort")
    else:
        url = git_out(3, PRESUBMIT, owner, log, "config", "--get",
                      "remote.origin.url").strip()
        git_out(3, PRESUBMIT, owner, log, "clone", "--quiet", "--no-checkout",
                url, workspace)
    git_out(3, PRESUBMIT, workspace, log, "fetch", "--quiet", "origin")
    git_out(3, PRESUBMIT, workspace, log, "checkout", "--quiet", "--force",
            "--detach", base)
    git_out(3, PRESUBMIT, workspace, log, "clean", "-fdq")


@contextlib.contextmanager
def queue_workspace(env, owner, run, log):
    """StartTest: linear integration of immutable reviewed tips, not authors.

    A singleton already on this exact main needs no integration and retains
    its warm lane. Otherwise git-rebase(1) --onto builds in the standalone
    clone.
    Its own `.gate` is main's tip, never batch code.
    """
    members, base = run["members"], run["base"]
    first = members[0]
    source = os.path.join(env.lanes_root, "lane-" + first["lane"])
    ancestor = run_git(source, log, "a", "merge-base", "--is-ancestor",
                       base, first["tip"])
    if len(members) == 1 and ancestor.returncode == 0:
        manifest = os.path.join(owner, LOG_DIR, "merge_queue.batch.json")
        premerge.write_json(manifest, {
            "base": base, "members": [dict(first, integrated=first["tip"],
                                           parent=base)]})
        yield source, first["branch"], manifest
        return
    workspace = os.path.join(env.lanes_root, QUEUE_TREE)
    branch = QUEUE_BRANCH
    manifest = os.path.join(owner, LOG_DIR, "merge_queue.batch.json")
    try:
        prepare_queue_tree(owner, workspace, base, log)
        user_rc = os.path.join(owner, "user.bazelrc")
        if os.path.isfile(user_rc):  # .bazelrc try-imports it
            shutil.copyfile(user_rc, os.path.join(workspace, "user.bazelrc"))
        parent = base
        integrated = []
        for member in members:
            entry = integrate_queue_member(
                env, workspace, member, base, parent, log)
            integrated.append(entry)
            parent = entry["integrated"]
        git_out(3, PRESUBMIT, workspace, log, "branch", "--force", branch,
                parent)
        premerge.write_json(
            manifest, {"base": base, "members": integrated})
        yield workspace, branch, manifest
    finally:
        # Only the private ref is removed; the tree stays for the next batch.
        if os.path.isdir(workspace):
            run_git(workspace, log, "a", "update-ref", "-d",
                    "refs/heads/" + branch)


def queue_base(owner, log):
    """Fetch, then resolve the main identity StartTest/Invalidate use."""
    git_out(3, PRESUBMIT, owner, log, "fetch", "--quiet", "origin")
    return git_out(3, PRESUBMIT, owner, log, "rev-parse", "origin/main").strip()


def current_base(owner, log):
    """queue_base, then main's land: SELF_FILES that changed on main while
    this process worked (step 2, or the wait on runner.lock) are a hand-over,
    never a reason to run steps 3 to 5 on stale code
    (docs/rules/process/fleet-services-run-from-main.md)."""
    base = queue_base(owner, log)
    moved = SourceMoved(3, PRESUBMIT, HAND_OVER, log)
    if not same_land_as_main(owner, moved):
        raise moved
    return base


def queue_failure_targets(workspace, failed):
    """Reject uses main's commit-pinned BEP diagnostic, never log scraping."""
    try:
        with open(os.path.join(workspace, premerge.FAILURE_FILE),
                  encoding="utf-8") as source:
            record = json.load(source)
        if (not isinstance(record, dict) or record.get("marker") is not True
                or type(record.get("status")) is not int
                or record["status"] not in premerge.BLAMED_STATUSES
                or failed.why != status_why(record["status"])
                or record.get("commit") != premerge.git(
                    workspace, "rev-parse", "HEAD")
                or record.get("tree") != premerge.git(
                    workspace, "rev-parse", "HEAD^{tree}")
                or not isinstance(record.get("targets"), list)
                or not all(premerge.valid_label(t)
                           for t in record["targets"])):
            return None
        return sorted(set(record["targets"]))
    except (OSError, ValueError, premerge.GitFailure):
        return None


def return_failed_member(env, member, target, log, stdout, refusal=None):
    """Keep the singleton's failure at its author, even after later batches."""
    author_log = os.path.join(env.lanes_root, "lane-" + member["lane"],
                              LOG_DIR, "land-queue-failure.log")
    with open(log, encoding="utf-8", errors="replace") as source:
        text = source.read()
    # Preserve evidence before attempting a write into the author's lane.
    durable_log = env.path("merge_queue_results/" + member["tip"] + ".log")
    os.makedirs(os.path.dirname(durable_log), exist_ok=True)
    with open(durable_log, "w", encoding="utf-8") as destination:
        destination.write(text)
    try:
        os.makedirs(os.path.dirname(author_log), exist_ok=True)
        with open(author_log, "w", encoding="utf-8") as destination:
            destination.write(text)
    except OSError as error:
        stdout.write("land: author log unavailable: %s; evidence at %s\n"
                     % (error, durable_log))
        author_log = durable_log
    if refusal is None:
        why = "%s failed %s; log %s" % (member["branch"], target, author_log)
    elif isinstance(refusal, GateRefused):
        # merge_lane's own words, not the `$ command` lines land logged.
        said = " ".join(line for line in log_tail(refusal.log).splitlines()
                        if not line.startswith("$ "))
        why = "%s refused by %s (%s): %s; log %s" % (
            member["branch"], MERGE_LANE_TARGET, refusal.why, said,
            author_log)
    else:
        why = refusal.why
    queue_outcome(env, member, {"ok": False, "why": why, "log": author_log,
                                "target": target,
                                "refused": refusal is not None,
                                "number": refusal.number if refusal else 3,
                                "name": refusal.name if refusal else PRESUBMIT})
    dashboard_lanes.lane_state(env, ["lane-" + member["lane"],
                                    "needs-fix", why])
    stdout.write("land: returned to author: " + why + "\n")
    stdout.flush()


def validate_landing_journal(pending):
    """Corrupt recovery state is no answer, never a reason to discard it."""
    if (not isinstance(pending, dict) or set(pending) != {"tip", "run"}
            or not isinstance(pending["tip"], str)
            or not review_verdict.OBJECT_ID.fullmatch(pending["tip"])
            or not isinstance(pending["run"], dict)):
        raise ValueError("invalid landing journal")
    run = pending["run"]
    shape = merge_queue.QueueState(QUEUE_BATCH_SIZE).record()
    shape.update(waiting=run.get("members"), current=run)
    try:
        merge_queue.QueueState.from_record(shape)
    except ValueError as error:
        raise ValueError("invalid landing journal: %s" % error) from error
    if (not review_verdict.OBJECT_ID.fullmatch(run["base"])
            or not all(review_verdict.OBJECT_ID.fullmatch(m["tip"])
                       for m in run["members"])):
        raise ValueError("invalid landing journal commit ids")


def acknowledge_landed(state, run):
    """Complete Apply bookkeeping only after the exact tree already landed.

    Admission may invalidate a source after ff but before this transaction.
    That cannot undo the ff or justify applying its patches a second time.
    Remove only the frozen identities, retaining newly reviewed admissions.
    """
    if state.current == run:
        state.apply(run, run["base"], True)
    elif state.current is None:
        state.forget(run["members"])
    else:
        raise ValueError("another current batch conflicts with landing journal")


def tip_is_landed(owner, tip, base, log):
    """Whether `tip` is in main's history at `base`, in O(1): cat-file -e
    (git-cat-file(1)) says whether this runner has the object at all, and
    merge-base --is-ancestor (git-merge-base(1): 1 is no, another status an
    error) answers without loading main's history. An object this runner
    lacks is not on its fetched main, so it did not land."""
    if run_git(owner, log, "a", "cat-file", "-e",
               tip + "^{commit}").returncode != 0:
        return False
    result = run_git(owner, log, "a", "merge-base", "--is-ancestor", tip,
                     base)
    if result.returncode > 1:
        raise StepFailed(3, PRESUBMIT, "git merge-base failed: "
                         + (result.stderr.strip()
                            or status_why(result.returncode)), log)
    return result.returncode == 0


def landed_outcome(member):
    """The receipt of a member that is on main though no runner of this
    process saw merge_lane print its line: a resumed land prints this one."""
    return {"ok": True, "merged": "merged %s of lane-%s into main: %s "
            "(already landed; recovered)" % (
                member["branch"], member["lane"], member["tip"][:12])}


def restart_queue(env, owner, journal, log):
    """Restart reconciles an interrupted Land before dropping stale evidence."""
    try:
        with open(journal, encoding="utf-8") as source:
            pending = json.load(source)
    except FileNotFoundError:
        pending = None
    if pending is not None:
        validate_landing_journal(pending)
        base = current_base(owner, log)
        if tip_is_landed(owner, pending["tip"], base, log):
            with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
                acknowledge_landed(state, pending["run"])
                for member in pending["run"]["members"]:
                    queue_outcome(env, member, landed_outcome(member))
        os.unlink(journal)
    with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
        state.restart()  # Restart: abandon current evidence, not admission.


def observe_queue(env, log, skip_lane=None):
    """(snapshot, tips, refusals): the waiting members and what their
    sources hold now, observed with git outside the dashboard lock."""
    with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
        snapshot = [m for m in state.waiting if m["lane"] != skip_lane]
    refusals = {}
    return snapshot, queued_tips(env, snapshot, log, refusals), refusals


def invalidate_observed(env, state, base, observation, landed=()):
    """Invalidate the members whose source changed since the observation.

    A member in `landed` is on main already (it landed outside the queue):
    it is consumed with an ok receipt, not tested again.

    Admission can replace an identity while git runs: only members still
    waiting unchanged are judged, never a new identity by an old source.
    """
    snapshot, observed, refusals = observation
    tips = {m["lane"]: (None if m in landed else observed[m["lane"]])
            for m in snapshot if m in state.waiting}
    removed = [m for m in snapshot if m in state.waiting
               if tips[m["lane"]] != m["tip"]]
    state.invalidate(base, tips)
    for member in removed:
        if member in landed:
            queue_outcome(env, member, landed_outcome(member))
            continue
        why = refusals.get(member["lane"],
                           "queued member changed; review again")
        queue_outcome(env, member, {"ok": False, "why": why})


def start_queue_batch(env, owner, base, log):
    """Invalidate observed source changes, then StartTest the current prefix."""
    observation = observe_queue(env, log)
    landed = [m for m in observation[0]
              if tip_is_landed(owner, m["tip"], base, log)]
    with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
        invalidate_observed(env, state, base, observation, landed)
        return state.start_test(base)


def runner_wait_line(env):
    """What a land says before it waits for the queue's runner (F1384).

    It names the batch the runner tests, and says what becomes of this
    land's commit if the land ends while it waits. The queue names no batch
    before the runner starts one and after a member of the batch was
    dropped (a new tip replaced it, or its lane was found dirty, off its
    branch, without its ref or with its branch moved off the queued tip),
    which the runner may still be testing.
    """
    with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
        current = state.current
    tested = ("no batch now (none started, or a member of its batch was "
              "dropped)")
    if current is not None:
        tested = "the batch of %s on %s" % (
            ", ".join("lane-%s %s" % (member["lane"], member["branch"])
                      for member in current["members"]),
            current["base"][:12])
    return ("land: waiting for the queue's runner, another land: it tests "
            "%s. If this land ends, its commit stays queued and is tested "
            "with its batch while a land runs the queue, as long as its "
            "lane stays clean, on that branch and at that tip: run land "
            "again only with the tip unchanged\n" % tested)


def wait_for_lock(handle, flock, stdout, waiting):
    """Takes flock(2) on `handle`.

    If the lock is taken, writes `waiting()` to `stdout` before blocking.
    """
    try:
        flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        stdout.write(waiting())
        stdout.flush()
        flock(handle.fileno(), fcntl.LOCK_EX)


def drain_queue(env, owner, stdout, flock):
    """One exclusive runner; each iteration is a model action, not a retry.

    A land that finds another runner says what it waits for
    (runner_wait_line) and waits for the runner's lock.
    StartTest/Apply/Invalidate consume a batch snapshot. Infrastructure and
    no-answer statuses stop the runner. Reject (a presubmit failure naming a
    target, or a deterministic gate defect of step 4) changes the split level;
    a member whose construction was refused is evicted, and when it was not
    the first the clean prefix before it lands alone next.
    """
    os.makedirs(env.dashboard_dir, exist_ok=True)
    runner = env.path("merge_queue.runner.lock")
    with open(runner, "a", encoding="utf-8") as handle:
        wait_for_lock(handle, flock, stdout,
                      lambda: runner_wait_line(env))
        journal = env.path("merge_queue_landing.json")
        log = os.path.join(owner, STEP_LOG % PRESUBMIT)
        restart_queue(env, owner, journal, log)
        # Each Reject split strictly reduces the next prefix (asserted by
        # QueueState.apply); at most the batch size such retests can occur.
        # Land/ejection consume admissions. Invalidate handles external moves,
        # not infrastructure retries: formal/merge_queue.tla:Invalidate.
        while True:
            base = current_base(owner, log)
            run = start_queue_batch(env, owner, base, log)
            if run is None:
                return
            try:
                with queue_workspace(env, owner, run, log) as prepared:
                    workspace, branch, manifest = prepared
                    process_queue_batch(env, owner, stdout, flock, journal,
                                        log, base, run, workspace, branch,
                                        manifest)
            except MemberRefused as error:
                # Construction has identified one source, not a failed tree.
                # Invalidate only that identity (formal/merge_queue.tla:
                # Invalidate); QueueState.shrink makes the members before it,
                # which integrated cleanly, the next run, so the ones after it
                # never ride in their presubmit.
                index = run["members"].index(error.member)
                with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
                    still_waiting = error.member in state.waiting
                    if still_waiting:
                        state.invalidate(base, {error.member["lane"]: None})
                        if index > 0:
                            state.shrink(index)
                if still_waiting:
                    return_failed_member(env, error.member, None, log, stdout,
                                         refusal=error)


def invalidate_changed(env, log, run, current):
    """Invalidate: whether `run` is stale on `current` or a member moved.

    A member whose checkout changed is dropped with a not-ok receipt that
    names why; admission again, after a fix, replaces it.
    """
    refusals = {}
    tips = queued_tips(env, run["members"], log, refusals)
    with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
        tips = {m["lane"]: tips[m["lane"]] for m in run["members"]
                if m in state.waiting}
        changed = [m for m in run["members"]
                   if m["lane"] in tips and tips[m["lane"]] != m["tip"]]
        invalidated = state.invalidate(current, tips)
        for member in changed:
            queue_outcome(env, member, {
                "ok": False, "why": refusals.get(
                    member["lane"], "queued member changed; review again")})
        return invalidated or state.current != run


def process_queue_batch(env, owner, stdout, flock, journal, log, base, run,
                        workspace, branch, manifest):
    """Finish/Apply one constructed tree, without rebuilding its tested tip."""
    failed = None
    try:
        step(3, PRESUBMIT, run_presubmit, stdout, workspace, log)
    except StepFailed as error:
        targets = queue_failure_targets(workspace, error)
        if targets is None or (not targets and len(run["members"]) == 1):
            raise  # Infrastructure is no answer, never blame.
        failed = error
    with land_lock(env, stdout, flock):
        current = current_base(owner, log)
        invalid = invalidate_changed(env, log, run, current)
        if invalid:
            stdout.write("land: invalidated batch; integrate and test the "
                         "new snapshot outside the land lock\n")
            return  # Invalidate: do not apply a stale pass.
        if failed is not None:
            reject_batch(env, stdout, base, run, log,
                         targets[0] if targets else None, failed)
            return  # Reject, followed by a new StartTest.
        merged = check_and_merge(env, owner, stdout, journal, log, base, run,
                                 workspace, branch, manifest)
        if merged is None:
            return  # a refused check was a Reject or an Invalidate
        with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
            acknowledge_landed(state, run)  # Apply/Land, no rebase.
            for member in run["members"]:
                queue_outcome(env, member, {"ok": True, "merged": merged})
        os.unlink(journal)


def reject_batch(env, stdout, base, run, log, target, failure):
    """Reject: halve the batch, or return a failing singleton to its author.

    `failure` is the StepFailed that is the evidence: a presubmit failure
    with its BEP target, or a merge_lane --check refusal, a gate defect of
    this tree that names the check as its target.
    """
    with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
        action = state.apply(run, base, False, target)
    if action == "ejected":
        refusal = failure if isinstance(failure, GateRefused) else None
        return_failed_member(env, run["members"][0], target, log, stdout,
                             refusal=refusal)
    elif action == "split":
        stdout.write("land: split failing batch; "
                     "test its head half next\n")


def check_and_merge(env, owner, stdout, journal, log, base, run, workspace,
                    branch, manifest):
    """Steps 4 and 5 under the land lock: the merged line, or None when the
    check refused and the queue answered it (Reject, or Invalidate when main
    moved under it)."""
    for number, name, check in ((4, CHECK, True), (5, MERGE, False)):
        target_log = os.path.join(owner, STEP_LOG % name)
        refresh_gate(number, name, workspace, target_log, "w")
        if not check:
            tested = git_out(5, MERGE, workspace, target_log,
                             "rev-parse", "HEAD").strip()
            premerge.write_json(journal, {"tip": tested, "run": run})
        try:
            step(number, name, run_merge_lane, stdout, workspace,
                 target_log, run["members"][0]["lane"], branch,
                 check, manifest)
        except GateRefused as refusal:
            if not check:
                raise
            moved = current_base(owner, log)
            if moved != base:
                with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
                    state.invalidate(moved)
                return None
            reject_batch(env, stdout, base, run, target_log,
                         MERGE_LANE_TARGET, refusal)
            return None
        except MemberDrifted:
            if not check:
                raise
            # Invalidate the member whose checkout moved, never Reject it.
            if not invalidate_changed(env, log, run, base):
                raise
            return None
    return log_text(target_log)


class StepFailed(Exception):
    """A step failed: `why` is the refusal land prints, `log` the step's log
    whose tail goes under the refusal (None: the step refused before its
    commands wrote anything worth showing)."""

    def __init__(self, number, name, why, log=None):
        super().__init__(why)
        self.number = number
        self.name = name
        self.why = why
        self.log = log


class GateRefused(StepFailed):
    """merge_lane exited 1: it refused this tree (its Refusal)."""


class MemberDrifted(StepFailed):
    """merge_lane saw a queued member's checkout move: Invalidate."""


class MainMoved(StepFailed):
    """Pre-admission staleness: origin/main is not an ancestor of HEAD."""


class SourceMoved(StepFailed):
    """Main's land.py changed under this process: a source hand-over."""


class MemberRefused(StepFailed):
    """A construction refusal attributable to one immutable reviewed member."""

    def __init__(self, member, why, log, number=3, name=PRESUBMIT):
        super().__init__(number, name, why, log)
        self.member = member


def gate_dir(lane_dir):
    """The persistent gate checkout beside the lane, `<lane>.gate`: main's
    tip, where every tool land runs lives (F417; foreman.py,
    prepare_gate_checkout, makes it)."""
    return lane_dir + ".gate"


def gate_command(lane_dir, *args):
    """The gate as the docs invoke it, but main's copy: `python3 -I
    <lane>.gate/tools/agents/bazel_gate.py ...`. The pre-merge record names
    the lane-relative command (premerge.COMMAND), not the path run, so the
    record is the same."""
    return tool_command(lane_dir, "bazel_gate.py", *args)


def tool_command(lane_dir, tool, *args):
    """`python3 -I <lane>.gate/tools/agents/TOOL ...`: main's copy of a tool."""
    return ["python3", "-I", os.path.join(
        gate_dir(lane_dir), "tools/agents", tool), *args]


def presubmit_command(lane_dir):
    """Step 3: the pre-merge run with its events shown; the gate writes the
    pre-merge record on the tree it leaves, the lane's, which is the working
    directory (tools/agents/README.md, "The pre-merge record")."""
    return gate_command(lane_dir, "bazel", "test", "--config=presubmit",
                        "//...",
                        "--ui_event_filters=+info,+stdout,+stderr,+fail",
                        "--test_output=errors")


# What merge_lane needs from Bazel, as `bazel run //tools/agents:merge_lane`
# gives it: the binary's runfiles tree (BUILD.bazel: its data and its
# `--test-graph`, `--test-list` and `--pinned-file` arguments, which are
# rlocation paths in that tree), built here and read in place.
MERGE_LANE_TARGET = "//tools/agents:merge_lane"
# merge_lane.DRIFT_STATUS: `--check` saw a queued member's checkout move.
# Its NO_ANSWER_STATUS (3) and any other status fail the step without blame.
DRIFT_STATUS = 4
PINNED_GUIDE = "@google_styleguide//:cppguide.html"
# The runfiles tree beside the binary in bazel-bin, and the paths in it of the
# test graph and list (the main repository is `_main`).
RUNFILES = "tools/agents/merge_lane.runfiles"
TEST_GRAPH = "_main/tools/test_graph"
TEST_LIST = "_main/tools/test_list"


def merge_lane_command(lane_dir, lane, branch, check, graph, tests, pinned):
    """Steps 4 and 5: merge_lane's gates, as a check or as the merge, run as
    plain Python from the gate checkout (main's tip), with the flags that
    `bazel run //tools/agents:merge_lane` would give it."""
    return tool_command(lane_dir, "merge_lane.py",
                        *(["--check"] if check else []),
                        "--lane", lane, "--branch", branch,
                        "--test-graph", graph, "--test-list", tests,
                        "--pinned-file", pinned)


def status_why(returncode):
    """The WHY of a command that did not exit 0. A negative returncode means
    the child was terminated by signal -returncode (the subprocess docs,
    "subprocess.run")."""
    if returncode < 0:
        return "terminated by signal %d" % -returncode
    return "exited with status %d" % returncode


def run_git(lane_dir, log_path, mode, *args, quiet=False):
    """One git command of a step, in the lane, its command line and its
    output (both streams) in the step's log; with `quiet` only the command
    line and stderr (the stdout is a file's text, not a log)."""
    result = subprocess.run(["git", *args], cwd=lane_dir, capture_output=True,
                            text=True, check=False)
    with open(log_path, mode, encoding="utf-8") as log:
        log.write("$ git %s\n%s%s" % (" ".join(args),
                                      "" if quiet else result.stdout,
                                      result.stderr))
    return result


def run_step_command(cwd, log_path, mode, command):
    """A step's command, in `cwd`, both streams into the step's log as
    the command runs (the shell's `>| ... 2>&1`)."""
    with open(log_path, mode, encoding="utf-8") as log:
        log.write("$ %s\n" % " ".join(command))
        log.flush()
        return subprocess.run(command, cwd=cwd, stdout=log,
                              stderr=subprocess.STDOUT, check=False)


def toplevel_and_common_dir(directory, log_path):
    """(the top level, the common git directory) of the repository that
    `directory` is in, as absolute real paths, or None when git says it is in
    none (git-rev-parse(1): --show-toplevel, --git-common-dir)."""
    result = run_git(directory, log_path, "a", "rev-parse",
                     "--path-format=absolute", "--show-toplevel",
                     "--git-common-dir")
    if result.returncode != 0:
        return None
    toplevel, common_dir = result.stdout.split("\n")[:2]
    return os.path.realpath(toplevel), os.path.realpath(common_dir)


def own_worktree_problem(lane_dir, log_path):
    """Why `<lane>.gate` is not a worktree of the lane's own repository, or
    None when it is: a directory whose top level is itself and whose common
    git directory is the lane's. A file or a dangling symlink, a `.git` of
    another repository, or a directory inside some other repository, is not
    ours to check out into."""
    gate = gate_dir(lane_dir)
    if not os.path.isdir(gate):
        return "%s is not a directory" % gate
    ours = toplevel_and_common_dir(lane_dir, log_path)
    theirs = toplevel_and_common_dir(gate, log_path)
    if theirs is None or theirs[0] != os.path.realpath(gate) or (
            theirs[1] != ours[1]):
        return "%s is not a worktree of %s's repository %s" % (
            gate, lane_dir, ours[1])
    return None


def refresh_gate(number, name, lane_dir, log_path, mode):
    """Moves `<lane>.gate` to origin/main, detached and forced, with git
    only (git-worktree(1), git-checkout(1)); makes the worktree when it is
    missing, and refuses one that is not a worktree of the lane's repository.
    The lane's own HEAD, branch and files are never touched: a switch there
    would invalidate its warm Bazel output base. A checkout that cannot be
    moved is no answer and fails the step. (foreman.py,
    prepare_gate_checkout, is a second mover of the same directory.)"""
    gate = gate_dir(lane_dir)
    result = run_git(lane_dir, log_path, mode, "worktree", "prune")
    if result.returncode == 0:
        if os.path.lexists(gate) and not (
                os.path.isdir(gate) and not os.listdir(gate)):
            problem = own_worktree_problem(lane_dir, log_path)
            if problem is not None:
                raise StepFailed(number, name, "cannot move %s to "
                                 "origin/main: %s" % (gate, problem),
                                 log_path)
            result = run_git(gate, log_path, "a", "checkout", "-q", "--force",
                             "--detach", "origin/main")
        else:
            result = run_git(lane_dir, log_path, "a", "worktree", "add", "-q",
                             "--detach", gate, "origin/main")
    if result.returncode != 0:
        raise StepFailed(number, name, "cannot move %s to origin/main: %s" % (
            gate, result.stderr.strip() or status_why(result.returncode)),
            log_path)


def lane_bazel(lane_dir, log_path, *args, capture=False):
    """One Bazel command in the lane (its warm output base), through main's
    bazel_gate.py: (exit status, stdout when `capture`). Stderr goes to the
    step's log; stdout does too unless captured, since `info` and `cquery`
    print the answer there."""
    command = gate_command(lane_dir, "bazel", *args)
    with open(log_path, "a", encoding="utf-8") as log:
        log.write("$ %s\n" % " ".join(command))
        log.flush()
        result = subprocess.run(
            command, cwd=lane_dir, stdout=subprocess.PIPE if capture else log,
            stderr=log, text=True, check=False)
    return result.returncode, (result.stdout or "")


def lane_answer(number, name, lane_dir, log_path, *args):
    """The one line that `bazel ARGS` prints, run in the lane; no line, or a
    failure, is no answer."""
    status, out = lane_bazel(lane_dir, log_path, *args, capture=True)
    if status != 0 or not out.strip():
        raise StepFailed(number, name, "bazel %s: %s" % (
            " ".join(args), status_why(status) if status != 0
            else "printed nothing"), log_path)
    return out.strip().splitlines()[-1]


def merge_lane_inputs(number, name, lane_dir, log_path):
    """(test graph, test list, pinned guide) paths in the runfiles tree of the
    merge_lane binary that Bazel builds in the lane (`bazel build`, `bazel info
    bazel-bin`): the tree `bazel run` would start it in. The pinned guide is
    the `bazel cquery --output=files` answer of its repository without its
    `external/` (an rlocation path), joined with the runfiles tree and not
    with the execution root, whose symlink forest need not hold external
    repositories. A path that is no file is no answer."""
    status, _ = lane_bazel(lane_dir, log_path, "build", MERGE_LANE_TARGET)
    if status != 0:
        raise StepFailed(number, name, "building merge_lane's inputs: %s"
                         % status_why(status), log_path)
    bazel_bin = lane_answer(number, name, lane_dir, log_path, "info",
                            "bazel-bin")
    external = lane_answer(number, name, lane_dir, log_path, "cquery",
                           "--output=files", PINNED_GUIDE)
    runfiles = os.path.join(bazel_bin, RUNFILES)
    paths = (os.path.join(runfiles, TEST_GRAPH),
             os.path.join(runfiles, TEST_LIST),
             os.path.join(runfiles, external[len("external/"):]))
    for path in paths:
        if not os.path.isfile(path):
            raise StepFailed(number, name, "building merge_lane's inputs "
                             "left no file at %s" % path, log_path)
    return paths


ROWS_DIR = followups.FOLLOWUPS_DIR_PATH + "/"


def followups_at(number, name, lane_dir, log_path, rev):
    """(row ids, whether `rev` has the single followups.tsv) at `rev`
    (followups.ids_at); a git failure is a StepFailed
    (docs/rules/process/fail-no-answer.md). The log holds the command
    lines, not the rows."""
    def git(*args):
        result = run_git(lane_dir, log_path, "a", *args, quiet=True)
        if result.returncode != 0:
            raise StepFailed(number, name, "git %s failed: %s" % (
                " ".join(args),
                result.stderr.strip() or status_why(result.returncode)),
                             log_path)
        return result.stdout

    return followups.ids_at(git, rev)


def followups_ids_problem(number, name, lane_dir, log_path, env,
                          main="origin/main"):
    """Why the followups rows of HEAD may not merge, or None (F524, F853): a
    row origin/main has that HEAD lacks (a stale copy deleted it), the single
    followups.tsv once origin/main has split it into one file per row, an id
    on two rows, or a new row (an id origin/main does not have) whose number
    `dashboard_lanes.py f-number allocate` did not issue. Most authors took
    main's maximum plus one. The register is f_numbers.issued, a file of this
    host's dashboard, so repo_shape, which runs in a sandbox, cannot read it:
    land is where it is checked. The branch that moves the single file's rows
    into files keeps every row, so it passes."""
    old, old_single = followups_at(number, name, lane_dir, log_path, main)
    new, new_single = followups_at(number, name, lane_dir, log_path, "HEAD")
    lost = sorted(set(old) - set(new))
    if lost:
        return ("the branch deletes the followups rows %s, which origin/main "
                "has: a stale copy of the rows, or a row removed by hand; "
                "rebase and keep main's rows" % ", ".join(lost))
    if new_single and not old_single:
        return ("the branch has %s, which origin/main split into one file "
                "per row under %s (F853): `git rebase origin/main` in the "
                "lane, and where it stops on the file run `python3 -I "
                "tools/agents/followups.py migrate`, then `git rebase "
                "--continue`" % (followups.OLD_FILE, ROWS_DIR))
    for row in sorted(set(new), key=new.index):
        if new.count(row) > 1:
            return ("%s is on two rows (lines of %s or files of %s): two "
                    "branches took the same number; re-allocate "
                    "the later one with `python3 -I tools/agents/"
                    "dashboard_lanes.py f-number allocate TEXT` and renumber "
                    "its row" % (row, followups.OLD_FILE, ROWS_DIR))
    added = [row for row in new if row not in old]
    if not added:
        return None
    register = env.path(dashboard_lanes.F_ISSUED)
    if not os.path.exists(register):
        return ("the register of issued numbers, %s, is missing: %s is a new "
                "followups row, and land cannot say whether `python3 -I tools/"
                "agents/dashboard_lanes.py f-number allocate TEXT` issued it"
                % (register, added[0]))
    try:
        issued = {"F%d" % n for n in dashboard_lanes.issued_f_numbers(env)}
    except (OSError, ValueError) as error:
        return "the register of issued numbers, %s, cannot be read: %s" % (
            register, error)
    issued |= {"F%d" % n for n in dashboard_lanes.F_SEEDED}
    unissued = followups.unissued_ids(added, issued)
    if unissued:
        return ("the followups row %s was not issued by `python3 -I "
                "tools/agents/dashboard_lanes.py f-number allocate TEXT`: "
                "take a number from it, not main's maximum plus one, and "
                "renumber the row" % unissued[0])
    return None


def findings_problem(number, name, lane_dir, log_path, main="origin/main"):
    """Why the review findings of HEAD may not merge, or None (F854): a
    review file origin/main has that HEAD lacks (a stale copy dropped it), or
    the single review-findings.tsv back on a branch once origin/main has split
    it into one file per review."""

    def listed(rev):
        result = run_git(lane_dir, log_path, "a", "ls-tree", "-r", "-z",
                         "--full-tree", "--name-only", rev, "--",
                         review_findings.REVIEWS_DIR + "/",
                         review_findings.OLD_FILE, quiet=True)
        if result.returncode != 0:
            raise StepFailed(number, name, "git ls-tree %s failed: %s" % (
                rev, result.stderr.strip() or status_why(result.returncode)),
                             log_path)
        return {path for path in result.stdout.split("\0") if path}

    old, new = listed(main), listed("HEAD")
    prefix = review_findings.REVIEWS_DIR + "/"
    lost = sorted(path[len(prefix):] for path in old - new
                  if path != review_findings.OLD_FILE)
    if lost:
        return ("the branch deletes the review findings %s, which "
                "origin/main has: a stale copy of the findings; rebase and "
                "keep main's reviews" % ", ".join(lost))
    if review_findings.OLD_FILE in new - old:
        return ("the branch has %s, which origin/main split into one file "
                "per review under %s (F854): `git rebase origin/main` in the "
                "lane; where it stops on the file take main's deletion with "
                "`git rm %s`, record the branch's own new rows with "
                "`python3 -I tools/agents/review_findings.py add --step S "
                "--round R --reviewer X --date D` (one review, one file; "
                "tools/agents/README.md, review_findings), then "
                "`git rebase --continue`"
                % (review_findings.OLD_FILE, prefix, review_findings.OLD_FILE))
    return None


def run_ancestor(number, name, lane_dir, log_path, branch, env):
    """Step 1: branch checked out, origin fetched, then origin/main an ancestor
    of HEAD and the tree clean (`git status --porcelain` empty). A tree that is
    not clean is refused. A main that moved is MainMoved: land answers it with
    the regate, and only a regate that fails is a refusal."""
    if not os.path.isdir(lane_dir):
        raise StepFailed(number, name, "no %s at %s"
                         % (os.path.basename(lane_dir), lane_dir))
    os.makedirs(os.path.join(lane_dir, LOG_DIR), exist_ok=True)
    result = run_git(lane_dir, log_path, "w", "symbolic-ref", "--short",
                     "HEAD")
    if result.returncode != 0:
        raise StepFailed(number, name,
                         "HEAD is detached: check out %s in the lane" % branch,
                         log_path)
    head_branch = result.stdout.strip()
    if head_branch != branch:
        raise StepFailed(number, name,
                         "%s is checked out, not %s: check out %s in the lane"
                         % (head_branch, branch, branch), log_path)
    result = run_git(lane_dir, log_path, "a", "fetch", "-q", "origin")
    if result.returncode != 0:
        why = result.stderr.strip() or status_why(result.returncode)
        raise StepFailed(number, name, "git fetch origin failed: %s"
                         % why, log_path)
    result = run_git(lane_dir, log_path, "a", "status", "--porcelain")
    if result.returncode != 0:
        raise StepFailed(number, name, "git status failed: %s"
                         % result.stderr.strip(), log_path)
    if result.stdout.strip():
        raise StepFailed(number, name, "the tree is not clean (git status "
                         "--porcelain is not empty): " + REBASE_ADVICE,
                         log_path)
    # git-merge-base(1), --is-ancestor: exit status 1 says "no", and any
    # other non-zero status is an error of the call, not a "no".
    result = run_git(lane_dir, log_path, "a", "merge-base", "--is-ancestor",
                     "origin/main", "HEAD")
    if result.returncode == 1:
        raise MainMoved(number, name, "origin/main is not an ancestor of "
                        "HEAD: " + REBASE_ADVICE, log_path)
    if result.returncode != 0:
        raise StepFailed(number, name, "git merge-base failed: %s"
                         % result.stderr.strip(), log_path)
    problem = followups_ids_problem(number, name, lane_dir, log_path, env)
    if problem is None:
        problem = findings_problem(number, name, lane_dir, log_path)
    if problem is not None:
        raise StepFailed(number, name, problem, log_path)


def git_out(number, name, lane_dir, log_path, *args):
    """A git command of a step that must succeed; its stdout."""
    result = run_git(lane_dir, log_path, "a", *args)
    if result.returncode != 0:
        raise StepFailed(number, name, "git %s failed: %s" % (
            args[0], result.stderr.strip() or status_why(result.returncode)),
            log_path)
    return result.stdout


def check_earlier_trailers(number, name, lane_dir, log_path, dashboard,
                          main="origin/main"):
    """Every Reviewed-By trailer of a commit of the branch below the tip is
    one that a record of that commit's tree gives (review_verdict
    .backed_trailers): only land writes them, and only from the records. A
    record of such a tree that cannot be read is no answer and refuses
    (docs/rules/process/fail-no-answer.md)."""
    out = git_out(number, name, lane_dir, log_path, "log", "-z",
                  "--format=%H %T%n%B", main + "..HEAD^")
    for entry in filter(None, out.split("\0")):
        ids, _, message = entry.partition("\n")
        commit, _, tree = ids.partition(" ")
        try:
            backed = review_verdict.backed_trailers(dashboard, tree)
        except review_verdict.RecordError as error:
            raise StepFailed(number, name, str(error), log_path)
        for line in review_verdict.reviewed_by(message):
            if line not in backed:
                raise StepFailed(number, name, (
                    "commit %s carries `%s`, which no recorded verdict of "
                    "its tree gives: only land writes Reviewed-By trailers, "
                    "on the tip, from the records; reword the commit "
                    "without it" % (commit[:12], line)), log_path)


def rewrite_tip(number, name, lane_dir, log_path, branch, message,
                trailers):
    """The tip with `message`: the same tree, parents, author and committer
    identity (git-commit-tree(1), which runs no hook), and the branch moved
    to it only if it is still the tip (git-update-ref(1)'s old value).
    Returns (the old tip, the new tip)."""
    out = git_out(number, name, lane_dir, log_path, "log", "-1",
                  "--date=raw", "--format=%H%x00%T%x00%P%x00%an%x00%ae%x00"
                  "%ad%x00%cn%x00%ce", "HEAD")
    tip, tree, parents, *identity = out.rstrip("\n").split("\0")
    environ = dict(os.environ, **dict(zip(
        ("GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_AUTHOR_DATE",
         "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL"), identity)))
    command = ["git", "commit-tree", tree]
    for parent in parents.split():
        command += ["-p", parent]
    result = subprocess.run(command + ["-F", "-"], cwd=lane_dir,
                            input=message, capture_output=True, text=True,
                            env=environ, check=False)
    with open(log_path, "a", encoding="utf-8") as log:
        log.write("$ %s\n%s%s" % (" ".join(command + ["-F", "-"]),
                                   result.stdout, result.stderr))
    if result.returncode != 0:
        raise StepFailed(number, name, "git commit-tree failed: %s" % (
            result.stderr.strip() or status_why(result.returncode)),
            log_path)
    new = result.stdout.strip()
    git_out(number, name, lane_dir, log_path, "update-ref", "-m",
            "land: %d Reviewed-By trailers" % len(trailers),
            "refs/heads/" + branch, new, tip)
    return tip, new


def run_review(number, name, lane_dir, log_path, branch, dashboard, stdout):
    """Step 2: a verdict that passes for HEAD's tree, earlier trailers that
    records back, then the tip's trailers from the records. The log is
    truncated first, as the first command of a step writes it."""
    with open(log_path, "w", encoding="utf-8"):
        pass
    count = git_out(number, name, lane_dir, log_path, "rev-list", "--count",
                    "origin/main..HEAD").strip()
    if count == "0":
        raise StepFailed(number, name, "the branch adds no commit to "
                         "origin/main: there is nothing to review or land",
                         log_path)
    head, tree = git_out(number, name, lane_dir, log_path, "rev-parse",
                         "HEAD", "HEAD^{tree}").split()
    problem, trailers = review_verdict.judge(lane_dir, dashboard, head,
                                             "origin/main")
    if problem is not None:
        raise StepFailed(number, name, problem, log_path)
    check_earlier_trailers(number, name, lane_dir, log_path, dashboard)
    for line in trailers:
        stdout.write("land: review: %s\n" % line)
    try:
        moved = retrailer_tip(number, name, lane_dir, log_path, branch,
                              trailers)
    except review_verdict.RecordError as error:
        raise StepFailed(number, name, str(error), log_path)
    if moved is not None:
        stdout.write("land: review: the tip is %s, was %s (tree %s kept)\n"
                     % (moved[1][:12], moved[0][:12], tree[:12]))


def retrailer_tip(number, name, lane_dir, log_path, branch, trailers):
    """Makes `trailers` the Reviewed-By trailers of the branch's tip.

    (the old tip, the new one) of rewrite_tip, or None where the tip's
    message has exactly those already and nothing is rewritten. Step 2
    writes the records' trailers so, and unwrite_trailers none."""
    raw = git_out(number, name, lane_dir, log_path, "cat-file", "commit",
                  "HEAD")
    message = raw.partition("\n\n")[2]
    wanted = review_verdict.with_trailers(lane_dir, message, trailers)
    if wanted == message:
        return None
    return rewrite_tip(number, name, lane_dir, log_path, branch, wanted,
                       trailers)


def unwrite_trailers(env, lane_dir, member, stdout):
    """Strips the trailers step 2 wrote from `member`, which did not land.

    Left on the tip, they stand on an earlier commit once its author
    commits a fix on top, and after a rebase no record of that commit's
    tree gives them (check_earlier_trailers; F1360). Nothing is rewritten
    while the queue holds the commit, which it knows by this id; when it
    landed, which its receipt says or, a receipt being pruned, main's
    history as just fetched; or when the branch is no longer checked out
    at it (strip_is_due).

    The queue's entry of an ejected commit and its receipt follow it to
    the new id, so that a retry with nothing changed is refused as before.
    The whole, its undo included, is under the queue's lock: no admission
    sees the commit between its two ids. A strip that ends early, by a
    failure or an interrupt, before the queue's file holds the new id is
    undone (restore_strip) and what ended it is raised; when that file
    cannot be read, nothing is undone and StripNotUndone is raised
    (queue_holds_strip). An interrupt
    inside rewrite_tip, after its ref moved and before it returned, is not
    undone."""
    log = os.path.join(lane_dir, STEP_LOG % REVIEW)
    git_out(2, REVIEW, lane_dir, log, "fetch", "--quiet", "origin")
    with dashboard_lanes.lock(env):
        state = read_queue(env, QUEUE_BATCH_SIZE)
        if not strip_is_due(env, lane_dir, member, state, log):
            return
        moved = retrailer_tip(2, REVIEW, lane_dir, log, member["branch"], [])
        if moved is None:
            return
        try:
            state.retip(*moved)
            move_queue_outcome(env, member, dict(member, tip=moved[1]))
            premerge.write_json(env.path(QUEUE_RECORD), state.record())
        except BaseException:
            if not queue_holds_strip(env, moved, log):
                restore_strip(env, lane_dir, log, member, moved, stdout)
            raise
    stdout.write("land: review: the tip is %s, was %s: it did not land, and "
                 "is without the Reviewed-By trailers land wrote\n"
                 % (moved[1][:12], moved[0][:12]))


def strip_is_due(env, lane_dir, member, state, log):
    """Whether unwrite_trailers strips `member`'s tip.

    It does when the queue (`state`) does not hold the tip, it did not
    land, and its branch is checked out at it.
    """
    receipt = queue_outcome(env, member)
    if (member in state.waiting or (receipt and receipt.get("ok"))
            or tip_is_landed(lane_dir, member["tip"], "origin/main", log)):
        return False
    on = run_git(lane_dir, log, "a", "symbolic-ref", "--short", "HEAD")
    if on.returncode != 0 or on.stdout.strip() != member["branch"]:
        return False
    return git_out(2, REVIEW, lane_dir, log, "rev-parse",
                   "HEAD").strip() == member["tip"]


def queue_holds_strip(env, moved, log):
    """Whether the queue's file holds the stripped id as an ejected commit.

    `moved` is (the id with its trailers, the stripped one). The file is
    read by read_queue, under the lock its caller holds. A file that
    cannot be read is no answer: StripNotUndone, and nothing is put back,
    since the branch may be where the file says it is.
    """
    try:
        ejected = read_queue(env, QUEUE_BATCH_SIZE).ejected
    except (OSError, ValueError) as error:
        raise StripNotUndone(
            2, REVIEW, "the queue's file could not be read, so nothing was "
            "put back: the branch is at %s, and the commit's id before the "
            "strip was %s: %s" % (moved[1][:12], moved[0][:12], error),
            log) from error
    return any(entry["tip"] == moved[1] for entry in ejected)


def restore_strip(env, lane_dir, log, member, moved, stdout):
    """Undoes a strip that ended before the queue's file held the new id.

    A queue that holds the commit then holds it by its old id: the branch
    goes back
    first (undo_strip), as it is what land's message is about, then the
    receipt, which goes back whether or not the branch did, since the
    queue's entry names the old id. A branch that cannot be put back
    raises StripNotUndone; a receipt that cannot is said on `stdout`."""
    try:
        undo_strip(lane_dir, log, member["branch"], moved)
    finally:
        try:
            move_queue_outcome(env, dict(member, tip=moved[1]), member)
        except OSError as error:
            stdout.write("land: review: the receipt stays at %s: %s\n" % (
                moved[1][:12], error))


class StripNotUndone(StepFailed):
    """A strip of the trailers ended early and was not undone.

    Its branch could not be put back, or the queue's file could not say
    whether it should be: the branch may not be at the commit it was at
    before the strip.
    """


def undo_strip(lane_dir, log, branch, moved):
    """Puts `branch` back from the stripped commit to the one with trailers.

    `moved` is (that one, the stripped one). StripNotUndone
    when git refuses, as it does when the branch has moved on since or
    the ref cannot be written, or cannot be run. The command and what
    git said go to the step's `log` when that can be written; a log that
    cannot hides neither git's refusal nor what ended the strip."""
    args = ["update-ref", "-m", "land: the strip of the trailers is undone",
            "refs/heads/" + branch, moved[0], moved[1]]
    try:
        result = subprocess.run(["git", *args], cwd=lane_dir,
                                capture_output=True, text=True, check=False)
        why = result.stderr.strip() or status_why(result.returncode)
        refused, said = result.returncode != 0, result.stderr
    except OSError as error:
        why = said = "git did not run: %s" % error
        refused = True
    try:
        with open(log, "a", encoding="utf-8") as record:
            record.write("$ git %s\n%s" % (" ".join(args), said))
    except OSError:
        pass
    if refused:
        raise StripNotUndone(
            2, REVIEW, "the branch is no longer at %s, or could not be "
            "moved back to %s, which is the id the commit had before the "
            "strip: %s" % (
                moved[1][:12], moved[0][:12], why), log)


def run_presubmit(number, name, lane_dir, log_path):
    """Step 3: the gate checkout at origin/main, then the presubmit in the
    lane with that checkout's harness; a status other than 0 fails the step,
    and its log carries the reason."""
    refresh_gate(number, name, lane_dir, log_path, "w")
    try:
        os.unlink(os.path.join(lane_dir, premerge.FAILURE_FILE))
    except FileNotFoundError:
        pass
    result = run_step_command(lane_dir, log_path, "a",
                              presubmit_command(lane_dir))
    if result.returncode != 0:
        raise StepFailed(number, name, status_why(result.returncode),
                         log_path)


def run_merge_lane(number, name, lane_dir, log_path, lane, branch, check,
                   manifest=None):
    """merge_lane from the gate checkout, as plain Python, on the inputs that
    Bazel built in the lane. Its stdout and stderr go to the step's log."""
    graph, tests, pinned = merge_lane_inputs(number, name, lane_dir, log_path)
    command = merge_lane_command(lane_dir, lane, branch, check, graph, tests,
                                 pinned)
    if manifest is not None:
        command += ["--batch-record", manifest, "--batch-repo", lane_dir]
    result = run_step_command(gate_dir(lane_dir), log_path, "a", command)
    if result.returncode == 1:
        raise GateRefused(number, name, status_why(1), log_path)
    if result.returncode == DRIFT_STATUS:
        raise MemberDrifted(number, name, status_why(result.returncode),
                            log_path)
    if result.returncode != 0:
        raise StepFailed(number, name, status_why(result.returncode),
                         log_path)


def regate(lane_dir, log_path, dashboard, stdout, number, name):
    """F549: main moved past the branch while it was gated. Rebases the
    branch onto origin/main in the lane (git rebase; the lane's HEAD stays on
    the branch), carries the verdicts of the old tip to the new one
    (review_verdict.rebased_entries: the same patch, every record
    rewritten), and the steps then run again on the new tip. A conflict or a
    record that cannot be carried restores the old tip and fails the step
    that found the move with the reason; records already written stay (they
    are of the new tree, and judged again at merge)."""
    status = git_out(number, name, lane_dir, log_path, "status",
                     "--porcelain")
    if status.strip():
        raise StepFailed(number, name, "regate: the tree is not clean (git "
                         "status --porcelain is not empty): commit or "
                         "discard what changed in the lane, then run land "
                         "again", log_path)
    old = git_out(number, name, lane_dir, log_path, "rev-parse", "HEAD")
    old = old.strip()
    result = run_git(lane_dir, log_path, "a", "rebase", "-q", "origin/main")
    if result.returncode != 0:
        why = result.stderr.strip() or status_why(result.returncode)
        undo = run_git(lane_dir, log_path, "a", "rebase", "--abort")
        if undo.returncode != 0:
            why += "; git rebase --abort failed too: %s" % (
                undo.stderr.strip() or status_why(undo.returncode))
        raise StepFailed(number, name, "regate: rebase onto origin/main "
                         "conflicted: %s: %s" % (why, REBASE_ADVICE),
                         log_path)
    new = git_out(number, name, lane_dir, log_path, "rev-parse",
                  "HEAD").strip()
    try:
        entries = review_verdict.rebased_entries(
            lane_dir, dashboard, new, old, "origin/main",
            premerge.utc_now())
        for entry in entries:
            review_verdict.writable_path(dashboard, entry)
        for entry in entries:
            review_verdict.write_entry(dashboard, entry)
    except (review_verdict.RecordError, OSError) as error:
        why = str(error)
        undo = run_git(lane_dir, log_path, "a", "reset", "-q", "--hard", old)
        if undo.returncode != 0:
            why += ("; git reset --hard %s failed too, the branch is left "
                    "rebased: %s" % (old[:12], undo.stderr.strip()
                                     or status_why(undo.returncode)))
        raise StepFailed(number, name, "regate: the verdicts cannot be "
                         "carried: %s" % why, log_path)
    stdout.write("land: regate: main moved; the branch is rebased, %s was "
                 "%s, %d verdict records carried\n"
                 % (new[:12], old[:12], len(entries)))


def step(number, name, body, stdout, *args):
    """One attempt of one step: its name when it starts, its duration when
    it ends (time.monotonic, for the human; no timeout anywhere)."""
    started = time.monotonic()
    stdout.write("land: step %d (%s) started\n" % (number, name))
    stdout.flush()
    try:
        return body(number, name, *args)
    finally:
        stdout.write("land: step %d (%s) done in %.1fs\n"
                     % (number, name, time.monotonic() - started))
        stdout.flush()


def log_tail(path):
    """The last TAIL_LINES lines of a step's log, for the failure block;
    nothing without a log."""
    if path is None:
        return ""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return ""
    if not lines:
        return ""
    return "\n".join(lines[-TAIL_LINES:]) + "\n"


def log_text(path):
    """The `merged ...` line the spec says to print on success, isolated
    from Bazel build noise and the `$ command` headers land wrote."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f.read().splitlines():
                if line.startswith("merged "):
                    return line
    except OSError:
        return ""
    return ""


def hand_over(lane_dir, log_path, argv, stdout, reexec):
    """Makes sure this process is main's land (F474). land and the
    review_verdict.py it imports judge the branch, so a branch that edits them
    must not land itself by its own copy: the entry point is the gate
    checkout's land.py, and after step 1's fetch GATE is moved to origin/main
    and that land.py replaces this process when it is not this file or when
    the SELF_FILES there are not the bytes this process started on. The
    copy that comes up finds them the same and goes on. A gate that cannot
    be moved, or that has no land.py, fails step 1: the branch's own code
    goes no further."""
    refresh_gate(1, ANCESTOR, lane_dir, log_path, "a")
    tools = os.path.join(gate_dir(lane_dir), "tools/agents")
    main_land = os.path.join(tools, "land.py")
    if not os.path.isfile(main_land):
        raise StepFailed(1, ANCESTOR, "%s has no land.py: main's land is "
                         "the one that lands" % gate_dir(lane_dir), log_path)
    if os.path.realpath(main_land) == os.path.realpath(__file__) and (
            read_sources(tools) == STARTED_WITH):
        return
    stdout.flush()
    reexec("python3", ["python3", "-I", main_land, *argv])


def same_land_as_main(lane_dir, moved):
    """Whether, with GATE moved to origin/main, the SELF_FILES there are the
    bytes this process started on (F474)."""
    refresh_gate(moved.number, moved.name, lane_dir, moved.log, "a")
    tools = os.path.join(gate_dir(lane_dir), "tools/agents")
    return read_sources(tools) == STARTED_WITH


def lock_path(env):
    """The land lock: one file for all the lanes of the host."""
    return os.path.join(env.lanes_root, LAND_LOCK)


@contextlib.contextmanager
def land_lock(env, stdout, flock):
    """Holds the land lock until the caller leaves the with block. Lands
    check and merge one at a time, from the check against the main of now to
    the merge (the presubmit runs outside it): a land that has passed its
    checks must not lose to another land, whose merge moves main and voids
    them (Main, messages 588 and 589, 2026-11-07). It is flock(2), so it
    goes with the process, SIGKILL included; a land that finds it taken says
    so and waits for it.
    https://man7.org/linux/man-pages/man2/flock.2.html
    Prints how long it was held, to measure what the lock costs.
    """
    os.makedirs(env.lanes_root, exist_ok=True)
    with open(lock_path(env), "a", encoding="utf-8") as handle:
        wait_for_lock(
            handle, flock, stdout,
            lambda: "land: waiting for the land lock: another land runs\n")
        held = time.monotonic()
        try:
            yield
        finally:
            stdout.write("land: held the land lock for %.1fs\n"
                         % (time.monotonic() - held))


def drain_for(env, member, owner, stdout, flock):
    """Drain; a failure of a later batch does not undo this member's land."""
    try:
        drain_queue(env, owner, stdout, flock)
    except StepFailed:
        receipt = queue_outcome(env, member)
        if receipt is None or not receipt.get("ok"):
            raise


def queue_result(env, member, ejected=None):
    """The member's receipt as a landed summary, or the refusal it holds.

    `ejected` is the member's entry of the queue's ejected history: receipts
    are pruned by every outcome, the history only by ejections, so an
    ejected commit whose receipt expired is still reported as ejected.
    """
    result = queue_outcome(env, member)
    if result is None and ejected is not None:
        raise StepFailed(3, PRESUBMIT, "%s was already ejected by %s"
                         % (ejected["branch"], ejected["target"]))
    if result is None or not result.get("ok"):
        result = result or {}
        raise StepFailed(result.get("number", 3), result.get("name", PRESUBMIT),
                         result.get("why", "queued; not landed"),
                         result.get("log"))
    return result.get("merged") or ""


def enqueue_reviewed_member(env, member, admission_base, log):
    """Enqueue a reviewed identity, replacing only its own stale admission.

    Other lanes' moved sources are invalidated first (their stale entries
    would make this admission a duplicate), and any waiting entry of this
    lane that is not this exact identity goes, a renamed branch at the same
    tip included.
    """
    lane = member["lane"]
    clear_failed_outcome(env, member)
    observation = observe_queue(env, log, skip_lane=lane)
    with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
        # Do not let an admission's stale fetch discard an unrelated test
        # already on a newer main: Invalidate only source identities.
        base = (state.current["base"] if state.current is not None
                else admission_base)
        invalidate_observed(env, state, base, observation)
        replaced = [m for m in state.waiting
                    if m["lane"] == lane and m != member]
        if replaced:
            state.invalidate(base, {lane: None})
            for old in replaced:
                queue_outcome(env, old, {
                    "ok": False,
                    "why": "queued member replaced by a new reviewed tip"})
        state.enqueue(**member)


def land(env, lane, branch, stdout, stderr, argv=(), reexec=os.execvp,
         flock=fcntl.flock, dry_run=False):
    """Admit through ancestor/review, then observe this commit's queue result.

    Only pre-admission staleness rebases the author. Once admitted, batch
    integration and invalidation never rewrite an author's branch. A land
    that fails once step 2 has passed, or once it found the queue holding,
    having ejected or having landed the commit, on a commit which neither
    landed nor is still queued, rewrites the tip once more, without the
    trailers step 2 wrote (unwrite_trailers). A failure that
    is no step's (the queue's file or a record cannot be read: "queue
    refused") strips nothing, as nothing is known of the commit.
    """
    lane_dir = os.path.join(env.lanes_root, "lane-" + lane)
    ancestor_log = os.path.join(lane_dir, STEP_LOG % ANCESTOR)
    # The commit this process found in the queue's keeping, or the tip once
    # step 2 has passed (before it is queued), None until then: a land that
    # fails before it wrote no trailers on the tip, and strips none
    # (unwrite_trailers).
    member = None
    try:
        if dry_run:
            # F867: the checks of step 1 and nothing else, for a branch not
            # yet reviewed: no regate, no rewrite, no presubmit, no merge.
            # It sits above the try below on purpose: that try answers
            # MainMoved with the hand over and a rebase of the branch, which
            # a dry run must not do, so a moved main is its refusal.
            step(1, ANCESTOR, run_ancestor, stdout, lane_dir, ancestor_log,
                 branch, env)
            stdout.write("land: dry run: step 1 passed; the review, the "
                         "presubmit and the merge were not run\n")
            return 0
        if os.path.isfile(env.path(QUEUE_RECORD)) and os.path.isdir(lane_dir):
            os.makedirs(os.path.join(lane_dir, LOG_DIR), exist_ok=True)
            on = run_git(lane_dir, ancestor_log, "w", "symbolic-ref",
                         "--short", "HEAD")
            if on.returncode == 0 and on.stdout.strip() == branch:
                tip = git_out(1, ANCESTOR, lane_dir, ancestor_log,
                              "rev-parse", "HEAD").strip()
                found = {"lane": lane, "branch": branch, "tip": tip}
                # Main's land first: this process's merge_queue.json writes
                # are those of the land it started on
                # (docs/rules/process/fleet-services-run-from-main.md).
                git_out(1, ANCESTOR, lane_dir, ancestor_log,
                        "fetch", "--quiet", "origin")
                hand_over(lane_dir, ancestor_log, argv, stdout, reexec)
                with queue_transaction(env, QUEUE_BATCH_SIZE) as state:
                    admitted = found in state.waiting
                    ejected = next((old for old in state.ejected
                                    if old["tip"] == tip), None)
                receipt = queue_outcome(env, found)
                # Only these answer for the commit. Any other failure
                # receipt (an invalidation, a construction refusal, an
                # ejection since pruned) is the past: admit it again.
                if admitted or ejected is not None or (
                        receipt is not None and receipt.get("ok")):
                    member = found
                    # Restart must not rebase a frozen admitted tip before
                    # reconciling an ff that may already have happened.
                    queued_tips(env, [member], ancestor_log)
                    if admitted:
                        drain_for(env, member, lane_dir, stdout, flock)
                    merged = queue_result(env, member, ejected)
                    if merged:
                        stdout.write(merged + "\n")
                    return 0
        try:
            step(1, ANCESTOR, run_ancestor, stdout, lane_dir, ancestor_log,
                 branch, env)
        except MainMoved:
            # Step 1 has fetched: main's land.py does the rebase and the
            # carrying of the verdicts, not a copy this process started on.
            hand_over(lane_dir, ancestor_log, argv, stdout, reexec)
            regate(lane_dir, ancestor_log, env.dashboard_dir, stdout, 1,
                   ANCESTOR)
            step(1, ANCESTOR, run_ancestor, stdout, lane_dir, ancestor_log,
                 branch, env)
        hand_over(lane_dir, ancestor_log, argv, stdout, reexec)
        review_log = os.path.join(lane_dir, STEP_LOG % REVIEW)
        step(2, REVIEW, run_review, stdout, lane_dir, review_log, branch,
             env.dashboard_dir, stdout)
        tip = git_out(2, REVIEW, lane_dir, review_log,
                      "rev-parse", "HEAD").strip()
        member = {"lane": lane, "branch": branch, "tip": tip}
        admission_base = git_out(2, REVIEW, lane_dir, review_log,
                                 "rev-parse", "origin/main").strip()
        enqueue_reviewed_member(env, member, admission_base, review_log)
        drain_for(env, member, lane_dir, stdout, flock)
        merged = queue_result(env, member)
    except StepFailed as failed:
        if isinstance(failed, SourceMoved) and not dry_run:
            # drain_queue released both locks before this source hand-over.
            hand_over(lane_dir, failed.log, argv, stdout, reexec)
            stderr.write("land: main's land is the one this process started "
                         "on again; run land again\n")
            return 1
        stderr.write("land: step %d (%s) failed: %s\n"
                     % (failed.number, failed.name, failed.why))
        tail = log_tail(failed.log)
        if tail:
            stderr.write(tail)
        if member is not None:
            # After the tail: the rewrite adds to step 2's log.
            try:
                unwrite_trailers(env, lane_dir, member, stdout)
            except StripNotUndone as error:
                stderr.write("land: the strip of the trailers was not "
                             "undone: %s\n" % error.why)
            except (StepFailed, OSError, ValueError,
                    review_verdict.RecordError) as error:
                stderr.write("land: the tip keeps its Reviewed-By trailers: "
                             "%s\n" % getattr(error, "why", error))
        return 1
    except (OSError, ValueError, review_verdict.RecordError) as error:
        stderr.write("land: queue refused: %s\n" % error)
        return 1
    if merged:
        stdout.write(merged + "\n")
    return 0


def main(argv, env=None, stdout=sys.stdout, stderr=sys.stderr,
         reexec=os.execvp, flock=fcntl.flock):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lane", required=True, help="the lane's number")
    parser.add_argument("--branch", required=True, help="the step branch")
    parser.add_argument("--dry-run", action="store_true",
                        help="run step 1 only, and change nothing")
    args = parser.parse_args(argv)
    env = env or dashboard_lanes.Env.from_environ(os.environ)
    return land(env, args.lane, args.branch, stdout, stderr, argv, reexec,
                flock, args.dry_run)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
