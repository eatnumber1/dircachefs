#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generated harness measurements report.

Generates a Markdown report from dispatch_ledger.tsv (in $DCFS_DASHBOARD_DIR)
and docs/plan/review-findings.tsv:
1. First-review acceptance rate and rounds per step, by agent type, by model,
   by brief shape, and by slice size.
2. Findings by category over time (per ISO week) and share with
   mechanizable=checked.
3. Tokens per merged line (ledger tokens / squashed commit numstat).
4. Percent of each pool's weekly quota spent per merged step: the Claude,
   Gemini, Gemini 4 Argon, agy Claude/GPT and OpenCode Go weeks, converted
   by quota_share.py (the dashboard's conversion) from the ledger and the
   quota readings in $DCFS_DASHBOARD_DIR and foreman's runs.
5. Data quality section counting malformed rows and empty fields.
"""

import argparse
import collections
import dataclasses
import datetime
import os
import subprocess
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard  # noqa: E402
import dashboard_base as base  # noqa: E402
import quota_share  # noqa: E402

QUOTA_NO_READING = (
    "A pool or week with no reading is unmeasured, never 0; a step with no "
    "row in a pool shows `-` there. A merged step is one with a ledger row "
    "whose verdict says merged, or that has a commit on main whose subject "
    "starts with its number; its rows are its own and those that name it "
    "as `parent=`. A step belongs to the week of its newest row in the pool."
)


def find_repo_root(root_arg=None, environ=None):
    """Resolves the repository root directory with precedence rules."""
    if root_arg:
        return os.path.abspath(root_arg)
    if environ is None:
        environ = os.environ
    if "BUILD_WORKSPACE_DIRECTORY" in environ and environ[
        "BUILD_WORKSPACE_DIRECTORY"
    ]:
        return os.path.abspath(environ["BUILD_WORKSPACE_DIRECTORY"])
    if "DCFS_MAIN_REPO" in environ and environ["DCFS_MAIN_REPO"]:
        return os.path.abspath(environ["DCFS_MAIN_REPO"])
    try:
        out = subprocess.check_output(
            ["git", "rev-parse", "--show-toplevel"],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
        if out:
            return os.path.abspath(out)
    except (subprocess.SubprocessError, OSError):
        pass
    return os.path.abspath(".")


def parse_iso_week(date_str):
    """Converts a date string into ISO week format YYYY-Www."""
    clean = date_str.strip().split("T")[0]
    d = datetime.date.fromisoformat(clean)
    year, week, _ = d.isocalendar()
    return f"{year}-W{week:02d}"


def git_all_lines_merged(repo_root):
    """Maps step -> lines merged from commits whose subject starts with STEP:

    Runs a single git log --numstat pass in the repository root, and in no
    repository above it: git does not search above GIT_CEILING_DIRECTORIES
    (git(1), "Environment Variables", https://git-scm.com/docs/git), and the
    root is a checkout's top level, so its parent is the ceiling.
    """
    merged_map = {}
    # The caller's own ceilings stay (a colon-separated list).
    ceiling = os.pathsep.join(filter(None, (
        os.environ.get("GIT_CEILING_DIRECTORIES"),
        os.path.dirname(os.path.abspath(repo_root)))))
    try:
        proc = subprocess.run(
            [
                "git",
                "-C",
                repo_root,
                "log",
                "--numstat",
                "--format=commit %H %s",
                "--grep=: ",
            ],
            capture_output=True,
            text=True,
            check=True,
            env=dict(os.environ, GIT_CEILING_DIRECTORIES=ceiling),
        )
    except (subprocess.SubprocessError, OSError):
        return merged_map

    current_step = None
    for line in proc.stdout.splitlines():
        if line.startswith("commit "):
            parts = line.split(" ", 2)
            if len(parts) >= 3:
                subject = parts[2].strip()
                if ": " in subject:
                    prefix = subject.split(": ", 1)[0].strip()
                    current_step = prefix
                    if current_step not in merged_map:
                        merged_map[current_step] = 0
                else:
                    current_step = None
            else:
                current_step = None
            continue

        if current_step:
            parts = line.split("\t")
            if len(parts) == 3 and parts[0].isdigit() and parts[1].isdigit():
                lines_changed = int(parts[0]) + int(parts[1])
                merged_map[current_step] += lines_changed
    return merged_map


def quota_lines(repo_root, ledger_rows, landed, environ, stderr):
    """The Markdown lines of the quota percent per merged step section."""
    env = dataclasses.replace(
        dashboard.Env.from_environ(environ), main_repo=repo_root,
        stderr=stderr, read_meters=False)
    notes = []
    try:
        data = dashboard.share_data(
            env, {"errors": []}, ledger_rows, notes, landed
        )
    except dashboard.COLLECT_ERRORS as e:
        notes.append(f"quota readings could not be read: {e}")
        data = {"pools": [], "steps": []}

    lines = ["## 4. Quota percent per merged step", "", QUOTA_NO_READING, ""]
    lines.append("### Per merged step")
    lines.append("")
    lines.append("| Step | " + " | ".join(quota_share.POOLS) + " |")
    lines.append("|:---" + "|---:" * len(quota_share.POOLS) + "|")
    for st in data["steps"]:
        cells = [
            quota_share.cell_text(st["pools"][pool]) if pool in st["pools"]
            else "-" for pool in quota_share.POOLS
        ]
        lines.append(f"| {st['step']} | " + " | ".join(cells) + " |")
    if not data["steps"]:
        lines.append("| (none) |" + " - |" * len(quota_share.POOLS))
    lines.append("")

    lines.append("### Weekly")
    lines.append("")
    lines.append(
        "| Pool | Week to | Peak % | Tokens | % per million tokens | "
        "Measured steps | Unmeasured steps | Mean % per measured step |"
    )
    lines.append("|:---|:---|---:|---:|---:|---:|---:|---:|")
    weekly_rows = 0
    for pool in data["pools"]:
        for week in pool["weeks"]:
            peak = week["peak_pct"]
            if week["pct_per_mtok"] is not None:
                rate = quota_share.number_text(week["pct_per_mtok"])
            else:
                rate = "unmeasured" if peak is None else "no tokens"
            mean = "-" if week["mean_pct"] is None else (
                quota_share.number_text(week["mean_pct"])
            )
            lines.append(
                f"| {pool['pool']} | {week['resets']} | "
                f"{'unmeasured' if peak is None else f'{peak:g}'} | "
                f"{week['tokens']} | {rate} | {week['measured']} | "
                f"{week['unmeasured']} | {mean} |"
            )
            weekly_rows += 1
    if not weekly_rows:
        lines.append("| (none) | - | - | - | - | - | - | - |")
    lines.append("")

    for note in notes + dashboard.SHARE_NOTES:
        lines.append(f"- {note}")
    lines.append("")
    return lines


def generate_report(repo_root, stderr=sys.stderr, environ=None):
    """Generates the Markdown report text and returns (report_text, quality)."""
    ledger_path = dashboard.Env.from_environ(
        os.environ if environ is None else environ
    ).ledger_path()
    findings_path = os.path.join(
        repo_root, "docs", "plan", "review-findings.tsv"
    )

    malformed_counts = {"dispatch-ledger.tsv": 0, "review-findings.tsv": 0}

    def on_bad_row(name, lineno, line, got, want):
        malformed_counts[name] = malformed_counts.get(name, 0) + 1
        stderr.write(
            f"{name} line {lineno}: malformed field count (got {got}, "
            f"want {want})\n"
        )

    ledger_rows = []
    if os.path.exists(ledger_path):
        with open(ledger_path, "r", encoding="utf-8") as f:
            text = f.read()
        ledger_rows = base.parse_ledger(text, on_bad_row=on_bad_row)

    findings_rows = []
    if os.path.exists(findings_path):
        with open(findings_path, "r", encoding="utf-8") as f:
            text = f.read()
        findings_rows = base.parse_findings(text, on_bad_row=on_bad_row)

    # Count empty rounds and tokens across all parsed ledger rows.
    empty_rounds_count = sum(
        1 for r in ledger_rows if not r.get("rounds", "").strip()
    )
    empty_tokens_count = sum(
        1 for r in ledger_rows if not r.get("tokens", "").strip()
    )

    # 1. Acceptance rate and rounds per step.
    by_step = collections.defaultdict(list)
    for r in ledger_rows:
        step = r.get("step", "").strip()
        if step:
            by_step[step].append(r)

    step_info = {}
    for step, rows in by_step.items():
        rounds_vals = [
            int(r["rounds"].strip())
            for r in rows
            if r.get("rounds", "").strip().isdigit()
        ]
        blockers_vals = [
            int(r["blockers"].strip())
            for r in rows
            if r.get("blockers", "").strip().isdigit()
        ]
        if rounds_vals:
            step_rounds = max(rounds_vals)
            has_blocker = any(b > 0 for b in blockers_vals)
            accepted = step_rounds <= 1 and not has_blocker
        else:
            step_rounds = None
            accepted = None

        agents = {
            r["agent"].strip() for r in rows if r.get("agent", "").strip()
        }
        models = {
            base.model_name(r["model"].strip())
            for r in rows
            if r.get("model", "").strip()
        }
        step_info[step] = {
            "rounds": step_rounds,
            "accepted": accepted,
            "agents": agents,
            "models": models,
        }

    def group_metrics(dimension_key):
        groups = collections.defaultdict(list)
        for step, info in step_info.items():
            for val in info[dimension_key]:
                groups[val].append(step)

        rows_out = []
        for val in sorted(groups.keys()):
            steps = groups[val]
            total_steps = len(steps)
            known = [s for s in steps if step_info[s]["rounds"] is not None]
            accepted = [s for s in known if step_info[s]["accepted"]]
            if known:
                rate_str = f"{len(accepted) / len(known) * 100:.1f}%"
                avg_rounds = sum(step_info[s]["rounds"] for s in known) / len(
                    known
                )
                rounds_str = f"{avg_rounds:.1f}"
            else:
                rate_str = "-"
                rounds_str = "-"
            rows_out.append(
                f"| {val} | {total_steps} | {len(known)} | {len(accepted)} | "
                f"{rate_str} | {rounds_str} |"
            )
        return rows_out

    lines = ["# Harness measurements report", ""]
    lines.append("## 1. Acceptance rate and rounds")
    lines.append("")
    lines.append("### By agent type")
    lines.append("")
    lines.append(
        "| Agent | Steps | With rounds recorded | Accepted at first "
        "review | Acceptance rate | Rounds / step |"
    )
    lines.append("|:---|---:|---:|---:|---:|---:|")
    agent_rows = group_metrics("agents")
    if agent_rows:
        lines.extend(agent_rows)
    else:
        lines.append("| (none) | 0 | 0 | 0 | - | - |")
    lines.append("")

    lines.append("### By model")
    lines.append("")
    lines.append(
        "| Model | Steps | With rounds recorded | Accepted at first "
        "review | Acceptance rate | Rounds / step |"
    )
    lines.append("|:---|---:|---:|---:|---:|---:|")
    model_rows = group_metrics("models")
    if model_rows:
        lines.extend(model_rows)
    else:
        lines.append("| (none) | 0 | 0 | 0 | - | - |")
    lines.append("")

    lines.append("### By brief shape")
    lines.append("")
    lines.append(
        "Brief shape: missing column `brief_shape` in dispatch-ledger.tsv; "
        "recording it would take logging the brief shape (e.g. prompt "
        "template, instruction format) at dispatch."
    )
    lines.append("")

    lines.append("### By slice size")
    lines.append("")
    lines.append(
        "Slice size: missing column `slice_size` in dispatch-ledger.tsv; "
        "recording it would take logging lines changed per slice at "
        "dispatch/completion."
    )
    lines.append("")

    # 2. Findings by category over time.
    lines.append("## 2. Findings by category over time")
    lines.append("")

    by_week = collections.defaultdict(
        lambda: {"categories": collections.Counter(), "total": 0, "checked": 0}
    )
    all_categories = set()

    for r in findings_rows:
        severity = r.get("severity", "").strip().lower()
        if severity == "none":
            continue
        category = r.get("category", "").strip()
        if not category or category.lower() in ("none", "clean-review"):
            continue
        date_str = r.get("date", "").strip()
        if not date_str:
            continue
        try:
            week = parse_iso_week(date_str)
        except ValueError:
            continue
        is_checked = r.get("mechanizable", "").strip().lower() == "checked"
        by_week[week]["categories"][category] += 1
        by_week[week]["total"] += 1
        if is_checked:
            by_week[week]["checked"] += 1
        all_categories.add(category)

    sorted_weeks = sorted(by_week.keys())
    sorted_cats = sorted(all_categories)

    if sorted_weeks:
        cat_headers = " | ".join(sorted_cats)
        header_line = (
            f"| Week | {cat_headers} | Total | Checked | Checked share |"
            if sorted_cats
            else "| Week | Total | Checked | Checked share |"
        )
        sep_cols = ["|:---"] + ["---:"] * (len(sorted_cats) + 3)
        sep_line = " | ".join(sep_cols) + " |"
        lines.append(header_line)
        lines.append(sep_line)
        for week in sorted_weeks:
            w_data = by_week[week]
            cat_counts = [
                str(w_data["categories"].get(c, 0)) for c in sorted_cats
            ]
            tot = w_data["total"]
            chk = w_data["checked"]
            share_str = f"{chk / tot * 100:.1f}%" if tot > 0 else "0.0%"
            row_items = [week] + cat_counts + [str(tot), str(chk), share_str]
            lines.append("| " + " | ".join(row_items) + " |")
    else:
        lines.append("No review findings recorded.")
    lines.append("")

    # 3. Tokens per merged line.
    lines.append("## 3. Tokens per merged line")
    lines.append("")
    lines.append("| Step | Tokens | Lines merged | Tokens / line |")
    lines.append("|:---|---:|---:|---:|")

    all_merged = git_all_lines_merged(repo_root)

    sorted_steps = sorted(by_step.keys())
    if sorted_steps:
        for step in sorted_steps:
            rows = by_step[step]
            missing_tokens = sum(
                1 for r in rows if not r.get("tokens", "").strip()
            )
            if missing_tokens > 0:
                tokens_val = None
                tokens_str = f"unknown ({missing_tokens} missing)"
            else:
                tokens_val = sum(
                    int(r["tokens"].strip())
                    for r in rows
                    if r.get("tokens", "").strip().isdigit()
                )
                tokens_str = str(tokens_val)

            merged_lines = all_merged.get(step)
            if merged_lines is None:
                lines_str = "not merged"
            else:
                lines_str = str(merged_lines)

            if tokens_val is not None and merged_lines is not None:
                if merged_lines > 0:
                    ratio = tokens_val / merged_lines
                    ratio_str = f"{ratio:.1f}"
                else:
                    ratio_str = "-"
            else:
                ratio_str = "-"

            lines.append(
                f"| {step} | {tokens_str} | {lines_str} | {ratio_str} |"
            )
    else:
        lines.append("| (none) | - | - | - |")
    lines.append("")

    landed = [s for s in all_merged if base.base_step(s) == s]
    lines.extend(
        quota_lines(
            repo_root,
            ledger_rows,
            landed,
            os.environ if environ is None else environ,
            stderr,
        )
    )

    # 5. Data quality.
    lines.append("## 5. Data quality")
    lines.append("")
    lines.append(
        f"- Malformed rows skipped in dispatch-ledger.tsv: "
        f"{malformed_counts.get('dispatch-ledger.tsv', 0)}"
    )
    lines.append(
        f"- Malformed rows skipped in review-findings.tsv: "
        f"{malformed_counts.get('review-findings.tsv', 0)}"
    )
    lines.append(
        f"- Rows with empty rounds in dispatch-ledger.tsv: {empty_rounds_count}"
    )
    lines.append(
        f"- Rows with empty tokens in dispatch-ledger.tsv: {empty_tokens_count}"
    )
    lines.append("")

    return "\n".join(lines), {
        "malformed_ledger": malformed_counts.get("dispatch-ledger.tsv", 0),
        "malformed_findings": malformed_counts.get("review-findings.tsv", 0),
        "empty_rounds": empty_rounds_count,
        "empty_tokens": empty_tokens_count,
    }


def main(argv):
    parser = argparse.ArgumentParser(
        description="Generates harness measurement report from plan TSVs."
    )
    parser.add_argument(
        "--root",
        help="Repository root directory override.",
        default=None,
    )
    parser.add_argument(
        "--out",
        help="Output file path (default: stdout).",
        default=None,
    )
    args = parser.parse_args(argv)

    repo_root = find_repo_root(args.root)
    report_text, _ = generate_report(repo_root, stderr=sys.stderr)

    if args.out:
        os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(report_text)
    else:
        sys.stdout.write(report_text)

    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
