# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Formats the tracked C and C++ files with the pinned clang-format.

`bazel run //tools:format` rewrites in place (clang-format -i) the files that
differ from the commit of main the branch began at, new ones that are not added
yet too: main's own are formatted, as the history gate runs
//tools:format_test. It takes every file if what formats them differs too
(FORMATTERS), if the checkout knows no origin/main, and with `-- --all`. All
1,155 files took over two minutes on a machine with a load of 45, where four
lanes did so at once (2026-12-24). `-- --check` changes nothing and exits 1
when a file would change (clang-format --dry-run -Werror); it looks at all.

The files are the C and C++ files git tracks minus the unmodified third-party
copies of tools/carried_copies.txt (a modified copy is ours and is formatted)
and the known-bad fixtures, as //tools:format_test sees them.
"""

import argparse
import os
import re
import subprocess
import sys

import repo_shape

# A known-bad fixture for //tools:format_test's self-check: not formatted on
# purpose, so it is never part of the list.
FIXTURE = "tools/format_bad_fixture.cc"

# clang-format's diagnostic for a file that would change: "path:line:col: ...".
DIAGNOSTIC = re.compile(r"^(.+?):\d+:\d+: (?:warning|error): ", re.MULTILINE)


def wanted(path):
    """Whether the formatter owns the tracked file at `path`."""
    if not path.endswith((".c", ".cc", ".h")):
        return False
    if path == FIXTURE:
        return False
    if path.startswith("tools/mutation/fixture"):
        return False
    # The known-bad clang-tidy and clang-query fixtures.
    if path.startswith("tools/style_matchers/") and path.endswith("_bad.cc"):
        return False
    return True


def tracked_files(root, listed=None):
    """The formatter's files: `listed` or else `git ls-files` under `root`,
    filtered. A check that runs where there is no git (Bazel's runfiles) is
    handed the list of C and C++ files it was declared."""
    if listed is None:
        listed = subprocess.run(
            ["git", "ls-files", "--", "*.c", "*.cc", "*.h"],
            cwd=root, capture_output=True, text=True,
            check=True).stdout.splitlines()
    carried = repo_shape.unmodified_copies(root)
    return [path for path in listed
            if wanted(path) and path not in carried]


# What decides how a file is formatted, or which are: a path, or a directory.
FORMATTERS = (".clang-format", "MODULE.bazel", "MODULE.bazel.lock",
              "third_party/llvm/", "tools/carried_copies.txt")


def changed_files(root):
    """Those of the formatter's files that a run has to look at (the module's
    docstring)."""
    def git(*args):
        return subprocess.run(["git", *args], cwd=root, capture_output=True,
                              text=True, check=False)
    # A lane's origin is a checkout on this disk, and nobody else refreshes its
    # origin/main; one that can't be read leaves the ref as it is.
    if os.path.isdir(git("remote", "get-url", "origin").stdout.strip()):
        git("fetch", "-q", "--no-tags", "origin",
            "+refs/heads/main:refs/remotes/origin/main")
    start = git("merge-base", "HEAD", "refs/remotes/origin/main")
    if start.returncode != 0:
        return tracked_files(root)
    # Against the files as they are, so what is staged or not is in it.
    diff = git("diff", "--name-only", "--no-renames", start.stdout.strip())
    new = git("ls-files", "--others", "--exclude-standard")
    if diff.returncode != 0 or new.returncode != 0:
        return tracked_files(root)
    changed = diff.stdout.splitlines() + new.stdout.splitlines()
    if any(path.startswith(FORMATTERS) for path in changed):
        return tracked_files(root)
    return tracked_files(root, sorted(
        path for path in set(changed)
        if os.path.exists(os.path.join(root, path))))


def check(clang_format, style, root, files):
    """(exit status, files that would change, diagnostics) of --dry-run."""
    proc = subprocess.run(
        [clang_format, "--style=file:" + style, "--dry-run", "-Werror"]
        + files,
        cwd=root, capture_output=True, text=True, check=False)
    bad = sorted(set(DIAGNOSTIC.findall(proc.stderr)))
    return proc.returncode, bad, proc.stderr


def fix(clang_format, style, root, files):
    """Rewrites `files` in place; returns clang-format's exit status."""
    return subprocess.run(
        [clang_format, "--style=file:" + style, "-i"] + files,
        cwd=root, check=False).returncode


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--root", default=os.environ.get(
        "BUILD_WORKSPACE_DIRECTORY", ""))
    parser.add_argument("--clang-format", required=True)
    parser.add_argument("--style", required=True)
    args = parser.parse_args(argv)
    clang_format = os.path.abspath(args.clang_format)
    style = os.path.abspath(args.style)
    root = os.path.abspath(args.root)
    if not args.check:
        files = tracked_files(root) if args.all else changed_files(root)
        print(f"format: {len(files)} files")
        return fix(clang_format, style, root, files) if files else 0
    files = tracked_files(root)
    rc, bad, diagnostics = check(clang_format, style, root, files)
    sys.stderr.write(diagnostics)
    print(f"{len(bad)} of {len(files)} files need formatting")
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
