# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Derives the use a queries from docs/plan/review-findings/.

`bazel run //tools/embeddings:derive_queries` writes, beside the note,
data/use_a_rows.tsv (each usable row, the commit its code was read at, and
the rules its `rule` column names) and data/use_a_queries.jsonl (the code
around the reviewed line at that commit). It needs `git` and the repository's
history, so it is not part of the tests; the two files it writes are
committed.

A row is usable when its `file` column starts with path:line and its `rule`
column names a rule file or a docs/style.md section that still exists.
The reviewed commit is not in the table: it is the last commit of the row's
step (a commit subject starting "<step>:") dated on or before the row's
date that has the file with the line; failing that, the last commit that
touched the file on or before that date.
"""

import collections
import json
import re
import subprocess
import sys

import common
import review_findings
import rules as rules_lib

# chosen: the reviewed range with a few lines either side, and at most one
# screen (60 lines) of it, so a query stays within a model's 512 tokens for
# most rows (52 to 59 of 806 texts were truncated, report.md).
CONTEXT_LINES = 6
MAX_LINES = 60
# docs/style.md sections, as the `rule` column writes them: 1.9, 1.10a, 2.
_SECTION = re.compile(r"(?<![\w./-])(\d{1,2}(?:\.\d{1,2}[a-z]?)?)(?![\w/-])")
_FILE = re.compile(r"^([\w./+-]*[\w+-]\.[A-Za-z]\w*|[\w./-]*BUILD\.bazel):"
                   r"(\d+)(?:-(\d+))?")


def git(*args, check=True):
    return subprocess.run(["git", "-C", common.workspace()] + list(args),
                          capture_output=True, text=True,
                          check=check).stdout


def resolve_rules(raw, rules):
    """Returns (class, [rule ids]) for a `rule` cell.

    class is 'named' when a rule's file name or title appears in the cell,
    'section' when only a docs/style.md section number does (every rule of
    that section then counts), and 'none' when neither resolves.
    """
    flat = re.sub(r"[^a-z0-9]+", "-", raw.lower()).strip("-")
    named = []
    for rule in rules:
        slug = rule["name"]
        title = re.sub(r"[^a-z0-9]+", "-", rule["title"].lower()).strip("-")
        if rule["topic"] == "google":
            continue
        if (len(slug) >= 8 and slug in flat) or (
                title.count("-") >= 1 and len(title) >= 8 and title in flat):
            named.append(rule["id"])
    if named:
        return "named", sorted(set(named))
    if "style" in raw.lower() or re.match(r"\d", raw):
        sections = _SECTION.findall(raw)
        ids = [r["id"] for r in rules
               if r["topic"] == "style" and r["section"] in sections]
        if ids:
            return "section", sorted(ids)
    return "none", []


def step_commits():
    """Returns {step: [(sha, date)]} newest first, from commit subjects."""
    by_step = collections.defaultdict(list)
    for line in git("log", "--format=%H %cs %s").splitlines():
        sha, date, subject = line.split(" ", 2)
        match = re.match(r"([\w.-]+?):", subject)
        if match:
            by_step[match.group(1)].append((sha, date))
    return by_step


def file_at(sha, path):
    result = subprocess.run(
        ["git", "-C", common.workspace(), "show", "%s:%s" % (sha, path)],
        capture_output=True, text=True)
    return result.stdout if result.returncode == 0 else None


def reviewed_commit(row, path, last, by_step):
    """Returns (sha, method, file text) or None."""
    for sha, date in by_step.get(row["step"], []):
        if date <= row["date"]:
            text = file_at(sha, path)
            if text is not None and len(text.splitlines()) >= last:
                return sha, "step-commit", text
    log = git("log", "--format=%H %cs", "-n", "5", "--before=%sT23:59:59"
              % row["date"], "--", path, check=False).splitlines()
    for line in log:
        sha = line.split()[0]
        text = file_at(sha, path)
        if text is not None and len(text.splitlines()) >= last:
            return sha, "file-history", text
    return None


def findings_rows(root=None):
    """[(id, cells)] of every review file, in file-name order. The id is
    STEP/FILE:ROW (the file without .tsv, the row from 1), so a new review
    file renumbers no other row. review_findings reads the files, so a blank
    line or a row in the wrong file raises ValueError here as everywhere."""
    return [(f"{where[:-len('.tsv')]}:{number}", fields)
            for where, number, fields
            in review_findings.read_reviews(root or common.workspace())]


def main(argv):
    del argv
    rules = rules_lib.load()
    by_step = step_commits()
    header, body = review_findings.COLUMNS, findings_rows()
    stats = collections.Counter()
    rows_out, queries = [], []
    for rid, cells in body:
        row = dict(zip(header, cells))
        stats["rows"] += 1
        match = _FILE.match(row.get("file", ""))
        if not match or row.get("rule", "") in ("", "-"):
            continue
        stats["file+rule"] += 1
        kind, ids = resolve_rules(row["rule"], rules)
        if kind == "none":
            stats["rule unresolved"] += 1
            continue
        path = match.group(1)
        first = int(match.group(2))
        last = int(match.group(3) or first)
        found = reviewed_commit(row, path, last, by_step)
        if found is None:
            stats["code not recoverable"] += 1
            continue
        sha, method, text = found
        stats["usable (%s)" % method] += 1
        lines = text.splitlines()
        start = max(first - CONTEXT_LINES, 1)
        end = min(last + CONTEXT_LINES, len(lines), start + MAX_LINES - 1)
        rows_out.append([rid, row["date"], row["step"], path,
                         "%d-%d" % (first, last), sha[:12], method, kind,
                         row["rule"], ",".join(ids)])
        queries.append({"row": rid, "file": path, "start": start, "end": end,
                        "text": "\n".join(lines[start - 1:end])})
    with open(common.data_path("use_a_rows.tsv"), "w",
              encoding="utf-8") as f:
        f.write("\t".join(["row", "date", "step", "file", "lines", "commit",
                           "method", "rule_class", "rule_cell",
                           "relevant_rules"]) + "\n")
        for cells in rows_out:
            f.write("\t".join(cells) + "\n")
    with open(common.data_path("use_a_queries.jsonl"), "w",
              encoding="utf-8") as f:
        for q in queries:
            f.write(json.dumps(q, sort_keys=True) + "\n")
    common.write_json(common.results_path("use_a_derivation.json"),
                      dict(stats))
    print(json.dumps(dict(stats), indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
