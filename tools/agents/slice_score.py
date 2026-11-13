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

A finding of severity blocker, must or should blocks; a nit is a remark
the reviewer judged non-blocking (russ, 2026-11-13: "Remarks are permitted
if the reviewer decides that they are non-blocking, but only if they are
not violations of a rule"; F872), and a defect it names merges. The verdict
is derived: MERGE exactly when no finding blocks. A positive is a hit when a
blocking finding names a file matching file_re and says something matching
text_re (case insensitive); a mention in the per-rule summary or in a nit is
not a hit. A clean unit with a blocking finding is an alarm, its findings
sent to the error stream for a person to adjudicate. A unit with no VERDICT
line is unanswered.

Prints one TSV row per (TAG, slice) of KEYS, with exact one-sided
Clopper-Pearson 95% bounds: recall_lo for hits/positives and alarm_hi for
alarms/cleans. The bar these feed is
docs/plan/notes/slice-screen-bar-2026-11-06.md.

With --write TABLE and one TAG, it writes the rows instead into the table
land reads (docs/plan/slice-screen.tsv), one row per (model, slice), each
replacing the row of its model and slice in place. The model is the chain
entry (--entry) with every run of characters outside [A-Za-z0-9._-] turned
into one "-". The status is deciding when recall_lo meets the bar note's
recall bar and the slice's clean answers, at least one, raised no alarm (the
note's loose twin bar), advisory when the model found at least one keyed
defect, and refused otherwise. The table and the output give the bounds to
four decimals.

With --stop-now it answers instead whether each (TAG, slice) screen should
stop now, by the early-failure rule (F820): "stop" once even every open
positive caught (a unit not yet run, or run with no verdict) would leave
recall_lo under the recall bar, or once more alarms than the alarm bar are
false alarms a person confirmed, as listed in the --confirmed TSV (TAG,
slice, unit: a unit can be clean in more than one slice, and a ruling holds
for one). An alarm not yet confirmed does not stop the screen: a clean twin
often holds a real defect. It prints one row per (TAG, slice) with the
answer and why, and exits 3 when any row says stop, so a driver stops by
program. It gives no answer (exit 1) on keys with no rows, a tag with no
runs, a runs directory or --confirmed file that cannot be read, or a
--confirmed line that does not parse, names a unit not clean in its slice
or names a tag with no runs.
"""

import argparse
import csv
import dataclasses
import hashlib
import math
import os
import re
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import review_findings  # noqa: E402

# A finding is read by review_findings' grammar, the one the ledger reads
# (F847): "should | path:line | text", in any case, wrapped over indented
# lines. A finding of these severities blocks; a nit is read so that the
# lines after it are not joined to the finding before it.
BLOCKING = ("blocker", "must", "should")
SEVERITIES = frozenset(BLOCKING + ("nit",))
VERDICT = re.compile(r"VERDICT\W*(MERGE|FIX|BLOCK)")
# A heading that holds no verdict, "## 1. VERDICT" or "**Verdict:**": the
# verdict is the first word of the next line that is neither blank nor a code
# fence ("**FIX** - ..."). Any case, as FINDINGS.
VERDICT_HEADING = re.compile(r"^\W*(?:\d+[.)]\W*)?VERDICT\W*$", re.I)
VERDICT_WORD = re.compile(r"^\W*(MERGE|FIX|BLOCK)\b", re.I)
# The heading of a findings list: "FINDINGS:", "2. FINDINGS", "**Findings**".
FINDINGS = re.compile(r"^\W*(?:\d+[.)]\W*)?FINDINGS\b", re.I)
# One-sided 95% bounds, as the bar note's cp_lower: each tail holds 5%.
ALPHA = 0.05
# The bar note's screen of 13 rules x 3 passes at 36 of 39, which proves
# recall >= 0.81 ("What a pass of the screen proves").
RECALL_BAR = 0.81
# The bar note's recommendation bars the clean twin loosely: no rule of the
# slice flagged on its twin ("Recommendation"). Proving its f <= 0.5 / N
# would take about 470 clean answers a model.
ALARM_BAR = 0
COLUMNS = ("model", "slice", "hits", "positives", "recall_lo", "alarms",
           "cleans", "alarm_hi", "verdict_fix", "unanswered")
# The table land reads, in the format agreed with Fagan (2026-11-06).
# A row's scorer is scorer_digest: review_verdict refuses a row whose scorer
# is not that of main's SCORER_FILES (F872).
SCORER_FILES = ("tools/agents/slice_score.py",
                "tools/agents/review_findings.py")
# The checkout this file is in, whose scorer a table row names.
CHECKOUT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
TABLE_COLUMNS = ("model", "slice", "corpus", "hits", "positives",
                 "recall_lo", "alarms", "cleans", "alarm_hi", "alarm_bar",
                 "status", "measured", "evidence", "scorer")


@dataclasses.dataclass
class Slice:
    hits: int = 0
    positives: int = 0
    alarms: int = 0
    cleans: int = 0
    verdict_fix: int = 0
    unanswered: int = 0
    open_positives: int = 0
    false_alarms: int = 0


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

    A model may draft its findings before its final answer, so only the
    final answer's findings count. The narrow screens' prompts put VERDICT
    before FINDINGS, others end with VERDICT: the findings are those after
    the last line naming a verdict. Only when no findings line follows it
    (neither a finding nor a FINDINGS heading, such as "FINDINGS: none") are
    they those between the line before that names one (or the start) and it.

    A VERDICT heading that holds no verdict names the one on its next line
    that is neither blank nor a code fence, and that line counts as the one
    naming it; a line that itself names a verdict counts on its own. When the
    last such heading is followed by no verdict, there is no verdict: a
    verdict quoted before it (a model quoting its brief) never stands in.
    """
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except FileNotFoundError:
        return None, []
    lines = text.splitlines()
    starts, verdicts = [], []
    for i, line in enumerate(lines):
        if VERDICT.search(line):
            starts.append(i)
            verdicts.append(VERDICT.findall(line)[-1])
        elif VERDICT_HEADING.match(line):
            j = next((j for j in range(i + 1, len(lines))
                      if lines[j].strip().strip("`")), None)
            if j is not None and VERDICT.search(lines[j]):
                continue
            word = None if j is None else VERDICT_WORD.match(lines[j])
            starts.append(i if j is None else j)
            verdicts.append(word[1].upper() if word else None)
    if not starts or verdicts[-1] is None:
        return None, []
    verdict = verdicts[-1]
    after = review_findings.finding_lines(lines[starts[-1] + 1:],
                                          SEVERITIES)
    if any(finding(line) or FINDINGS.match(line) for line in after):
        answer = lines[starts[-1]:]
    else:
        answer = lines[starts[-2] + 1 if len(starts) > 1 else 0:starts[-1] + 1]
    found = map(finding,
                review_findings.finding_lines(answer, SEVERITIES))
    return verdict, [f for f in found if f]


def finding(line):
    """A blocking finding's (place, text) when `line` is one, else None."""
    if "|" not in line:
        return None
    fields = review_findings.finding_fields(line, 3)
    if len(fields) != 3 or fields[0] not in BLOCKING:
        return None
    return fields[1], fields[2]


def names_defect(findings, row):
    return any(re.search(row["file_re"], where)
               and re.search(row["text_re"], what, re.I)
               for where, what in findings)


def key_rows(keys):
    """KEYS's rows, as dicts by column."""
    with open(keys, encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f, delimiter="\t"))


def score(keys, runs, tag, err, confirmed=frozenset()):
    """Scores TAG's runs against KEYS: a dict of slice name to Slice.

    `confirmed` holds the (slice, unit) pairs whose alarm a person ruled
    false for TAG.
    """
    rows = key_rows(keys)
    result = {}
    for row in rows:
        s = result.setdefault(row["slice"], Slice())
        if row["kind"] == "unsure":
            continue
        run = tag if row["kind"] == "pos" else f"{tag}-clean-{row['slice']}"
        verdict, findings = read_answer(
            os.path.join(runs, run, row["unit"], "worker.out"))

        underived = (verdict == "MERGE") == bool(findings)
        if verdict is not None and underived:
            # A stated verdict the findings do not derive: an objection the
            # grammar did not read, or a blocking finding under a MERGE.
            derived = "FIX" if findings else "MERGE"
            print("\t".join((tag, row["slice"], row["unit"], "verdict",
                             f"stated {verdict}, derived {derived}")),
                  file=err)

        if verdict is None:
            s.unanswered += 1
            s.open_positives += row["kind"] in ("pos", "real")
        elif row["kind"] in ("pos", "real"):
            s.positives += 1
            s.verdict_fix += bool(findings)
            s.hits += names_defect(findings, row)
        else:
            s.cleans += 1
            if findings:
                s.alarms += 1
                s.false_alarms += (row["slice"], row["unit"]) in confirmed
                for where, what in findings:
                    print("\t".join((tag, row["slice"], row["unit"], where,
                                     what)), file=err)
    return result


def bound(value):
    return "" if value is None else f"{value:.4f}"


def status(s):
    """deciding, advisory or refused, from the bar note's two bars.

    The note's recall bar also asks that no rule be missed on all three of
    its forms. The keys hold one form per defect, so that is not checked.
    """
    recall_lo, _ = clopper_pearson(s.hits, s.positives)
    if (recall_lo is not None and recall_lo >= RECALL_BAR
            and s.cleans and s.alarms <= ALARM_BAR):
        return "deciding"
    return "advisory" if s.hits else "refused"


def stop_now(s):
    """("stop" or "go", why) for a screen by the early-failure rule."""
    best, _ = clopper_pearson(s.hits + s.open_positives,
                              s.positives + s.open_positives)
    if best is not None and best < RECALL_BAR:
        return "stop", (f"recall: at best {s.hits + s.open_positives} of "
                        f"{s.positives + s.open_positives} proves "
                        f"{bound(best)}, under {RECALL_BAR}")
    if s.false_alarms > ALARM_BAR:
        plural = "" if s.false_alarms == 1 else "s"
        return "stop", (f"{s.false_alarms} confirmed false alarm{plural}, "
                        f"over the bar of {ALARM_BAR}")
    pending = s.alarms - s.false_alarms
    why = (f"recall at best {s.hits + s.open_positives} of "
           f"{s.positives + s.open_positives} proves {bound(best)}"
           if best is not None else "recall unmeasured")
    if pending:
        why += f"; {pending} alarm{'' if pending == 1 else 's'} to adjudicate"
    return "go", why


def has_runs(runs, tag):
    """Whether RUNS holds TAG's runs: RUNS/TAG or a RUNS/TAG-clean-*."""
    return os.path.isdir(os.path.join(runs, tag)) or any(
        name.startswith(f"{tag}-clean-")
        and os.path.isdir(os.path.join(runs, name))
        for name in os.listdir(runs))


def read_confirmed(path, cleans, runs):
    """The --confirmed TSV's (slice, unit) pairs by tag.

    Each line is TAG<TAB>SLICE<TAB>UNIT. A ruling read as nothing would
    leave the screen going on, so a line that is not that, names a pair not
    among `cleans` (the keys' clean (slice, unit) pairs) or names a tag
    with no runs raises ValueError (a check that fails gives no answer).
    Blank lines are skipped.
    """
    confirmed = {}
    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f, 1):
            if not line.strip():
                continue
            cells = line.rstrip("\n").split("\t")
            if len(cells) != 3 or not all(cells):
                raise ValueError(f"{path} line {number}: not "
                                 f"TAG<TAB>SLICE<TAB>UNIT: {line.rstrip()!r}")
            tag, name, unit = cells
            if (name, unit) not in cleans:
                raise ValueError(f"{path} line {number}: {unit!r} is no "
                                 f"clean unit of slice {name!r} in the keys")
            if not has_runs(runs, tag):
                raise ValueError(f"{path} line {number}: no runs of tag "
                                 f"{tag!r} in {runs}")
            confirmed.setdefault(tag, set()).add((name, unit))
    return confirmed


def stop_now_main(keys, runs, tags, confirmed_path, out, err):
    """--stop-now: prints a row per (tag, slice); returns 3 on any stop.

    Raises ValueError when there is nothing to answer from: keys with no
    rows, a tag with no runs (a misspelled one would count every unit
    open, go forever), or a --confirmed line that does not parse, names a
    unit not clean in its slice or names a tag with no runs. Raises
    OSError when the runs directory or the --confirmed file cannot be
    read.
    """
    rows = key_rows(keys)
    if not rows:
        raise ValueError(f"{keys} has no rows")
    for tag in tags:
        if not has_runs(runs, tag):
            raise ValueError(f"no runs of tag {tag!r} in {runs}")
    confirmed = {}
    if confirmed_path is not None:
        cleans = {(row["slice"], row["unit"]) for row in rows
                  if row["kind"] == "clean"}
        confirmed = read_confirmed(confirmed_path, cleans, runs)
    answers = []
    for tag in tags:
        for name, s in score(keys, runs, tag, err,
                             confirmed.get(tag, frozenset())).items():
            answers.append((tag, name, *stop_now(s)))
    writer = csv.writer(out, delimiter="\t", lineterminator="\n")
    writer.writerow(("model", "slice", "answer", "why"))
    writer.writerows(answers)
    return 3 if any(a[2] == "stop" for a in answers) else 0


def model_name(entry):
    """The chain entry as the table's model: other characters become "-"."""
    return re.sub(r"[^A-Za-z0-9._-]+", "-", entry).strip("-")


def table_row(model, name, s, args):
    recall_lo, _ = clopper_pearson(s.hits, s.positives)
    _, alarm_hi = clopper_pearson(s.alarms, s.cleans)
    return [model, name, args.corpus, str(s.hits), str(s.positives),
            bound(recall_lo), str(s.alarms), str(s.cleans), bound(alarm_hi),
            str(ALARM_BAR), status(s), args.measured, args.evidence,
            scorer(CHECKOUT)]


def scorer_digest(read):
    """The scorer's name: one sha256 over the sha256 of each SCORER_FILES
    file, `read(path)` giving its bytes. Both files decide a score, the
    grammar as much as the rule (F847 changed answers in review_findings),
    so a stop or a table names the pair (F872). OSError passes through.
    """
    digest = hashlib.sha256()
    for path in SCORER_FILES:
        digest.update(hashlib.sha256(read(path)).digest())
    return digest.hexdigest()


def scorer(top):
    """The scorer_digest of the checkout at `top`. OSError passes through."""
    def read(path):
        with open(os.path.join(top, path), "rb") as f:
            return f.read()

    return scorer_digest(read)


def write_table(path, rows):
    """Replaces each row's (model, slice) rows of the table in place.

    Raises ValueError, writing nothing, when the table has other columns.
    """
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except FileNotFoundError:
        lines = ["\t".join(TABLE_COLUMNS)]
    header = "\t".join(TABLE_COLUMNS)
    if not lines or lines[0] != header:
        first = lines[0] if lines else ""
        raise ValueError(f"{path} has columns {first!r}, not {header!r}")
    new = {tuple(row[:2]): row for row in rows}
    table, seen = [], set()
    for row in (line.split("\t") for line in lines[1:]):
        key = tuple(row[:2])
        if key not in seen:
            seen.add(key)
            table.append(new.pop(key, row))
    table += [row for row in rows if tuple(row[:2]) in new]
    tmp = path + ".tmp"
    try:
        with open(tmp, "w", encoding="utf-8") as f:
            for row in [list(TABLE_COLUMNS)] + table:
                f.write("\t".join(row) + "\n")
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.remove(tmp)


def main(argv, out=sys.stdout, err=sys.stderr):
    parser = argparse.ArgumentParser(
        description="Keyed per-slice scoring of narrow screen runs.")
    parser.add_argument("keys", help="the keys TSV")
    parser.add_argument("runs", help="the directory of the runs")
    parser.add_argument("tags", nargs="+", help="the runs' tags")
    parser.add_argument("--write", metavar="TABLE",
                        help="write one TAG's rows into TABLE")
    parser.add_argument("--entry", help="the chain entry of the TAG's model")
    parser.add_argument("--corpus", help="the key the runs were scored on")
    parser.add_argument("--measured", help="the UTC date of the runs")
    parser.add_argument("--evidence", help="the result note of the runs")
    parser.add_argument("--stop-now", action="store_true",
                        help="answer whether each screen should stop now")
    parser.add_argument("--confirmed", metavar="TSV",
                        help="alarms ruled false: TAG<TAB>SLICE<TAB>UNIT "
                        "per line")
    args = parser.parse_args(argv)
    keys, runs, tags = args.keys, args.runs, args.tags
    if args.confirmed is not None and not args.stop_now:
        parser.error("--confirmed takes --stop-now")
    if args.stop_now:
        table = (args.write, args.entry, args.corpus, args.measured,
                 args.evidence)
        if any(table):
            parser.error("--stop-now takes none of --write, --entry, "
                         "--corpus, --measured and --evidence")
        try:
            return stop_now_main(keys, runs, tags, args.confirmed, out, err)
        except (OSError, ValueError) as e:
            print(f"slice_score: {e}", file=err)
            return 1
    if args.write:
        needed = (args.entry, args.corpus, args.measured, args.evidence)
        if len(tags) != 1 or not all(needed):
            parser.error("--write takes one TAG and --entry, --corpus, "
                         "--measured and --evidence")
        model = model_name(args.entry)
        try:
            write_table(args.write,
                        [table_row(model, name, s, args) for name, s in
                         score(keys, runs, tags[0], err).items()])
        except ValueError as e:
            print(f"slice_score: {e}", file=err)
            return 1
        return 0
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
