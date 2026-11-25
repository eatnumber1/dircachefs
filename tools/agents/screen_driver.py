# SPDX-License-Identifier: MIT
"""Runs a model screen: one blind review per corpus unit (F816).

Each unit's TIP, with the unit's mutant folded in when it has one, is
exported with `git archive` into a private directory under TREES (--trees,
outside RUNS) and committed there as a repository of one commit, which
foreman reviews as its lane. A screen so holds no lane, never moves a
checkout and never writes into the source repository. See README.md in
this directory, "screen_driver".
"""

import argparse
import csv
import ctypes
import dataclasses
import datetime
import errno
import fcntl
import io
import json
import os
import re
import select
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time

# As foreman.py does: run as a script with -I, the directory is not on
# sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission  # noqa: E402
import deferred_launch  # noqa: E402
import model_chain  # noqa: E402
import review_findings  # noqa: E402
import slice_score  # noqa: E402

# The review ledger: one file per review since F854, a single file before.
LEDGER = review_findings.REVIEWS_DIR
OLD_LEDGER = review_findings.OLD_FILE
# A provider's quota, spent: what foreman's refusal line says when the
# provider refused for its plan's limit, as against a refusal for any other
# reason: OpenCode's provider.quota (MiniMax's Token Plan, 2026-11-11; Go
# and ChatGPT Plus, model_chain's "go-reset" and "codex-reset" rows) and
# agy's spent quota (foreman.AGY_QUOTA_PREFIX).
QUOTA_LIMIT = re.compile(r"provider\.quota|usage limit reached|"
                         r"agy quota spent|Individual quota reached")
# What a refused launch leaves in foreman's run.log or summary.md: a quota,
# or foreman's own "not starting".
REFUSED = re.compile(r"not starting|" + QUOTA_LIMIT.pattern)
# Reads that may name a step's findings, inside or outside the tree.
RECORDS = re.compile(
    '"[^"]*(?:' + re.escape(LEDGER) + "/|" + re.escape(OLD_LEDGER)
    + '|docs/plan/notes/|screen-keys|dispatch-ledger)[^"]*"')
ABSOLUTE = re.compile(r'"(/[^"]*)"')
# The brief's lane, and its range paragraph, in the corpus's prompts.
TEMPLATE_LANE = "/home/russ/Sources/dircachefs/lanes/lane-14"
RANGE_PARAGRAPH = re.compile(
    r"The change under review is the commit range.*?Read the files it "
    r"touches in full\nwherever the diff needs context\.", re.S)
EXTRACTED = (
    "The change under review is already extracted for you:\n"
    "- the diff: {tree}/.screen/diff-{unit}.patch\n"
    "- the commit list: {tree}/.screen/log-{unit}.txt\n"
    "- the commit messages: {tree}/.screen/messages-{unit}.txt\n"
    "Read those with the Read tool. The lane's files are checked out at "
    "TIP, so read\nthe files it touches in full wherever the diff needs "
    "context. Read only inside\nyour lane; do not look for other reviews "
    "or notes of this change anywhere else.\nDo not use webfetch or "
    "websearch. Read at most 40 files in all; stop exploring and write "
    "your review (findings, remarks or none) once you have them.\nDo not "
    "open files outside the diff's "
    "own files and the style docs it cites.")


class SnapshotError(Exception):
    """A unit's tree could not be built (a patch that does not apply)."""


@dataclasses.dataclass(frozen=True)
class Snapshot:
    """A unit's tree: the diff's base, the tree's one commit, the ledger.

    `rules` is the sha of the commit whose docs/rules/ the tree holds, or
    "" when the tree keeps TIP's own.

    `ledger` is "truncated" when TIP has the review ledger (a directory of
    one file per review, or the single file of before F854; the tree keeps
    none) and "absent" when it has none.
    """
    base: str
    tip: str
    ledger: str
    rules: str = ""


def _git(repo, *args, env=None, stdin=None):
    """Runs git in `repo` and returns its stdout as bytes."""
    res = subprocess.run(["git", "-C", repo, *args], input=stdin,
                         capture_output=True, env=env, check=False)
    if res.returncode != 0:
        raise SnapshotError(f"git {' '.join(args)}: "
                            f"{res.stderr.decode(errors='replace').strip()}")
    return res.stdout


def _text(repo, *args, env=None):
    return _git(repo, *args, env=env).decode().strip()


def _commit_env(repo, tip):
    """TIP's author and committer, so the tree's commit carries them."""
    fields = _text(repo, "log", "-1", "--format=%an%x00%ae%x00%aI%x00"
                   "%cn%x00%ce%x00%cI", tip).split("\0")
    names = ("GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_AUTHOR_DATE",
             "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL",
             "GIT_COMMITTER_DATE")
    return dict(os.environ, **dict(zip(names, fields)))


def _tree_with_patch(repo, tip, patch, objects):
    """The tree of TIP with `patch` applied, written into `objects` only.

    The source's object directory is an alternate (gitrepository-layout(5),
    objects/info/alternates; GIT_ALTERNATE_OBJECT_DIRECTORIES in git(1)),
    so the source repository gains nothing.
    """
    source = _text(repo, "rev-parse", "--path-format=absolute",
                   "--git-path", "objects")
    env = dict(os.environ, GIT_OBJECT_DIRECTORY=objects,
               GIT_ALTERNATE_OBJECT_DIRECTORIES=source,
               GIT_INDEX_FILE=os.path.join(objects, "index"))
    if not patch:
        return tip, env
    _git(repo, "read-tree", tip, env=env)
    _git(repo, "apply", "--cached", patch, env=env)
    return _text(repo, "write-tree", env=env), env


def _with_rules(repo, target, rules, env):
    """TARGET's tree with docs/rules/ as it is at commit `rules`.

    A patchless unit's temporary index is empty (_tree_with_patch loads it
    only to apply a patch), so TARGET is read into it first; without that,
    write-tree would hold docs/rules/ alone.

    Only the temporary index is edited: `git rm` would check its entries
    against the source checkout's HEAD and files, and fail for exactly
    the old TIPs whose rules differ from the checkout's.
    """
    _git(repo, "read-tree", target, env=env)
    old = _git(repo, "ls-files", "-z", "--", "docs/rules", env=env)
    _git(repo, "update-index", "-z", "--force-remove", "--stdin", env=env,
         stdin=old)
    _git(repo, "read-tree", "--prefix=docs/rules/", f"{rules}:docs/rules",
         env=env)
    return _text(repo, "write-tree", env=env)


def _write(path, data):
    with open(path, "wb") as f:
        f.write(data)


def _truncate_ledger(tree):
    found = False
    reviews = os.path.join(tree, LEDGER)
    if os.path.isdir(reviews):
        shutil.rmtree(reviews)
        found = True
    old = os.path.join(tree, OLD_LEDGER)
    if os.path.isfile(old):
        os.remove(old)
        found = True
    return "truncated" if found else "absent"


def snapshot(repo, base, tip, patch, tree, unit, rules=""):
    """Builds unit's tree at `tree` from `repo` and returns its Snapshot.

    The diff is from merge-base(BASE, TIP): some corpus bases are not
    ancestors of their tips. Review rows go on the step's own branch
    (docs/rules/process/track-review-findings.md), so the rows BASE..TIP
    adds name the change's own findings: the tree has no review file, in
    the commit too, and the diff leaves them out. The commit has TIP's
    message and author and no parent, so the tree holds none of the
    source's history. The screen files (diff, commit list, messages) are
    in `.screen/`, which the tree's git excludes. `repo` may name a
    directory inside the checkout: git apply, git archive and pathspecs
    work from the current directory, so its top is used. A non-empty
    `rules` names a commit whose docs/rules/ replaces the tree's, after the
    diff is taken: TIP may predate the rules the reviewer is told to read,
    and the diff, the log and the messages must stay the change's own.
    """
    repo = _text(repo, "rev-parse", "--show-toplevel")
    base = _text(repo, "merge-base", base, tip)
    if rules:
        # One resolved sha for the overlay and the record; also keeps a
        # value that starts with "-" from being read as an option.
        rules = _text(repo, "rev-parse", "--verify", "--end-of-options",
                      f"{rules}^{{commit}}")
    with tempfile.TemporaryDirectory() as objects:
        target, env = _tree_with_patch(repo, tip, patch, objects)
        # gitglossary(7), "pathspec": the exclude magic.
        diff = _git(repo, "diff", base, target, "--", ".",
                    f":(exclude){LEDGER}", f":(exclude){OLD_LEDGER}",
                    env=env)
        if rules:
            target = _with_rules(repo, target, rules, env)
        archive = _git(repo, "archive", "--format=tar", target, env=env)
    log = _git(repo, "log", "--oneline", f"{base}..{tip}")
    messages = _git(repo, "log", "--format=%h %s%n%b---", f"{base}..{tip}")
    message = _git(repo, "log", "-1", "--format=%B", tip)
    os.makedirs(tree, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        tar.extractall(tree, filter="tar")
    ledger = _truncate_ledger(tree)
    _git(tree, "init", "-q")
    with open(os.path.join(tree, ".git", "info", "exclude"), "a",
              encoding="utf-8") as f:
        f.write("/.screen/\n/.review/\n")
    _git(tree, "add", "-A")
    _git(tree, "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null",
         "commit", "-q", "--no-verify",
         "--allow-empty", "-F", "-", env=_commit_env(repo, tip),
         stdin=message)
    screen = os.path.join(tree, ".screen")
    os.makedirs(screen)
    os.makedirs(os.path.join(tree, ".review", "tmp"))
    _write(os.path.join(screen, f"diff-{unit}.patch"), diff)
    _write(os.path.join(screen, f"log-{unit}.txt"), log)
    _write(os.path.join(screen, f"messages-{unit}.txt"), messages)
    return Snapshot(base, _text(tree, "rev-parse", "HEAD"), ledger, rules)


def unit_prompt(template, tree, unit, base, tip):
    """The unit's brief: the slice prompt pointed at the tree's files."""
    text = template.replace("@BASE@", base[:8]).replace("@TIP@", tip[:8])
    text = text.replace(TEMPLATE_LANE, tree)
    text = re.sub(r"BASE\.\.TIP = [0-9a-f]+\.\.", f"BASE..TIP = {base[:8]}..",
                  text)
    return RANGE_PARAGRAPH.sub(
        lambda m: EXTRACTED.format(tree=tree, unit=unit), text)


def _tsv(path):
    with open(path, encoding="utf-8") as f:
        return [line.rstrip("\n").split("\t") for line in f if line.strip()]


def read_corpus(corpus):
    """CORPUS.tsv's rows by unit id."""
    rows = _tsv(os.path.join(corpus, "CORPUS.tsv"))
    header = rows[0]
    return {row[0]: dict(zip(header, row + [""] * len(header)))
            for row in rows[1:]}


def answered(out):
    """Whether a unit's run holds a report or a worker answer."""
    report = os.path.join(out, "report.md")
    if os.path.isfile(report) and os.path.getsize(report):
        return True
    try:
        with open(os.path.join(out, "worker.out"), encoding="utf-8",
                  errors="replace") as f:
            text = f.read()
    except FileNotFoundError:
        return False
    # A refused review is still the model's answer: a re-run would not
    # change the model (F903).
    return review_findings.read_review(text.splitlines()) is not None


def _read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except FileNotFoundError:
        return ""


DEFERRED_AS = re.compile(r"^foreman: deferred as ", re.M)
# A sweep's re-run whose record was cancelled meanwhile (foreman.py,
# refuse_capacity): the provider refused nothing.
CANCELLED = re.compile(r"the deferred launch \S+ was cancelled")


def _last_attempt(log):
    """Returns run.log after its last deferral.

    foreman appends each attempt, and a capacity deferral writes "WHY; not
    starting." before "deferred as ID" (foreman.py, refuse_capacity), so
    only what follows tells how the run that ended went.
    """
    marks = list(DEFERRED_AS.finditer(log))
    if not marks:
        return log
    end = log.find("\n", marks[-1].start())
    return "" if end < 0 else log[end + 1:]


def deferral_ended(wake, out):
    """Whether the unit's deferred launch ended without starting it.

    deferred_launch.py's notice says so (cancelled, or its entry gone from
    the chains), or the sweep's re-run found its record cancelled and
    refused. An answer is an answer whatever it quotes.
    """
    if DEFERRAL_ENDED.match(wake):
        return True
    return not answered(out) and bool(CANCELLED.search(refusal(out) or ""))


def refusal(out):
    """The first line saying the launch was refused, else None."""
    texts = (_last_attempt(_read(os.path.join(out, "run.log"))),
             _read(os.path.join(out, "summary.md")))
    for text in texts:
        for line in text.splitlines():
            if REFUSED.search(line):
                return line
    return None


def worker_error(out):
    """The worker's first error event in worker.jsonl, else None.

    opencode's run --format json writes an event per line; a failed request
    is {"type":"error",...} (c3-cf-nemotron-3-120b: provider.no-route).
    """
    for line in _read(os.path.join(out, "worker.jsonl")).splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if isinstance(event, dict) and event.get("type") == "error":
            return line
    return None


def no_answer(out):
    """Returns why a unit's run gave no answer, else None.

    No answer is a worker error event or no worker output, with no answer
    (docs/rules/process/fail-no-answer.md). A run with output and no
    review in review_findings' grammar is left to slice_score.
    """
    if answered(out):
        return None
    error = worker_error(out)
    if error:
        return f"worker error: {error[:300]}"
    if not _read(os.path.join(out, "worker.out")).strip():
        return "no worker output"
    return None


# A provider's daily allowance, spent: Workers AI's free neurons and
# OpenCode's free models (model_chain.ERROR_PATTERNS, where foreman's
# from-error marks them until the reset).
DAILY_LIMIT = re.compile(
    r"used up your daily free allocation|free usage limit reached", re.I)


def limit_reset(meter, fallback="next-utc-midnight", unheld_before=False):
    """Returns until when a spent limit holds the entry, or None.

    The meter's reset when it shows the window used up. A meter that shows
    room means the refusal is stale (Workers AI refused while its meter
    read 0% on 2026-11-11, Main msg 667), so nothing holds the entry and
    the meter read before the unit's re-run decides; but when the unit's
    last refusal held nothing either (`unheld_before`), the provider is
    refusing whatever its meter says (it did from 03:09Z to 09:05Z that
    day), and the meter's reset holds, so that the sweep does not re-run
    the unit into the same refusal every round (style 1.12). With no meter,
    or no reading, `fallback`: the next UTC midnight, a daily limit's
    documented reset, and None for a quota, whose reset only its meter
    knows.
    """
    reading = meter() if meter else None
    if reading is None:
        return fallback
    if reading[0] < 100 and not unheld_before:
        return None
    return reading[1]


def quota_limit(out):
    """Returns the line saying the last attempt hit a provider's quota, or
    None. An answer is an answer whatever it quotes."""
    if answered(out):
        return None
    why = refusal(out)
    return why.strip() if why and QUOTA_LIMIT.search(why) else None


def daily_limit(out):
    """Returns the line saying the last attempt hit a daily limit, or None.

    An answer is an answer whatever it quotes.
    """
    if answered(out):
        return None
    texts = (worker_error(out) or "",
             _last_attempt(_read(os.path.join(out, "run.log"))),
             _read(os.path.join(out, "summary.md")))
    for text in texts:
        for line in text.splitlines():
            if DAILY_LIMIT.search(line):
                return line.strip()
    return None


def _worker_ran(out):
    return any(os.path.exists(os.path.join(out, name))
               for name in ("worker.out", "worker.jsonl", "report.md"))


def _set_aside(out, why):
    n = 1
    while os.path.exists(f"{out}.{why}-{n}"):
        n += 1
    os.rename(out, f"{out}.{why}-{n}")
    return f"{os.path.basename(out)}.{why}-{n}"


def audit(out, tree, ledger):
    """Writes the unit's audit files and returns their line counts.

    outside-lane.txt lists every absolute path the run named outside its
    tree, normalized first so that TREE/../x counts as outside;
    records-read.txt lists paths of review records, notes or keys.
    """
    jsonl = _read(os.path.join(out, "worker.jsonl"))
    paths = {os.path.normpath(p) for p in ABSOLUTE.findall(jsonl)}
    outside = sorted(f'"{p}"' for p in paths
                     if p != tree and not p.startswith(tree + "/"))
    records = sorted(set(RECORDS.findall(jsonl)))
    for name, lines in (("outside-lane.txt", outside),
                        ("records-read.txt", records)):
        with open(os.path.join(out, name), "w", encoding="utf-8") as f:
            f.writelines(line + "\n" for line in lines)
    with open(os.path.join(out, "ledger-state.txt"), "w",
              encoding="utf-8") as f:
        f.write(f"ledger={ledger}\n")
    return len(outside), len(records)


def _sweep(trees, prefix):
    """Removes the trees mkdtemp named `prefix` + its 8 characters
    (CPython's Lib/tempfile.py, _RandomNameSequence: eight of a-z, 0-9, _).

    Only the unit's claim holder runs this, so a match is a crashed run's:
    that holds while a tag names one RUNS for one TREES (two drivers of one
    tag on two RUNS would each claim the unit and sweep each other's live
    tree), and a crashed unit's RUNS/TAG/UNIT is removed by hand before the
    unit runs again (its claim is otherwise never retaken). The fixed
    length keeps another tag that starts with this one's name (tag
    "t1-s01" beside tag "t1" and unit "s01") from matching.
    """
    name = re.compile(re.escape(prefix) + r"[a-z0-9_]{8}")
    for entry in os.listdir(trees):
        if name.fullmatch(entry):
            shutil.rmtree(os.path.join(trees, entry), ignore_errors=True)


def _prepare(*, unit, rows, slices, repo, corpus, narrow_map, top, trees,
             tag, log):
    """Claims `unit` and builds its tree and prompt.

    Returns the unit's pending record (what _finish needs), or None when
    the unit is skipped: not in the corpus or the map, claimed already, or
    its snapshot failed.
    """
    out = os.path.join(top, unit)
    row = rows.get(unit)
    if row is None:
        log(f"{unit} not in corpus")
        return None
    if unit not in slices:
        log(f"{unit} has no slice in {narrow_map}")
        return None
    try:
        os.mkdir(out)
    except FileExistsError:
        return None
    os.makedirs(trees, exist_ok=True)
    _sweep(trees, f"{tag}-{unit}-")
    tree = tempfile.mkdtemp(prefix=f"{tag}-{unit}-", dir=trees)
    patch = os.path.join(corpus, row["patch"]) if row["patch"] else ""
    # A corpus from before the column has no such key.
    rules = row.get("rules") or ""
    try:
        snap = snapshot(repo, row["base"], row["tip"], patch, tree, unit,
                        rules=rules)
    except SnapshotError as e:
        log(f"{unit} snapshot failed: {e}")
        shutil.rmtree(tree, ignore_errors=True)
        shutil.rmtree(out)
        return None
    template = _read(os.path.join(os.path.dirname(narrow_map),
                                  f"prompt-{slices[unit]}.md"))
    prompt = os.path.join(out, "prompt.md")
    with open(prompt, "w", encoding="utf-8") as f:
        f.write(unit_prompt(template, tree, unit, snap.base, snap.tip))
    log(f"{unit} start {snap.base}..{row['tip']} as {snap.tip}")
    return {"unit": unit, "out": out, "tree": tree, "prompt": prompt,
            "base": snap.base, "tip": row["tip"], "patch": row["patch"],
            "rules": snap.rules,
            "snapshot": snap.tip, "ledger": snap.ledger}


def _finish(pending, started, log):
    """Ends a unit `_prepare` built, once its worker has ended.

    Returns None for a unit that was screened, else why the run stops:
    "launch" for one that never started, "quota" for one foreman refused,
    "no-answer" for one whose worker failed or wrote nothing (kept as
    UNIT.no-answer-N, so slice_score never counts it as a miss).
    """
    unit, out, tree = pending["unit"], pending["out"], pending["tree"]
    shutil.rmtree(tree, ignore_errors=True)
    # Written only now: its patch line says whether the unit is seeded. A
    # chain resumed from an older driver's state has no "rules" key.
    with open(os.path.join(out, "snapshot.txt"), "w", encoding="utf-8") as f:
        f.write(f"base\t{pending['base']}\ntip\t{pending['tip']}\n"
                f"patch\t{pending['patch']}\n"
                f"rules\t{pending.get('rules', '')}\n"
                f"snapshot\t{pending['snapshot']}\n")
    if not started:
        kept = _set_aside(out, "launch-fail")
        log(f"{unit} LAUNCH FAILURE (kept as {kept}, not scored; see "
            "its launch.log); run stopped")
        return "launch"
    # An answer whose summary quotes a refused command is an answer.
    why = None if answered(out) else refusal(out)
    if why:
        log(f"{unit} refused: {why}")
        kept = _set_aside(out, "quota-fail")
        log(f"{unit} REFUSED (kept as {kept}, not scored); run stopped")
        return "quota"
    why = no_answer(out)
    if why:
        log(f"{unit} NO ANSWER: {why}")
        kept = _set_aside(out, "no-answer")
        log(f"{unit} NO ANSWER (kept as {kept}, not scored); run stopped")
        return "no-answer"
    outside, records = audit(out, tree, pending["ledger"])
    log(f"{unit} done; ledger {pending['ledger']}; outside-lane paths: "
        f"{outside}; record reads: {records}")
    return None


def _next_units(units, top, guards, log):
    """Yields the units still to screen, asking the guards before each.

    Raises _Guarded, after logging why, when a guard objects.
    """
    for unit in units:
        if answered(os.path.join(top, unit)):
            continue
        for guard in guards:
            why = guard(unit)
            if why:
                log(f"{unit} not started: {why}")
                raise _Guarded()
        yield unit


class _Guarded(Exception):
    """A guard stopped the run before a unit."""


def run(*, repo, corpus, narrow_map, runs, trees, tag, units, launch,
        guards, log):
    """Screens `units` of `corpus` in turn under RUNS/TAG.

    A unit is claimed by creating its directory, so several drivers share
    a queue and a directory that exists is never taken again. Each unit's
    tree is a fresh mkdtemp directory TREES/TAG-UNIT-XXXXXXXX: outside
    RUNS, where one directory up would hold its twin's answer, and named so
    a twin that can list TREES cannot find it by name (F819). A crashed
    run's TAG-UNIT tree is removed once the unit is claimed again, after
    its RUNS/TAG/UNIT has been removed by hand. Each guard is asked before
    a unit starts and stops the run with its reason. A launch foreman
    refused (quota, or any "not starting") is set aside as
    UNIT.quota-fail-N, and one that never started as UNIT.launch-fail-N,
    unscored, and either stops the run: no answer is never a pass. So does
    a run whose worker failed or wrote nothing, kept as UNIT.no-answer-N.
    `launch` returns whether a worker started.
    Returns "done", "guard", "quota", "launch" or "no-answer".
    """
    rows = read_corpus(corpus)
    slices = {row[0]: row[1] for row in _tsv(narrow_map) if len(row) > 1}
    top = os.path.join(runs, tag)
    os.makedirs(top, exist_ok=True)
    try:
        for unit in _next_units(units, top, guards, log):
            pending = _prepare(unit=unit, rows=rows, slices=slices,
                               repo=repo, corpus=corpus,
                               narrow_map=narrow_map, top=top, trees=trees,
                               tag=tag, log=log)
            if pending is None:
                continue
            try:
                started = launch(unit, pending["tree"], pending["out"],
                                 pending["prompt"])
            finally:
                shutil.rmtree(pending["tree"], ignore_errors=True)
            result = _finish(pending, started, log)
            if result:
                return result
    except _Guarded:
        return "guard"
    return "done"


def _save(path, state):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(state, f, indent=1)
    os.replace(tmp, path)


# foreman's wake message after a detached run deferred the launch (its
# outcome's verdict is "deferred: WHY"; wake_orchestrator).
DEFERRAL_WAKE = re.compile(r"\S+ finished: deferred: ")
# deferred_launch.py's notice that a record ended without starting its job
# and without failing: cancelled, or its entry left the chains. A record
# that "cannot start" (a script gone) is a launch that failed.
DEFERRAL_ENDED = re.compile(
    r"deferred launch \S+ (?:cancelled|ended: .* is on no model chain)")
FINISHED_WAKE = re.compile(r"(\S+) finished: ")


def unit_step(tag, unit):
    """foreman's step name for a unit's run."""
    return f"knuth-{tag}-{unit}"


def chain_step(*, state_path, resume, wake="", repo, corpus, narrow_map,
               runs, trees, tag, units, launch, guards, stop_now, log,
               meter=None, release=None, hold=None):
    """One step of a chain: at most one unit of the tag in flight.

    A start (resume false) queues the first unit still to screen. A resume
    (the unit's foreman ran the driver as its --wake-cmd, or
    deferred_launch.py's notify command told it that the unit's deferred
    record ended) finishes the unit in flight, asks `stop_now` whether the
    screen has failed, and queues the next. So a deferred launch holds one
    unit, not the whole screen: deferred_launch.py starts records oldest
    first, and a queue of every unit would stand ahead of each launch made
    after it.

    When the deferred launch that held the unit ends without starting it
    (cancelled, or its entry gone from the chains), the chain pauses: the
    run is kept as UNIT.deferral-ended-N, unscored, and a start runs the
    unit again (Main msg 690).

    The unit's record is saved in STATE before its launch, under a lock
    the resume also takes, so the unit's end cannot be read first. A
    detached foreman checks the pool only in its detached run, so a full
    pool reaches the chain as a resume whose `wake` message says
    "finished: deferred:": the unit stays in flight, with its tree, until
    the deferred launch runs it and wakes the driver again. A unit with
    no worker output and no refusal never started. `launch` returns
    "started", "deferred" or "failed".
    A unit whose last attempt hit a provider's daily limit (Main msg 603)
    or its quota (Main msg 682) runs again after the reset: its run is
    kept as UNIT.daily-limit-N or UNIT.quota-limit-N, `hold(why, until)`
    marks the entry until the reset limit_reset reads from `release` (it
    returns (percent used, reset) or None), else from `meter`, if any, and
    the unit is filed as a deferred launch (`launch(..., defer=WHY,
    until=RESET)`) that the sweep starts once admission admits it.

    With `meter` (it returns (percent of the day used, reset) or None), a
    unit's cost is the meter's rise over its run, and a unit starts only
    when the day's rest covers the largest of the last three costs; else
    `hold` marks the entry until the meter's reset and the unit is
    deferred, so a unit is unlikely to die partway (the cost is an
    estimate; the daily-limit path above is the fallback). A meter that
    gives no reading starts nothing.

    Returns "queued", "busy" (a unit is in flight), "idle" (a resume with
    none), "waiting" (the unit was deferred), "paused" (its deferral ended
    unstarted), or as run() does, "stop" (stop_now's answer).
    """
    rows = read_corpus(corpus)
    slices = {row[0]: row[1] for row in _tsv(narrow_map) if len(row) > 1}
    top = os.path.join(runs, tag)
    os.makedirs(top, exist_ok=True)
    with open(state_path + ".lock", "a", encoding="utf-8") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        state = {}
        if os.path.exists(state_path):
            with open(state_path, encoding="utf-8") as f:
                state = json.load(f)
        pending = state.get("pending")
        if pending and not resume:
            log(f"{pending['unit']} still in flight; not starting another")
            return "busy"
        if not pending and resume:
            log("resumed with no unit in flight")
            return "idle"
        finished = FINISHED_WAKE.match(wake)
        if (pending and finished
                and finished[1] != unit_step(tag, pending["unit"])):
            log(f"{pending['unit']} still in flight; ignored a wake for "
                f"{finished[1]}")
            return "waiting"
        if pending and DEFERRAL_WAKE.match(wake):
            log(f"{pending['unit']} deferred: {wake}")
            return "waiting"
        if pending and deferral_ended(wake, pending["out"]):
            # A deferral is a wait, not a failure (Main msg 690): the unit
            # never started, so it is not scored, and a start runs it again.
            unit = pending["unit"]
            shutil.rmtree(pending["tree"], ignore_errors=True)
            kept = _set_aside(pending["out"], "deferral-ended")
            state.pop("pending")
            _save(state_path, state)
            log(f"{unit}: its deferred launch ended unstarted ({wake}); "
                f"kept as {kept}, not scored; the chain pauses, and a start "
                f"resumes at {unit}")
            return "paused"
        kind, limit, fallback = "daily limit", None, "next-utc-midnight"
        if pending:
            limit = daily_limit(pending["out"])
            if not limit:
                kind, limit, fallback = (
                    "quota limit", quota_limit(pending["out"]), None)
        if limit:
            unheld = pending.get("unheld", False)
            until = limit_reset(release or meter, fallback, unheld)
            if until is None and unheld:
                # A quota no meter reads, refused twice: nothing says when it
                # ends, so the unit is not re-run blind (style 1.12); the
                # chain stops as on any other refusal.
                log(f"{pending['unit']} hit a {kind} again ({limit}), and no "
                    "meter says when it ends")
                limit = None
        if limit:
            out, unit = pending["out"], pending["unit"]
            kept = _set_aside(out, kind.replace(" ", "-"))
            os.mkdir(out)
            shutil.copy(os.path.join(top, kept, "prompt.md"), pending["prompt"])
            log(f"{unit} hit a {kind} ({limit}); kept as {kept}; it runs "
                "again after the reset")
            why = f"{kind}: {limit[:200]}"
            # Refused with nothing held: the next refusal is held or stops.
            pending["unheld"] = until is None
            if hold and until:
                hold(why, until)
            elif until is None:
                log(f"{unit}: no meter shows the limit spent, so the entry "
                    "is not held unless the re-run is refused too")
            pending["meter_before"] = None
            _save(state_path, state)
            log(f"{unit} " + launch(unit, pending["tree"], out,
                                    pending["prompt"], defer=why,
                                    until=until))
            return "waiting"
        if pending:
            out = pending["out"]
            why = refusal(out)
            started = _worker_ran(out) or why is not None
            result = _finish(pending, started, log)
            state.pop("pending")
            _save(state_path, state)
            if result:
                return result
            before = pending.get("meter_before")
            reading = meter() if meter and before is not None else None
            if reading and reading[0] >= before:
                state.setdefault("costs", []).append(
                    round(reading[0] - before, 1))
                _save(state_path, state)
            why = stop_now()
            if why:
                log(f"stop-now after {pending['unit']}: {why}; "
                    "chain stopped")
                return "stop"
        try:
            for unit in _next_units(units, top, guards, log):
                reading = meter() if meter else None
                if meter and reading is None:
                    log(f"{unit} not started: the meter gave no reading")
                    return "guard"
                pending = _prepare(unit=unit, rows=rows, slices=slices,
                                   repo=repo, corpus=corpus,
                                   narrow_map=narrow_map, top=top,
                                   trees=trees, tag=tag, log=log)
                if pending is None:
                    continue
                defer = until = None
                costs = state.get("costs", [])[-3:]
                if reading and costs and reading[0] + max(costs) > 100:
                    defer = (f"{reading[0]:.1f}% of the day is used and a "
                             f"unit takes up to {max(costs):.1f}%")
                    until = reading[1]
                    if hold:
                        hold(defer, until)
                pending["meter_before"] = (
                    reading[0] if reading and not defer else None)
                state["pending"] = pending
                _save(state_path, state)
                args = (unit, pending["tree"], pending["out"],
                        pending["prompt"])
                how = launch(*args, defer=defer, until=until)
                log(f"{unit} {how}" + (f": {defer}" if defer else ""))
                if how == "failed":
                    state.pop("pending")
                    _save(state_path, state)
                    return _finish(pending, False, log)
                return "waiting" if defer else "queued"
        except _Guarded:
            return "guard"
        return "done"


def link_cleans(keys, runs, tag):
    """Links the tag's real, clean and unsure units where slice_score reads.

    slice_score reads RUNS/TAG-clean-SLICE/UNIT; a chain runs every unit
    under RUNS/TAG.
    """
    for row in _tsv(keys)[1:]:
        if len(row) < 3 or row[2] not in ("real", "clean", "unsure"):
            continue
        unit, slice_ = row[0], row[1]
        if not os.path.isdir(os.path.join(runs, tag, unit)):
            continue
        clean = os.path.join(runs, f"{tag}-clean-{slice_}")
        os.makedirs(clean, exist_ok=True)
        link = os.path.join(clean, unit)
        if not os.path.lexists(link):
            os.symlink(os.path.join("..", tag, unit), link)


# A model's identity: what a screen's result names besides the entry
# (russ, 2026-11-11, Main msg 693: "you need to track the model's size in
# addition to its name when doing the testing"). A route matters only
# through what it decides (Main msg 694): the identity holds the model's
# size, the serving variables that change its output, each value with its
# source, and the route only as the label of where it ran.
IDENTITY_FIELDS = ("total", "active", "size_source", "precision",
                   "precision_source", "context", "context_source", "effort",
                   "effort_source", "route")


def identity_table(tools):
    """The identity table in the checkout `tools`."""
    return os.path.join(tools, "tools", "agents", "config",
                        "model_identity.tsv")


def model_identity(path, entry):
    """(identity, None) for `entry` on record in the table at `path`.

    The table is tab-separated with a header naming IDENTITY_FIELDS after
    `entry`. `active` is "dense" for a dense model. `precision` is the
    precision or quantization as served, `context` the context limit the
    route enforces, and `effort` the reasoning-effort setting and how it
    maps to the model's own. A value nobody publishes is "unknown", never
    "undisclosed" or a guess; none may be blank, and an entry has one row:
    a model served two ways is two entries. The identity is one line:
    `ENTRY [SIZE; precision P; context C; effort E; route R]`. Without one
    it is (None, why).
    """
    try:
        with open(path, encoding="utf-8", newline="") as f:
            rows = list(csv.DictReader(f, delimiter="\t",
                                       quoting=csv.QUOTE_NONE))
    except OSError as e:
        return None, f"cannot read the identity table {path}: {e.strerror}"
    found = [r for r in rows if r.get("entry") == entry]
    if not found:
        return None, f"{entry} is not in the identity table {path}"
    if len(found) > 1:
        return None, (f"{entry} has {len(found)} rows in the identity "
                      f"table {path}")
    row = {k: (v or "").strip() for k, v in found[0].items() if k}
    for field in IDENTITY_FIELDS:
        if not row.get(field):
            return None, f"{entry} has no {field} in the identity table {path}"
        if re.search(r"\bundisclosed\b", row[field], re.I):
            return None, (f"{entry}'s {field} says undisclosed: write "
                          f"unknown (identity table {path})")
    size = (f"{row['total']} dense" if row["active"] == "dense"
            else f"{row['total']} total, {row['active']} active")
    return (f"{entry} [{size}; precision {row['precision']}; context "
            f"{row['context']}; effort {row['effort']}; route "
            f"{row['route']}]"), None


def end_notice(tag, identity, result, run_log):
    """The message --wake gets when a run or a chain ends."""
    return f"screen_driver ended ({tag}, {identity}, {result}): see {run_log}"


def stop_now_check(tools, keys, runs, tag, identity):
    """A stop_now for chain_step: `slice_score.py --stop-now` on the tag.

    It exits 3 for stop and 0 for go. Any other exit is no answer, and
    stops the chain too: units spent past it would go unscored. The answer
    names the scorer, slice_score.scorer_digest of `tools` read before the
    run: a stop is history, not a verdict kept (F872), and a later scorer
    may say go.
    """
    score = os.path.join(tools, "tools", "agents", "slice_score.py")

    def stop_now():
        try:
            # Twelve hex digits name a scorer in a log line a person reads;
            # the table and judge compare the whole digest.
            name = f"scorer {slice_score.scorer(tools)[:12]}"
        except OSError as e:
            return (f"{identity}: slice_score gave no answer (its scorer "
                    f"cannot be read: {e})")

        link_cleans(keys, runs, tag)
        res = subprocess.run(
            [sys.executable, "-I", score, keys, runs, tag, "--stop-now"],
            stdin=subprocess.DEVNULL, capture_output=True, text=True,
            check=False)
        if res.returncode == 0:
            return None
        if res.returncode == 3:
            # stdout has a row per slice (model, slice, answer, why); the
            # reason is each stopping slice's. stderr holds the findings of
            # alarms, which name no stop rule.
            # It exits 3 only when a row says stop; the header's answer is
            # "answer".
            rows = [line.split("\t") for line in res.stdout.splitlines()]
            why = "; ".join(f"{part}: {reason}"
                            for _, part, answer, reason in rows
                            if answer == "stop")
        else:
            text = (res.stdout + res.stderr).strip()
            why = f"slice_score gave no answer (exit {res.returncode}): {text}"
        return f"{identity} ({name}): {why}"
    return stop_now


def _percent(text, label):
    """The N of a meter line `LABEL N% used`, else None."""
    m = re.search(rf"^{label}\s+([0-9.]+)% used", text, re.M)
    return float(m[1]) if m else None


def minimax_guard(read_meter, stop_pct):
    """Stops once the MiniMax week reaches stop_pct (Lamport msg 487: the
    week is wasted below 99%, so 95)."""
    def guard(unit):
        del unit
        week = _percent(read_meter(), "week")
        if week is None or week >= stop_pct:
            shown = "unreadable" if week is None else f"{week}%"
            return f"MiniMax week {shown} (stop at {stop_pct}%)"
        return None
    return guard


def percent_guard(label, read_meter, line, stop_pct, inclusive=True):
    """Stops when the meter's `line` is at (or past) stop_pct used."""
    def guard(unit):
        del unit
        used = _percent(read_meter(), line)
        if used is None or used > stop_pct or (inclusive
                                               and used == stop_pct):
            shown = "unreadable" if used is None else f"{used}%"
            return f"{label} {shown} used (stop at {stop_pct}%)"
        return None
    return guard


def _command(argv, timeout):
    """A meter reader: the command's stdout, or "" when it fails."""
    def read():
        try:
            # No inherited stdin: one nobody writes or closes hung a run
            # (foreman.py, read_usage).
            return subprocess.run(argv, stdin=subprocess.DEVNULL,
                                  capture_output=True, text=True,
                                  timeout=timeout, check=False).stdout
        except (OSError, subprocess.TimeoutExpired):
            return ""
    return read


# A `model_chain.py show` line of a marked entry (cmd_show, describe_mark):
# "  1. MODEL [kind] exhausted KEY until TIME (reason)", where KEY is the
# model or its provider.
SHOW_EXHAUSTED = re.compile(
    r"^\s*\d+\.\s+(?:non-deciding )?(\S+) \[[^\]]*\] exhausted (\S+) ")


def exhausted_guard(read_chains, entry):
    """Stops when model_chain marks the entry (at any effort) or its
    provider exhausted."""
    provider = entry.split("/", 1)[0]
    model = entry.split("#", 1)[0]

    def guard(unit):
        del unit
        for line in read_chains().splitlines():
            m = SHOW_EXHAUSTED.match(line)
            if m and (m[1].split("#", 1)[0] == model
                      or m[2].split("#", 1)[0] in (model, provider)):
                return f"{entry} or {provider} is marked exhausted"
        return None
    return guard


def gemini_guard(read_usage, min_left):
    """Stops while the Gemini five-hour window has under min_left% left
    (Lamport msg 245)."""
    def guard(unit):
        del unit
        for line in read_usage().splitlines():
            cells = [cell.strip() for cell in line.split("\t")]
            if (len(cells) > 2 and "Gemini Models" in cells[0]
                    and "Five Hour" in cells[1]):
                try:
                    left = float(cells[2].rstrip("%"))
                except ValueError:
                    break
                if left < min_left:
                    return (f"Gemini five-hour {left}% left "
                            f"(stop under {min_left}%)")
                return None
        return "Gemini five-hour unreadable"
    return guard


def max_week(text):
    """The Max meter's "Current week (all models)" percent used."""
    m = re.search(r"Current week \(all models\).*?\n[^\n]*?([0-9.]+)% used",
                  text, re.S)
    return float(m[1]) if m else None


def max_guard(read_usage, read_ceiling, start_file, share):
    """Stops once this run used `share` points of the Max week (Main msg
    275) or the week reaches the account ceiling (Lamport msg 279)."""
    def guard(unit):
        del unit
        week = max_week(read_usage())
        if week is None:
            return "Max week unreadable"
        if not os.path.exists(start_file):
            with open(start_file, "w", encoding="utf-8") as f:
                f.write(f"{week}\n")
        start = float(_read(start_file).strip())
        # The meter prints one decimal; 58.4 - 50 is 8.3999... in floats.
        if round(week - start, 6) >= share:
            return (f"Max week {week}% used, start {start}% "
                    f"(share {share} points)")
        m = re.search(r"meter ceiling ([0-9.]+)", read_ceiling())
        if not m or week >= float(m[1]):
            return (f"Max week {week}% used, account ceiling "
                    f"{m[1] if m else 'unreadable'}")
        return None
    return guard


def deepseek_guard(read_balance, start_file, cap, floor=0.5):
    """Stops once the batch spent `cap` dollars of the prepaid DeepSeek
    balance, counted from its first unit, or the balance is under
    `floor` (Lamport msg 351)."""
    def guard(unit):
        del unit
        try:
            balance = float(read_balance().strip())
        except ValueError:
            return "DeepSeek balance unreadable"
        if not os.path.exists(start_file):
            with open(start_file, "w", encoding="utf-8") as f:
                f.write(f"{balance:.4f}\n")
        start = float(_read(start_file).strip())
        if round(start - balance, 4) >= cap or balance < floor:
            return (f"DeepSeek balance ${balance:.4f}, batch start "
                    f"${start:.4f} (cap ${cap})")
        return None
    return guard


DEEPSEEK_BALANCE = (
    "import os,sys; sys.path.insert(0,'.'); import openrouter_meter as r; "
    "print('%.4f' % r.read_deepseek_status(r.db_path("
    "os.environ['HOME']))['balance'])")


def production_guards(entry, tools, top, args):
    """The guards blind21.sh ran, for the entry's provider.

    A chain (--chain) leaves two of them to foreman's admission, which
    defers the unit while the entry is marked exhausted or the Workers AI
    day is at its ceiling; the sweep starts it once admission admits it
    (Main msg 603). A run stops on them instead.
    """
    agents = os.path.join(tools, "tools", "agents")
    py = [sys.executable, "-I"]
    provider = entry.split("/", 1)[0]
    guards = []
    if provider != "agy" and not args.chain:
        # agy's chain mark went stale on 2026-11-05 (Lamport msg 234);
        # its /usage is read directly below.
        guards.append(exhausted_guard(_command(
            py + [os.path.join(agents, "model_chain.py"), "show"], 60),
            entry))
    if provider == "deepseek":
        guards.append(deepseek_guard(
            lambda: subprocess.run(py + ["-c", DEEPSEEK_BALANCE],
                                   cwd=agents, stdin=subprocess.DEVNULL,
                                   capture_output=True, text=True,
                                   check=False).stdout,
            args.balance_start, args.balance_cap))
    if provider == "cloudflare-workers-ai" and not args.chain:
        guards.append(percent_guard("Cloudflare daily", _command(
            py + [os.path.join(agents, "cloudflare_meter.py")], 60),
            "daily", args.cf_stop_pct))
    if provider == "minimax-coding-plan":
        guards.append(minimax_guard(_command(
            py + [os.path.join(agents, "minimax_meter.py")], 60),
            args.max_week_pct))
    if provider == "agy":
        guards.append(gemini_guard(_command(["agy", "-p", "/usage"], 120),
                                   40))
    if provider == "openai":
        codex = _command(py + [os.path.join(agents, "codex_meter.py")], 120)
        guards.append(percent_guard("Plus five-hour", codex, "five-hour",
                                    args.codex_5h_stop, inclusive=False))
        guards.append(percent_guard("Plus week", codex, "week",
                                    args.codex_week_stop))
    if provider == "max":
        guards.append(max_guard(
            _command(py + [os.path.join(agents, "claude_usage.py")], 150),
            _command(py + [args.max_line], 60),
            os.path.join(top, "max.start"), args.max_share))
    return guards


# pidfd_open(2), since Linux 5.3: 434 in the generic and x86-64 tables
# (alpha alone numbers it 544; this tool runs on the x86-64 host).
SYS_PIDFD_OPEN = 434


def wait_for_exit(pid):
    """Blocks until process `pid` (not necessarily a child) has ended.

    pidfd_open(2): a PID file descriptor polls readable once the process
    terminates, so the wait needs no timer. A pid already gone (ESRCH) has
    ended. The call goes through libc's syscall(2), as in liveness_scan.py:
    the hermetic Python has no os.pidfd_open.
    """
    libc = ctypes.CDLL(None, use_errno=True)
    fd = libc.syscall(SYS_PIDFD_OPEN, pid, 0)
    if fd < 0:
        err = ctypes.get_errno()
        if err == errno.ESRCH:
            return
        raise OSError(err, os.strerror(err))
    try:
        select.select([fd], [], [])
    finally:
        os.close(fd)


def foreman_launcher(tools, entry, tag, flags):
    """Launches foreman on a unit's tree and waits for its worker.

    Units do not wake the session (--wake-cmd /bin/true, Main msgs 273,
    275); the driver wakes it once when it ends. For agy, the driver's
    Gemini guard reads /usage instead of foreman's guard
    (--min-weekly-pct 0).
    """
    foreman = os.path.join(tools, "tools", "agents", "foreman.py")
    extra = ["--min-weekly-pct", "0"] if entry.startswith("agy/") else []

    def launch(unit, tree, out, prompt):
        # A screen measures this entry, not whichever model a role picks.
        res = subprocess.run(
            [sys.executable, "-I", foreman, unit_step(tag, unit), tree,
             prompt, "--single", "--read-only", *flags, *extra,
             "--pin-model", f"screen of {entry}",
             "--parent", admission.SCREEN_PARENT, "--out", out, "--detach",
             "--wake-cmd", "/bin/true"],
            stdin=subprocess.DEVNULL, capture_output=True, text=True,
            check=False)
        _write(os.path.join(out, "launch.log"),
               (res.stdout + res.stderr).encode())
        # foreman prints "foreman: launched PID; results OUT" once its
        # detached owner runs; with no such line nothing started.
        m = re.search(r"launched (\d+);", res.stdout + res.stderr)
        if not m:
            return False
        wait_for_exit(int(m[1]))
        return True
    return launch


def chain_launcher(tools, entry, tag, flags, wake_cmd, deferred_dir=None):
    """Launches foreman on a unit's tree for a chain, without waiting.

    The unit's foreman runs `wake_cmd` when it ends, and so does a deferred
    launch that ends without starting (foreman's --notify defaults to
    --wake-cmd). foreman --detach prints "launched PID" and exits 0 before
    any pool check, which its detached run makes (tools/agents/README.md,
    "foreman.py"); a deferral there wakes the driver with "deferred:", for
    chain_step. While another
    launch is deferred on one of the entry's quota buckets (the sweep's key,
    deferred_launch.record_buckets), the unit is deferred behind it
    without asking foreman: a pool that frees between two sweeps would
    otherwise admit the unit ahead of the launch that waited. The record
    is foreman's (deferred_launch.defer), and the sweep runs it with
    --detach. A unit held until a time (`until`, model_chain's --until)
    is queued from then (F971, Main 519: a held screen is queued work).
    Without admission's pools file the launch fails, said in its
    launch.log.
    Returns "started", "deferred" or "failed".
    """
    foreman = os.path.join(tools, "tools", "agents", "foreman.py")
    extra = ["--min-weekly-pct", "0"] if entry.startswith("agy/") else []
    if deferred_dir is None:
        deferred_dir = os.path.expanduser(deferred_launch.DEFAULT_DIR)

    def launch(unit, tree, out, prompt, defer=None, until=None):
        """`defer`: why the unit waits; it is deferred without foreman,
        not before `until`, the end of its hold, if it has one."""
        # A screen measures this entry, not whichever model a role picks.
        argv = [sys.executable, "-I", foreman, unit_step(tag, unit), tree,
                prompt, "--single", "--read-only", *flags, *extra,
                "--pin-model", f"screen of {entry}",
                "--parent", admission.SCREEN_PARENT, "--out", out,
                "--wake-cmd", shlex.join(wake_cmd)]
        # The sweep's key (F974): the quota buckets of admission's pools,
        # read now as the sweep reads them. Without them admission refuses
        # the run as no answer, and the sweep starts nothing: it fails.
        said = io.StringIO()
        pools = deferred_launch.admission_pools(said)
        if pools is None:
            _write(os.path.join(out, "launch.log"),
                   ("screen_driver: not launched: " + said.getvalue()).encode())
            return "failed"
        mine = deferred_launch.record_buckets({"entries": [entry]}, pools)
        ahead = [rec["id"] for rec in deferred_launch.load(deferred_dir)
                 if deferred_launch.record_buckets(rec, pools) & mine]
        if defer or ahead:
            why = defer or f"behind the deferred launches {', '.join(ahead)}"
            now = time.time()
            not_before = None
            try:
                if defer and until:
                    not_before = model_chain.parse_when(
                        until, datetime.datetime.fromtimestamp(
                            now, datetime.timezone.utc)).timestamp()
            except (TypeError, ValueError):
                # An end that is no time holds nothing back: the sweep
                # tries the unit in its turn, as before F971.
                not_before = None
            ident = deferred_launch.defer(
                deferred_dir, argv, os.getcwd(), [entry], why, wake_cmd,
                int(now), not_before=not_before, environ=os.environ,
                step=unit_step(tag, unit), parent=admission.SCREEN_PARENT)
            _write(os.path.join(out, "launch.log"),
                   f"screen_driver: deferred as {ident}: {why}\n".encode())
            return "deferred"
        res = subprocess.run(
            argv + ["--detach"], stdin=subprocess.DEVNULL,
            capture_output=True, text=True, check=False)
        _write(os.path.join(out, "launch.log"),
               (res.stdout + res.stderr).encode())
        if re.search(r"launched (\d+);", res.stdout + res.stderr):
            return "started"
        return "failed"
    return launch


CLOUDFLARE_LINE = re.compile(
    r"^daily\s+([0-9]+(?:\.[0-9]+)?)% used\s+resets (\S+)", re.M)


OPENROUTER_FREE_LINE = re.compile(
    r"^free\s+([0-9]+(?:\.[0-9]+)?)% used\s+resets (\S+)", re.M)


def _reading(pattern, read):
    """Returns a meter for chain_step from a meter's output line.

    The meter returns (percent of the day used, reset), or None with no
    reading.
    """
    def meter():
        found = pattern.search(read())
        return (float(found[1]), found[2]) if found else None
    return meter


def cloudflare_reading(read):
    """Returns a meter for chain_step from cloudflare_meter.py's output."""
    return _reading(CLOUDFLARE_LINE, read)


def chain_meter(entry, tools):
    """Returns chain_step's meter for the entry's daily allowance, or None.

    Workers AI's daily neurons are read with cloudflare_meter.py. An
    OpenRouter :free entry reads the account's free requests of the UTC
    day (openrouter_meter.py --free): every :free chain shares them, so
    each starts a unit only while the day's rest covers one (Main msg
    613). The other chains' requests count in a unit's measured cost, which
    errs toward waiting.
    """
    agents = os.path.join(tools, "tools", "agents")
    if entry.startswith("cloudflare-workers-ai/"):
        return cloudflare_reading(_command(
            [sys.executable, "-I",
             os.path.join(agents, "cloudflare_meter.py")], 60))
    if entry.startswith("openrouter/") and entry.endswith(":free"):
        return _reading(OPENROUTER_FREE_LINE, _command(
            [sys.executable, "-I", os.path.join(
                agents, "openrouter_meter.py"), "--free"], 60))
    return None


MINIMAX_WINDOW = re.compile(
    r"^(?:five-hour|week)\s+([0-9]+(?:\.[0-9]+)?)% used\s+resets (\S+)", re.M)


def minimax_release(read):
    """Returns a release reader for chain_step from minimax_meter.py's
    output.

    It returns (percent used, reset) of the window that holds the plan: of
    the windows used up, the one that resets last, else the fullest; None
    with no reading.
    """
    def release():
        windows = [(float(p), r) for p, r in MINIMAX_WINDOW.findall(read())]
        used = [w for w in windows if w[0] >= 100]
        if used:
            return max(used, key=lambda w: w[1])
        return max(windows) if windows else None
    return release


def chain_release(entry, tools):
    """Returns chain_step's release reader for the entry's quota, or None.

    A minimax-coding-plan entry reads its Token Plan's windows with
    minimax_meter.py (Main msg 682).
    """
    if entry.startswith("minimax-coding-plan/"):
        return minimax_release(_command(
            [sys.executable, "-I", os.path.join(
                tools, "tools", "agents", "minimax_meter.py")], 60))
    return None


def hold_entry(tools, entry, log):
    """Returns a hold for chain_step that marks ENTRY exhausted.

    The hold runs `model_chain.py exhausted ENTRY` until a reset, so
    foreman's admission keeps the entry's deferred launch until then.
    """
    chain = os.path.join(tools, "tools", "agents", "model_chain.py")

    def hold(why, until):
        res = subprocess.run(
            [sys.executable, "-I", chain, "exhausted", entry, "--until",
             until, "--reason", why],
            stdin=subprocess.DEVNULL, capture_output=True, text=True,
            check=False)
        log(f"hold {entry} until {until}: exit {res.returncode} "
            f"{(res.stdout + res.stderr).strip()}")
    return hold


def opencode_model(flags):
    """The model of foreman flags for the opencode backend, else None.

    Without its `#variant`: `opencode run --model` takes PROVIDER/ID#VARIANT
    (a yubaba chain's units ran with one, by their tokens.json, F842), but
    `opencode models` lists PROVIDER/ID alone.
    """
    values = {}
    rest = iter(flags)
    for flag in rest:
        if flag == "--":
            break
        name, equals, value = flag.partition("=")
        if name in ("--model", "--backend", "--pin-model"):
            values[name] = value if equals else next(rest, "")
    if values.get("--backend") != "opencode" or not values.get("--model"):
        return None
    return values["--model"].split("#", 1)[0]


def route_guard(read_models, model):
    """Refuses a model `opencode models` does not list.

    opencode answers provider.no-route for each of its runs.
    `read_models` returns (exit status, stdout); a list that cannot be read
    refuses too.
    """
    def guard(unit):
        del unit
        status, text = read_models()
        if status != 0 or not text.strip():
            return f"cannot list opencode models (exit {status})"
        if model not in text.split():
            return (f"{model} is not in `opencode models`; opencode would "
                    "answer provider.no-route")
        return None
    return guard


def _read_models():
    try:
        res = subprocess.run(["opencode", "models"], stdin=subprocess.DEVNULL,
                             capture_output=True, text=True, timeout=120,
                             check=False)
    except (OSError, subprocess.TimeoutExpired):
        return None, ""
    return res.returncode, res.stdout


def parse_args(argv, environ, cwd=None):
    """main's arguments, every path made absolute.

    `bazel run` starts the binary in its runfiles tree and names the
    caller's directory in BUILD_WORKING_DIRECTORY, and the checkout in
    BUILD_WORKSPACE_DIRECTORY (Bazel's user manual, "bazel run"), so a
    relative path is taken from the caller's directory.
    """
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("entry", help="a model_chain entry")
    parser.add_argument("tag", help="the run's name under RUNS")
    parser.add_argument("units", nargs="*",
                        help="corpus unit ids (default: all, in order)")
    workspace = environ.get("BUILD_WORKSPACE_DIRECTORY")
    parser.add_argument("--repo", default=workspace, required=not workspace,
                        help="the repository holding the corpus commits")
    parser.add_argument("--tools", help="the checkout whose tools/agents "
                        "runs foreman and the meters (default: --repo)")
    parser.add_argument("--corpus", required=True)
    parser.add_argument("--narrow-map", required=True,
                        help="unit<TAB>slice; prompt-SLICE.md beside it")
    parser.add_argument("--runs", required=True)
    parser.add_argument("--trees", default=os.path.join(
        environ.get("HOME", "/"), ".cache", "dcfs", "screen-trees"),
                        help="where the units' trees are built, below HOME "
                        "and outside RUNS "
                        "(default: ~/.cache/dcfs/screen-trees)")
    parser.add_argument("--flags", help="foreman flags, overriding "
                        "`model_chain.py foreman-args ENTRY`")
    parser.add_argument("--wake", help="a foreman session to tell when the "
                        "run ends")
    parser.add_argument("--chain", action="store_true", help="queue one "
                        "unit at a time; its end runs the next (see "
                        "chain_step)")
    parser.add_argument("--keys", help="KEYS.tsv, for --chain's "
                        "`slice_score --stop-now` after each unit")
    parser.add_argument("--balance-start", help="the batch's first "
                        "DeepSeek balance, shared by its runs")
    parser.add_argument("--balance-cap", type=float, default=5)
    parser.add_argument("--cf-stop-pct", type=float, default=80)
    parser.add_argument("--max-week-pct", type=float, default=95)
    parser.add_argument("--codex-5h-stop", type=float, default=70)
    parser.add_argument("--codex-week-stop", type=float, default=73)
    parser.add_argument("--max-share", type=float, default=8.4)
    parser.add_argument("--max-line", help="a script printing the Max "
                        "account's 'meter ceiling N' (needed for max/)")
    args = parser.parse_args(argv)
    if args.entry.startswith("deepseek/") and not args.balance_start:
        parser.error("a deepseek/ entry needs --balance-start")
    if args.entry.startswith("max/") and not args.max_line:
        parser.error("a max/ entry needs --max-line")
    if args.chain and not args.keys:
        parser.error("--chain needs --keys")
    base = environ.get("BUILD_WORKING_DIRECTORY") or cwd or os.getcwd()
    for name in ("repo", "tools", "corpus", "narrow_map", "runs", "trees",
                 "balance_start", "max_line", "keys"):
        value = getattr(args, name)
        if value:
            setattr(args, name, os.path.normpath(os.path.join(base, value)))
    args.tools = args.tools or args.repo
    trees, runs = os.path.realpath(args.trees), os.path.realpath(args.runs)
    if (trees + os.sep).startswith(runs + os.sep):
        parser.error("--trees must lie outside --runs")
    home = environ.get("HOME", "")
    if not os.path.isabs(home) or os.path.realpath(home) == os.sep:
        parser.error("HOME must be an absolute nonroot directory")
    # lane_sandbox.cc:BuildBwrapArgv hides HOME and /tmp, not the rest of
    # the host root, so a tree must lie below HOME (F819); the check asks
    # only for HOME, not for /tmp.
    # Resolve links as the sandbox does before checking the directory boundary.
    home = os.path.realpath(home)
    if not trees.startswith(home + os.sep):
        parser.error("--trees must lie below HOME (also through symlinks)")
    return args


CHAIN_ENVIRON = ("BUILD_WORKSPACE_DIRECTORY", "BUILD_WORKING_DIRECTORY",
                 "HOME")


def start_chain(state_path, argv, cwd, environ):
    """Records a chain's arguments in STATE, for its resumes to read.

    While a unit is in flight the chain keeps the arguments it runs with
    (the start will be refused as busy). Only the environment parse_args
    reads is kept.
    """
    with open(state_path + ".lock", "a", encoding="utf-8") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if os.path.exists(state_path):
            with open(state_path, encoding="utf-8") as f:
                if json.load(f).get("pending"):
                    return
        _save(state_path, {"argv": argv, "cwd": cwd, "environ": {
            k: environ[k] for k in CHAIN_ENVIRON if k in environ}})


def load_chain(state_path):
    """The (argv, environ, cwd) start_chain recorded."""
    with open(state_path, encoding="utf-8") as f:
        saved = json.load(f)
    return saved["argv"], saved["environ"], saved["cwd"]


def main(argv, environ=os.environ):
    resume = None
    wake = ""
    if argv[:1] == ["--resume"]:
        # foreman appends its message ("STEP finished: ...") to the command.
        resume, wake = argv[1], " ".join(argv[2:])
        argv, environ, cwd = load_chain(resume)
        args = parse_args(argv, environ, cwd=cwd)
    else:
        args = parse_args(argv, environ)
    tools = args.tools
    identity, why = model_identity(identity_table(tools), args.entry)
    if why and resume is None:
        print(f"screen_driver: not starting {args.tag}: {why}; the entry "
              "needs one row with the columns entry, "
              f"{', '.join(IDENTITY_FIELDS)}, each a value or unknown",
              file=sys.stderr)
        return 2
    identity = identity or f"{args.entry} [identity off the record: {why}]"
    flags = args.flags
    if flags is None:
        res = subprocess.run(
            [sys.executable, "-I",
             os.path.join(tools, "tools", "agents", "model_chain.py"),
             "foreman-args", args.entry],
            stdin=subprocess.DEVNULL, capture_output=True, text=True,
            check=False)
        if res.returncode != 0:
            print(res.stderr, file=sys.stderr, end="")
            return 1
        flags = res.stdout
    top = os.path.join(args.runs, args.tag)
    os.makedirs(top, exist_ok=True)
    os.makedirs(args.trees, exist_ok=True)

    def log(line):
        with open(os.path.join(top, "run.log"), "a", encoding="utf-8") as f:
            f.write(f"{time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())} "
                    f"{line}\n")
    if resume is None:
        log(f"identity: {identity}")
    units = args.units or list(read_corpus(args.corpus))
    guards = production_guards(args.entry, tools, top, args)
    model = opencode_model(flags.split())
    if model:
        guards.insert(0, route_guard(_read_models, model))
    if args.chain:
        state = os.path.join(args.runs, f"{args.tag}.chain.json")
        if resume is None:
            start_chain(state, argv, os.getcwd(), environ)
        wake_cmd = [sys.executable, "-I",
                    os.path.join(tools, "tools", "agents", "screen_driver.py"),
                    "--resume", state]
        result = chain_step(
            state_path=state, resume=resume is not None, wake=wake,
            repo=args.repo,
            corpus=args.corpus, narrow_map=args.narrow_map, runs=args.runs,
            trees=args.trees, tag=args.tag, units=units,
            launch=chain_launcher(tools, args.entry, args.tag, flags.split(),
                                  wake_cmd),
            guards=guards,
            stop_now=stop_now_check(tools, args.keys, args.runs, args.tag,
                                    identity=identity),
            meter=chain_meter(args.entry, tools),
            release=chain_release(args.entry, tools),
            hold=hold_entry(tools, args.entry, log),
            log=log)
        print(f"screen_driver: {args.tag}: {result}")
        if result in ("queued", "idle", "waiting"):
            return 0
        if result == "busy":
            return 1
    else:
        result = run(repo=args.repo, corpus=args.corpus,
                     narrow_map=args.narrow_map, runs=args.runs,
                     trees=args.trees,
                     tag=args.tag, units=units,
                     launch=foreman_launcher(tools, args.entry, args.tag,
                                             flags.split()),
                     guards=guards, log=log)
    if args.wake:
        subprocess.run(
            [sys.executable, "-I",
             os.path.join(tools, "tools", "agents", "foreman_session.py"),
             args.wake, end_notice(args.tag, identity, result,
                                   os.path.join(top, "run.log"))],
            stdin=subprocess.DEVNULL, capture_output=True, check=False)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
