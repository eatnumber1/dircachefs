# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Select cited live briefs for the checked-in effort state."""

import argparse
import csv
import os
from pathlib import Path
import re
import subprocess
import sys

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import followups  # noqa: E402


def git(repo, *args):
    """Reads the supplied repository, never the main checkout implicitly."""
    return subprocess.run(
        ["git", "-C", str(repo), *args], capture_output=True, text=True,
        check=True).stdout


def owners(repo):
    """Reads the effort index's transitional foreman-number mapping."""
    # This Markdown table has no structured companion; do not infer ownership
    # from historical prompts, whose old assignments can now be wrong.
    text = (repo / "docs/plan/efforts/README.md").read_text(encoding="utf-8")
    return {name: (owner, number) for name, owner, number in re.findall(
        r"\| ([\w-]+) \| (\w+) \(was foreman-(\d+)[^|]*\|", text)}


def open_rows(repo):
    """The open followups rows, one file each under docs/plan/followups/.
    A missing directory or a malformed row raises: rows that cannot be read
    are no answer, never "no open row" (docs/rules/process/fail-no-answer.md).
    """
    path = repo / followups.FOLLOWUPS_DIR_PATH
    files = followups.read_dir(str(path))
    if files is None:
        raise FileNotFoundError(2, "No such directory", str(path))
    rows, problems = followups.parse_files(files)
    if problems:
        raise ValueError("followups: " + "; ".join(problems))
    return {row["id"]: row for row in rows
            if row["status"].lower().startswith(("open", "reopened"))}


def unmerged_branches(repo, base):
    """Uses Git ancestry, excluding archived keep/backup refs."""
    git(repo, "rev-parse", "--verify", base)
    refs = git(repo, "for-each-ref", "--format=%(refname)",
               "--no-merged=" + base, "refs/heads", "refs/remotes")
    return {ref.removeprefix("refs/heads/").removeprefix(
        "refs/remotes/origin/") for ref in refs.splitlines()
            if "/keep" not in ref and "/backup" not in ref}


def cited(text, name):
    return re.search(r"(?<![\w.-])" + re.escape(name) + r"(?![\w-]|\.[\w])",
                     text) is not None


def collect(repo, prompts, handoffs, base="origin/main"):
    """Returns effort -> (owner, handoff, [(source, reasons)]), read-only.

    A candidate must be cited by its effort index or owner's handoff. Its
    filename identifies its F job, not incidental F numbers in instructions.
    Named jobs use live-brief-jobs.tsv, an explicit alias table reviewed with
    the effort state. Non-F jobs can also name an extant unmerged branch.
    Missing refs cannot prove liveness; open rows can. No network is used.
    """
    mapping = owners(repo)
    rows = open_rows(repo)
    branches = unmerged_branches(repo, base)
    aliases = {}
    alias_file = repo / "docs/plan/efforts/live-brief-jobs.tsv"
    if alias_file.exists():
        with alias_file.open(encoding="utf-8") as stream:
            for row in csv.DictReader(stream, delimiter="\t"):
                aliases[(row["effort"], row["brief"])] = row["job"]
    result = {}
    for effort in sorted((repo / "docs/plan/efforts").iterdir()):
        if not effort.is_dir() or effort.name not in mapping:
            continue  # not in the README mapping; cold_boot_test.py
            # backstops every effort dir without a brief.md
        owner, number = mapping[effort.name]
        handoff = handoffs / f"foreman-{number}.handoff.md"
        context = handoff.read_text(encoding="utf-8")
        context += "\n" + "\n".join(
            name for (effort_name, name) in aliases
            if effort_name == effort.name)
        for name in ("AGENTS.md", "README.md"):
            if (effort / name).is_file():
                context += "\n" + (effort / name).read_text(encoding="utf-8")
        # Follow prompt-to-prompt citations too: a resume brief alone is not
        # enough when it explicitly says to follow the original specification.
        pending = list(sorted(prompts.glob("*.md")))
        referenced = set()
        while pending:
            found = [p for p in pending if cited(context, p.name)]
            if not found:
                break
            for prompt in found:
                referenced.add(prompt)
                context += "\n" + prompt.read_text(encoding="utf-8")
                pending.remove(prompt)
        selected = []
        for prompt in sorted(prompts.glob("*.md")):
            if prompt.is_symlink():
                raise ValueError(f"symlink prompt: {prompt.name}")
            if prompt not in referenced:
                continue
            reasons = []
            match = re.match(r"(F\d+)(?!\d)", prompt.stem, re.IGNORECASE)
            job = aliases.get((effort.name, prompt.name),
                              match[1].upper() if match else "")
            if job in rows:
                row = rows[job]
                if (owner in row["owner"] or effort.name in row["owner"]
                        or f"foreman-{number}" in row["owner"]):
                    reasons.append("open:" + row["id"])
            text = prompt.read_text(encoding="utf-8")
            for branch in sorted(branches):
                if cited(text, branch):
                    reasons.append("unmerged:" + branch)
            if reasons:
                selected.append((prompt, reasons))
        result[effort.name] = (owner, handoff, selected)
    return result


def sanitize(text):
    """Produces a portable, verbatim copy and a value-free audit of removals.

    Keyword hits alone are not credentials (kernel keys and token counts are
    ordinary prose). Credential assignments, emails and blind-key references
    are removed as whole lines. Other keyword hits are reported for review.
    """
    output = []
    audit = []
    for number, line in enumerate(text.splitlines(), 1):
        if re.search(
                r"screen-keys|dcfs-trial-keys|cloudflare\.toml|"
                r"Bearer\s+\S+|sk-[A-Za-z0-9_-]+|"
                r"[\w.+-]+@[\w.-]+\.[A-Za-z]+|"
                r"(?:token|secret|password|api[_ -]?key|account[_ -]?id)"
                r"\s*[=:]\s*\S+", line, re.IGNORECASE):
            output.append("[Sensitive or blind-key reference omitted.]")
            audit.append(f"{number}: sensitive line omitted")
            continue
        portable = re.sub(r"(?:/home/[^/\s`'\"]+|~)/Sources/dircachefs",
                          "$REPO", line)
        portable = re.sub(r"(?:/home/[^/\s`'\"]+|~)/\.cache/dcfs",
                          "$LOCAL_CACHE", portable)
        portable = re.sub(r"/home/[^\s`'\";,)]+", "$LOCAL_PATH", portable)
        if portable != line:
            audit.append(f"{number}: private path made portable")
        if re.search(r"token|key|secret|password|@|Bearer|sk-", portable,
                     re.IGNORECASE):
            audit.append(f"{number}: keyword hit; review sanitized copy")
        output.append(portable)
    return "\n".join(output) + "\n", audit


def fenced(body):
    """The text in a fenced block longer than any backtick run inside it, so
    the copy is verbatim and Markdown prose checks leave it alone."""
    longest = max([len(run) for run in re.findall(r"`+", body)] + [2])
    fence = "`" * (longest + 1)
    return f"{fence}text\n{body}{fence}\n"


def copy_selected(repo, selected):
    """Copies sanitized state, never removing or modifying the input cache.

    Existing different destination content is refused rather than overwritten.
    Every source is read and sanitized before any destination is written.
    """
    planned = []
    for effort, (_, _, briefs) in selected.items():
        directory = repo / "docs/plan/efforts" / effort
        if not briefs:
            planned.append((directory / "briefs/.gitkeep", "", []))
        for source, _ in briefs:
            body, audit = sanitize(source.read_text(encoding="utf-8"))
            planned.append((directory / "briefs" / source.name,
                            f"# {source.name}\n\nVerbatim copy of a live "
                            f"brief.\n\n{fenced(body)}", audit))
    copies = []
    for destination, clean, audit in planned:
        if destination.is_symlink():
            raise ValueError(f"symlink destination: {destination}")
        if destination.exists() and destination.read_text() != clean:
            raise ValueError(f"different destination exists: {destination}")
        copies.append((destination, clean, audit))
    for destination, clean, audit in copies:
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_text(clean, encoding="utf-8")
        for finding in audit:
            print(f"{destination.relative_to(repo)}:{finding}", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path.cwd())
    parser.add_argument("--prompts-dir", type=Path,
                        default=Path.home() / ".cache/dcfs/foreman-prompts")
    parser.add_argument("--handoffs-dir", type=Path,
                        default=Path.home() / ".cache/dcfs")
    parser.add_argument("--base", default="origin/main")
    parser.add_argument("--copy", action="store_true")
    args = parser.parse_args()
    try:
        selected = collect(args.repo, args.prompts_dir, args.handoffs_dir,
                           args.base)
        for effort, (owner, _, briefs) in selected.items():
            print(f"{effort}\t{owner}\t{len(briefs)} live")
            for source, reasons in briefs:
                print(f"  {source.name}\t{','.join(reasons)}")
        if args.copy:
            copy_selected(args.repo, selected)
    except (OSError, ValueError, KeyError,
            subprocess.CalledProcessError) as exc:
        parser.exit(1, f"live_briefs: {exc}\n")


if __name__ == "__main__":
    main()
