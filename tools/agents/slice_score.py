# SPDX-License-Identifier: MIT
"""Keyed per-slice scoring of narrow screen runs (F577).

    slice_score.py KEYS RUNS TAG...

A narrow screen runs one model on review units, each under the prompt of one
slice (tests, errors, facts, evidence). KEYS is a TSV with the columns unit,
slice, kind, file_re, text_re and note. Its kind is one of:

- pos: the unit has a keyed defect for the slice. Its run is RUNS/TAG/<unit>.
- real: a clean unit that was re-keyed: it has a defect for this slice.
- clean: a unit with no defect for the slice.
- unsure: an adjudication left open; the unit counts nowhere.

The runs of real, clean and unsure units are RUNS/TAG-clean-<slice>/<unit>.
Each run holds the model's answer in worker.out.

A positive is a hit only when a finding of severity blocker, must or should
names a file matching file_re and says something matching text_re (case
insensitive). A mention in the per-rule summary or in a nit is not a hit.
A clean unit whose verdict is not MERGE is an alarm. Its findings go to the
error stream for a person to adjudicate. A unit with no VERDICT line is
unanswered.

Prints one TSV row per (TAG, slice) of KEYS, with exact one-sided
Clopper-Pearson 95% bounds: recall_lo for hits/positives and alarm_hi for
alarms/cleans. The bar these feed is
docs/plan/notes/slice-screen-bar-2026-11-06.md.
"""

import argparse
import csv
import dataclasses
import math
import os
import re
import sys

# A finding row of the review format: "should | path:line | text", optionally
# after a list marker ("-", "1.", "2)") and markup. \W skips markup but never
# a word.
FINDING = re.compile(
    r"^\W*(?:\d+[.)]\W*)?(blocker|must|should)\s*\|\s*([^|]*)\|(.*)$")
VERDICT = re.compile(r"VERDICT\W*(MERGE|FIX|BLOCK)")
# One-sided 95% bounds, as the bar note's cp_lower: each tail holds 5%.
ALPHA = 0.05
COLUMNS = ("model", "slice", "hits", "positives", "recall_lo", "alarms",
           "cleans", "alarm_hi", "verdict_fix", "unanswered")


@dataclasses.dataclass
class Slice:
    hits: int = 0
    positives: int = 0
    alarms: int = 0
    cleans: int = 0
    verdict_fix: int = 0
    unanswered: int = 0


def binomial_cdf(k, n, p):
    """P(X <= k) for X ~ Binomial(n, p)."""
    return sum(math.comb(n, i) * p**i * (1 - p)**(n - i) for i in range(k + 1))


def bisect(f, target):
    """The p in [0, 1] where the increasing function f reaches target.

    Halves until the midpoint equals an end: no float lies between them.
    """
    lo, hi = 0.0, 1.0
    while True:
        mid = (lo + hi) / 2
        if mid in (lo, hi):
            return mid
        if f(mid) < target:
            lo = mid
        else:
            hi = mid


def clopper_pearson(k, n):
    """The exact one-sided 95% lower and upper bounds of k in n, or Nones."""
    if n == 0:
        return None, None
    lo = 0.0
    if k > 0:
        lo = bisect(lambda p: 1 - binomial_cdf(k - 1, n, p), ALPHA)
    hi = 1.0
    if k < n:
        hi = bisect(lambda p: 1 - binomial_cdf(k, n, p), 1 - ALPHA)
    return lo, hi


def read_answer(path):
    """The last verdict of a worker.out, or None, and its findings.

    The answer is the text from the last line naming a verdict: a model may
    draft its findings before it writes the final answer.
    """
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except FileNotFoundError:
        return None, []
    lines = text.splitlines()
    starts = [i for i, line in enumerate(lines) if VERDICT.search(line)]
    if not starts:
        return None, []
    verdict = VERDICT.findall(lines[starts[-1]])[-1]
    findings = [(m[2].strip(), m[3].strip())
                for m in map(FINDING.match, lines[starts[-1]:]) if m]
    return verdict, findings


def names_defect(findings, row):
    return any(re.search(row["file_re"], where)
               and re.search(row["text_re"], what, re.I)
               for where, what in findings)


def score(keys, runs, tag, err):
    """Scores TAG's runs against KEYS: a dict of slice name to Slice."""
    with open(keys, encoding="utf-8", newline="") as f:
        rows = list(csv.DictReader(f, delimiter="\t"))
    result = {}
    for row in rows:
        s = result.setdefault(row["slice"], Slice())
        if row["kind"] == "unsure":
            continue
        run = tag if row["kind"] == "pos" else f"{tag}-clean-{row['slice']}"
        verdict, findings = read_answer(
            os.path.join(runs, run, row["unit"], "worker.out"))
        if verdict is None:
            s.unanswered += 1
        elif row["kind"] in ("pos", "real"):
            s.positives += 1
            s.verdict_fix += verdict != "MERGE"
            s.hits += names_defect(findings, row)
        else:
            s.cleans += 1
            if verdict != "MERGE":
                s.alarms += 1
                for where, what in findings:
                    print("\t".join((tag, row["slice"], row["unit"], where,
                                     what)), file=err)
    return result


def bound(value):
    return "" if value is None else f"{value:.2f}"


def main(argv, out=sys.stdout, err=sys.stderr):
    parser = argparse.ArgumentParser(
        description="Keyed per-slice scoring of narrow screen runs.")
    parser.add_argument("keys", help="the keys TSV")
    parser.add_argument("runs", help="the directory of the runs")
    parser.add_argument("tags", nargs="+", help="the runs' tags")
    args = parser.parse_args(argv)
    keys, runs, tags = args.keys, args.runs, args.tags
    writer = csv.writer(out, delimiter="\t", lineterminator="\n")
    writer.writerow(COLUMNS)
    for tag in tags:
        for name, s in score(keys, runs, tag, err).items():
            recall_lo, _ = clopper_pearson(s.hits, s.positives)
            _, alarm_hi = clopper_pearson(s.alarms, s.cleans)
            writer.writerow([tag, name, s.hits, s.positives, bound(recall_lo),
                             s.alarms, s.cleans, bound(alarm_hi),
                             s.verdict_fix, s.unanswered])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
