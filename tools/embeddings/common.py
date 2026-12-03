# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Paths and small helpers shared by the embeddings benchmark (step 25.27-exp).

The tools run under `bazel run`, so the workspace is
BUILD_WORKSPACE_DIRECTORY: they read the repository's files there and write
under the note's directory.
"""

import json
import os
import textwrap

NOTE_DIR = "docs/plan/notes/embeddings-benchmark-2026-10-24"


def workspace():
    """Returns the checkout `bazel run` was started in."""
    return os.environ["BUILD_WORKSPACE_DIRECTORY"]


def path_in_workspace(*parts):
    return os.path.join(workspace(), *parts)


def data_path(name):
    """Returns the path of an input file committed beside the note."""
    return path_in_workspace(NOTE_DIR, "data", name)


def results_path(name):
    """Returns the path of a result file the benchmark regenerates."""
    path = path_in_workspace(NOTE_DIR, "results", name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    return path


def read_text(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def write_json(path, value):
    with open(path, "w", encoding="utf-8") as f:
        json.dump(value, f, indent=1, sort_keys=True)
        f.write("\n")


def write_or_remove(path, text):
    """Writes `text` to `path`, or removes the file when `text` is blank, so
    a clean run leaves no empty file behind."""
    if text.strip():
        with open(path, "w", encoding="utf-8") as f:
            f.write(text if text.endswith("\n") else text + "\n")
    elif os.path.exists(path):
        os.remove(path)


def read_tsv(path):
    """Returns the rows of a tab-separated file as lists, skipping comments
    (lines starting with '#') and blank lines."""
    rows = []
    for line in read_text(path).splitlines():
        if line.strip() and not line.startswith("#"):
            rows.append(line.split("\t"))
    return rows


def para(text):
    """Returns `text` as a Markdown paragraph wrapped to 80 columns."""
    return textwrap.fill(text, 80, break_long_words=False,
                         break_on_hyphens=False)


def md_table(header, rows):
    """Returns a GitHub-flavoured Markdown table."""
    lines = ["| " + " | ".join(header) + " |",
             "|" + "|".join("---" for _ in header) + "|"]
    for row in rows:
        lines.append("| " + " | ".join(str(c) for c in row) + " |")
    return "\n".join(lines)
