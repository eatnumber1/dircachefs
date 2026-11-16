# SPDX-License-Identifier: MIT
"""Review findings ledger and analysis tool.

Maintains docs/plan/review-findings.tsv and provides summary statistics
on code review findings across review sessions and models, and lists the
findings that could become mechanical checks. `add` writes in the checkout it
runs in (a lane, committed on the step's branch) and refuses the main
checkout, which no tool writes into; the reading commands default to main.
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


def get_tsv_path(repo_dir):
  """Returns the full path to review-findings.tsv."""
  return os.path.join(repo_dir, "docs", "plan", "review-findings.tsv")


def ensure_tsv_file(tsv_path):
  """Creates the TSV file with a header row if it does not already exist."""
  if not os.path.exists(tsv_path) or os.path.getsize(tsv_path) == 0:
    os.makedirs(os.path.dirname(tsv_path), exist_ok=True)
    with open(tsv_path, "w", encoding="utf-8") as f:
      f.write(TSV_HEADER)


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


def cmd_add(args, stdin=sys.stdin, stderr=sys.stderr):
    """Parses a findings block from stdin and appends to review-findings.tsv."""
    for arg_name, arg_val in [
        ("step", args.step),
        ("round", args.round),
        ("reviewer", args.reviewer),
        ("date", args.date),
    ]:
        if not arg_val:
            stderr.write(f"Error: missing required argument --{arg_name}\n")
            return 1
        if "\t" in str(arg_val):
            stderr.write(
                f"Error: argument --{arg_name} contains tab character\n")
            return 1

    findings = []
    # A wrapped finding is one line here, so a line number after it counts
    # joined lines; the error quotes the line too. An old grade still starts
    # a line, so the refusal names its severity.
    lines = finding_lines([raw.rstrip("\r\n") for raw in stdin],
                          ALLOWED_SEVERITIES | OLD_GRADES, 7)
    for line_num, line in enumerate(lines, start=1):
        if not line.strip():
            continue
        try:
            finding = parse_finding_line(line, line_num)
            findings.append(finding)
        except ValueError as e:
            stderr.write(f"Error: {e}\n")
            return 1

    if not findings:
        stderr.write("Warning: no findings provided in block\n")
        return 0

    repo = args.repo or find_checkout()
    if not repo:
        stderr.write(
            "Error: not in a git checkout; run in the step's lane or pass"
            " --repo\n"
        )
        return 1
    main_repo = find_main_repo()
    if os.path.realpath(repo) == os.path.realpath(main_repo):
        stderr.write(
            f"Error: {repo} is the main checkout; record the findings in"
            " the checkout of the step's branch (its lane) and commit"
            " them there\n"
        )
        return 1
    tsv_path = get_tsv_path(repo)
    ensure_tsv_file(tsv_path)

    with open(tsv_path, "a", encoding="utf-8") as f:
        for (severity, category, rule, file_loc, summary, mech,
             outcome) in findings:
            row = (
                f"{args.date}\t{args.step}\t{args.round}\t"
                f"{args.reviewer}\t{severity}\t{category}\t{rule}\t"
                f"{file_loc}\t{summary}\t{mech}\t{outcome}\n"
            )
            f.write(row)

    return 0


def cmd_summary(args, stdout=sys.stdout, stderr=sys.stderr):
  """Prints summary statistics from review-findings.tsv."""
  repo = args.repo or find_main_repo()
  tsv_path = get_tsv_path(repo)

  if not os.path.exists(tsv_path):
    stderr.write(f"Error: {tsv_path} does not exist\n")
    return 1

  counts_category = collections.Counter()
  counts_rule = collections.Counter()
  counts_severity = collections.Counter()
  counts_mechanizable = collections.Counter()

  with open(tsv_path, "r", encoding="utf-8") as f:
    lines = f.readlines()

  for line in lines[1:]:
    line = line.rstrip("\r\n")
    if not line:
      continue
    fields = line.split("\t")
    if len(fields) < 11:
      continue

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
    ) = fields[:11]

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
    for key, count in sorted(counter.items(), key=lambda kv: (-kv[1], kv[0])):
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
  tsv_path = get_tsv_path(repo)

  if not os.path.exists(tsv_path):
    stderr.write(f"Error: {tsv_path} does not exist\n")
    return 1

  with open(tsv_path, "r", encoding="utf-8") as f:
    lines = f.read().splitlines()

  stdout.write("step\tfile\tsummary\n")
  inexact = []
  for line_num, line in enumerate(lines[1:], start=2):
    fields = line.split("\t")
    if len(fields) < 11:
      continue
    step, file_loc, summary, mechanizable = (
        fields[1], fields[7], fields[8], fields[9]
    )
    if mechanizable == "could":
      stdout.write(f"{step}\t{file_loc}\t{summary}\n")
    elif "could" in mechanizable:
      inexact.append((line_num, mechanizable))

  if inexact:
    shown = ", ".join(f"line {n} ({cell!r})" for n, cell in inexact)
    stderr.write(
        f"Warning: {len(inexact)} rows mention 'could' in the mechanizable"
        " column without being exactly 'could', so they are not listed:"
        f" {shown}\n"
    )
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
  parser_add.add_argument("--step", required=True, help="Plan step number/name")
  parser_add.add_argument("--round", required=True, help="Review round number")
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
  elif args.subcommand == "summary":
    return cmd_summary(args, stdout=stdout, stderr=stderr)
  elif args.subcommand == "checks-owed":
    return cmd_checks_owed(args, stdout=stdout, stderr=stderr)
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
