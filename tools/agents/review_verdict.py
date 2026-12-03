#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The review verdicts of a tree (tools/agents/README.md, "review_verdict").

    python3 -I tools/agents/review_verdict.py record --commit ID \\
        --model MODEL --role ROLE --verdict MERGE --round N [--reviewed ID]
    python3 -I tools/agents/review_verdict.py record --commit ID \\
        --rebased-from ID [--main REV]
    python3 -I tools/agents/review_verdict.py show --commit REV [--main REV]
    python3 -I tools/agents/review_verdict.py next --commit TIP \\
        [--main REV]
    python3 -I tools/agents/review_verdict.py note-run --run DIR \\
        --commit HEAD --role ROLE --model MODEL [--main REV]
    python3 -I tools/agents/review_verdict.py record-run --run DIR \\
        [--main REV]
    python3 -I tools/agents/review_verdict.py send --label NAME \\
        [--repo LANE] [--main REV] [--out DIR] [--answers FILE] \\
        [--wake-cmd CMD]

A step merges after its review (docs/rules/process/step-review.md). A
foreman records each review round's verdict here, by the git tree of the
commit the round decided on, beside the pre-merge record of that tree
(premerge.record_path); land and merge_lane refuse a branch whose final tree
has none that passes (judge), and land writes the Reviewed-By trailers of
the records, never of text a foreman types, on the branch's tip
(with_trailers). A later commit changes the tree, so it voids the verdict as
it voids the pre-merge record; a rebase that keeps the patch carries it
(--rebased-from), and one that main's change is independent of (a record
names its delta_id and base) needs no record at all (mechanical_carry).
`next` says which reviewer seat to send a tip to and which to
hold (docs/rules/process/review-seat-scheduling.md), and `send` sends
that round: one `seat` per seat, which notes its run, runs the review and
records its verdict, with no coordinator between (F1373).
"""

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
from typing import NamedTuple, Optional

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premerge  # noqa: E402
import slice_score  # noqa: E402

# Beside premerge.RECORD_DIR in the dashboard directory: one directory per
# tree, one file per role and round, so that two reviewers recording the
# same tree never write the same file.
RECORD_DIR = "review"
# The verdicts. NITS-FIXED is a MERGE whose nits were fixed after the round:
# it is recorded on the fixed commit, and `reviewed` names the commit the
# reviewer read. FIX and BLOCK send the branch back.
VERDICTS = ("MERGE", "NITS-FIXED", "FIX", "BLOCK")
PASSING = ("MERGE", "NITS-FIXED")
NITS_FIXED = "NITS-FIXED"
MERGE = "MERGE"
TRAILER_KEY = "Reviewed-By"
TRAILER = TRAILER_KEY + ": %s (%s, %s)"
# .github/ci/commit_subjects.sh holds a Reviewed-By trailer to 72 columns.
MAX_COLUMNS = 72
# What a model may hold: no space, comma or parenthesis, which would make
# the trailer ambiguous to read back.
MODEL = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
# The reviewer roles, as .claude/agents/ names them: the correctness
# reviewer, the style reviewer every step has (STYLE_ROLE) and the fact
# checker of a document.
ROLES = ("dcfs-reviewer", "dcfs-style-reviewer", "dcfs-fact-checker")
STYLE_ROLE = "dcfs-style-reviewer"
DECIDING_ROLE = "dcfs-reviewer"
# These are the seats whose review foreman.py takes --deciding-review
# for: those of model_chain.DECIDING_ROLES that are seats here, which
# //tools/agents:review_verdict_test checks. The list is written out
# because land.py loads this module, and must not load the chain's.
DECIDING_REVIEWS = (DECIDING_ROLE, STYLE_ROLE)
# A trailer line: a key of letters, digits and `-`, then the separator
# (git-interpret-trailers(1): no whitespace before or inside the key, any
# spaces and tabs after it). A line that starts with whitespace continues
# the trailer above it.
TRAILER_LINE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9-]*[ \t]*:")
# A commit named by its id (abbreviated or full), not by a ref: a ref such
# as HEAD may have moved since the reviewer read the branch.
COMMIT_ID = re.compile(r"^[0-9a-f]{7,64}$")
OBJECT_ID = re.compile(r"^[0-9a-f]{40}([0-9a-f]{24})?$")
STEP_REVIEW = "docs/rules/process/step-review.md"
FIELDS = ("tree", "commit", "reviewed", "rebased_from", "model", "role",
          "verdict", "round", "date")
# The branch a record is judged against when none is named: land's, which
# fetches origin before it judges.
DEFAULT_MAIN = "origin/main"
BAR_RULE = "docs/rules/process/one-review-bar.md"
# The table of narrow-screen results, read from main (the commit the tip
# fast-forwards), so that a status takes effect once landed there.
SLICE_TABLE = "docs/plan/slice-screen.tsv"
# The review slices a model must hold `deciding` for, every one, to decide a
# step alone: the slice ids of the narrow screens. The step's files do not
# choose among them yet.
SLICES = ("tests", "errors", "facts", "evidence")
# russ's grants of a deciding seat to a model no screen has measured yet,
# read from main like SLICE_TABLE (F942). Each names the event that ends
# it; the one end there is, `slice-screen`, comes when SLICE_TABLE holds a
# row for the model (russ, 2026-11-14: "Carbon's exception ends when its
# screen reports").
GRANT_TABLE = "docs/plan/deciding-grants.tsv"
GRANT_ENDS = ("slice-screen",)
# A grant is russ's, quoted: its words start with his name and the day, so
# that a row added without them seats no one (F942).
GRANT_WORDS = re.compile(r"russ, [0-9]{4}-[0-9]{2}-[0-9]{2}\b")
# Opus holds the seat that no screen has measured (the rulings this bar
# replaces, F493 and F532, left Opus the deciding reviewer). The id is the
# chain entry as the records hold it: an optional route (`max-`, `agy-`,
# `api-`: the same model by another billing route), claude-opus 5 or later,
# an effort suffix at most. A longer name that merely contains "opus" is
# not Opus.
OPUS = re.compile(r"(max-|agy-|api-)?claude-opus-([5-9]|[1-9][0-9]+)(-[0-9]+)*"
                  r"(-(low|medium|high|xhigh|max))?")


class RecordError(Exception):
    """A verdict record cannot be written; the message is why."""


def record_dir(directory, tree):
    """The verdicts of `tree`, keyed like premerge.record_path."""
    return os.path.join(directory, RECORD_DIR, tree)


def entry_name(role, round_number):
    return "%s-%d.json" % (role, round_number)


def trailer(entry):
    return TRAILER % (entry["model"], entry["role"], entry["verdict"])


def git(repo, *args, stdin=None):
    """git in `repo`; (status, stdout without the trailing newline)."""
    done = subprocess.run(["git", "-C", repo, *args], input=stdin,
                          capture_output=True, text=True, check=False)
    return done.returncode, done.stdout.rstrip("\n")


def resolve(repo, rev, kind):
    """The full id of `rev`'s `kind` (commit or tree), or None."""
    status, out = git(repo, "rev-parse", "--verify", "-q",
                      "%s^{%s}" % (rev, kind))
    return out if status == 0 else None


def write_entry(directory, entry):
    """Writes `entry` whole or not at all (premerge.write_json), when
    writable_path allows it."""
    return premerge.write_json(writable_path(directory, entry), entry)


def writable_path(directory, entry):
    """Where write_entry writes `entry`. A record of the same role and round
    is replaced only when it has the same verdict: a verdict that changed is
    a new round, and a record that cannot be read is no answer (RecordError
    either way)."""
    path = os.path.join(record_dir(directory, entry["tree"]),
                        entry_name(entry["role"], entry["round"]))
    try:
        with open(path, encoding="utf-8") as f:
            old = json.load(f)
    except FileNotFoundError:
        old = None
    except (OSError, ValueError) as error:
        raise RecordError("the verdict record %s cannot be read: %s (no "
                          "answer, %s)" % (path, error, premerge.NO_ANSWER))
    if old is not None:
        verdict = old.get("verdict") if isinstance(old, dict) else None
        if verdict != entry["verdict"]:
            raise RecordError(
                "round %d of %s on tree %s is recorded as %s (%s): a round's "
                "verdict is never rewritten; record the new one as a new "
                "round (--round %d)" % (entry["round"], entry["role"],
                                        entry["tree"][:12], verdict, path,
                                        entry["round"] + 1))
    return path


def git_bytes(repo, *args, stdin=None):
    """git in `repo`; (status, stdout as bytes). `stdin` is bytes too."""
    done = subprocess.run(["git", "-C", repo, *args], input=stdin,
                          capture_output=True, check=False)
    return done.returncode, done.stdout


def patch_id(repo, main, commit):
    """`git patch-id --verbatim` of the change `commit` makes over its merge
    base with `main`; "" for an empty change, None when git fails (no
    answer).
    git-patch-id(1): `--verbatim` does "not strip any whitespace" and
    "Implies --stable and forbids --unstable" (the git 2.43 page installed
    here lacks that sentence; its synopsis lists `--stable | --unstable |
    --verbatim` as alternatives), and `--stable` is the sum that the order of
    the file diffs does not change. The ID ignores line numbers only, because
    indentation is code in Python, YAML and Makefiles."""
    status, base = git(repo, "merge-base", main, commit)
    if status != 0:
        return None
    # Bytes, not text: text mode folds CR and CRLF into a line feed and
    # refuses a diff that is not UTF-8.
    status, diff = git_bytes(repo, "diff", "--no-color", "--no-ext-diff",
                             "--no-renames", "--full-index", "--binary", base,
                             commit, "--", ".")
    if status != 0:
        return None
    if not diff:
        return ""
    status, out = git_bytes(repo, "patch-id", "--verbatim", stdin=diff)
    words = out.split()
    return words[0].decode("ascii") if status == 0 and words else None


def same_patch_problem(repo, main, old, new):
    """Why `new` is no rebase of `old` onto `main` that keeps its patch, or
    None."""
    before, after = patch_id(repo, main, old), patch_id(repo, main, new)
    if before is None or after is None:
        return ("git could not give the patch-id of %s or of %s over its "
                "merge base with %s (no answer, %s)" % (
                    old[:12], new[:12], main, premerge.NO_ANSWER))
    if before == "":
        return ("the change of %s over its merge base with %s is empty: "
                "nothing to carry" % (old[:12], main))
    if before != after:
        return ("the change of %s over its merge base with %s is not that of "
                "%s (git patch-id --verbatim: %s, %s): a rebase that changed "
                "the patch needs a review of the new tree" % (
                    new[:12], main, old[:12], after, before))
    return None


# F738 (docs/plan/notes/review-records-as-cached-actions-2026-11-07.md): a
# review is of the delta, the branch's own +/- lines, whatever base it sits
# on. delta_id names the delta; independence says whether main's change since
# the base the reviewer read cannot have changed what the reviewer judged.
HUNK_HEADER = re.compile(rb"^@@ -(\d+)(?:,(\d+))? \+\d+(?:,\d+)? @@")
# git's default context window: the lines around a change that a reader of
# the diff sees.
CONTEXT_LINES = 3
# The header lines of a file's diff that are part of its delta.
FILE_HEADERS = (b"old mode ", b"new mode ", b"new file mode ",
                b"deleted file mode ")


def delta_files(repo, base, tip):
    """{path: (its header lines, its +/- lines in order, its hunks as
    (first old line, old line count))} of `tip` over `base`; None when git
    gives no answer."""
    status, diff = git_bytes(
        repo, "-c", "core.quotePath=false", "diff", "--no-color",
        "--no-ext-diff", "--no-textconv", "--text", "--no-renames",
        "--diff-algorithm=myers", "--src-prefix=a/", "--dst-prefix=b/",
        "--unified=0", base, tip, "--", ".")
    if status != 0:
        return None
    files, current = {}, None
    for line in diff.split(b"\n")[:-1] if diff else []:
        if line.startswith(b"diff --git "):
            # A path git quotes (a tab, a newline, a quote) has no parse
            # here, and its lines would be filed under the file before it:
            # no answer.
            if not line.startswith(b"diff --git a/"):
                return None
            rest = line[len(b"diff --git a/"):]
            current = rest[:(len(rest) - len(b" b/")) // 2].decode(
                "utf-8", "replace")
            files[current] = ([], [], [])
        elif current is None:
            return None
        elif line.startswith(b"@@ "):
            found = HUNK_HEADER.match(line)
            if found is None:
                return None
            count = 1 if found.group(2) is None else int(found.group(2))
            files[current][2].append((int(found.group(1)), count))
        elif files[current][2]:
            # Inside a hunk every line is the file's: a removed line
            # `-- x` begins with `--- ` too. `\ No newline` belongs to the
            # line before it.
            if line.startswith(b"\\") and files[current][1]:
                files[current][1][-1] += b"\n" + line
            elif line.startswith((b"+", b"-")):
                files[current][1].append(line)
        elif line.startswith(FILE_HEADERS):
            files[current][0].append(line)
    return files


def delta_id(repo, main, commit):
    """(the id of the delta `commit` makes over its merge base with `main`,
    that merge base), or None when git gives no answer. The id hashes, per
    file in path order, the path, the mode lines and the +/- lines sorted:
    no line number and no context, which are the base's and not the
    branch's."""
    status, base = git(repo, "merge-base", main, commit)
    if status != 0:
        return None
    files = delta_files(repo, base, commit)
    if files is None:
        return None
    return files_hash(files), base


def files_hash(files):
    """The id of delta_files' answer."""
    digest = hashlib.sha256()
    for path in sorted(files):
        headers, changes, _ = files[path]
        for part in (path.encode("utf-8"), *headers, *sorted(changes)):
            digest.update(len(part).to_bytes(8, "big") + part)
        digest.update(b"\0")
    return digest.hexdigest()


def hunk_span(hunk):
    """The old-side lines a hunk covers as (first, last); an insertion is a
    point between two lines."""
    start, count = hunk
    return (start, start + count - 1) if count else (start + .5, start + .5)


def lines_named(hunks):
    """The old-side lines of `hunks`, as a person reads them."""
    return ", ".join(
        "%d" % h[0] if h[1] <= 1 else "%d-%d" % (h[0], h[0] + h[1] - 1)
        for h in hunks)


def independence(repo, old_base, old_tip, new_base):
    """(the row that holds, None) or (None, why not): whether main's change
    `old_base..new_base` is independent of the delta of `old_tip` over
    `old_base`, so that a review of the delta stands on `new_base`, whatever
    the path (russ, 2026-11-07: one bar for all code).
    "no shared file": main touches no file of the delta. "disjoint hunks":
    it touches a file but none of the delta's lines, nor within
    CONTEXT_LINES of them. Otherwise none: main's change is in the delta's
    lines or its context window and a person reads it against the delta."""
    delta = delta_files(repo, old_base, old_tip)
    moved = delta_files(repo, old_base, new_base)
    if delta is None or moved is None:
        return None, ("git gave no diff of the delta or of main's change "
                      "(no answer, %s)" % premerge.NO_ANSWER)
    shared = sorted(set(delta) & set(moved))
    if not shared:
        return "no shared file", None
    for path in shared:
        if delta[path][0] or moved[path][0]:
            return None, ("%s has a mode change on one side: a small delta "
                          "read of main's change is needed" % path)
        if not delta[path][2] or not moved[path][2]:
            return None, ("%s is changed by both with no line to compare: a "
                          "small delta read of main's change is needed"
                          % path)
        for mine in delta[path][2]:
            for theirs in moved[path][2]:
                a, b = hunk_span(mine), hunk_span(theirs)
                gap = max(b[0] - a[1], a[0] - b[1])
                if gap <= 0:
                    return None, ("main changes lines %s of %s, which the "
                                  "delta changes: a small delta read of "
                                  "main's change is needed" % (
                                      lines_named([theirs]), path))
                if gap <= CONTEXT_LINES:
                    return None, ("main changes lines %s of %s, in the "
                                  "context window of the delta: a small "
                                  "delta read of main's change is needed"
                                  % (lines_named([theirs]), path))
    return "disjoint hunks", None


def delta_records(directory, delta):
    """(every readable record whose `delta_id` is `delta`, the paths under
    the record directory that cannot be read as a record): an unreadable
    file, or a record of the delta that `entry_defect` refuses, may be a
    later FIX, so the caller refuses. Names without `.json` are the
    temporary files of a writer (premerge.write_json)."""
    found, unreadable = [], []
    try:
        trees = os.listdir(os.path.join(directory, RECORD_DIR))
    except OSError:
        return found, unreadable
    for tree in trees:
        try:
            names = os.listdir(record_dir(directory, tree))
        except OSError:
            unreadable.append(tree)
            continue
        for name in names:
            if not name.endswith(".json"):
                continue  # premerge.write_json's .tmp-* files
            try:
                with open(os.path.join(record_dir(directory, tree), name),
                          encoding="utf-8") as f:
                    entry = json.load(f)
            except (OSError, ValueError):
                unreadable.append(os.path.join(tree, name))
                continue
            if not isinstance(entry, dict) or (
                    entry.get("delta_id") == delta
                    and entry_defect(entry, tree, name) is not None):
                unreadable.append(os.path.join(tree, name))
            elif entry.get("delta_id") == delta:
                found.append(entry)
    return found, unreadable


def delta_sources(records):
    """The (commit, base) of `records`, one per commit, in the order of the
    commit ids: no clock orders the sources, so none picks one."""
    found = {}
    for entry in records:
        found.setdefault(entry.get("commit"), entry.get("base"))
    return sorted(found.items(), key=lambda source: str(source[0]))


def reproduces(repo, base, new_base, source, commit):
    """Whether main's change `base..new_base` merged into `source` gives
    exactly the tree of `commit` (git-merge-tree(1), `--write-tree`: exit
    status 0 for a clean merge, and the first line of stdout is the id of
    the toplevel tree): the delta_id is a multiset of lines, so two
    different edits can share one, and the carry stands only for the edit
    that was read."""
    status, out = git(repo, "merge-tree", "--write-tree", "--merge-base",
                      base, new_base, source)
    return (status == 0 and out.split("\n")[0] ==
            resolve(repo, commit, "tree"))


def carry_from(repo, directory, commit, main, seen, tables=None):
    """(row, source commit, trailers, None) when the verdicts recorded for
    the same delta on another base stand for `commit`, else (None, None, [],
    why not or None when no record names the delta)."""
    found = delta_id(repo, main, commit)
    if found is None:
        return None, None, [], None
    delta, new_base = found
    records, unreadable = delta_records(directory, delta)
    if unreadable:
        return None, None, [], ("%d file(s) under %s cannot be read as a "
                                "record (no answer, %s): %s" % (
                                    len(unreadable), RECORD_DIR,
                                    premerge.NO_ANSWER,
                                    ", ".join(sorted(unreadable)[:5])))
    # A role whose last round on a tree did not pass (rounds are ordered by
    # their number on a tree, never by a date: the dates have one-second
    # resolution and the clocks of the hosts differ) means the delta was
    # read again and found wanting: no source carries past it.
    last = {}
    for entry in records:
        key = (entry.get("tree"), entry.get("role"))
        if key not in last or entry["round"] > last[key]["round"]:
            last[key] = entry
    failed = min((entry for entry in last.values()
                  if entry.get("verdict") not in PASSING),
                 key=lambda entry: (entry["tree"], entry["role"]),
                 default=None)
    reasons = []
    for source, base in delta_sources(records):
        if source in seen or base is None or source == commit:
            continue
        label = (source or "?")[:12]
        if failed is not None:
            reasons.append("a later round of the delta was %s, after %s" %
                           (failed["verdict"], label))
            continue
        if resolve(repo, source, "commit") is None or resolve(
                repo, base, "commit") is None:
            reasons.append("%s or its base is no commit of the checkout"
                           % label)
            continue
        if not is_ancestor(repo, base, new_base) or not is_ancestor(
                repo, base, source):
            reasons.append("the base of %s is not behind this one" % label)
            continue
        files = delta_files(repo, base, source)
        if files is None or files_hash(files) != delta:
            reasons.append("%s is not the delta its record names" % label)
            continue
        row, why = independence(repo, base, source, new_base)
        if row is None:
            reasons.append("from %s: %s" % (label, why))
            continue
        if not reproduces(repo, base, new_base, source, commit):
            reasons.append("main's change merged into %s does not "
                           "reproduce this tree" % label)
            continue
        problem, trailers = judge(repo, directory, source, main,
                                  seen | {commit}, tables)
        if problem is not None:
            reasons.append("from %s: %s" % (label, problem))
            continue
        return row, source, trailers, None
    return None, None, [], "; ".join(reasons) or None


def mechanical_carry(repo, directory, commit, main, tables=None):
    """(the row, the source commit) or (None, why not)."""
    row, source, _, why = carry_from(repo, directory, commit, main,
                                     frozenset(), tables)
    return (row, source) if row is not None else (None, why)


def make_entry(repo, commit, model, role, verdict, round_number, reviewed,
               date, main=None, route=None):
    """The record of one round, checked; RecordError says what is wrong.
    With `main` it names the delta of the commit and its base (delta_id), so
    that a rebase main's change is independent of needs no record carried."""
    if not COMMIT_ID.match(commit):
        raise RecordError(
            "--commit %s: name the commit the reviewer read by its id (as "
            "the review brief has it), not by a ref, which may have moved "
            "since" % commit)
    full = resolve(repo, commit, "commit")
    if full is None:
        raise RecordError("--commit %s is no commit of %s" % (commit, repo))
    if not MODEL.match(model):
        raise RecordError("--model %r: letters, digits, `.`, `_` and `-` "
                          "only" % model)
    if route is not None and not MODEL.match(route):
        raise RecordError("--route %r: letters, digits, `.`, `_` and `-` "
                          "only" % route)
    if role not in ROLES:
        raise RecordError("--role %r: one of the reviewer roles, %s" % (
            role, ", ".join(ROLES)))
    if not round_number.isdigit() or int(round_number) < 1:
        raise RecordError("--round %r: a round is a number from 1" %
                          round_number)
    if verdict == NITS_FIXED:
        if reviewed is None:
            raise RecordError(
                "NITS-FIXED needs --reviewed, the commit the reviewer read "
                "before the nits were fixed")
        if not COMMIT_ID.match(reviewed):
            raise RecordError("--reviewed %s: name it by its id" % reviewed)
        seen = resolve(repo, reviewed, "commit")
        if seen is None:
            raise RecordError("--reviewed %s is no commit of %s" %
                              (reviewed, repo))
        status, _ = git(repo, "merge-base", "--is-ancestor", seen, full)
        if status != 0 or seen == full:
            raise RecordError(
                "--reviewed %s is not an ancestor of --commit %s: the nits "
                "are fixed after the round" % (reviewed, commit))
    elif reviewed is not None:
        raise RecordError("--reviewed is for NITS-FIXED only: a %s is of "
                          "the commit the reviewer read" % verdict)
    else:
        seen = full
    entry = {"tree": resolve(repo, full, "tree"), "commit": full,
             "reviewed": seen, "rebased_from": None, "model": model,
             "role": role, "verdict": verdict, "round": int(round_number),
             "date": date}
    if route is not None:
        entry["route"] = route
    if len(trailer(entry)) > MAX_COLUMNS:
        raise RecordError(
            "the trailer `%s` is over %d columns, which "
            ".github/ci/commit_subjects.sh refuses: name the model or the "
            "role shorter" % (trailer(entry), MAX_COLUMNS))
    if main is not None:
        found = delta_id(repo, main, full)
        if found is None:
            raise RecordError(
                "git gave no delta of %s over %s (no answer, %s): a record "
                "without one would hide a later round from the carry" % (
                    commit[:12], main, premerge.NO_ANSWER))
        entry["delta_id"], entry["base"] = found
    return entry


def rebased_entries(repo, directory, commit, old, main, date, tables=None):
    """The records of `old`'s tree carried to `commit`'s, a rebase of `old`
    onto `main` that keeps its patch, each marked `rebased_from`; RecordError
    when `old`'s tree may not merge or the patch differs. `tables` as in
    judge. A tree that stands by a mechanical carry (F738) has no record of
    its own: the records of its source are carried."""
    ids = []
    for flag, rev in (("--commit", commit), ("--rebased-from", old)):
        if not COMMIT_ID.match(rev):
            raise RecordError("%s %s: name the commit by its id" % (flag, rev))
        full = resolve(repo, rev, "commit")
        if full is None:
            raise RecordError("%s %s is no commit of %s" % (flag, rev, repo))
        ids.append(full)
    new, old = ids
    tree, old_tree = resolve(repo, new, "tree"), resolve(repo, old, "tree")
    if tree == old_tree:
        raise RecordError(
            "--rebased-from %s has the tree of --commit %s, whose records "
            "are that tree's already" % (old[:12], new[:12]))
    problem = same_patch_problem(repo, main, old, new)
    if problem is None:
        problem, _ = judge(repo, directory, old, main, tables=tables)
    if problem is not None:
        raise RecordError("--rebased-from %s: %s" % (old[:12], problem))
    moved = {}
    found = delta_id(repo, main, new)
    if found is not None:
        moved = {"delta_id": found[0], "base": found[1]}
    entries = read_entries(directory, old_tree)
    if not entries:
        _, source = mechanical_carry(repo, directory, old, main, tables)
        if source is not None:
            entries = read_entries(directory, resolve(repo, source, "tree"))
    return [dict(entry, tree=tree, commit=new, rebased_from=old, date=date,
                 **moved)
            for entry in entries]


def entry_defect(entry, tree, name):
    """Why the file `name` of tree `tree`'s verdicts is no record, or None."""
    if not isinstance(entry, dict):
        return "it is no JSON object"
    missing = [field for field in FIELDS if field not in entry]
    if missing:
        return "it has no %s" % ", ".join(missing)
    if entry["tree"] != tree:
        return "it is of tree %r, and is filed under %s" % (entry["tree"],
                                                           tree)
    for field in ("commit", "reviewed", "rebased_from"):
        value = entry[field]
        if field == "rebased_from" and value is None:
            continue
        if not isinstance(value, str) or not OBJECT_ID.match(value):
            return "its %s is no commit id" % field
    if entry["verdict"] not in VERDICTS:
        return "its verdict %r is none of %s" % (entry["verdict"],
                                                 ", ".join(VERDICTS))
    if not isinstance(entry["model"], str) or not MODEL.match(entry["model"]):
        return "its model %r cannot be a trailer's" % (entry["model"],)
    if entry["role"] not in ROLES:
        return "its role %r is none of %s" % (entry["role"], ", ".join(ROLES))
    route = entry.get("route")
    if route is not None and (not isinstance(route, str)
                              or not MODEL.match(route)):
        return "its route %r cannot be a name" % (route,)
    number = entry["round"]
    if type(number) is not int or number < 1:
        return "its round %r is no round" % (number,)
    if name != entry_name(entry["role"], number):
        return "its role and round are not its name's"
    if not isinstance(entry["date"], str):
        return "its date %r is no date" % (entry["date"],)
    if entry["rebased_from"] == entry["commit"]:
        return "it is rebased from its own commit"
    # A rebased record keeps the reviewed commit of the record it carries.
    if entry["rebased_from"] is None:
        if entry["verdict"] == NITS_FIXED and (
                entry["reviewed"] == entry["commit"]):
            return "it is a NITS-FIXED of the commit the reviewer read"
        if entry["verdict"] != NITS_FIXED and (
                entry["reviewed"] != entry["commit"]):
            return "it is a %s of a commit the reviewer did not read" % (
                entry["verdict"],)
    if len(trailer(entry)) > MAX_COLUMNS:
        return "its trailer is over %d columns" % MAX_COLUMNS
    return None


def read_entries(directory, tree):
    """The verdicts recorded for `tree`; RecordError names a file that is no
    record, which is no answer, never a verdict
    (docs/rules/process/fail-no-answer.md)."""
    where = record_dir(directory, tree)
    try:
        names = sorted(n for n in os.listdir(where) if n.endswith(".json"))
    except FileNotFoundError:
        return []
    except OSError as error:
        raise RecordError("%s cannot be read: %s" % (where, error))
    entries = []
    for name in names:
        path = os.path.join(where, name)
        try:
            with open(path, encoding="utf-8") as f:
                entry = json.load(f)
        except (OSError, ValueError) as error:
            raise RecordError("the verdict record %s cannot be read: %s (no "
                              "answer, %s)" % (path, error,
                                               premerge.NO_ANSWER))
        defect = entry_defect(entry, tree, name)
        if defect is not None:
            raise RecordError("the verdict record %s cannot be read: %s (no "
                              "answer, %s)" % (path, defect,
                                               premerge.NO_ANSWER))
        entries.append(entry)
    return entries


def rounds_by_role(entries):
    """{role: its entries by round}."""
    roles = {}
    for entry in entries:
        roles.setdefault(entry["role"], []).append(entry)
    for rounds in roles.values():
        rounds.sort(key=lambda entry: entry["round"])
    return roles


def is_ancestor(repo, ancestor, commit):
    """git-merge-base(1), --is-ancestor: exit status 0 is yes, 1 no, any
    other an error, which is no answer (None)."""
    status, _ = git(repo, "merge-base", "--is-ancestor", ancestor, commit)
    return {0: True, 1: False}.get(status)


def nits_fixed_problem(repo, directory, entry, commit, main):
    """Why the NITS-FIXED `entry` does not pass for `commit`, or None: the
    commit the reviewer read is in `commit` and not on `main`, and its tree
    has a deciding MERGE of the same role, which is what NITS-FIXED stands
    for (a FIX of it is no MERGE whose nits were fixed)."""
    reviewed, role = entry["reviewed"], entry["role"]
    on_main = is_ancestor(repo, reviewed, main)
    contained = is_ancestor(repo, reviewed, commit)
    if on_main is None or contained is None:
        return ("the NITS-FIXED of %s names %s, whose place in the history "
                "of %s and %s git cannot tell, which is no answer (%s)" % (
                    role, reviewed[:12], commit[:12], main,
                    premerge.NO_ANSWER))
    if on_main:
        return ("the NITS-FIXED of %s names %s, which is on main: it is no "
                "review of the step" % (role, reviewed[:12]))
    if not contained or reviewed == commit:
        return ("the NITS-FIXED of %s names %s, which is not an ancestor of "
                "%s" % (role, reviewed[:12], commit[:12]))
    rounds = rounds_by_role(read_entries(
        directory, resolve(repo, reviewed, "tree"))).get(role)
    if not rounds or rounds[-1]["verdict"] != MERGE:
        return ("the NITS-FIXED of %s names %s, whose tree has no MERGE of "
                "%s as its deciding verdict: a FIX is fixed by a new round "
                "on the new tree" % (role, reviewed[:12], role))
    return None


def judge(repo, directory, commit, main, seen=frozenset(), tables=None):
    """(why `commit` may not merge onto `main`, or None; the trailers land
    writes). `repo` holds both and every commit a record names.

    The verdicts are those of `commit`'s tree. Each role's last round
    decides for it. The tree merges when every role's deciding verdict
    passes (PASSING), the style reviewer's among them (step-review.md: every
    step's diff is reviewed by dcfs-style-reviewer), a dcfs-reviewer round
    stands on the one review bar (bar_problem: Opus, or a model with
    status deciding for every slice; one-review-bar.md), every deciding
    NITS-FIXED stands (nits_fixed_problem) and every record carried by a
    rebase still has the patch of a commit whose tree merges. Its trailers
    are each role's first round and its deciding one, by round and then
    role. `seen`: the commits judged already, for the rebases. `tables`: the
    commit whose review-bar tables apply (main's, for a batch member whose
    `main` is an unlanded preceding member); default `main`.
    """
    tree = resolve(repo, commit, "tree")
    if tree is None:
        return "%s is no commit of %s" % (commit, repo), []
    try:
        entries = read_entries(directory, tree)
        problem = verdicts_problem(repo, directory, commit, main, tree,
                                   entries, seen | {commit}, tables)
    except RecordError as error:
        return str(error), []
    if problem is not None and not entries:
        # No verdict of this tree: the verdicts of the same delta on another
        # base stand when main's change is independent of it (F738).
        _, _, trailers, why = carry_from(repo, directory, commit, main,
                                         seen | {commit}, tables)
        if trailers:
            return None, trailers
        if why:
            problem += "; no mechanical carry: " + why
    if problem is not None:
        return problem, []
    roles = rounds_by_role(entries)
    chosen = []
    for rounds in roles.values():
        chosen.append(rounds[0])
        if len(rounds) > 1:
            chosen.append(rounds[-1])
    chosen.sort(key=lambda entry: (entry["round"], entry["role"]))
    return None, [trailer(entry) for entry in chosen]


def is_opus(model):
    return OPUS.fullmatch(model) is not None


def table_no_answer(path, main):
    """The RecordError for `path` on `main`, given why it is no answer."""
    def no_answer(why):
        return RecordError("%s of %s %s, which is no answer (%s)" % (
            path, main, why, premerge.NO_ANSWER))

    return no_answer


def main_rows(repo, main, path):
    """The rows of the table at `path` on `main`, split on tabs, its header
    first; None when main has no such file. RecordError when git cannot
    read it or it is not UTF-8: no answer, never a pass."""
    no_answer = table_no_answer(path, main)
    status, listing = git(repo, "ls-tree", main, "--", path)
    if status != 0:
        raise no_answer("cannot be read by git")
    if not listing.strip():
        return None
    try:
        status, text = git(repo, "show", "%s:%s" % (main, path))
    except UnicodeDecodeError:
        raise no_answer("is not UTF-8") from None
    if status != 0:
        raise no_answer("cannot be shown by git")
    return [line.split("\t") for line in text.splitlines()]


def granted_models(repo, main):
    """The models GRANT_TABLE on `main` seats, a grant that has ended left
    out: one whose model SLICE_TABLE on `main` holds a row for. Empty when
    main has no grants table. RecordError when either table cannot be read,
    the grants table has other columns than model, granted, words and
    ends, names a model twice, an end not in GRANT_ENDS or words GRANT_WORDS
    does not match: no answer, never a pass. The granted column is for the
    reader; the gate does not read it."""
    no_answer = table_no_answer(GRANT_TABLE, main)
    rows = main_rows(repo, main, GRANT_TABLE)
    if rows is None:
        return set()
    if not rows or rows[0] != ["model", "granted", "words", "ends"]:
        raise no_answer("has not the columns model, granted, words and ends")
    granted = set()
    for row in rows[1:]:
        if len(row) != 4:
            raise no_answer("has a row of %d columns" % len(row))
        if row[3] not in GRANT_ENDS:
            raise no_answer("names the end %r, not one of %s" % (
                row[3], ", ".join(GRANT_ENDS)))
        if not GRANT_WORDS.match(row[2]):
            raise no_answer("grants %s in words that do not start "
                            "`russ, YYYY-MM-DD`" % row[0])
        if row[0] in granted:
            raise no_answer("names %s twice" % row[0])
        granted.add(row[0])
    screened = main_rows(repo, main, SLICE_TABLE) or []
    return granted - {row[0] for row in screened[1:]}


def deciding_slices(repo, main):
    """{model: slices it holds `deciding` for} in SLICE_TABLE on `main`;
    empty when main has no table. RecordError when git or the table cannot
    be read, or names a model and slice twice: no answer, never a pass; and
    when a table with rows is stale (stale_check), for every model, one
    that holds no row in it included."""
    no_answer = table_no_answer(SLICE_TABLE, main)
    rows = main_rows(repo, main, SLICE_TABLE)
    if rows is None:
        return {}
    if not rows or rows[0][:2] != ["model", "slice"] \
            or "status" not in rows[0]:
        raise no_answer("has no model, slice and status columns")
    column = rows[0].index("status")
    held, seen = {}, set()
    for row in rows[1:]:
        if len(row) <= column:
            raise no_answer("has a row with no status")
        if tuple(row[:2]) in seen:
            raise no_answer("names %s on %s twice" % (row[0], row[1]))
        seen.add(tuple(row[:2]))
        if row[column] == "deciding":
            held.setdefault(row[0], set()).add(row[1])

    if len(rows) > 1:
        stale_check(repo, main, rows, no_answer)
    return held


def stale_check(repo, main, rows, no_answer):
    """Raises RecordError unless every row names as its scorer the
    slice_score.scorer_digest of `main`: a table outlives no rule change
    (F872). The scorer files are read from `main` through git, so the check
    needs nothing outside the repository."""
    stale = "slice-screen.tsv is stale: rerun slice_score --write"
    if "scorer" not in rows[0]:
        raise RecordError("%s (it has no scorer column)" % stale)

    def read(path):
        status, data = git_bytes(repo, "show", "%s:%s" % (main, path))
        if status != 0:
            raise no_answer("has no %s on %s to check it by" % (path, main))
        return data

    digest = slice_score.scorer_digest(read)
    column = rows[0].index("scorer")
    if any(len(row) <= column or row[column] != digest for row in rows[1:]):
        raise RecordError("%s (its rows must name the scorer %s of %s on %s)"
                          % (stale, digest, ", ".join(
                              slice_score.SCORER_FILES), main))


def standing_merges(repo, directory, main, role, rounds, commit=None,
                    trees=frozenset()):
    """The passing entries that stand for the tree of `rounds`, each the
    MERGE that decides: the rounds after the last FIX or BLOCK (a later
    verdict of the same reviewer outvotes an earlier one), with each
    NITS-FIXED replaced by the standing merges of the tree it reviewed
    (fixing the nits of a review is not a review). A NITS-FIXED that is not
    a rebase carry (no `rebased_from`) passes nits_fixed_problem, at every
    level: against `commit`, the judged tip, when it is given (the first
    level), and against the entry's own commit otherwise (the levels
    below, whose entries were recorded against another commit than the
    tip). A carried NITS-FIXED is not checked (F821). RecordError when a
    check fails, or a NITS-FIXED names no commit of the checkout."""
    after = []
    for entry in rounds:
        after = [] if entry["verdict"] not in PASSING else after + [entry]
    merges = []
    for entry in after:
        if entry["verdict"] != NITS_FIXED:
            merges.append(entry)
            continue
        tree = (resolve(repo, entry["reviewed"], "tree")
                if entry["reviewed"] is not None else None)
        if tree is None:
            raise RecordError("the NITS-FIXED of %s names %s, which is no "
                              "commit of the checkout: no answer (%s)" % (
                                  role, (entry["reviewed"] or "nothing")[:12],
                                  premerge.NO_ANSWER))
        if entry.get("rebased_from") is None:
            problem = nits_fixed_problem(
                repo, directory, entry, commit or entry["commit"], main)
            if problem is not None:
                raise RecordError(problem)
        if tree not in trees:
            reviewed = rounds_by_role(read_entries(directory, tree)).get(
                role, [])
            merges += standing_merges(repo, directory, main, role, reviewed,
                                      None, trees | {tree})
    return merges


def may_decide(model, held, granted):
    """Returns whether a MERGE of `model` meets BAR_RULE alone.

    It does for Opus, for a model GRANT_TABLE seats (`granted`,
    granted_models), and for one that holds `deciding` for every one of
    SLICES (`held`, deciding_slices).
    """
    if is_opus(model) or model in granted:
        return True
    return bool(SLICES) and all(name in held.get(model, ())
                                for name in SLICES)


def bar_problem(repo, directory, main, role, rounds, commit=None,
                tables=None):
    """Why the deciding verdict of `role` (its `rounds`, passing) may not
    stand under BAR_RULE, or None: one bar on every path. The deciding
    reviewer stands for a tree only when Opus, or a model that holds
    `deciding` for every one of SLICES, has a MERGE that stands for it
    (standing_merges), or a model GRANT_TABLE seats (granted_models)."""
    if role != DECIDING_ROLE:
        return None
    merges = standing_merges(repo, directory, main, role, rounds, commit)
    if any(is_opus(entry["model"]) for entry in merges):
        return None
    tables = main if tables is None else tables
    held = deciding_slices(repo, tables) if merges else {}
    granted = granted_models(repo, tables) if merges else set()
    if any(may_decide(entry["model"], held, granted) for entry in merges):
        return None
    last = rounds[-1]
    lacking = list(SLICES)
    for entry in merges:
        if entry["model"] == last["model"]:
            lacking = [name for name in SLICES
                       if name not in held.get(entry["model"], ())] or lacking
    return ("the deciding verdict of %s (round %d) stands on the MERGE of "
            "%s, which may not decide a step alone: it holds no deciding "
            "status in %s for %s (one bar for every path, %s); review the "
            "tree with Opus or a model that does" % (
                role, last["round"],
                ", ".join(sorted({e["model"] for e in merges}) or
                          [last["model"]]),
                SLICE_TABLE, ", ".join(lacking), BAR_RULE))


def verdicts_problem(repo, directory, commit, main, tree, entries, seen,
                     tables=None):
    """judge's refusals, in order; None when `entries` let `commit` merge."""
    if not entries:
        return ("no review verdict is recorded for tree %s: a step merges "
                "after its review (%s); record the deciding round with "
                "`review_verdict.py record` (tools/agents/README.md, "
                "\"review_verdict\")" % (tree, STEP_REVIEW))
    roles = rounds_by_role(entries)
    for role, rounds in sorted(roles.items()):
        last = rounds[-1]
        if last["verdict"] not in PASSING:
            return ("the deciding verdict of %s (round %d, %s) on tree %s is "
                    "%s: fix the findings, then review the new tree" % (
                        role, last["round"], last["model"], tree,
                        last["verdict"]))
    if STYLE_ROLE not in roles:
        return ("no %s verdict is recorded for tree %s: every step's diff is "
                "reviewed by %s before it merges (%s)" % (
                    STYLE_ROLE, tree, STYLE_ROLE, STEP_REVIEW))
    if DECIDING_ROLE not in roles:
        return ("no %s verdict is recorded for tree %s: every step needs a "
                "deciding review that meets the bar (%s)" % (
                    DECIDING_ROLE, tree, BAR_RULE))
    for role, rounds in sorted(roles.items()):
        last = rounds[-1]
        if last["verdict"] == NITS_FIXED and last["rebased_from"] is None:
            problem = nits_fixed_problem(repo, directory, last, commit, main)
            if problem is not None:
                return problem
    for role, rounds in sorted(roles.items()):
        problem = bar_problem(repo, directory, main, role, rounds, commit,
                              tables)
        if problem is not None:
            return problem
    for old in sorted({entry["rebased_from"] for entry in entries
                       if entry["rebased_from"] is not None}):
        problem = (("the verdicts rebased from %s come back to it" %
                    old[:12]) if old in seen else
                   same_patch_problem(repo, main, old, commit))
        if problem is None:
            problem, _ = judge(repo, directory, old, main, seen, tables)
        if problem is not None:
            return ("the verdicts of tree %s rebased from %s do not stand: "
                    "%s" % (tree, old[:12], problem))
    return None


def backed_trailers(directory, tree):
    """Every trailer a record of `tree` gives, whatever its verdict: what a
    Reviewed-By of an earlier commit of a branch may say. RecordError when
    a record of it cannot be read (read_entries), which is no answer."""
    return {trailer(entry) for entry in read_entries(directory, tree)}


def is_reviewed_by(line):
    # git-interpret-trailers(1): a trailer's key is matched without regard
    # to case, and a line that starts with whitespace continues the trailer
    # above it, so it is part of that value and starts no trailer.
    if line[:1].isspace():
        return False
    key, colon, _ = line.partition(":")
    return bool(colon) and key.strip().lower() == TRAILER_KEY.lower()


def split_trailer_block(message):
    """(the lines of `message` before its trailer block, the block's lines).

    The block is the last paragraph when every line of it is a trailer or
    continues one (git-interpret-trailers(1): a group that "is all
    trailers", preceded by an empty line), and the paragraph is not the
    subject. Its other rule, a group of at least 25% trailers with one
    Git-generated, is not taken: land's tips end with trailers only."""
    lines = message.rstrip("\n").split("\n")
    start = len(lines)
    while start > 0 and lines[start - 1].strip():
        start -= 1
    block = lines[start:]
    if start == 0 or not block or not TRAILER_LINE.match(block[0]) or any(
            not TRAILER_LINE.match(line) and not line[:1].isspace()
            for line in block):
        return lines, []
    return lines[:start], block


def reviewed_by(message):
    """The Reviewed-By trailers of `message`'s trailer block, with the key
    spelled as land writes it."""
    return [TRAILER_KEY + ":" + line.partition(":")[2]
            for line in split_trailer_block(message)[1]
            if is_reviewed_by(line)]


def with_trailers(repo, message, trailers):
    """`message` without the Reviewed-By trailers of its trailer block
    (split_trailer_block; the subject and the body are text, whatever they
    say) and with `trailers`, in order, at the start of the block, ahead of
    the Co-Authored-By and any Claude-Session: line the block ends with
    (docs/rules/style/commit-body.md puts the Co-Authored-By in that block). By
    git-interpret-trailers(1): `--where start` puts a trailer at the start
    of the block and `--where after` just after the last one of its key,
    `--if-exists add` keeps two rounds whose trailers read the same,
    `--no-divider` reads the whole message (a `---` line in it is text).
    A failure of git raises subprocess.CalledProcessError: no input is
    known to make it fail. RecordError when git placed them elsewhere than
    the block split_trailer_block reads, so land never writes trailers it
    would not read back."""
    head, block = split_trailer_block(message)
    kept_block, dropping = [], False
    for line in block:
        if line[:1].isspace():
            # A continuation goes with the trailer it continues.
            if not dropping:
                kept_block.append(line)
            continue
        dropping = is_reviewed_by(line)
        if not dropping:
            kept_block.append(line)
    kept = "\n".join(head + kept_block).rstrip("\n") + "\n"
    command = ["git", "-C", repo, "interpret-trailers", "--no-divider",
               "--if-exists", "add"]
    for index, line in enumerate(trailers):
        command += ["--where", "after" if index else "start",
                    "--trailer", line]
    out = subprocess.run(command, input=kept, capture_output=True, text=True,
                         check=True).stdout.rstrip("\n") + "\n"
    if reviewed_by(out) != list(trailers):
        raise RecordError(
            "git interpret-trailers did not put the Reviewed-By trailers in "
            "the message's last paragraph of trailers; end the message with "
            "a paragraph of trailers alone, its Co-Authored-By among them "
            "(docs/rules/style/commit-body.md)")
    return out


def repo_of(path):
    status, out = git(path or ".", "rev-parse", "--show-toplevel")
    return out if status == 0 else None


# The options of a round's record, which a rebased record takes from the
# records it carries.
ROUND_OPTIONS = ("model", "role", "verdict", "round", "reviewed", "route")


def entries_to_record(repo, args, directory, now):
    """The records `record` writes; RecordError says why there are none."""
    given = ["--" + name for name in ROUND_OPTIONS
             if getattr(args, name) is not None]
    if args.rebased_from is not None:
        if given:
            raise RecordError(
                "--rebased-from carries the recorded rounds of the commit "
                "it names; give none of %s with it" % ", ".join(given))
        return rebased_entries(repo, directory, args.commit,
                               args.rebased_from, args.main, now())
    missing = ["--" + name for name in ROUND_OPTIONS[:4]
               if getattr(args, name) is None]
    if missing:
        raise RecordError("a round's record needs %s" % ", ".join(missing))
    return [make_entry(repo, args.commit, args.model, args.role,
                       args.verdict, args.round, args.reviewed, now(),
                       args.main, args.route)]


def checkout_of(path, stderr):
    """The checkout of `path` (default: the current directory); None, after
    saying so on `stderr`, when it is in none."""
    repo = repo_of(path)
    if repo is None:
        stderr.write("review_verdict: %s is no git checkout\n" %
                     (path or os.getcwd()))
    return repo


def cmd_record(args, environ, stdout, stderr, now):
    repo = checkout_of(args.repo, stderr)
    if repo is None:
        return 1
    directory = premerge.dashboard_dir(environ)
    try:
        entries = entries_to_record(repo, args, directory, now)
        # A carry (--rebased-from) has several records: each is checked
        # before any is written, so that a refusal writes none of them.
        for entry in entries:
            writable_path(directory, entry)
        for entry in entries:
            path = write_entry(directory, entry)
            stdout.write("recorded %s: round %d of tree %s, commit %s%s\n" % (
                path, entry["round"], entry["tree"][:12],
                entry["commit"][:12],
                "" if entry["rebased_from"] is None else
                ", rebased from %s" % entry["rebased_from"][:12]))
    except RecordError as error:
        stderr.write("review_verdict: %s\n" % error)
        return 1
    return 0


def cmd_show(args, environ, stdout, stderr):
    repo = repo_of(args.repo)
    commit = resolve(repo, args.commit, "commit") if repo else None
    if commit is None:
        stderr.write("review_verdict: %s is no commit of %s\n" %
                     (args.commit, repo or args.repo or os.getcwd()))
        return 1
    problem, trailers = judge(repo, premerge.dashboard_dir(environ), commit,
                              args.main)
    if problem is not None:
        stderr.write("review_verdict: %s\n" % problem)
        return 1
    tree = resolve(repo, commit, "tree")
    try:
        own = read_entries(premerge.dashboard_dir(environ), tree)
    except RecordError:
        own = []
    if not own:
        row, source, _, _ = carry_from(
            repo, premerge.dashboard_dir(environ), commit, args.main,
            frozenset())
        stdout.write("carried mechanically (%s) from %s\n" % (
            row, (source or "")[:12]))
    stdout.write("tree %s may merge; land writes:\n%s\n" % (
        tree, "\n".join(trailers)))
    return 0


SEND = "SEND"
HOLD = "HOLD"
DONE = "DONE"
FIX = "FIX"
MAY_MERGE = "MAY MERGE"
NO_MERGE = "NO MERGE: "


def seat_verdicts(repo, directory, tip, main):
    """Maps each role to its latest verdict over main..tip.

    The value is (a commit, the entry): the latest verdict is the highest
    round on the latest commit whose tree has one for the role.
    """
    status, out = git(repo, "rev-list", "--topo-order", "%s..%s" % (
        main, tip))
    if status != 0:
        raise RecordError("%s..%s is no range of %s" % (main, tip, repo))
    if not out.split():
        raise RecordError("%s..%s holds no commits to review (no answer, %s)"
                          % (main, tip, premerge.NO_ANSWER))
    latest = {}
    for commit in out.split():
        entries = read_entries(directory, resolve(repo, commit, "tree"))
        for role, rounds in rounds_by_role(entries).items():
            latest.setdefault(role, (commit, rounds[-1]))
    return latest


def seat_states(repo, directory, tip, main):
    """Returns the state of each review seat for `tip`.

    The result is ([(role, state, the commit its latest verdict is on, or
    None)] for each seat in ROLES order, the roles awaiting a first look or
    a fix). The states: DONE (a passing verdict on the tip's tree, or
    carried to it), FIX (a failing one on it), SEND (none, or a failing one
    on an older tree), HOLD (a passing one on an older tree, sent again
    only when no other seat awaits a first look or a fix).
    """
    latest = seat_verdicts(repo, directory, tip, main)
    tree = resolve(repo, tip, "tree")
    carried = False
    if not read_entries(directory, tree):
        # A tip with no record of its own is current for every seat when a
        # mechanical carry stands for it (review-seat-scheduling.md); a carry
        # that cannot be read is no answer, not a seat to send.
        row, why = mechanical_carry(repo, directory, tip, main)
        if row is None and why and premerge.NO_ANSWER in why:
            raise RecordError(why)
        carried = row is not None
    seats = [role for role in ROLES
             if role in latest or role in (DECIDING_ROLE, STYLE_ROLE)]
    states = []
    for role in seats:
        found = latest.get(role)
        if carried:
            states.append((role, DONE, None))
        elif found is None:
            states.append((role, SEND, None))
        else:
            commit, entry = found
            current = resolve(repo, commit, "tree") == tree
            if entry["verdict"] in PASSING:
                states.append((role, DONE if current else HOLD, commit))
            else:
                states.append((role, FIX if current else SEND, commit))

    # A seat on an older MERGE waits while another seat has yet to look at
    # anything or the author has yet to fix; once none does, each gets its
    # one round on the tip.
    waiting = [role for role, state, _ in states
               if state in (SEND, FIX)]
    return [(role, SEND if state == HOLD and not waiting else state, commit)
            for role, state, commit in states], waiting


def seat_lines(states, waiting):
    """Returns what `next` prints of each seat, as {role: its line}.

    The order is that of `states` (seat_states).
    """
    lines = {}
    for role, state, commit in states:
        if state == HOLD:
            lines[role] = "HOLD %s: MERGE on %s, waits for %s" % (
                role, commit[:12], ", ".join(waiting))
        elif state == FIX:
            lines[role] = "FIX %s: author fixes or answers first" % role
        else:
            lines[role] = "%s %s" % (state, role)
    return lines


def merge_line(repo, directory, tip, main, states):
    """Returns the last line of `next` when every seat is DONE, else None.

    DONE is the seat's, not land's: the bar of the deciding round and a
    NITS-FIXED stand only when judge passes them."""
    if not all(state == DONE for _, state, _ in states):
        return None
    why, _ = judge(repo, directory, tip, main)
    return MAY_MERGE if why is None else NO_MERGE + why


def cmd_next(args, environ, stdout, stderr):
    repo = repo_of(args.repo)
    tip = resolve(repo, args.commit, "commit") if repo else None
    if tip is None:
        stderr.write("review_verdict: %s is no commit of %s\n" %
                     (args.commit, repo or args.repo or os.getcwd()))
        return 1
    directory = premerge.dashboard_dir(environ)
    try:
        states, waiting = seat_states(repo, directory, tip, args.main)
    except RecordError as error:
        stderr.write("review_verdict: %s\n" % error)
        return 1
    lines = list(seat_lines(states, waiting).values())
    last = merge_line(repo, directory, tip, args.main, states)
    stdout.write("\n".join(lines + ([last] if last else [])) + "\n")
    return 0


# A review run writes its own record (Main, 2026-11-11, F877: the
# hand-typed MERGE of 2026-11-08): `note-run` writes RUN_NOTE before the
# review, `record-run` reads the verdict from the report after it, never
# from a person or a model that copies it. How the launcher runs them is
# in tools/agents/README.md, under `record-run`; the note is made with
# `--commit HEAD`, which the tree check of cmd_record_run reads.
RUN_NOTE = "review-run.json"
# The verdicts a run records: those of a round, not the NITS-FIXED of a fix.
RUN_VERDICTS = tuple(v for v in VERDICTS if v != NITS_FIXED)
VERDICT_LINE = re.compile(r"VERDICT: (%s)" % "|".join(RUN_VERDICTS))


def run_model(entry):
    """The chain entry as the records and the slice table name it: every run
    of characters outside `[A-Za-z0-9._-]` is one `-`."""
    return re.sub(r"[^A-Za-z0-9._-]+", "-", entry).strip("-")


def write_run_note(directory, repo, commit, role, model):
    """Writes the note of a review run on `commit` (the role is one of
    ROLES: the parser of `note-run` sees to it); RecordError when it names
    no commit or a model that no record can hold."""
    full, tree = resolve(repo, commit, "commit"), resolve(repo, commit, "tree")
    if full is None:
        raise RecordError("%s is no commit of %s" % (commit, repo))
    if MODEL.match(run_model(model)) is None:
        raise RecordError("--model %r names no model the records can "
                          "hold: fails now, not after the review" % model)
    return premerge.write_json(
        os.path.join(directory, RUN_NOTE),
        {"commit": full, "tree": tree, "role": role,
         "model": run_model(model)})


def report_verdict(text):
    """The verdict of a reviewer's report, from its last line alone: that
    line is `VERDICT: ` and MERGE, FIX or BLOCK, and no other line counts
    (Main, 2026-11-13, F877). RecordError otherwise: a report without it
    has no verdict (docs/rules/process/fail-no-answer.md)."""
    lines = [line.rstrip() for line in text.splitlines() if line.strip()]
    last = lines[-1] if lines else ""
    found = VERDICT_LINE.fullmatch(last)
    if found is None:
        raise RecordError("the report's last line %r is no `VERDICT: ` and "
                          "%s" % (last, ", ".join(RUN_VERDICTS)))
    return found.group(1)


def held_problem(repo, directory, commit, role, main):
    """Why a run of `role` on `commit` must not start, or None: the seat
    said MERGE and is held while another seat awaits a first look or a fix
    (review-seat-scheduling.md). Only that case refuses: any other state,
    and a range `next` cannot read, leaves note-run as it was, since a
    run may read a commit that is on main or on no branch."""
    full = resolve(repo, commit, "commit")
    if full is None:
        return None
    try:
        states, waiting = seat_states(repo, directory, full, main)
    except RecordError:
        return None
    for seat, state, found in states:
        if seat == role and state == HOLD:
            return ("%s said MERGE on %s and is held until %s say MERGE: "
                    "send it nothing (%s)" % (
                        role, found[:12], ", ".join(waiting),
                        "docs/rules/process/review-seat-scheduling.md"))
    return None


def cmd_note_run(args, environ, stderr):
    repo = checkout_of(args.repo, stderr)
    if repo is None:
        return 1
    held = held_problem(repo, premerge.dashboard_dir(environ), args.commit,
                        args.role, args.main)
    if held is not None:
        stderr.write("review_verdict: %s\n" % held)
        return 1
    try:
        write_run_note(args.run, repo, args.commit, args.role, args.model)
    except (RecordError, OSError) as error:
        stderr.write("review_verdict: %s\n" % error)
        return 1
    return 0


def read_run(run, repo):
    """The note of the run in `run` and the verdict of its report, as
    (commit, tree, role, model, verdict); RecordError when either cannot be
    read, a field of the note is no string, or the lane's tree is no longer
    the one the note names."""
    try:
        with open(os.path.join(run, RUN_NOTE), encoding="utf-8") as f:
            note = json.load(f)
        commit, tree = note["commit"], note["tree"]
        role, model = note["role"], note["model"]
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise RecordError("the run's %s cannot be read: %s" % (
            RUN_NOTE, error))
    if not all(isinstance(field, str) for field in (commit, tree, role,
                                                    model)):
        raise RecordError("the run's %s has a field that is no string" %
                          RUN_NOTE)

    try:
        with open(os.path.join(run, "report.md"), encoding="utf-8") as f:
            verdict = report_verdict(f.read())
    except (OSError, ValueError) as error:
        raise RecordError("the run's report.md cannot be read: %s" % error)

    if resolve(repo, "HEAD", "tree") != tree:
        raise RecordError(
            "the tree moved while the run read it (it read %s): no "
            "verdict is recorded for a tree no reviewer read" % tree[:12])
    return commit, tree, role, model, verdict


def cmd_record_run(args, environ, stdout, stderr, now):
    repo = checkout_of(args.repo, stderr)
    if repo is None:
        return 1
    directory = premerge.dashboard_dir(environ)
    try:
        commit, tree, role, model, verdict = read_run(args.run, repo)
        taken = [entry["round"] for entry in read_entries(directory, tree)
                 if entry["role"] == role]
    except RecordError as error:
        stderr.write("review_verdict: %s\n" % error)
        return 1

    code = main(["record", "--repo", repo, "--commit", commit,
                 "--model", model, "--role", role, "--verdict", verdict,
                 "--round", str(max(taken, default=0) + 1),
                 "--main", args.main],
                environ, stdout, stderr, now)
    if code != 0:
        return code

    # The record that completes what the tree needs is the event that
    # starts its land (Main, 2026-11-11, F877): the launcher runs
    # record-run after foreman.py returns, and its output is this line.
    problem, _ = judge(repo, directory, commit, args.main)
    if problem is None:
        # A detached HEAD has no branch name: land HEAD.
        _, branch = git(repo, "branch", "--show-current")
        stdout.write("tree %s may merge: land %s\n" % (
            tree[:12], branch or "HEAD"))
    return 0


# What follows sends a round with no coordinator's session between a
# branch and its seats (F1373; on 2026-12-04 the review coordinator's
# turns were refused for a day while admission admitted the reviewers'
# models). `send` starts a `seat` for each seat `next` lists as SEND; a
# seat is the three steps of "A run records its own verdict"
# (tools/agents/README.md).
BRIEF_FILE = "brief.md"
EXPORT_DIR = ".review"
SEAT_LOG = "seat.log"
# Each seat reads this index of main's rules first.
SEAT_RULES = {
    DECIDING_ROLE: "docs/rules/reviewer-correctness.md",
    STYLE_ROLE: "docs/rules/reviewer-style-review.md",
    "dcfs-fact-checker": "docs/rules/reviewer-fact-check.md",
}
# A seat is given these paths of main as the rules in force.
RULE_PATHS = ("AGENTS.md", "docs/rules")
DELTA = "delta-%s.diff"

BRIEF = """\
You are the {role} seat of a review round: {kind}, read-only.
You have no shell and no git. Run nothing, and say in your report that
you ran nothing.

Read first {rules}
and the rule files it lists. The rules in force are main's, under
{folder}/rules; the branch's own copies of them do not count.

The change is branch {branch} at {tip},
on the base {base}
(its merge base with {main}). Its commit messages say what it is for.

What to read, all under {folder}:
- tip/: every file of the tip, as committed.
- branch.diff: the whole change against the base.
- commits.diff: each commit's own patch, oldest first, for the checks of
  one commit (a tests-only commit before its fix, what a message claims).
- log: the commit messages.
- files: the changed paths. tree: every path of the tip.
- rules/: main's AGENTS.md and docs/rules.
{delta}
Read the whole of branch.diff in every round, never a sample of it. A
later round's difference file only says which lines are new.

Search with Glob and Grep rooted at {folder}/tip
or {folder}/rules, never at the lane or at
{folder} itself: a root that wide times out. A finding
that a path does not exist cites the file tree.

{answers}Report each finding as `file:line | what is wrong | the fix`. Every
finding blocks. A remark that blocks nothing is labelled a remark and
names no broken rule (docs/rules/process/every-finding-blocks.md).

docs/rules/process/reviewed-slices.md 3a says when the wording of a
commit message that an earlier round of this review already read
stands: "A style-only fault in the message of a reviewed commit, one no
history check refuses, that states nothing false and that no tool would
act wrongly on (row F1294), stands". Commits no round has read yet
follow the rules as written, and a message that states something false
is a finding in any commit.

Before the verdict, write a section headed Access: for each export and
each changed file and rule file, `read all of X: yes` or the lines you
did not read; every check you could not do or finish, and why; every
tool call that was refused, with its text. Write `none` only after going
through your checks one by one.

End the report with the verdict on a line of its own: `VERDICT: MERGE`
or `VERDICT: FIX`. No other line of the report is read for it. Then print
the launcher's completion line, JOB-COMPLETE, as its own instruction
asks: it comes after the verdict and is no part of the report, and a run
that ends without it is recorded as failed.
"""


def beside(script):
    """Returns the command that runs `script` of this file's directory."""
    return "%s -I %s" % (shlex.quote(sys.executable), shlex.quote(
        os.path.join(os.path.dirname(os.path.abspath(__file__)), script)))


def run_tool(command, args, environ):
    """Runs `command`, a command line, with `args` added.

    Returns the finished process, with its output as text.
    """
    return subprocess.run(shlex.split(command) + list(args), env=environ,
                          capture_output=True, text=True, check=False)


def deciders_wanted(repo, directory, tip, main, states):
    """Returns the seats only a model that may decide alone moves on.

    They are given as two sets of the seats of `states` (seat_states of
    `tip`): those seats, and those among them that are DONE.

    The deciding seat is one when its latest verdict passes and the bar
    refuses what stands for that verdict's tree (bar_refuses), a
    NITS-FIXED counting as the MERGE it reviewed: as SEND, since a second
    round of a model that may not decide alone would end where its first
    did, and as DONE once every seat is DONE (a seat that said MERGE is
    sent nothing before, review-seat-scheduling.md).
    """
    found = seat_verdicts(repo, directory, tip, main).get(DECIDING_ROLE)
    state = {role: state for role, state, _ in states}.get(DECIDING_ROLE)
    if found is None or state not in (SEND, DONE):
        return set(), set()
    if found[1]["verdict"] not in PASSING:
        return set(), set()
    if state == DONE and any(other != DONE for _, other, _ in states):
        return set(), set()
    judged = tip if state == DONE else found[0]
    rounds = rounds_by_role(read_entries(
        directory, resolve(repo, judged, "tree"))).get(DECIDING_ROLE)
    if not rounds or not bar_refuses(repo, directory, main, rounds, judged):
        return set(), set()
    return {DECIDING_ROLE}, {DECIDING_ROLE} if state == DONE else set()


def bar_refuses(repo, directory, main, rounds, commit):
    """Returns whether the bar refuses what stands for `commit`.

    What stands is read from the deciding seat's `rounds` (bar_problem). A
    NITS-FIXED among them that does not stand (standing_merges) is no
    MERGE the bar refuses, so it returns False; when git could not tell,
    which is no answer, it raises RecordError. A table the bar cannot be
    read from (stale_check) is no answer either.
    """
    try:
        standing_merges(repo, directory, main, DECIDING_ROLE, rounds, commit)
    except RecordError as error:
        if premerge.NO_ANSWER in str(error):
            raise
        return False
    return bar_problem(repo, directory, main, DECIDING_ROLE, rounds,
                       commit) is not None


# This matches a line of `model_chain.py show` for an entry of a role's
# chain, as model_chain.cmd_show writes it.
SHOWN_ENTRY = re.compile(r"  \d+\. (non-deciding )?(\S+) \[")


def deciding_entries(command, role, repo, main, environ):
    """Returns the entries of the chain of `role` whose model may decide alone.

    may_decide says which of them may decide alone. They are in the
    chain's order, the ones it lists as non-deciding left out, and are
    read from `model_chain.py show` (`command` runs model_chain.py).
    Raises RecordError when show fails or the chain has none.
    """
    done = run_tool(command, ["show"], environ)
    if done.returncode != 0:
        raise RecordError("no model: " + (
            " ".join(done.stderr.split())
            or "model_chain.py show exited %d" % done.returncode))
    held, granted = deciding_slices(repo, main), granted_models(repo, main)
    entries, mine = [], False
    for line in done.stdout.splitlines():
        if not line.startswith(" "):
            mine = line == role + ":"
            continue
        shown = SHOWN_ENTRY.match(line)
        if mine and shown and not shown.group(1) and may_decide(
                run_model(shown.group(2)), held, granted):
            entries.append(shown.group(2))
    if not entries:
        raise RecordError(
            "no entry of the chain of %s is of a model that may decide "
            "alone (%s)" % (role, BAR_RULE))
    return entries


def seat_entry(args, environ, repo, role, deciders):
    """Returns the chain entry the seat of `role` runs on now.

    It is the chain's pick, among its entries that may decide alone
    (deciding_entries) for a seat of `deciders`. Raises RecordError when
    there is none.
    """
    among = ()
    if role in deciders:
        among = deciding_entries(args.model_chain_cmd, role, repo,
                                 args.main, environ)
    return picked_entry(args.model_chain_cmd, role, environ, among)


def picked_entry(command, role, environ, among=()):
    """Returns the chain entry `role` should run now.

    It is the first line of `model_chain.py pick ROLE` (`command` runs
    model_chain.py), the pick being among the entries `among` when it
    names any. Raises RecordError, with what pick said, when it names none.
    """
    only = [word for entry in among for word in ("--only", entry)]
    done = run_tool(command, ["pick", role, *only], environ)
    lines = done.stdout.splitlines()
    if done.returncode != 0 or not lines:
        raise RecordError("no model: " + (
            " ".join(done.stderr.split())
            or "model_chain.py pick exited %d" % done.returncode))
    return lines[0]


def export_tree(repo, rev, paths, folder):
    """Writes the files of `rev` under `folder`, which it makes.

    It writes all of them, or those under `paths`. Raises RecordError when
    git cannot give them all, or when one cannot be written under `folder`
    (tarfile's data filter: a link that leaves it).
    """
    os.makedirs(folder)
    try:
        archive = subprocess.Popen(
            ["git", "-C", repo, "archive", "--format=tar", rev, "--", *paths],
            stdout=subprocess.PIPE)
        refused = None
        with archive:
            try:
                with tarfile.open(fileobj=archive.stdout, mode="r|") as files:
                    files.extractall(folder, filter="data")
            except tarfile.TarError as error:
                # This is an archive git did not write (it then exits
                # with its own status), or a member the data filter
                # refuses, such as a link that leaves the folder.
                refused = error
        # A git that fails after whole members leaves a stream tarfile reads
        # to its end: only the status says that files are missing.
        if refused is not None or archive.returncode != 0:
            raise RecordError(
                "%s cannot be exported from %s: %s (git archive exited %d)" % (
                    rev, repo, refused or "the archive is not whole",
                    archive.returncode))
    except BaseException:
        shutil.rmtree(folder, ignore_errors=True)
        raise


def export_text(repo, path, *args):
    """Writes what `git ARGS` prints in `repo` to `path`.

    Raises RecordError when git fails.
    """
    status, out = git_bytes(repo, *args)
    if status != 0:
        raise RecordError("git %s exited %d in %s" % (
            " ".join(args), status, repo))
    with open(path, "wb") as f:
        f.write(out)


def export_round(repo, folder, tip, base, main, seats):
    """Writes into `folder` what the seats of a round read, having no shell.

    They are the tip's tree; main's rules (RULE_PATHS, those main has); the
    branch's diff against `base`, each commit's patch, the log, the changed
    paths and every path of the tip; and for each of `seats`, (role, the
    commit its latest verdict is on, or None when it has no verdict or its
    latest is on the tip), the diff since that commit (DELTA)."""
    export_tree(repo, tip, (), os.path.join(folder, "tip"))
    status, rules = git(repo, "ls-tree", "--name-only", main, "--",
                        *RULE_PATHS)
    if status != 0:
        raise RecordError("git ls-tree %s exited %d in %s" % (
            main, status, repo))
    # git archive fails on a path the commit lacks, and with no path it
    # gives the whole tree.
    if rules.split():
        export_tree(repo, main, rules.split(), os.path.join(folder, "rules"))
    else:
        os.makedirs(os.path.join(folder, "rules"))

    for name, args in (
            ("branch.diff", ("diff", base, tip)),
            ("commits.diff", ("log", "--reverse", "-p",
                              "%s..%s" % (base, tip))),
            ("log", ("log", "%s..%s" % (base, tip))),
            ("files", ("diff", "--name-only", base, tip)),
            ("tree", ("ls-tree", "-r", "--name-only", tip))):
        export_text(repo, os.path.join(folder, name), *args)
    for role, previous in seats:
        if previous is not None:
            export_text(repo, os.path.join(folder, DELTA % role),
                        "diff", previous, tip)


ANSWERS = """\
The author's answers to earlier findings follow, between the two rules.
They are the author's claims, for you to check like any other: a finding
the author declines stands or falls by your reading of its reason.
----
{text}
----

"""


def seat_brief(role, folder, branch, tip, base, main, previous, answers):
    """Returns the brief of `role`'s review of `tip`.

    The round's exports are in `folder`. `previous` is the commit the
    seat's latest verdict is on, or None when it has no verdict or its
    latest is on the tip; `answers` is what the author says of earlier
    findings, or None.
    """
    delta = ""
    if previous is not None:
        delta = ("- %s: the change since %s, the commit this seat's last\n"
                 "  verdict is on.\n" % (DELTA % role, previous))
    kind = "a review that does not decide"
    if role in DECIDING_REVIEWS:
        kind = "a deciding review"
    return BRIEF.format(
        role=role, kind=kind, folder=folder, branch=branch or "(detached)",
        tip=tip, base=base, main=main, delta=delta,
        answers=("" if answers is None
                 else ANSWERS.format(text=answers.strip())),
        rules=os.path.join(folder, "rules", SEAT_RULES[role]))


def read_answers(path):
    """Returns the text of the author's answers in the file `path`.

    Returns None when no file is named. Raises OSError when it cannot be
    opened, RecordError when it is not UTF-8 text.
    """
    if path is None:
        return None
    with open(path, encoding="utf-8") as f:
        try:
            return f.read()
        except UnicodeDecodeError as error:
            raise RecordError("%s is not UTF-8 text: %s" % (path, error))


def committed_tip(repo):
    """Returns the HEAD of `repo`.

    Raises RecordError for a checkout with uncommitted changes to tracked
    files.
    """
    status, changes = git(repo, "status", "--porcelain",
                          "--untracked-files=no")
    if status != 0:
        raise RecordError("git status exited %d in %s" % (status, repo))
    if changes:
        raise RecordError(
            "%s has changes that are not committed: a seat reads the "
            "commit, and its verdict is recorded for the lane's tree" % repo)
    return resolve(repo, "HEAD", "commit")


class Round(NamedTuple):
    """The round `send` sends (planned_round).

    Attributes:
      tip: The commit the round reviews, the lane's HEAD.
      lines: What `next` prints, as {role: line}.
      last: The last line `next` prints, or None.
      seats: The seats to send, each as (role, the commit its latest
        verdict is on and the tip is not, or None).
      runs: Each seat's run folder, as {role: path}.
      deciders: The seats to send to a model that may decide alone
        (deciders_wanted).
    """

    tip: str
    lines: dict[str, str]
    last: Optional[str]
    seats: list[tuple[str, Optional[str]]]
    runs: dict[str, str]
    deciders: set[str]


def planned_round(repo, directory, folder, args, answered):
    """Returns the Round `send` sends for the HEAD of `repo`.

    The seats are those `next` lists as SEND, when the author has
    `answered`, those it lists as FIX, a round that reads the answers on
    the same tree (review-seat-scheduling.md), and a DONE one that
    deciders_wanted names. Raises RecordError for a checkout
    with uncommitted changes to tracked files, and, when there is a seat
    to send, for a label whose folders are there already."""
    tip = committed_tip(repo)
    states, waiting = seat_states(repo, directory, tip, args.main)
    sent = (SEND, FIX) if answered else (SEND,)
    deciders, done = deciders_wanted(repo, directory, tip, args.main, states)
    # A seat whose latest verdict is on the tip itself has no difference
    # to read.
    seats = [(role, commit if commit != tip else None)
             for role, state, commit in states
             if state in sent or role in done]
    # Absolute: a seat runs in the lane, where a relative folder of the
    # sender's would be another one.
    runs = {role: os.path.join(os.path.abspath(args.out),
                               "%s-%s" % (args.label, role))
            for role, _ in seats}
    used = [path for path in [folder, *runs.values()]
            if os.path.exists(path)]
    if seats and used:
        raise RecordError(
            "label %s was used (%s is there): a round is sent once, so "
            "name a new label to send another" % (args.label, used[0]))
    last = None
    if not done:
        # NO MERGE is not the last word of a round that sends the seat the
        # bar waits for.
        last = merge_line(repo, directory, tip, args.main, states)
    return Round(tip, seat_lines(states, waiting), last, seats, runs,
                 deciders)


def exported_base(repo, folder, tip, main, seats):
    """Exports the round of `seats` into `folder` (export_round).

    Returns the merge base it is read against. Raises RecordError or
    OSError when it cannot, and then removes the folder, as it does on an
    interrupt, so that the label of a round that was never sent stays free.
    """
    status, base = git(repo, "merge-base", main, tip)
    if status != 0:
        raise RecordError("%s and %s have no merge base in %s" % (
            main, tip, repo))
    try:
        export_round(repo, folder, tip, base, main, seats)
    except BaseException:
        shutil.rmtree(folder, ignore_errors=True)
        raise
    return base


def start_seat(args, environ, spawn, repo, tip, role, entry, run, brief):
    """Starts the seat of `role` on `entry` in a session of its own.

    The session outlives this command. `run` is made, with `brief` and the
    seat's log in it, and removed when the seat does not start.
    """
    passed_on = ["--model-chain-cmd", args.model_chain_cmd,
                 "--foreman-cmd", args.foreman_cmd]
    if args.wake_cmd:
        passed_on += ["--wake-cmd", args.wake_cmd]
    os.makedirs(run)
    try:
        with open(os.path.join(run, BRIEF_FILE), "w",
                  encoding="utf-8") as f:
            f.write(brief)
        with open(os.path.join(run, SEAT_LOG), "wb") as log:
            spawn([sys.executable, "-I", os.path.abspath(__file__), "seat",
                   "--repo", repo, "--main", args.main, "--run", run,
                   "--commit", tip, "--role", role, "--entry", entry,
                   "--step", "%s-%s" % (args.label, role), *passed_on],
                  stdin=subprocess.DEVNULL, stdout=log,
                  stderr=subprocess.STDOUT, start_new_session=True,
                  env=environ, cwd=repo)
    except BaseException:
        shutil.rmtree(run, ignore_errors=True)
        raise


# A round's label is one file name, which is a folder of EXPORT_DIR and
# the start of each run folder's name.
LABEL = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*")


def round_folder(repo, label):
    """Returns the folder of `repo` the round `label` is exported into.

    Raises RecordError for a label that is no file name: ".." would name
    the checkout itself.
    """
    if LABEL.fullmatch(label) is None:
        raise RecordError(
            "--label %r is no name of a round: a letter or a digit, then "
            "letters, digits, dots, underscores and hyphens" % label)
    return os.path.join(repo, EXPORT_DIR, label)


def start_seats(args, environ, spawn, repo, folder, plan, base, answers,
                stderr):
    """Starts each seat of the Round `plan`; returns how many did not.

    `base` is the merge base its exports are read against and `answers`
    what the author says of earlier findings, or None. Where each seat
    went is said in the plan's lines, and each that did not start on
    `stderr`. When none started, `folder` is removed, on an interrupt
    too, so that the label of a round that was never sent stays free.
    """
    started = 0
    try:
        _, branch = git(repo, "branch", "--show-current")
        for role, previous in plan.seats:
            try:
                entry = seat_entry(args, environ, repo, role, plan.deciders)
                start_seat(args, environ, spawn, repo, plan.tip, role, entry,
                           plan.runs[role],
                           seat_brief(role, folder, branch, plan.tip, base,
                                      args.main, previous, answers))
            except (RecordError, OSError) as error:
                plan.lines.pop(role)
                stderr.write("SEND %s: not sent: %s\n" % (role, error))
                continue
            started += 1
            said = "SEND %s: sent" % role
            if plan.lines[role].startswith(FIX):
                said = "FIX %s: answers sent" % role
            plan.lines[role] = "%s to %s, run %s" % (said, entry,
                                                     plan.runs[role])
    finally:
        if plan.seats and not started:
            shutil.rmtree(folder, ignore_errors=True)
    return len(plan.seats) - started


def callers_path(environ, path):
    """Returns `path` as the caller of the tool meant it.

    `bazel run` starts a tool in its runfiles and names the caller's
    directory in BUILD_WORKING_DIRECTORY (bazel.build/docs/user-manual,
    "run"), which a relative path, or none, is then relative to.
    """
    where = environ.get("BUILD_WORKING_DIRECTORY")
    if where is None:
        return path
    return os.path.join(where, path or os.curdir)


def cmd_send(args, environ, stdout, stderr, spawn):
    """Sends the round `next` lists for the lane's HEAD.

    Writes the round's exports under `.review/LABEL` in the lane and a
    brief in each seat's run folder, then starts each seat with `spawn`
    (subprocess.Popen's signature) in a session of its own, and prints
    where each went and the states of the others. Returns 1 when the round
    cannot be planned or exported, said on `stderr`, or when a seat did
    not start; else 0.
    """
    args.repo = callers_path(environ, args.repo)
    args.out = callers_path(environ, args.out)
    if args.answers is not None:
        args.answers = callers_path(environ, args.answers)
    repo = checkout_of(args.repo, stderr)
    if repo is None:
        return 1
    base = None
    try:
        folder = round_folder(repo, args.label)
        answers = read_answers(args.answers)
        plan = planned_round(repo, premerge.dashboard_dir(environ), folder,
                             args, answers is not None)
        if plan.seats:
            base = exported_base(repo, folder, plan.tip, args.main,
                                 plan.seats)
    except (RecordError, OSError) as error:
        stderr.write("review_verdict: %s\n" % error)
        return 1

    failed = start_seats(args, environ, spawn, repo, folder, plan, base,
                         answers, stderr)
    said = list(plan.lines.values()) + ([plan.last] if plan.last else [])
    if said:
        stdout.write("\n".join(said) + "\n")
    return 1 if failed else 0


def cmd_seat(args, environ, stdout, stderr, now):
    """Runs one seat of a round: note-run, the review, then record-run.

    Each step runs only if the one before exited 0, and the status of the
    first that did not is returned; 0 when the verdict is recorded. A lane
    that is no longer at `--commit` starts no review and returns 1.
    """
    repo = checkout_of(args.repo, stderr)
    if repo is None:
        return 1
    # The seat reads the exports of --commit. A lane that has left it would
    # end with a record refused (read_run), after a review nobody can use.
    if resolve(repo, "HEAD", "commit") != args.commit:
        stderr.write("review_verdict: %s is no longer at %s, the commit "
                     "this round was sent for: no review starts\n" % (
                         repo, args.commit))
        return 1
    code = main(["note-run", "--repo", repo, "--main", args.main,
                 "--run", args.run, "--commit", args.commit,
                 "--role", args.role, "--model", args.entry],
                environ, stdout, stderr, now)
    if code != 0:
        return code
    stdout.flush()
    stderr.flush()
    code = seat_review(args, environ, repo, stderr)
    if code != 0:
        return code
    return main(["record-run", "--repo", repo, "--main", args.main,
                 "--run", args.run], environ, stdout, stderr, now)


def seat_command(args, environ, repo, stderr):
    """Returns foreman.py's command for the review of the seat `args` names.

    Returns None, and says why on `stderr`, when model_chain.py gives no
    flags for its entry.
    """
    # A deciding review names its own entry: foreman.py refuses --role
    # beside --deciding-review, and refuses --deciding-review for a model
    # of no reviewer chain, which the fact checker's may be.
    kind_flags, role_flags = [], ["--role", args.role]
    if args.role in DECIDING_REVIEWS:
        kind_flags, role_flags = ["--deciding-review"], []
    flags = run_tool(args.model_chain_cmd,
                     ["foreman-args", args.entry, *role_flags], environ)
    if flags.returncode != 0:
        stderr.write("review_verdict: model_chain.py foreman-args exited "
                     "%d: %s\n" % (flags.returncode,
                                   " ".join(flags.stderr.split())))
        return None
    # --no-defer: a deferred launch would be run again by a sweep, with
    # nobody left to record its verdict. A refusal is this seat's end, and
    # a later `send` under a new label sends the seat again.
    # --detached-run: the seat is in a session of its own (start_seat),
    # and without the flag foreman.py refuses a run whose environment
    # names a foreman session, as the turn that ran `send` does.
    command = shlex.split(args.foreman_cmd) + [
        "--single", "--read-only", "--no-defer", "--detached-run",
        *kind_flags, *flags.stdout.split(), "--out", args.run]
    if args.wake_cmd:
        command += ["--wake-cmd", args.wake_cmd]
    return command + [args.step, repo, os.path.join(args.run, BRIEF_FILE)]


def seat_review(args, environ, repo, stderr):
    """Runs the review of the seat `args` names, by foreman.py in `repo`.

    foreman.py leaves report.md in the run's folder. Returns the status to
    end the seat with: 0 for a review that finished, else what failed is
    said on `stderr`.
    """
    command = seat_command(args, environ, repo, stderr)
    if command is None:
        return 1
    try:
        status = subprocess.run(command, env=environ, cwd=repo,
                                check=False).returncode
    except OSError as error:
        stderr.write("review_verdict: foreman.py did not start: %s\n" %
                     error)
        return 1
    if status != 0:
        stderr.write("review_verdict: foreman.py exited %d: no verdict is "
                     "recorded\n" % status)
    return status


def main(argv, environ=None, stdout=sys.stdout, stderr=sys.stderr,
         now=premerge.utc_now, spawn=subprocess.Popen):
    environ = os.environ if environ is None else environ
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    record = commands.add_parser("record", help="record one round's verdict")
    record.add_argument("--commit", required=True,
                        help="the id of the commit the round decided on")
    record.add_argument("--model",
                        help="the reviewer's model, e.g. claude-opus-5-5")
    record.add_argument("--role", help="the reviewer's role: one of " +
                        ", ".join(ROLES))
    record.add_argument("--route", default=None,
                        help="how the model was reached, e.g. max, api, "
                        "agy: the record names it, the trailer does not")
    record.add_argument("--verdict", choices=VERDICTS)
    record.add_argument("--round", help="the review round, from 1")
    record.add_argument("--reviewed", default=None,
                        help="NITS-FIXED only: the id of the commit the "
                        "reviewer read")
    record.add_argument("--rebased-from", default=None,
                        help="instead of a round: the id of the commit "
                        "--commit rebases, keeping its patch, whose "
                        "records are carried")
    run = commands.add_parser(
        "record-run", help="record the verdict a review run's report ends "
        "with, for the commit its note names")
    run.add_argument("--run", required=True,
                     help="the run's directory: its %s and report.md" %
                     RUN_NOTE)
    note = commands.add_parser(
        "note-run", help="at a review run's launch: note the commit and "
        "tree it reads, its role and model, in the run's directory")
    note.add_argument("--run", required=True, help="the run's directory")
    note.add_argument("--commit", required=True, help="a commit or ref")
    note.add_argument("--role", required=True, choices=ROLES)
    note.add_argument("--model", required=True,
                      help="the chain entry the run uses")
    show = commands.add_parser("show", help="what land makes of a commit")
    show.add_argument("--commit", required=True, help="a commit or ref")
    next_seats = commands.add_parser(
        "next", help="which review seats to send a tip to, and which to hold")
    next_seats.add_argument("--commit", required=True,
                            help="the tip: a commit or ref")
    send = commands.add_parser(
        "send", help="start the review round `next` lists for the "
        "checkout's HEAD: one seat per seat listed as SEND, a FIX seat "
        "with --answers, and, once every seat is DONE, a DONE deciding "
        "seat the bar refuses")
    send.add_argument("--label", required=True,
                      help="the round's name, used once: its exports go "
                      "to %s/LABEL of the checkout and each seat's run to "
                      "LABEL-ROLE under --out" % EXPORT_DIR)
    send.add_argument("--out", default=os.path.join(
        environ.get("HOME") or os.path.expanduser("~"), ".cache", "dcfs",
        "foreman-runs"), help="where the runs' folders go (default: "
        "~/.cache/dcfs/foreman-runs)")
    send.add_argument("--answers", default=None, metavar="FILE",
                      help="what the author says of earlier findings (one "
                      "it declines and why, an answer to a question): its "
                      "text goes into every seat's brief")
    seat = commands.add_parser(
        "seat", help="one seat of a round, as `send` starts it: note-run, "
        "the review by foreman.py, record-run")
    seat.add_argument("--run", required=True,
                      help="the run's folder, which holds its %s" %
                      BRIEF_FILE)
    seat.add_argument("--commit", required=True,
                      help="the id of the commit whose exports the seat "
                      "reads, which the checkout must still be at")
    seat.add_argument("--role", required=True, choices=ROLES)
    seat.add_argument("--entry", required=True,
                      help="the chain entry that reviews")
    seat.add_argument("--step", required=True,
                      help="the step name foreman.py is given")
    for command in (send, seat):
        command.add_argument("--model-chain-cmd",
                             default=beside("model_chain.py"),
                             help="the command that runs model_chain.py "
                             "(default: the one beside this file)")
        command.add_argument("--foreman-cmd", default=beside("foreman.py"),
                             help="the command that runs foreman.py "
                             "(default: the one beside this file)")
        command.add_argument("--wake-cmd", default=None,
                             help="passed to foreman.py as its --wake-cmd, "
                             "which it runs at the review's end (default: "
                             "foreman.py's own)")
    every = (record, run, note, show, next_seats, send, seat)
    for command in every:
        command.add_argument("--repo", default=None,
                             help="the checkout (default: the current one)")
    for command in every:
        command.add_argument("--main", default=DEFAULT_MAIN,
                             help="the branch the step merges into "
                             "(default: %s)" % DEFAULT_MAIN)
    args = parser.parse_args(argv)
    if args.command == "send":
        return cmd_send(args, environ, stdout, stderr, spawn)
    if args.command == "seat":
        return cmd_seat(args, environ, stdout, stderr, now)
    if args.command == "record":
        return cmd_record(args, environ, stdout, stderr, now)
    if args.command == "next":
        return cmd_next(args, environ, stdout, stderr)
    if args.command == "note-run":
        return cmd_note_run(args, environ, stderr)
    if args.command == "record-run":
        return cmd_record_run(args, environ, stdout, stderr, now)
    return cmd_show(args, environ, stdout, stderr)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
