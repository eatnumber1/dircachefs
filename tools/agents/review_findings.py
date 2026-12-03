# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Review findings ledger and analysis tool.

Maintains docs/plan/review-findings/, one file per review (F854), and
provides summary statistics on code review findings across review sessions
and models, and lists the findings that could become mechanical checks.
`add` writes in the checkout it runs in (a lane, committed on the step's
branch) and refuses the main checkout, which no tool writes into; the
reading commands default to main.

A review is the file docs/plan/review-findings/STEP/ROLE-ROUND.tsv, its
findings one row each in the eleven columns of TSV_HEADER, no header line:
the step is the directory, the role the first part of the reviewer
(`dcfs-reviewer` of `dcfs-reviewer/opus/high`) and the round
the number. A review is written once, by `add`, as a new file that no other
branch writes, so two branches never conflict on the ledger (the F854 row of
docs/plan/followups has the words). `migrate` splits the single
docs/plan/review-findings.tsv this replaces.
"""

import argparse
import collections
import enum
import os
import re
import subprocess
import sys

# A finding is recorded as blocker and a remark as remark (F903); should
# and nit are grades of rows recorded before F875; add refuses them.
ALLOWED_SEVERITIES = {"blocker", "remark", "none"}
OLD_GRADES = {"should", "nit"}

ALLOWED_CATEGORIES = {
    "correctness",
    "test-gap",
    "model-gap",
    "dead-code",
    "comment-accuracy",
    "contract-claim",
    "status-handling",
    "naming",
    "test-shape",
    "commit-hygiene",
    "docs",
    "style-other",
}

ALLOWED_MECHANIZABLE = {"checked", "could", "no"}

TSV_HEADER = (
    "date\tstep\tround\treviewer\tseverity\tcategory\t"
    "rule\tfile\tsummary\tmechanizable\toutcome\n"
)


def find_main_repo(environ=None):
  """Finds the main repository checkout matching dashboard_lanes.py."""
  if environ is None:
    environ = os.environ
  home = environ.get("HOME", "/")
  return environ.get(
      "DCFS_MAIN_REPO",
      environ.get(
          "DCFS_MAIN_CHECKOUT",
          os.path.join(home, "Sources", "dircachefs"),
      ),
  )


def find_checkout(cwd=None):
  """Returns the root of the git checkout containing cwd, else None."""
  try:
    res = subprocess.run(
        ["git", "rev-parse", "--show-toplevel"], cwd=cwd,
        capture_output=True, text=True, check=False)
  except OSError:
    return None
  if res.returncode != 0 or not res.stdout.strip():
    return None
  return res.stdout.strip()


REVIEWS_DIR = os.path.join("docs", "plan", "review-findings")
OLD_FILE = os.path.join("docs", "plan", "review-findings.tsv")
COLUMNS = TSV_HEADER.split()
# A step, role or round as one file-name component: it starts with a letter
# or digit, so that it is no `.` or `..` and no option, and has no slash.
FILE_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*")


def slug(text):
    """`text` as one file-name component: every run of characters outside
    `[A-Za-z0-9._-]` is one `-`."""
    return re.sub(r"[^A-Za-z0-9._-]+", "-", text).strip("-")


def role_of(reviewer):
    """The role of a reviewer column: the part before the first "/", as a
    file-name component (`Sonnet (fresh)` is `Sonnet-fresh`)."""
    return slug(reviewer.split("/", 1)[0])


def tsv_lines(text):
    """The rows of a TSV text: it ends a row at a newline only, as add
    writes it, where str.splitlines also breaks at U+2028 and the like (the
    files are opened with newline="", so a CR is no row end either). A
    blank line stays a row, which no reader accepts."""
    lines = text.split("\n")
    if lines[-1] == "":
        lines.pop()
    return lines


def reviews_path(repo_dir):
    """The reviews directory under `repo_dir`; its files are
    STEP/ROLE-ROUND[-SUFFIX].tsv."""
    return os.path.join(repo_dir, REVIEWS_DIR)


def placement_problem(step, reviewer, round_no):
    """Why the review of `step` by `reviewer` in `round_no` has no file name
    (every bad name, joined with "; "), or None."""
    problems = [
        f"the {what} {value!r} is no file name"
        for what, value in (("step", step), ("role", role_of(reviewer)),
                            ("round", round_no))
        if FILE_NAME.fullmatch(value) is None]
    return "; ".join(problems) or None


def read_reviews(repo_dir):
    """Every row of every review under `repo_dir`, as (file, row number,
    fields), the file as STEP/NAME and in the directory's order.

    FileNotFoundError when there is no reviews directory; ValueError naming the
    file when a row does not have eleven columns or is not where its step, role
    and round put it (the directory names the step, the file the role and
    round): a misplaced or hand-edited row is no ledger row.
    """
    found = []
    base = reviews_path(repo_dir)
    for step in sorted(os.listdir(base)):
        for name in sorted(os.listdir(os.path.join(base, step))):
            where = f"{step}/{name}"
            with open(os.path.join(base, step, name), encoding="utf-8",
                      newline="") as f:
                lines = tsv_lines(f.read())
            for number, line in enumerate(lines, start=1):
                fields = line.split("\t")
                if len(fields) != len(COLUMNS):
                    raise ValueError(
                        f"{where} row {number}: {len(fields)} fields, want"
                        f" {len(COLUMNS)}")
                prefix = f"{role_of(fields[3])}-{fields[2]}"
                belongs = fields[1] == step and (
                    name == prefix + ".tsv"
                    or (name.startswith(prefix + "-")
                        and name.endswith(".tsv")))
                if not belongs:
                    raise ValueError(
                        f"{where} row {number} is the review of step"
                        f" {fields[1]!r} by {fields[3]!r} in round"
                        f" {fields[2]!r}: it belongs in"
                        f" {fields[1]}/{prefix}.tsv")
                found.append((where, number, fields))
    return found


def ledger_text(repo_dir):
    """The reviews of `repo_dir` as one ledger: TSV_HEADER and every row,
    sorted by date, step and round as strings (read_reviews raises)."""
    rows = sorted((fields for _, _, fields in read_reviews(repo_dir)),
                  key=lambda fields: fields[:3])
    return TSV_HEADER + "".join("\t".join(fields) + "\n" for fields in rows)


# The ledger's finding grammar (seven fields, F847). A list marker or
# markup before the severity ("- ", "1. ", "`") is not part of it; \W
# skips markup but never a word.
FINDING_PREFIX = re.compile(r"^\W*(?:\d+[.)]\W*)?")
# The list marker before a review's line (F903), "(1)" among them, but not
# ".", "/", "_", "[" or "(" alone, which start a file a finding names
# (.bazelrc, ../x.py, __init__.py). _line_kind drops a grade's markup. A file
# named by a number and a dot ("10.patch") loses it, as in the ledger.
REVIEW_PREFIX = re.compile(r"^[\s\-*+>#`]*(?:\(?\d+[.)][\s*`]*)?")
FIELD_SEPARATOR = re.compile(r"\s*\|\s*")


def _split_fields(body, count):
    """The fields of a finding line's `body`, at most `count`.

    Fields are split at " | " first, so a "|" inside a field stays in it, and
    at a bare "|" when that does not give `count` fields, or gives one that
    starts or ends with "|": an empty field ("docs | | b.md" splits at " | "
    into "docs" and "| b.md"). The last field keeps any further "|": a
    caller that wants exactly `count` fields checks it.
    """
    for split in (lambda: body.split(" | ", count - 1),
                  lambda: FIELD_SEPARATOR.split(body, count - 1)):
        fields = [field.strip() for field in split()]
        if (len(fields) == count and "|" not in fields[-1]
                and not any(f.startswith("|") or f.endswith("|")
                            for f in fields)):
            break
    return fields


def ledger_fields(line, count):
    """The fields of a ledger's finding line, at most `count`.

    The line starts with a severity, lowercased here.
    """
    fields = _split_fields(FINDING_PREFIX.sub("", line.strip(), count=1),
                           count)
    fields[0] = fields[0].lower()
    return fields


def review_fields(line, count):
    """The fields of a review's finding line, at most `count`.

    The line starts with a file, kept as written, so only its list marker
    is cut.
    """
    return _split_fields(REVIEW_PREFIX.sub("", line.strip(), count=1), count)


def join_continuations(lines, starts, breaks=None,
                       takes_more=lambda last: True):
    """`lines` with each item's indented continuation lines joined to it.

    An item starts on a line `starts` accepts. A line after it that starts
    with white space, is not blank and is not one `breaks` accepts (by
    default, one that starts an item) continues it, while `takes_more`
    accepts the item joined so far: models wrap a long item so.
    """
    breaks = breaks or starts
    joined = []
    open_item = False
    for line in lines:
        if (open_item and line[:1].isspace() and line.strip()
                and not breaks(line) and takes_more(joined[-1])):
            joined[-1] = joined[-1].rstrip() + " " + line.strip()
            continue
        joined.append(line)
        open_item = starts(line)
    return joined


def finding_lines(lines, severities, count=None):
    """`lines` with each finding's wrapped lines joined to it.

    A finding starts on a line whose first field is one of `severities`. A
    line after it that starts with white space, is not blank and starts no
    finding continues it: models wrap a long finding so. With `count`, a
    finding that has its `count` fields is complete and takes no more lines;
    without, its last field is free text and takes every one.
    """
    def starts(line):
        return "|" in line and ledger_fields(line, 2)[0] in severities

    def complete(line):
        fields = ledger_fields(line, count)
        return len(fields) == count and "|" not in fields[-1]

    return join_continuations(
        lines, starts,
        takes_more=lambda last: not (count and complete(last)))


# A review's grammar (F903, docs/rules/process/every-finding-blocks.md): a
# finding is "file:line | what | fix", a bare path where there is no line; a
# remark is "remark | file:line | text"; a review with neither is "none".
# Indented lines continue the finding or remark before them. A grade word
# or a VERDICT line refuses the review: a grade let a reviewer find a bug
# and still pass the change. The words of a severity scale are grades too
# ("HIGH", "Critical", "Non-blocking"), or NAME would read one as a file.
GRADES = frozenset((
    "blocker", "blocking", "nonblocking", "must", "should", "nit",
    "severity", "suggestion", "optional", "advisory", "critical", "high",
    "medium", "low", "major", "minor", "info", "note"))
# "VERDICT: MERGE", "**Verdict:** FIX", "**Verdict.** FIX" and
# "## 2. VERDICT", but not a file named verdict.py, verdict-check.py or
# Verdict/a.py.
VERDICT_LINE = re.compile(r"^\W*(?:\d+[.)]\W*)?verdict(?![\w/-]|\.\w)",
                          re.I)
# The file a finding names has no white space and a "/", a "." or a ":"
# (PATH), or is a top-level name in capitals (NAME: LICENSE, BUILD): a
# lower-case word alone is the text of a wrapped line. A NAME before a
# PATH is a label of the finding there ("P1 | a.py:3"), so a grade.
PATH = re.compile(r"^[^\s|]*[./:][^\s|]*$")
NAME = re.compile(r"^[A-Z][A-Z0-9_-]*$")
# The line of a review with no finding and no remark.
NONE_LINE = re.compile(r"^\W*none\W*$", re.I)

Review = collections.namedtuple("Review", "findings remarks")
# A review with a grade or a VERDICT line: the model's answer, which the
# tooling reads nothing from.
Refused = collections.namedtuple("Refused", "")


class Kind(enum.Enum):
    """What the first field of a review's line is."""

    GRADE = enum.auto()
    REMARK = enum.auto()
    FILE = enum.auto()


def _line_kind(line):
    """The Kind of a review's line, or None for a line outside the grammar.

    A grade is read with its markup dropped ("**should**", "[nit]",
    "_nit_"). A markdown table's row, which starts with "|", is outside
    the grammar.
    """
    if "|" not in line or line.lstrip().startswith("|"):
        return None

    head, second = review_fields(line, 3)[:2]
    word = re.sub(r"[\W_]", "", head).lower()
    if word in GRADES or (NAME.match(head) and PATH.match(second)):
        return Kind.GRADE

    if word == "remark":
        return Kind.REMARK

    return Kind.FILE if PATH.match(head) or NAME.match(head) else None


def read_review(lines):
    """The Review or Refused in `lines`, or None for no line of its grammar.

    findings are (file, what, fix) and remarks (file, text), a missing fix
    or text None. A review that writes a grade or a VERDICT line is
    Refused: it is still the model's answer, but no review the tooling
    reads.
    """
    def starts(line):
        return _line_kind(line) is not None

    joined = join_continuations(
        lines, starts,
        breaks=lambda line: starts(line) or VERDICT_LINE.match(line))

    findings, remarks = [], []
    empty = False
    for line in joined:
        kind = _line_kind(line)
        if VERDICT_LINE.match(line) or kind is Kind.GRADE:
            return Refused()

        if NONE_LINE.match(line):
            empty = True
        elif kind is not None:
            # A finding whose fix is missing still blocks.
            fields = review_fields(line, 3) + [None]
            if kind is Kind.REMARK:
                remarks.append((fields[1], fields[2]))
            else:
                findings.append(tuple(fields[:3]))

    if not (findings or remarks or empty):
        return None

    return Review(findings, remarks)


def parse_finding_line(line, line_num):
    """Parses and validates a single finding line separated by ' | '."""
    if "\t" in line:
        raise ValueError(f"Line {line_num}: contains forbidden tab character")

    parts = ledger_fields(line, 7)
    if len(parts) != 7 or "|" in parts[-1]:
        got = len(FIELD_SEPARATOR.split(
            FINDING_PREFIX.sub("", line.strip(), count=1)))
        raise ValueError(
            f"Line {line_num}: expected 7 fields separated by ' | ', got"
            f" {got}: {line.strip()}"
        )

    severity, category, rule, file_loc, summary, mechanizable, outcome = parts

    if severity not in ALLOWED_SEVERITIES:
        raise ValueError(
            f"Line {line_num}: invalid severity '{severity}', must be one"
            f" of {sorted(ALLOWED_SEVERITIES)}"
        )

    if severity == "remark" and rule:
        raise ValueError(
            f"Line {line_num}: a remark names no broken rule, and the"
            " rule field holds the rule a finding breaks"
            " (docs/rules/process/track-review-findings.md), but its rule"
            f" field is '{rule}'"
        )

    if severity == "remark" and outcome != "noted":
        raise ValueError(
            f"Line {line_num}: a remark is recorded as noted"
            " (docs/rules/process/track-review-findings.md), but its"
            f" outcome is '{outcome}'"
        )

    if severity == "blocker" and outcome == "noted":
        raise ValueError(
            f"Line {line_num}: a finding is not recorded as noted"
            " (docs/rules/process/track-review-findings.md); noted is a"
            " remark's outcome"
        )

    if severity == "none":
        if (category and category != "none"
                and category not in ALLOWED_CATEGORIES):
            raise ValueError(
                f"Line {line_num}: invalid category '{category}', must be"
                f" empty, 'none', or one of {sorted(ALLOWED_CATEGORIES)}"
            )
        if mechanizable and mechanizable not in ALLOWED_MECHANIZABLE:
            raise ValueError(
                f"Line {line_num}: invalid mechanizable '{mechanizable}',"
                f" must be empty or one of {sorted(ALLOWED_MECHANIZABLE)}"
            )
    else:
        if category not in ALLOWED_CATEGORIES:
            raise ValueError(
                f"Line {line_num}: invalid category '{category}', must be"
                f" one of {sorted(ALLOWED_CATEGORIES)}"
            )
        if mechanizable not in ALLOWED_MECHANIZABLE:
            raise ValueError(
                f"Line {line_num}: invalid mechanizable '{mechanizable}',"
                f" must be one of {sorted(ALLOWED_MECHANIZABLE)}"
            )

    return (severity, category, rule, file_loc, summary, mechanizable, outcome)


def writable_checkout(repo_arg, stderr):
    """The checkout to write in (`repo_arg` or the one containing the current
    directory), or None, after saying why on `stderr`: no checkout, or the main
    one, which no tool writes into."""
    repo = repo_arg or find_checkout()
    if not repo:
        stderr.write(
            "Error: not in a git checkout; run in the step's lane or pass"
            " --repo\n"
        )
        return None
    if os.path.realpath(repo) == os.path.realpath(find_main_repo()):
        stderr.write(
            f"Error: {repo} is the main checkout; record the findings in the"
            " checkout of the step's branch (its lane) and commit them there\n"
        )
        return None
    return repo


def argument_problem(args):
    """The first missing or tab-holding required argument, as a message."""
    for arg_name, arg_val in [
        ("step", args.step),
        ("round", args.round),
        ("reviewer", args.reviewer),
        ("date", args.date),
    ]:
        if not arg_val:
            return f"missing required argument --{arg_name}"
        if "\t" in str(arg_val):
            return f"argument --{arg_name} contains tab character"
    return None


def name_problems(args):
    """Every way step, role, round and suffix fail to make a file name,
    joined with "; ", or None."""
    problems = []
    placement = placement_problem(args.step, args.reviewer, args.round)
    if placement:
        problems.append(placement)
    suffix = args.suffix
    if suffix is not None and FILE_NAME.fullmatch(suffix) is None:
        problems.append(f"the suffix {suffix!r} is no file name")
    return "; ".join(problems) or None


def parse_block(stdin):
    """The findings of a block read from `stdin`; ValueError on a bad line."""
    findings = []
    # A wrapped finding is one line here, so a line number after it counts
    # joined lines; the error quotes the line too. An old grade still starts
    # a line, so the refusal names its severity.
    lines = finding_lines([raw.rstrip("\r\n") for raw in stdin],
                          ALLOWED_SEVERITIES | OLD_GRADES, 7)
    for line_num, line in enumerate(lines, start=1):
        if line.strip():
            findings.append(parse_finding_line(line, line_num))
    return findings


def write_review(args, repo, findings, stderr):
    """Writes the findings as the review's new file under `repo`; 1 when
    the file is already there."""
    stem = f"{role_of(args.reviewer)}-{args.round}"
    file_name = f"{stem}-{args.suffix}.tsv" if args.suffix else f"{stem}.tsv"
    where = os.path.join(args.step, file_name)
    path = os.path.join(reviews_path(repo), where)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    try:
        f = open(path, "x", encoding="utf-8", newline="")
    except FileExistsError:
        stderr.write(
            f"Error: {where} is already recorded: a review is written once;"
            " record this one as the next round, or, for a second reviewer"
            " of the same role in the round, with --suffix SUFFIX\n")
        return 1
    with f:
        for (severity, category, rule, file_loc, summary, mech,
             outcome) in findings:
            f.write(
                f"{args.date}\t{args.step}\t{args.round}\t{args.reviewer}\t"
                f"{severity}\t{category}\t{rule}\t{file_loc}\t{summary}\t"
                f"{mech}\t{outcome}\n"
            )
    return 0


def cmd_add(args, stdin=sys.stdin, stderr=sys.stderr):
    """Parses a findings block from stdin into the review's new file."""
    problem = argument_problem(args) or name_problems(args)
    if problem:
        stderr.write(f"Error: {problem}\n")
        return 1

    try:
        findings = parse_block(stdin)
    except ValueError as e:
        stderr.write(f"Error: {e}\n")
        return 1

    if not findings:
        stderr.write("Warning: no findings provided in block\n")
        return 0

    repo = writable_checkout(args.repo, stderr)
    if repo is None:
        return 1
    return write_review(args, repo, findings, stderr)


def read_or_say(repo, stderr):
    """The reviews of `repo`, or None after saying why on `stderr`."""
    try:
        return read_reviews(repo)
    except FileNotFoundError:
        stderr.write(f"Error: {reviews_path(repo)} does not exist\n")
    except (OSError, ValueError) as e:
        stderr.write(f"Error: {e}\n")
    return None


def cmd_summary(args, stdout=sys.stdout, stderr=sys.stderr):
    """Prints summary statistics from the review files."""
    repo = args.repo or find_main_repo()
    reviews = read_or_say(repo, stderr)
    if reviews is None:
        return 1

    counts_category = collections.Counter()
    counts_rule = collections.Counter()
    counts_severity = collections.Counter()
    counts_mechanizable = collections.Counter()

    for _, _, fields in reviews:
        (
            date,
            step,
            round_no,
            reviewer,
            severity,
            category,
            rule,
            file_loc,
            summary,
            mechanizable,
            outcome,
        ) = fields

        counts_severity[severity] += 1
        if category:
            counts_category[category] += 1
        else:
            counts_category["(none)"] += 1

        rule_key = rule if rule else "(none)"
        counts_rule[rule_key] += 1

        mech_key = mechanizable if mechanizable else "(none)"
        counts_mechanizable[mech_key] += 1

    def print_section(title, counter):
        stdout.write(f"{title}:\n")
        # Sort by count descending, then alphabetically
        for key, count in sorted(counter.items(),
                                 key=lambda kv: (-kv[1], kv[0])):
            stdout.write(f"  {key}: {count}\n")
        stdout.write("\n")

    print_section("Category", counts_category)
    print_section("Rule", counts_rule)
    print_section("Severity", counts_severity)
    print_section("Mechanizable", counts_mechanizable)

    return 0


def cmd_checks_owed(args, stdout=sys.stdout, stderr=sys.stderr):
    """Lists the step, file and summary of every row marked mechanizable=could.

    A cell that mentions "could" without being exactly it (a hand-written
    "mechanizable: could") is named on stderr, so that no finding the reviewer
    marked as mechanizable is missed by the exact match.
    """
    repo = args.repo or find_main_repo()
    reviews = read_or_say(repo, stderr)
    if reviews is None:
        return 1

    stdout.write("step\tfile\tsummary\n")
    inexact = []
    for where, number, fields in reviews:
        step, file_loc, summary, mechanizable = (
            fields[1], fields[7], fields[8], fields[9]
        )
        if mechanizable == "could":
            stdout.write(f"{step}\t{file_loc}\t{summary}\n")
        elif "could" in mechanizable:
            inexact.append((where, number, mechanizable))

    if inexact:
        shown = ", ".join(f"{where} row {n} ({cell!r})"
                          for where, n, cell in inexact)
        stderr.write(
            f"Warning: {len(inexact)} rows mention 'could' in the mechanizable"
            " column without being exactly 'could', so they are not listed:"
            f" {shown}\n"
        )
    return 0


def split_ledger(lines):
    """{(step, file name): rows} of the lines of a single-file ledger.

    `lines` are the rows below the header. One review is one (step, role,
    round); two reviewers of one role in one round are told apart by the rest
    of the reviewer field (model and effort), slugged, in the file name; two
    that slug alike get `-x` after the slug, once more for each further one.
    ValueError names the row that cannot be placed.
    """
    reviews = collections.defaultdict(list)
    for number, line in enumerate(lines, start=2):
        fields = line.split("\t")
        if len(fields) != len(COLUMNS):
            raise ValueError(f"{OLD_FILE} line {number}: {len(fields)} fields,"
                             f" want {len(COLUMNS)}")
        problem = placement_problem(fields[1], fields[3], fields[2])
        if problem:
            raise ValueError(f"{OLD_FILE} line {number}: {problem}")
        reviews[(fields[1], role_of(fields[3]), fields[2])].append(fields)
    files = {}
    for (step, role, round_no), group in reviews.items():
        reviewers = list(dict.fromkeys(fields[3] for fields in group))
        for reviewer in reviewers:
            suffix = ""
            if len(reviewers) > 1:
                suffix = "-" + slug(reviewer.split("/", 1)[-1])
            name = f"{role}-{round_no}{suffix}.tsv"
            while (step, name) in files:
                name = name[:-len(".tsv")] + "-x.tsv"
            files[(step, name)] = [fields for fields in group
                                   if fields[3] == reviewer]
    return files


def write_split(repo_dir, files):
    """Writes `files` (as split_ledger returns them) under the reviews dir."""
    for (step, name), group in files.items():
        os.makedirs(os.path.join(reviews_path(repo_dir), step), exist_ok=True)
        with open(os.path.join(reviews_path(repo_dir), step, name), "x",
                  encoding="utf-8", newline="") as f:
            f.write("".join("\t".join(fields) + "\n" for fields in group))


def cmd_migrate(args, stdout=sys.stdout, stderr=sys.stderr):
    """Splits docs/plan/review-findings.tsv into one file per review (F854).

    Nothing is written when a row cannot be placed or the reviews directory
    is in use, and the single file goes after the files are written. Two
    reviewers of one role in one round are told apart by the
    rest of the reviewer field (model and effort), slugged, in the file name.
    """
    repo = writable_checkout(args.repo, stderr)
    if repo is None:
        return 1

    old = os.path.join(repo, OLD_FILE)
    try:
        with open(old, encoding="utf-8", newline="") as f:
            lines = tsv_lines(f.read())
    except OSError as e:
        stderr.write(f"Error: {e}\n")
        return 1

    if os.path.exists(reviews_path(repo)) and os.listdir(reviews_path(repo)):
        stderr.write(f"Error: {reviews_path(repo)} is in use\n")
        return 1

    if lines[:1] != [TSV_HEADER.rstrip("\n")]:
        stderr.write(f"Error: {OLD_FILE}: unexpected header\n")
        return 1

    try:
        files = split_ledger(lines[1:])
    except ValueError as e:
        stderr.write(f"Error: {e}\n")
        return 1

    rows = [fields for group in files.values() for fields in group]
    write_split(repo, files)
    os.remove(old)

    stdout.write(f"migrated {len(rows)} rows into {len(files)} reviews of"
                 f" {reviews_path(repo)}\n")
    return 0


def main(
    argv,
    stdin=sys.stdin,
    stdout=sys.stdout,
    stderr=sys.stderr,
):
    parser = argparse.ArgumentParser(
        description="Review findings ledger and analysis tool"
    )
    subparsers = parser.add_subparsers(dest="subcommand", required=True)

    # Subcommand: add
    parser_add = subparsers.add_parser(
        "add", help="Add findings from block on stdin"
    )
    parser_add.add_argument(
        "--step", required=True, help="Plan step number/name"
    )
    parser_add.add_argument(
        "--round", required=True, help="Review round number"
    )
    parser_add.add_argument(
        "--suffix",
        default=None,
        help="Second reviewer of the same role in the round: ends the file"
        " name (ROLE-ROUND-SUFFIX.tsv), for example the model; it starts with"
        " a letter or digit, then [A-Za-z0-9._-]",
    )
    parser_add.add_argument(
        "--reviewer", required=True, help="Reviewer (agent type/model/effort)"
    )
    parser_add.add_argument(
        "--date", required=True, help="Review date (YYYY-MM-DD)"
    )
    parser_add.add_argument(
        "--repo",
        default=None,
        help="Checkout to write in (default: the one containing the current"
        " directory; never the main checkout)",
    )

    # Subcommand: migrate
    parser_migrate = subparsers.add_parser(
        "migrate", help="Split docs/plan/review-findings.tsv into one file per"
        " review"
    )
    parser_migrate.add_argument(
        "--repo",
        default=None,
        help="Checkout to migrate (default: the one containing the current"
        " directory; never the main checkout)",
    )

    # Subcommand: summary
    parser_summary = subparsers.add_parser(
        "summary", help="Print summary statistics"
    )
    parser_summary.add_argument(
        "--repo", default=None, help="Main repo path override"
    )

    # Subcommand: checks-owed
    parser_owed = subparsers.add_parser(
        "checks-owed", help="List every row with mechanizable=could"
    )
    parser_owed.add_argument(
        "--repo", default=None, help="Main repo path override"
    )

    args = parser.parse_args(argv)

    if args.subcommand == "add":
        return cmd_add(args, stdin=stdin, stderr=stderr)
    elif args.subcommand == "migrate":
        return cmd_migrate(args, stdout=stdout, stderr=stderr)
    elif args.subcommand == "summary":
        return cmd_summary(args, stdout=stdout, stderr=stderr)
    elif args.subcommand == "checks-owed":
        return cmd_checks_owed(args, stdout=stdout, stderr=stderr)
    return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
