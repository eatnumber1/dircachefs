#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The review verdicts of a tree (tools/agents/README.md, "review_verdict").

    python3 -I tools/agents/review_verdict.py record --commit ID \\
        --model MODEL --role ROLE --verdict MERGE --round N [--reviewed ID]
    python3 -I tools/agents/review_verdict.py show --commit REV

A step merges after its review (docs/rules/process/step-review.md). A
foreman records each review round's verdict here, by the git tree of the
commit the round decided on, beside the pre-merge record of that tree
(premerge.record_path); land refuses a branch whose final tree has none that
passes (judge) and writes the Reviewed-By trailers of the records, never of
text a foreman types, on the branch's tip (with_trailers). A later commit
changes the tree, so it voids the verdict as it voids the pre-merge record.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premerge  # noqa: E402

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
TRAILER_KEY = "Reviewed-By"
TRAILER = TRAILER_KEY + ": %s (%s, %s)"
# .github/ci/commit_subjects.sh holds a body line that is no Co-Authored-By
# trailer to 72 columns, a Reviewed-By trailer too.
MAX_COLUMNS = 72
# What a trailer's parts may hold: no space, comma or parenthesis, which
# would make the trailer ambiguous to read back.
MODEL = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
ROLE = re.compile(r"^[a-z0-9][a-z0-9-]*$")
# A commit named by its id (abbreviated or full), not by a ref: a ref such
# as HEAD may have moved since the reviewer read the branch.
COMMIT_ID = re.compile(r"^[0-9a-f]{7,64}$")
OBJECT_ID = re.compile(r"^[0-9a-f]{40}([0-9a-f]{24})?$")
STEP_REVIEW = "docs/rules/process/step-review.md"
FIELDS = ("tree", "commit", "reviewed", "model", "role", "verdict", "round",
          "date")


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
    """Writes `entry` whole or not at all (a temporary file in the same
    directory, flushed, renamed over the old one, as premerge.write_record
    does); a second record of the same role and round replaces the first."""
    path = os.path.join(record_dir(directory, entry["tree"]),
                        entry_name(entry["role"], entry["round"]))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(dir=os.path.dirname(path),
                                             prefix=".tmp-")
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as f:
            json.dump(entry, f, indent=2, sort_keys=True)
            f.write("\n")
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporary, path)
    except BaseException:
        if os.path.exists(temporary):
            os.unlink(temporary)
        raise
    return path


def make_entry(repo, commit, model, role, verdict, round_number, reviewed,
               date):
    """The record of one round, checked; RecordError says what is wrong."""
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
    if not ROLE.match(role):
        raise RecordError("--role %r: lower-case letters, digits and `-` "
                          "only, e.g. dcfs-reviewer" % role)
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
             "reviewed": seen, "model": model, "role": role,
             "verdict": verdict, "round": int(round_number), "date": date}
    if len(trailer(entry)) > MAX_COLUMNS:
        raise RecordError(
            "the trailer `%s` is over %d columns, which "
            ".github/ci/commit_subjects.sh refuses: name the model or the "
            "role shorter" % (trailer(entry), MAX_COLUMNS))
    return entry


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
    for field in ("commit", "reviewed"):
        if not isinstance(entry[field], str) or not OBJECT_ID.match(
                entry[field]):
            return "its %s is no commit id" % field
    if entry["verdict"] not in VERDICTS:
        return "its verdict %r is none of %s" % (entry["verdict"],
                                                 ", ".join(VERDICTS))
    for field, pattern in (("model", MODEL), ("role", ROLE)):
        if not isinstance(entry[field], str) or not pattern.match(
                entry[field]):
            return "its %s %r cannot be a trailer's" % (field, entry[field])
    number = entry["round"]
    if type(number) is not int or number < 1:
        return "its round %r is no round" % (number,)
    if name != entry_name(entry["role"], number):
        return "its role and round are not its name's"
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


def judge(directory, tree):
    """(why `tree` may not merge, or None; the trailers land writes).

    Each role's last round decides for it. The tree merges when at least one
    role recorded a verdict and every role's deciding verdict passes
    (PASSING); its trailers are each role's first round and its deciding
    one, by round and then role.
    """
    try:
        entries = read_entries(directory, tree)
    except RecordError as error:
        return str(error), []
    if not entries:
        return ("no review verdict is recorded for tree %s: a step merges "
                "after its review (%s); record the deciding round with "
                "`review_verdict.py record` (tools/agents/README.md, "
                "\"review_verdict\")" % (tree, STEP_REVIEW)), []
    roles = rounds_by_role(entries)
    for role, rounds in sorted(roles.items()):
        last = rounds[-1]
        if last["verdict"] not in PASSING:
            return ("the deciding verdict of %s (round %d, %s) on tree %s is "
                    "%s: fix the findings, then review the new tree" % (
                        role, last["round"], last["model"], tree,
                        last["verdict"])), []
    chosen = []
    for rounds in roles.values():
        chosen.append(rounds[0])
        if len(rounds) > 1:
            chosen.append(rounds[-1])
    chosen.sort(key=lambda entry: (entry["round"], entry["role"]))
    return None, [trailer(entry) for entry in chosen]


def backed_trailers(directory, tree):
    """Every trailer a record of `tree` gives, whatever its verdict: what a
    Reviewed-By of an earlier commit of a branch may say. A tree whose
    records cannot be read backs none."""
    try:
        return {trailer(entry) for entry in read_entries(directory, tree)}
    except RecordError:
        return set()


def is_reviewed_by(line):
    # git-interpret-trailers(1): a trailer's key is matched without regard
    # to case.
    key, colon, _ = line.partition(":")
    return bool(colon) and key.strip().lower() == TRAILER_KEY.lower()


def reviewed_by(message):
    """The Reviewed-By lines of `message`, with the key spelled as land
    writes it."""
    return [TRAILER_KEY + ":" + line.partition(":")[2]
            for line in message.splitlines() if is_reviewed_by(line)]


def with_trailers(repo, message, trailers):
    """`message` without its Reviewed-By lines and with `trailers` added to
    its trailer block, by git-interpret-trailers(1): `--if-exists add`
    keeps two rounds whose trailers read the same, `--no-divider` reads the
    whole message (a `---` line in it is text)."""
    kept = "\n".join(line for line in message.rstrip("\n").split("\n")
                     if not is_reviewed_by(line)).rstrip("\n") + "\n"
    args = ["interpret-trailers", "--no-divider", "--where", "end",
            "--if-exists", "add"]
    for line in trailers:
        args += ["--trailer", line]
    status, out = git(repo, *args, stdin=kept)
    if status != 0:
        raise RecordError("git interpret-trailers failed (status %d)" %
                          status)
    return out + "\n"


def repo_of(path):
    status, out = git(path or ".", "rev-parse", "--show-toplevel")
    return out if status == 0 else None


def cmd_record(args, environ, stdout, stderr, now):
    repo = repo_of(args.repo)
    if repo is None:
        stderr.write("review_verdict: %s is no git checkout\n" %
                     (args.repo or os.getcwd()))
        return 1
    try:
        entry = make_entry(repo, args.commit, args.model, args.role,
                           args.verdict, args.round, args.reviewed, now())
    except RecordError as error:
        stderr.write("review_verdict: %s\n" % error)
        return 1
    path = write_entry(premerge.dashboard_dir(environ), entry)
    stdout.write("recorded %s: round %d of tree %s, commit %s\n" % (
        path, entry["round"], entry["tree"][:12], entry["commit"][:12]))
    return 0


def cmd_show(args, environ, stdout, stderr):
    repo = repo_of(args.repo)
    tree = resolve(repo, args.commit, "tree") if repo else None
    if tree is None:
        stderr.write("review_verdict: %s is no commit of %s\n" %
                     (args.commit, repo or args.repo or os.getcwd()))
        return 1
    problem, trailers = judge(premerge.dashboard_dir(environ), tree)
    if problem is not None:
        stderr.write("review_verdict: %s\n" % problem)
        return 1
    stdout.write("tree %s may merge; land writes:\n%s\n" % (
        tree, "\n".join(trailers)))
    return 0


def main(argv, environ=None, stdout=sys.stdout, stderr=sys.stderr,
         now=premerge.utc_now):
    environ = os.environ if environ is None else environ
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    record = commands.add_parser("record", help="record one round's verdict")
    record.add_argument("--commit", required=True,
                        help="the id of the commit the round decided on")
    record.add_argument("--model", required=True,
                        help="the reviewer's model, e.g. claude-opus-5-5")
    record.add_argument("--role", required=True,
                        help="the reviewer's role, e.g. dcfs-reviewer")
    record.add_argument("--verdict", required=True, choices=VERDICTS)
    record.add_argument("--round", required=True,
                        help="the review round, from 1")
    record.add_argument("--reviewed", default=None,
                        help="NITS-FIXED only: the id of the commit the "
                        "reviewer read")
    record.add_argument("--repo", default=None,
                        help="the checkout (default: the current one)")
    show = commands.add_parser("show", help="what land makes of a commit")
    show.add_argument("--commit", required=True, help="a commit or ref")
    show.add_argument("--repo", default=None,
                      help="the checkout (default: the current one)")
    args = parser.parse_args(argv)
    if args.command == "record":
        return cmd_record(args, environ, stdout, stderr, now)
    return cmd_show(args, environ, stdout, stderr)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
