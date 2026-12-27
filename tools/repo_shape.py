# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules (plan step 26.13).

Each function takes the root of a source tree and returns a list of problems
(empty: the rule holds):

- guest_limit_table: test/qemu/guest_limits.bzl's UNMEASURED equals the rows
  of test/qemu/guest_limits_unmeasured.txt (a list that only shrinks), no
  label is in it and in GUEST_LIMITS, and each class of GUEST_LIMITS has a
  guest limit of at least twice the longest run over the builds, and a row
  names the build (plain, asan, ubsan, coverage) that gave it (russ, 2026-12-19:
  "Limit class, sizes kept");
- xfstests_slow_shards: BUILD's per-backing counts match ceil(slow tests / 2),
  keeping two per-test limits inside the run budget;
- explicit_test_tier: every test target of a BUILD file, and every named
  test call in a .bzl file, sets a size and a timeout explicitly
  (docs/rules/style/test-tiers.md; Bazel fills a missing timeout from the
  size, so only the text tells), except the known ones counted per file in
  tools/repo_shape_test_tiers.txt, a list that only shrinks. A BUILD call
  of a macro that takes no size is not read (the test inside the macro
  is). Whether the tier fits the measured duration is not checked;
- style_findings_last: a BUILD file that declares a cc_library, cc_binary or
  cc_test, or a macro of a .bzl file that calls one (directly or through other
  macros, a load() alias or native.cc_test included), ends with
  `style_findings_here()`, as its last top-level statement, since the macro reads only the targets
  above it (tools/style_checks.bzl); a package of such targets with no call
  is listed in tools/repo_shape_style_uncovered.txt with its reason, a list
  that only shrinks (a listed package that has a call, or no such target, is
  stale; one listed as "C sources only" or "carried third-party code" has
  no C++ file of ours; the reason is one of those, "known-bad fixtures" or
  a sentence naming an existing followup row F123, and "known-bad
  fixtures" only for tools/style_matchers and tools/warnings), and every
  package with the call is in the args and data of //tools:style_checks_test
  and lies inside kOurPaths (the paths whose findings it judges),
  or is listed in tools/repo_shape_style_unjudged.txt with a followup row;
  a missing or unreadable test is a problem;
- waiting_loops: in Python, shell and C++ (*.py, *.sh, *.sh.tpl,
  the guest `init`, *.c, *.cc, *.h), a loop that sleeps or counts attempts is
  a timer or a retry budget (docs/style.md 1.11 and 1.12) and is reported
  unless it carries the approval comment ("retry loop approved, russ,
  YYYY-MM-DD: ...") or an "unknowable:" comment naming the source that shows
  the behaviour has no authoritative model, or, if it only sleeps, a
  "cannot signal:" comment saying what cannot signal; a sleep in a guest
  script that tools/repo_shape_sleeps.txt counts is that list's (it only
  shrinks) and is not reported again (step 25.99); the loops of the tree
  when the check was switched on are counted per file in
  tools/repo_shape_waiting_loops.txt, a list that only shrinks;
- formal_model_registry: every stateful or concurrent component listed in
  tools/repo_shape_models.txt names the formal/ model and the trace spec that
  cover it, both of which exist, the trace spec EXTENDing the model, and
  source paths that exist; a component without a model or a trace spec needs
  a `gap:` line with its reason, and a `gap:` line for a component that now
  has both is reported (the list only shrinks); a registry of no component is
  no answer (docs/rules/process/formal-model-everything.md);
- bazel_through_the_gate: a script or tool of tools/, .github/, test/ or
  bench/ (not a test file) that runs `bazel` or `bazelisk` otherwise than
  through tools/agents/bazel_gate.py is reported with its file and line,
  unless tools/repo_shape_bazel_clients.txt lists the file with a reason; a
  row for a file that runs no Bazel outside the gate is reported (the list
  only shrinks; docs/rules/process/parallelism-and-budget.md);
- one_copy_of_each_library: a library linked into or loaded by what we build
  has one provider (docs/rules/style/one-copy-of-each-library.md). Every pin
  of the module graph (MODULE.bazel.lock), MODULE.bazel, the toolchain's and
  the rootfs's Debian packages has a row in
  tools/repo_shape_libraries.txt, which names the library it supplies and
  says linked or outside (host tools and guest userlands are outside until we
  link against them); a library with more than one linked provider needs a
  row in tools/repo_shape_one_copy.txt naming exactly those providers, its
  reason and the open row or plan step that removes the copy, and a row that
  no longer matches is stale (the list only shrinks). A repository of
  dcfs/shipped_deps.txt, the golden of the shipped binaries' closure, must be
  linked in the first list.
- approved_settings: every setting the shipped binaries can read (an
  ABSL_FLAG definition, a getenv or secure_getenv, a mount option
  the option parser of dcfs/ takes) in the C and C++ sources
  //dcfs:shipped_sources lists (the sources of //dcfs:main and of
  everything it depends on, Abseil and libfuse among them) has a row in
  tools/approved_settings.txt, and every row is a setting still read
  (docs/rules/design/knobless.md). It needs the
  manifest, so it is not in CHECKS: //tools:repo_shape_test runs it, and
  the command line with --shipped-sources;
- fds_never_paths: a shipped source calls a wrapper of bedrock/syscalls.h or
  bedrock/backing_syscalls.h that resolves a path from the current directory
  or from / (a path-only wrapper, or an *at wrapper passed DirFd::Cwd() or
  an absolute path) only in a function that
  tools/repo_shape_fds_never_paths.txt lists with its reason, a list that
  only shrinks (docs/rules/design/fds-never-paths.md: after startup the
  daemon holds no path). It needs the manifest too: //tools:repo_shape_test
  runs it, and the command line with --shipped-sources;
- host_tests_kernel_layer: a host test (one whose script is not
  run-qemu.sh) does not link the source that mounts the FUSE device
  (dcfs/main.cc, KERNEL_LAYER) through `deps` or `implementation_deps` unless
  tools/host_tests_kernel_layer.txt lists it (target | approver and date |
  reason), and every row names such a test: the list only shrinks
  (docs/rules/style/tests-in-qemu.md). It reads //tools:test_graph, so it
  is not in CHECKS: //tools:repo_shape_test runs it, and the command line
  with --test-graph;
- python_frozen: no new Python tool (russ, 2026-10-25): a tracked .py file
  outside the unmodified carried copies is listed in
  tools/repo_shape_python_files.txt, a module a listed file imports, or a
  test of one, and a py_binary or py_library target is listed too; a listed
  tool may grow, and the list only shrinks
  (docs/rules/style/freeze-python.md);
- rule_links: every link of a rule file (docs/rules/<topic>/*.md) to this
  repository names a file that exists;
- rule_waits: every row a rule file's `waits_for:` names is an open row of
  docs/plan/followups/. It does not see a promise the prose alone makes;
- followup_defects: every row file of docs/plan/followups/ has the form its
  README gives, and an open row one owner who exists;
- agents_md_rules_say_when: every rule file AGENTS.md links has
  `applies_when` in its front matter, so docs/rules/when.md lists it;
- refusal_clause: every function named *_refusal of the refusals file of each
  package in REFUSAL_PACKAGES returns None or a
  refusal(what, fix, rule) call, whose rule is a string literal naming a
  file of the tree, an anchor and quoted section the file has (a heading of
  a .md, `macro: arg` of the docstring Args of a .bzl), so every refusal
  says how to fix it and where the requirement is stated (russ,
  2026-12-17). It reads the file as Python reads it. It does not see a
  function not named *_refusal that makes a message;
- fail_takes_refusals: in the .bzl files of each directory of
  REFUSAL_PACKAGES and below it (not in a nested Bazel package, with a BUILD
  of its own, unless that is in the table: tools/warnings is not), fail()
  takes one call of a *_refusal function loaded from a refusals file by its
  own name, or a name every binding of which in its function is such a call;
  in test/qemu/refusals.bzl only refusal() fails, and in another package's
  refusals file nothing does. An alias of a load from a refusals file,
  `fail` used as a value and a wrapper whose fail() takes a parameter are
  reported. Not seen: a failure through a
  macro or rule, and whether `if r:` guards `fail(r)`. A package joins the
  table when every fail() of its .bzl files is a refusal a person acts on
  (a repository rule's or an internal assertion's is not), so the guard
  tells nothing apart by text;
- repository_rules_reproducible: a .bzl file that defines a
  `repository_rule(` has an `implementation = NAME` function of the file's
  top level whose only return, its last statement, is `return
  CTX.repo_metadata(reproducible = True)`, CTX being its first parameter,
  so Bazel's repository contents cache shares what it fetched across
  output bases (a cold lane then does not fetch it again), or has a line
  `# not reproducible: REASON` directly above that repository_rule call,
  naming what of the host or the environment the rule reads. It reads the
  file's syntax tree, so a comment or a docstring that mentions the call
  counts for nothing. It does not see whether the claim is true;
- mechanized_labels: every check a rule file's `mechanized:` names (each
  item of a list) exists: a `//pkg:target` is a test rule of
  //tools:test_graph (not a test_suite, which the graph does not hold), a
  `repo_shape:NAME` a check of this file and a `style_matcher:NAME` a
  tools/style_matchers/NAME.query. It does not tell
  whether the check covers the whole rule, nor whether a matcher is report
  only. It reads //tools:test_graph, so it is not in CHECKS:
  //tools:repo_shape_test runs it, and the command line with --test-graph;
- library_defines_main: no .cc source of a cc_library of that graph both
  defines `main` and names a flag (docs/rules/style/flags-in-main-only.md); a
  library with a main and no flag is allowed. Not in CHECKS, as the two above;
`python3 -I tools/repo_shape.py [root]` prints the problems of every check in
`CHECKS` (the list //tools:repo_shape_test runs) and exits 1 if there are
any. Commit subjects are checked by tools/commit_subjects.cc, not here.
"""

import argparse
import ast
import fnmatch
import functools
import glob
import hashlib
import io
import itertools
import json
import os
import re
import subprocess
import sys
import tokenize
import xml.etree.ElementTree as ElementTree

# banned_symbols is a sibling file; `python3 -I` does not put this directory
# on the path. followups is in tools/agents, sbom in tools/sbom.
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.realpath(__file__)), "agents"))
sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.realpath(__file__)), "sbom"))
import banned_symbols  # noqa: E402
import followups  # noqa: E402
import sbom  # noqa: E402

# The declared files of the tree: None (the real checkout, walked and asked
# of git) or (root, sorted paths) once declare_files has read a manifest, as
# //tools:repo_shape_test does from its runfiles.  Every directory walk and
# listing of the checks, and their list of tracked files, then come from it.
DECLARED = None


def declare_files(root, manifest):
    """Reads the tree from the paths `manifest` lists (one per line) and no
    longer from the file system below `root` or from git."""
    global DECLARED
    with open(manifest, encoding="utf-8") as f:
        paths = sorted(set(f.read().splitlines()))
    dirs = {"": (set(), set())}
    for path in paths:
        head, _, name = path.rpartition("/")
        dirs.setdefault(head, (set(), set()))[1].add(name)
        while head:
            parent, _, child = head.rpartition("/")
            dirs.setdefault(parent, (set(), set()))[0].add(child)
            head = parent
    DECLARED = (os.path.abspath(root), paths, dirs, frozenset(paths))


def declared_dir(path):
    """(subdirectories, files) of the directory `path` of the declared tree,
    or None if it holds none."""
    rel = os.path.relpath(path, DECLARED[0])
    return DECLARED[2].get("" if rel == "." else rel)


def walk(path):
    """os.walk(path), over the declared files if there are any."""
    if DECLARED is None:
        yield from os.walk(path)
        return
    entry = declared_dir(path)
    if entry is None:
        return
    dirnames, names = sorted(entry[0]), sorted(entry[1])
    yield path, dirnames, names
    for name in dirnames:
        yield from walk(os.path.join(path, name))


def listdir(path):
    """os.listdir(path), over the declared files if there are any."""
    if DECLARED is None:
        return os.listdir(path)
    entry = declared_dir(path)
    if entry is None:
        raise FileNotFoundError(path)
    return sorted(entry[0] | entry[1])


def isfile(path):
    """os.path.isfile(path), over the declared names if there are any: a file
    whose content is left out of the runfiles is there all the same."""
    if DECLARED is None:
        return os.path.isfile(path)
    rel = os.path.relpath(path, DECLARED[0])
    return os.path.isfile(path) if rel.startswith("..") else rel in DECLARED[3]


def exists(path):
    """os.path.exists(path), over the declared names if there are any."""
    if DECLARED is None:
        return os.path.exists(path)
    if os.path.relpath(path, DECLARED[0]).startswith(".."):
        return os.path.exists(path)
    return isfile(path) or declared_dir(path) is not None


def glob_files(root, pattern):
    """The paths glob.glob finds for `pattern` (relative to `root`, with
    `*` and `?` and no `**`; a name starting with a dot only for a pattern
    that does), as full paths: files and directories, as glob.glob's."""
    if DECLARED is None:
        return glob.glob(glob.escape(root) + "/" + pattern)
    want = pattern.split("/")
    return [os.path.join(root, path)
            for path in sorted(set(DECLARED[1]) | set(DECLARED[2]) - {""})
            if len(path.split("/")) == len(want) and all(
                fnmatch.fnmatchcase(name, part) and (
                    part.startswith(".") or not name.startswith("."))
                for name, part in zip(path.split("/"), want))]


def list_files(root):
    """The tracked files: `git ls-files -co --exclude-standard`, or the
    declared files."""
    if DECLARED is not None:
        return list(DECLARED[1])
    return subprocess.run(
        ["git", "ls-files", "-co", "--exclude-standard"], cwd=root,
        capture_output=True, text=True, check=True).stdout.splitlines()


def read(root, *parts):
    with open(os.path.join(root, *parts), encoding="utf-8") as f:
        return f.read()


def problem(path, what, fix, rule_file):
    """One error message: what is wrong, one imperative fix, and the file of
    the rule it enforces."""
    return "%s: %s; fix: %s; see %s" % (path, what, fix, rule_file)


SLEEPS_LIST = ("tools", "repo_shape_sleeps.txt")


def known_sleeps(root):
    """{path: (count, reason)} from tools/repo_shape_sleeps.txt."""
    known = {}
    for line in read(root, *SLEEPS_LIST).splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        head, _, reason = line.partition("|")
        path, count = head.split()
        known[path] = (int(count), reason.strip())
    return known


def read_text_or_none(root, path):
    """The file's text, or None for a file that is gone or not text."""
    try:
        return read(root, *path.split("/"))
    except (OSError, UnicodeDecodeError):
        return None


# The directories of the product's own code, bench/ and the tools aside.
PRODUCT_TOPS = ("bedrock/", "dcfs/", "fusewire/")

# Strings (with escapes), block comments and line comments, replaced by
# spaces (newlines kept, so line numbers hold). One pass, so a // inside a
# string is not a comment.
COMMENT_OR_STRING_RE = re.compile(
    r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|/\*.*?\*/|//[^\n]*', re.DOTALL)


def code_only(text):
    return COMMENT_OR_STRING_RE.sub(
        lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


THIRD_PARTY_LIST = ("tools", "third_party_files.txt")


def table_rows(root, parts):
    """The rows of a `a | b | ...` table; `#` lines and blanks are skipped."""
    rows = []
    for line in read(root, *parts).splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            rows.append([field.strip() for field in line.split("|")])
    return rows


# The manifest of carried third-party copies, tools/carried_copies.txt (step
# 25.63). One row per carried copy, one per `.c` file of ours under tools/
# or test/qemu/, and one per `.c`, `.cc` or `.h` file under third_party/:
#
#     path | status | upstream | pin | sha256
#
# - `unmodified`: a byte-for-byte copy of `upstream` at `pin`, whose hash is
#   `sha256`. Every check skips it (docs/style.md, rule-carried-third-party);
#   the `carried_copies` check holds it to the hash.
# - `modified`: a copy we changed. `sha256` is the upstream file's. It is
#   ours: every check applies to it.
# - `ours`: a file we wrote (upstream, pin and sha256 are `-`), listed so
#   that a copy cannot hide among the unlisted files. A `.cc` or `.h` file
#   under tools/ or test/qemu/ needs no row: unlisted, it is ours.
#
# The checks that walk files ask `unmodified_copies` which to skip. They live
# here, not in a module of their own, because `python3 -I tools/repo_shape.py`
# has no sibling modules on its path.
CARRIED_MANIFEST = ("tools", "carried_copies.txt")
CARRIED_UNMODIFIED = "unmodified"


def carried_rows(root):
    """The manifest's rows, each the list of its fields; [] if there is no
    manifest (`carried_copies` reports that)."""
    if not exists(os.path.join(root, *CARRIED_MANIFEST)):
        return []
    return table_rows(root, CARRIED_MANIFEST)


def unmodified_copies(root):
    """The paths of the unmodified copies: exempt from every check."""
    return frozenset(row[0] for row in carried_rows(root)
                     if len(row) > 1 and row[1] == CARRIED_UNMODIFIED)


FENCE_RE = re.compile(r"^\s*(```|~~~)")
LINK_DEFINITION_RE = re.compile(r"^\s*\[[^\]]+\]:\s")


def tracked_files(root, tracked):
    if tracked is not None:
        return tracked
    return list_files(root)


def unfenced_lines(text, markdown):
    """(number, line, in_prose) of each line; in_prose is False inside a
    Markdown fence (always True outside Markdown)."""
    fenced = False
    for number, line in enumerate(text.splitlines(), 1):
        if markdown and FENCE_RE.match(line):
            fenced = not fenced
            yield number, line, False
        else:
            yield number, line, not fenced


def known_counts(root, parts):
    """{path: count} from an allowlist of `path count` lines."""
    known = {}
    for line in read(root, *parts).splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            path, count = line.split()[:2]
            known[path] = int(count)
    return known


GENERATED_MARKER = "<!-- Generated by //tools:rules_gen"
# The topic of docs/rules/ that each guide page is made from.
GUIDE_TOPICS = {"docs/design.md": "design", "docs/licenses.md": "licenses",
                "docs/plan/process.md": "process", "docs/style.md": "style"}


def is_generated_page(root, path):
    """Whether the file starts with the marker of a page rules_gen writes;
    read as bytes, so a file that is not UTF-8 is not a page and no crash."""
    with open(os.path.join(root, path), "rb") as f:
        return f.read(len(GENERATED_MARKER)) == GENERATED_MARKER.encode()


def generated_fix(root, path, fix):
    """The fix for a line of a page //tools:rules_gen writes: nobody edits
    the page, so the fix names the rule file, or for a topic index the rule
    files and the template."""
    if root is None or not is_generated_page(root, path):
        return fix
    if path in GUIDE_TOPICS:
        where = ("the rule file under docs/rules/%s/ that holds" %
                 GUIDE_TOPICS[path])
    else:
        template = re.sub(r"index-", "_index-", path)
        where = ("the rule files or the template %s that hold" % template
                 if path.startswith("docs/rules/index-") else
                 "the rule file under docs/rules/ that holds")
    return ("edit %s the line (%s is generated), then run "
            "bazel run //tools:rules_gen -- --write" % (where, path))


def compare_counts(actual, known, list_name, what, fix, rule_file,
                   root=None):
    """`rule_file` maps a path to the file of its rule; with `root`, a line of
    a generated page gets the fix of editing its rule file."""
    problems = []
    for path in sorted(actual):
        allowed = known.get(path, 0)
        if actual[path] > allowed:
            problems.append(problem(
                path,
                "has %d %s, %d known (the list %s does not grow)" %
                (actual[path], what, allowed, list_name),
                generated_fix(root, path, fix), rule_file(path)))
    for path in sorted(known):
        if actual.get(path, 0) < known[path]:
            problems.append(problem(
                list_name,
                "lists %d for %s, which has %d (the list only shrinks)" %
                (known[path], path, actual.get(path, 0)),
                "set the count for %s to %d, or take the entry off" %
                (path, actual.get(path, 0)),
                rule_file(path)))
    return problems


def long_line_rule(path):
    """The file of the 80-column rule for a file. The limit differs per file
    type, so the file depends on the file's type."""
    if path.endswith(".md"):
        return "docs/rules/style/markdown-style.md"
    if path.endswith(".py"):
        return "docs/rules/style/python-style.md"
    if path.endswith(".sh"):
        if path.startswith("test/qemu/guest/"):
            return "docs/rules/style/guest-scripts-busybox-sh.md"
        return "docs/rules/style/host-scripts-bash.md"
    return "docs/rules/style/bazel-style.md"


TEST_TIERS_LIST = ("tools", "repo_shape_test_tiers.txt")


def blanked(match):
    return re.sub(r"[^\n]", " ", match.group(0))


def cxx_comment_lines(text):
    """[(line number, comment text, the line holds nothing else)] for each
    line a `//` or `/* */` comment touches. A regex, not a clang matcher:
    comments are text that no stock LLVM matcher exposes. One pass, so a //
    inside a string is not a comment (like code_only, a raw string with a
    quote in it is not understood)."""
    comments = {}
    first, counted = 1, 0  # The line of `counted`, an offset into `text`.
    for match in COMMENT_OR_STRING_RE.finditer(text):
        if match.group(0)[0] in "\"'":
            continue
        first += text.count("\n", counted, match.start())
        counted = match.start()
        for offset, piece in enumerate(match.group(0).split("\n")):
            comments[first + offset] = piece
    bare = COMMENT_OR_STRING_RE.sub(
        lambda m: m.group(0) if m.group(0)[0] in "\"'" else blanked(m),
        text).split("\n")
    return [(number, piece, not bare[number - 1].strip())
            for number, piece in sorted(comments.items())]


def python_comment_lines(text):
    """The same for Python, Starlark and BUILD files, from the tokenizer (a
    docstring is a string, not a comment)."""
    lines = text.split("\n")
    return [(token.start[0], token.string,
             not lines[token.start[0] - 1][:token.start[1]].strip())
            for token in tokenize.generate_tokens(io.StringIO(text).readline)
            if token.type == tokenize.COMMENT]


def shell_comment_lines(text):
    """The same for shell: a `#` that begins a word outside quotes (so not
    $# or ${#x}). A heredoc's text is read as code. A scan, not a parser:
    no shell parser we run exposes comments."""
    found = []
    quote = None
    for number, line in enumerate(text.split("\n"), 1):
        pos = 0
        while pos < len(line):
            char = line[pos]
            if char == "\\" and quote != "'":
                pos += 2
                continue
            if quote:
                quote = None if char == quote else quote
            elif char in "'\"":
                quote = char
            elif char == "#" and (pos == 0 or line[pos - 1] in " \t;&|("):
                found.append((number, line[pos:], not line[:pos].strip()))
                break
            pos += 1
    return found


# The prose checks (kernel citations, line citations, long comment blocks,
# step numbers) each read the comments and docstrings of every file; these
# memos make a run tokenize and parse each text once. Each is a pure
# function of the text (F996).
@functools.lru_cache(maxsize=None)
def _cached_cxx_comment_lines(text):
    """Memoized per text; a tuple so a caller cannot change the cache."""
    return tuple(cxx_comment_lines(text))


@functools.lru_cache(maxsize=None)
def _cached_shell_comment_lines(text):
    """Memoized per text; a tuple so a caller cannot change the cache."""
    return tuple(shell_comment_lines(text))


@functools.lru_cache(maxsize=None)
def _cached_python_comment_lines(text):
    """Memoized per text; a tuple so a caller cannot change the cache."""
    return tuple(python_comment_lines(text))


def comment_lines(path, text):
    if path.endswith((".c", ".cc", ".h")):
        return list(_cached_cxx_comment_lines(text))
    if path.endswith(".sh"):
        return list(_cached_shell_comment_lines(text))
    return list(_cached_python_comment_lines(text))


def code_after_main(root, tracked=None):
    """The `if __name__ == "__main__":` block ends a Python file: main() runs
    there and exits, so what follows is never defined. 21 of the 95 tests of
    the style checks' own test stood after it and never ran, and the
    test passed (2026-12-23)."""
    problems = []
    for path in tracked_files(root, tracked):
        if not path.endswith(".py"):
            continue
        try:
            body = ast.parse(read(root, path)).body
        except SyntaxError:
            continue  # a fixture of code that does not parse
        blocks = [i for i, node in enumerate(body) if isinstance(node, ast.If)
                  and "__name__" in ast.unparse(node.test)
                  and "__main__" in ast.unparse(node.test)]
        if blocks and blocks[0] + 1 < len(body):
            problems.append(problem(
                "%s:%d" % (path, body[blocks[0] + 1].lineno),
                'code after the `if __name__ == "__main__":` block: main() '
                "has exited by then, so a test here never runs",
                "move that block to the end of the file",
                "docs/rules/style/python-style.md"))
    return problems


def python_docstring_lines(text):
    """[(line number, line text, False)] for each line of a module, class or
    function docstring; none if the file does not parse."""
    return list(_cached_docstring_lines(text))


@functools.lru_cache(maxsize=None)
def _cached_docstring_lines(text):
    """Memoized per text; a tuple so a caller cannot change the cache."""
    try:
        tree = ast.parse(text)
    except (SyntaxError, ValueError):
        return ()
    lines = text.split("\n")
    found = []
    for node in ast.walk(tree):
        if not isinstance(node, (ast.Module, ast.ClassDef, ast.FunctionDef,
                                 ast.AsyncFunctionDef)):
            continue
        body = node.body[0] if node.body else None
        if (isinstance(body, ast.Expr) and
                isinstance(body.value, ast.Constant) and
                isinstance(body.value.value, str)):
            for number in range(body.lineno, body.end_lineno + 1):
                found.append((number, lines[number - 1], False))
    return tuple(found)


TLA_COMMENT_RE = re.compile(r"\(\*.*?\*\)|\\\*[^\n]*", re.DOTALL)


def tla_comment_lines(text):
    """[(line number, comment text, False)] for each line a `\\*` or
    `(* *)` comment touches. A scan, not a parser: a string holding `\\*`
    is read as a comment, and a nested comment ends at the first `*)`."""
    found = []
    for match in TLA_COMMENT_RE.finditer(text):
        first = text.count("\n", 0, match.start()) + 1
        for offset, piece in enumerate(match.group(0).split("\n")):
            found.append((first + offset, piece, False))
    return found


def prose_lines(path, text):
    """[(line number, text)] of the prose of a Markdown file (not its fenced
    blocks), or of the comments and docstrings of a code file."""
    if path.endswith(".md"):
        return [(number, line) for number, line, prose in
                unfenced_lines(text, True) if prose]
    if path.endswith(".tla"):
        found = tla_comment_lines(text)
    else:
        found = comment_lines(path, text)
        if path.endswith(".py"):
            found += python_docstring_lines(text)
    return [(number, piece) for number, piece, _ in found]


def sets_tier(function):
    """Whether a call in `function` sets `size` and `timeout` to literals
    (a call of one of GUEST_TEST_MACROS: a literal size and no timeout)."""
    for node in ast.walk(function):
        if isinstance(node, ast.Call):
            literal = {keyword.arg for keyword in node.keywords
                       if isinstance(keyword.value, ast.Constant) and
                       isinstance(keyword.value.value, str)}
            if {"size", "timeout"} <= literal:
                return True
            if (isinstance(node.func, ast.Name) and
                    node.func.id in GUEST_TEST_MACROS and
                    "size" in literal and "timeout" not in
                    {keyword.arg for keyword in node.keywords}):
                return True
    return False


def macros_without_a_size(root, paths):
    """The names of the macros of the .bzl files `paths` that take no `size`
    and either no `**kwargs`, or a test call inside that sets a size and a
    timeout to string literals: a BUILD call cannot pass them a size (it
    would be an unexpected or a duplicate keyword), so the test inside the
    macro is read instead. A name defined twice counts only if neither
    definition takes a size."""
    takes, lacks = set(), set()
    for path in paths:
        if not path.endswith(".bzl"):
            continue
        try:
            tree = ast.parse(read_bytes_text(root, path))
        except (SyntaxError, ValueError):
            continue
        for node in ast.walk(tree):
            if isinstance(node, ast.FunctionDef):
                args = node.args
                names = {a.arg for a in args.args + args.kwonlyargs}
                if "size" in names or (
                        args.kwarg and not sets_tier(node)):
                    takes.add(node.name)
                else:
                    lacks.add(node.name)
    return lacks - takes


def read_bytes_text(root, path):
    """The text of `path`, decoded from its bytes with replacement."""
    with open(os.path.join(root, path), "rb") as f:
        return f.read().decode("utf-8", errors="replace")


# The macros of a test that boots a guest. Such a test has the class its
# macro takes from test/qemu/guest_limits.bzl (russ, 2026-12-19: "Limit class,
# sizes kept"), so its call declares
# a size and no timeout.
GUEST_TEST_MACROS = frozenset({
    "qemu_test", "qemu_cc_test", "tla_trace_test", "kernel_facts_test",
    "wrapped_qemu_cc_test"})


def undeclared_test_tiers(path, tree, sizeless_macros=frozenset()):
    """How many test declarations of the BUILD or .bzl file `path` (its
    parsed `tree`) lack a size or a timeout: in a BUILD file each call of a
    `*_test` rule or macro, except one of `sizeless_macros`; in a .bzl file
    each call of a `*_test` function, or any call that passes a size, that
    has a `name`: a call without one declares no target. A call that
    forwards `**kwargs` is not read. A call of one of GUEST_TEST_MACROS
    declares a size and no timeout."""
    in_build = os.path.basename(path) in ("BUILD", "BUILD.bazel")
    count = 0
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        func = node.func
        name = (func.id if isinstance(func, ast.Name) else
                func.attr if isinstance(func, ast.Attribute) else "")
        keywords = {keyword.arg for keyword in node.keywords}
        if None in keywords:
            continue
        if in_build:
            if not name.endswith("_test") or name in sizeless_macros:
                continue
        elif "name" not in keywords or not (
                name.endswith("_test") or "size" in keywords):
            continue
        if name in GUEST_TEST_MACROS:
            declared = "size" in keywords and "timeout" not in keywords
        else:
            declared = {"size", "timeout"} <= keywords
        if not declared:
            count += 1
    return count


def explicit_test_tier(root, tracked=None):
    """Every test declares `size` and `timeout`
    (docs/rules/style/test-tiers.md), except the known declarations counted
    per file in tools/repo_shape_test_tiers.txt (a list that only shrinks).
    The text of the BUILD and .bzl files is read, since Bazel fills a
    missing timeout from the size. Unmodified carried copies are not read,
    and a file that does not parse is a problem."""
    exempt = unmodified_copies(root)
    paths = [path for path in tracked_files(root, tracked)
             if path not in exempt and (
                 path.endswith(".bzl") or
                 os.path.basename(path) in ("BUILD", "BUILD.bazel"))]
    sizeless = macros_without_a_size(root, paths)
    actual, problems = {}, []
    for path in paths:
        try:
            tree = ast.parse(read_bytes_text(root, path))
        except (SyntaxError, ValueError):
            problems.append(problem(
                path, "does not parse, so its tests cannot be read",
                "make it valid Starlark",
                "docs/rules/style/test-tiers.md"))
            continue
        count = undeclared_test_tiers(path, tree, sizeless)
        if count:
            actual[path] = count
    return problems + compare_counts(
        actual, known_counts(root, TEST_TIERS_LIST),
        "tools/repo_shape_test_tiers.txt",
        "test target(s) with no explicit size and timeout",
        "set size and timeout on the test, the tier picked from its "
        "measured duration",
        lambda path: "docs/rules/style/test-tiers.md", root)


# The expression of the genquery //tools:tree_check_candidates
# (tools/BUILD.bazel, "tree_checks"): the names of the tree-wide filegroups it
# finds. The tests of the other checks write that genquery with these names.
TREE_INPUT_NAMES = (
    "all_[a-z_]*_(files|sources)|[a-z_]*cxx_sources|tree_[a-z]+|"
    "rule_files|docs_for_totw")


# The lists with no leading comment, because their reader takes every line
# as data. Any other .txt list must start with a comment, where the marker
# and the header grows' heuristic reads belong.
HEADERLESS_LISTS = {
    "dcfs/coverage_baseline.txt":
        "the coverage gate reads `lines N` and `branches N` rows only",
    "third_party/act/runner_image.txt":
        "the one image reference the runner is pinned to, read whole",
}


STYLE_UNCOVERED_LIST = ("tools", "repo_shape_style_uncovered.txt")
STYLE_RULE = "docs/rules/style/structural-style-checks.md"
STYLE_C_ONLY = "C sources only"
STYLE_CARRIED = "carried third-party code"
STYLE_FIXTURES = "known-bad fixtures"
FOLLOWUP_RE = re.compile(r"\bF\d+\b")
STYLE_TEST_TARGET = "style_checks_test"
CC_RULE_RE = re.compile(r"(cc_library|cc_binary|cc_test)$")


def style_call_name(func):
    """The name a call's function is known by: `f` of `f(...)` and the
    attribute `f` of `native.f(...)`, else None."""
    if isinstance(func, ast.Name):
        return func.id
    if isinstance(func, ast.Attribute):
        return func.attr
    return None


def load_aliases(tree):
    """{alias: original name} of the load() statements of a parsed file."""
    aliases = {}
    for node in ast.walk(tree):
        if (isinstance(node, ast.Call) and
                isinstance(node.func, ast.Name) and node.func.id == "load"):
            for keyword in node.keywords:
                if (keyword.arg and isinstance(keyword.value, ast.Constant)
                        and isinstance(keyword.value.value, str)):
                    aliases[keyword.arg] = keyword.value.value
    return aliases


def cc_declaring_defs(root, tracked):
    """The names of the defs of the tree's .bzl files that declare a C++
    target: one whose body calls a cc_library, cc_binary or cc_test rule
    (a name ending so, `native.cc_test` and a load() alias included), or a
    def already in the set, to a fixed point. Read from the text; a .bzl file
    that does not parse is left out (explicit_test_tier reports it). A rule
    reached through a value, not a name (`rule = cc_test` then `rule(...)`, a
    rule passed as a macro's parameter, a dict of rules), is not seen."""
    calls = {}
    exempt = unmodified_copies(root)
    for path in tracked:
        if not path.endswith(".bzl") or path in exempt:
            continue
        try:
            tree = ast.parse(read_bytes_text(root, path))
        except (OSError, SyntaxError, ValueError):
            continue
        aliases = load_aliases(tree)
        for node in tree.body:
            if isinstance(node, ast.FunctionDef):
                names = {aliases.get(name, name) for name in (
                    style_call_name(call.func) for call in ast.walk(node)
                    if isinstance(call, ast.Call)) if name}
                calls.setdefault(node.name, set()).update(names)
    declaring = set()
    changed = True
    while changed:
        changed = False
        for name, called in calls.items():
            if name not in declaring and any(
                    CC_RULE_RE.search(c) or c in declaring for c in called):
                declaring.add(name)
                changed = True
    return declaring


def style_call_state(tree, declaring=frozenset()):
    """(declares C++ targets, has the call, the call is the last statement)
    of a parsed BUILD file. A call declares one if its name, or the name a
    load() alias resolves to, is a cc rule or in `declaring` (the defs of
    cc_declaring_defs), or it is an attribute call whose attribute is."""
    aliases = load_aliases(tree)
    declares = False
    for node in ast.walk(tree):
        if isinstance(node, ast.Call):
            name = style_call_name(node.func)
            name = aliases.get(name, name)
            if name and (CC_RULE_RE.search(name) or name in declaring):
                declares = True
    calls = [
        index for index, statement in enumerate(tree.body)
        if isinstance(statement, ast.Expr) and
        isinstance(statement.value, ast.Call) and
        isinstance(statement.value.func, ast.Name) and
        statement.value.func.id == "style_findings_here"]
    return declares, bool(calls), calls == [len(tree.body) - 1]


STYLE_ARG_RE = re.compile(r"\$\(rootpaths? (//[^:)]*)?:style_findings\)")


def style_test_packages(root):
    """(args, data): the packages whose `style_findings` target
    //tools:style_checks_test names in its args and in its data, read from
    tools/BUILD.bazel; None if the file does not parse or the test is not
    there. The test itself reads its args (style_checks_test.cc)."""
    try:
        tree = ast.parse(read_bytes_text(root, "tools/BUILD.bazel"))
    except (OSError, SyntaxError, ValueError):
        return None
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Call) and
                isinstance(node.func, ast.Name) and
                node.func.id.endswith("_test")):
            continue
        keywords = {k.arg: k.value for k in node.keywords}
        name = keywords.get("name")
        if not (isinstance(name, ast.Constant) and
                name.value == STYLE_TEST_TARGET):
            continue
        args, data = set(), set()
        for item in ast.walk(keywords.get("args", ast.Constant(None))):
            match = (STYLE_ARG_RE.fullmatch(item.value)
                     if isinstance(item, ast.Constant) and
                     isinstance(item.value, str) else None)
            if match:
                args.add(match.group(1)[2:] if match.group(1) else "tools")
        for item in ast.walk(keywords.get("data", ast.Constant(None))):
            if isinstance(item, ast.Constant) and isinstance(
                    item.value, str) and item.value.endswith(
                        ":style_findings"):
                label = item.value[:-len(":style_findings")]
                data.add(label[2:] if label.startswith("//") else "tools")
        return args, data
    return None


def own_cpp_files(root, path, tracked):
    """The tracked .cc and .h files of the package of BUILD file `path`
    that are ours: not in a package below it, not an unmodified carried
    copy and not a row of tools/third_party_files.txt, except a row whose
    provenance says it is ours ("ours, kept under ...")."""
    directory = os.path.dirname(path) + "/"
    below = {os.path.dirname(p) + "/" for p in tracked
             if os.path.basename(p) == "BUILD.bazel" and p != path and
             os.path.dirname(p) + "/" != directory}
    carried = set(unmodified_copies(root))
    if exists(os.path.join(root, *THIRD_PARTY_LIST)):
        carried |= {row[0] for row in table_rows(root, THIRD_PARTY_LIST)
                    if not (row[3:] and row[3].startswith("ours"))}
    return sorted(
        p for p in tracked
        if p.startswith(directory) and p.endswith((".cc", ".h")) and
        p not in carried and
        not any(p.startswith(b) for b in below if b.startswith(directory)))


STYLE_FIXTURE_PACKAGES = frozenset({
    "tools/style_matchers/BUILD.bazel", "tools/warnings/BUILD.bazel"})
STYLE_UNJUDGED_LIST = ("tools", "repo_shape_style_unjudged.txt")


def style_reason_problem(root, reason, path=None):
    """Why `reason` of a line of tools/repo_shape_style_uncovered.txt is not
    accepted, or None. It begins "C sources only", "carried third-party
    code" or "known-bad fixtures", or is a sentence naming a followup row
    (F123) that exists in docs/plan/followups/, so a gap stays owned.
    "known-bad fixtures" is accepted for STYLE_FIXTURE_PACKAGES only."""
    if reason.startswith(STYLE_FIXTURES) and path in STYLE_FIXTURE_PACKAGES:
        return None
    if reason.startswith((STYLE_C_ONLY, STYLE_CARRIED)):
        return None
    rows = FOLLOWUP_RE.findall(reason)
    if not rows:
        return ("is none of '%s', '%s', '%s' or a sentence naming a "
                "followup row" % (STYLE_C_ONLY, STYLE_CARRIED,
                                  STYLE_FIXTURES))
    for row in rows:
        if not exists(os.path.join(
                root, "docs", "plan", "followups", row + ".tsv")):
            return "names %s, which is no file of docs/plan/followups/" % row
    return None


def style_read_problems(root, tracked, with_call, ours):
    """The packages with the call are the ones //tools:style_checks_test
    reads (its args, and its data so that the files exist), and each lies
    inside kOurPaths, the paths whose findings it judges, apart from
    the packages tools/repo_shape_style_unjudged.txt lists with a followup
    row."""
    test = (style_test_packages(root)
            if "tools/BUILD.bazel" in tracked else None)
    if test is None and not with_call:
        test = (set(), set())
    if test is None:
        return [problem(
            "tools/BUILD.bazel",
            "cannot read //tools:%s (the file is missing or does not parse, "
            "or has no test of that name), so the packages with the call "
            "cannot be matched against it" % STYLE_TEST_TARGET,
            "restore the test", STYLE_RULE)]
    args, data = test
    problems = []
    for package in sorted(with_call - args):
        problems.append(problem(
            "%s/BUILD.bazel" % package,
            "calls style_findings_here(), but //tools:%s does not read "
            "its style_findings in its args, so no test reads the findings" %
            STYLE_TEST_TARGET,
            "add //%s:style_findings to the data and the args of "
            "//tools:%s" % (package, STYLE_TEST_TARGET), STYLE_RULE))
    for package in sorted(with_call & args - data):
        problems.append(problem(
            "tools/BUILD.bazel",
            "//tools:%s reads //%s:style_findings in its args but not in "
            "its data" % (STYLE_TEST_TARGET, package),
            "add it to the data", STYLE_RULE))
    for package in sorted((args | data) - with_call):
        problems.append(problem(
            "tools/BUILD.bazel",
            "//tools:%s reads //%s:style_findings, which has no call" %
            (STYLE_TEST_TARGET, package),
            "take it off the data and args, or add the call", STYLE_RULE))
    unjudged = {}
    if exists(os.path.join(root, *STYLE_UNJUDGED_LIST)):
        for line in read(root, *STYLE_UNJUDGED_LIST).splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                package, _, reason = line.partition(" ")
                unjudged[package] = reason.strip()
    out_of_scope = {}
    if with_call & args and ours is None:
        ours = style_judged_paths(root)
    for package in sorted(with_call & args):
        build = "%s/BUILD.bazel" % package
        files = [f for f in own_cpp_files(root, build, tracked)
                 if not ours.match(f)]
        if files:
            out_of_scope[package] = files
    for package, files in sorted(out_of_scope.items()):
        if package not in unjudged:
            problems.append(problem(
                "%s/BUILD.bazel" % package,
                "calls style_findings_here() and is read by //tools:%s, but "
                "kOurPaths drops the findings of %d file(s), %s" %
                (STYLE_TEST_TARGET, len(files), files[0]),
                "widen kOurPaths (tools/style/tidy_output.h, the matchers, "
                ".clang-tidy), or list the package in "
                "tools/repo_shape_style_unjudged.txt with a followup row",
                STYLE_RULE))
    for package, reason in sorted(unjudged.items()):
        rows = FOLLOWUP_RE.findall(reason)
        if reason.startswith((STYLE_C_ONLY, STYLE_CARRIED, STYLE_FIXTURES)):
            why = ("is a form of the uncovered list; this list takes a "
                   "sentence naming a followup row")
        elif rows:
            why = style_reason_problem(root, reason, None)
        else:
            why = "names no followup row"
        if why:
            problems.append(problem(
                "tools/repo_shape_style_unjudged.txt",
                "lists %s with a reason that %s" % (package, why),
                "name the followup row that owns the gap", STYLE_RULE))
        if package not in out_of_scope:
            problems.append(problem(
                "tools/repo_shape_style_unjudged.txt",
                "lists %s, which has no C++ file outside kOurPaths "
                "(the list only shrinks)" % package,
                "take the entry off", STYLE_RULE))
    return problems


def style_judged_paths(root):
    """The paths whose findings //tools:style_checks_test judges: the header
    filter of .clang-tidy, which //tools:style_matchers_test holds equal to
    kOurPaths of tools/style/tidy_output.h."""
    text = read(root, ".clang-tidy")
    return re.compile(re.search(r"^HeaderFilterRegex: '(.*)'$", text,
                                re.MULTILINE).group(1))


def style_findings_last(root, tracked=None, ours=None):
    """Every C++ target is covered by the style checks
    (docs/rules/style/structural-style-checks.md): style_findings_here()
    reads only the targets declared above it, so a BUILD file with such
    targets ends with the call; a package with the call is one of the data
    of //tools:style_checks_test (read from tools/BUILD.bazel), or its
    findings are read by no test; and one with no call is listed in
    tools/repo_shape_style_uncovered.txt (a list that only shrinks), with
    its reason (see style_reason_problem). A package listed as "C sources only" has no .cc or .h file
    of ours: the aspect reads C++. The text is read: a target a macro
    declares counts only if the macro's name ends in cc_library, cc_binary
    or cc_test, or is a def of a .bzl file that calls such a rule directly
    or through other defs (cc_declaring_defs), under a load() alias or as an
    attribute call (native.cc_test); a rule a macro makes some other way is
    not seen. A file that does not parse is a problem; unmodified carried
    copies are not read."""
    tracked = tracked_files(root, tracked)
    exempt = unmodified_copies(root)
    declaring = cc_declaring_defs(root, tracked)
    listed = {}
    for line in read(root, *STYLE_UNCOVERED_LIST).splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            path, _, reason = line.partition(" ")
            listed[path] = reason.strip()
    problems, seen, with_call = [], set(), set()
    for path in tracked:
        if path in exempt or os.path.basename(path) != "BUILD.bazel":
            continue
        try:
            tree = ast.parse(read_bytes_text(root, path))
        except (SyntaxError, ValueError):
            problems.append(problem(
                path, "does not parse, so its C++ targets cannot be read",
                "make it valid Starlark", STYLE_RULE))
            continue
        declares, has_call, is_last = style_call_state(tree, declaring)
        if has_call:
            with_call.add(os.path.dirname(path) or ".")
        if path in listed:
            seen.add(path)
            why = style_reason_problem(root, listed[path], path)
            if why:
                problems.append(problem(
                    "tools/repo_shape_style_uncovered.txt",
                    "lists %s with a reason that %s" % (path, why),
                    "give the reason as one of the accepted forms",
                    STYLE_RULE))
            if has_call or not declares:
                problems.append(problem(
                    "tools/repo_shape_style_uncovered.txt",
                    "lists %s, which %s (the list only shrinks)" % (
                        path, "has the call" if has_call
                        else "declares no C++ target"),
                    "take the entry off", STYLE_RULE))
            elif listed[path].startswith((STYLE_C_ONLY, STYLE_CARRIED)):
                for cpp in own_cpp_files(root, path, tracked):
                    problems.append(problem(
                        "tools/repo_shape_style_uncovered.txt",
                        "lists %s as C sources only, but %s is C++ of ours" %
                        (path, cpp),
                        "end %s with style_findings_here() and take the "
                        "entry off" % path, STYLE_RULE))
            continue
        if has_call and not is_last:
            problems.append(problem(
                path, "style_findings_here() is not the last statement, so "
                "the targets declared after it get no style checks",
                "move the call to the end of the file", STYLE_RULE))
        elif declares and not has_call:
            problems.append(problem(
                path, "declares C++ targets and calls no "
                "style_findings_here()",
                "end the file with style_findings_here() and add the "
                "package to //tools:style_checks_test", STYLE_RULE))
    for path in sorted(set(listed) - seen):
        problems.append(problem(
            "tools/repo_shape_style_uncovered.txt",
            "lists %s, which is not a tracked BUILD file" % path,
            "take the entry off", STYLE_RULE))
    problems += style_read_problems(root, tracked, with_call, ours)
    return problems


FLAGS_RULE = "docs/rules/style/flags-in-main-only.md"
MAIN_DEFINITION_RE = re.compile(r"(?m)^int\s+main\s*\([^;{]*\)\s*\{")
FLAG_NAME_RE = re.compile(
    r"\bABSL_(?:RETIRED_|DECLARE_)?FLAG\s*\(|\babsl::(?:Get|Set)Flag\b")


def library_defines_main(root, graph):
    """No .cc source of a cc_library of `graph` (//tools:test_graph, read by
    query_graph) both defines `main` and names a flag
    (docs/rules/style/flags-in-main-only.md): the flags matcher lets a flag
    stand in the main file of a translation unit that defines main, so a
    library source with both would be a way round it. A library with a main
    and no flag is allowed by design (uml_runner_lib, which provides the
    main of generated tests, as gtest_main does), and so is a cc_binary or a
    cc_test with both. The sources are the ones Bazel resolved (glob(),
    select and macros included), read as text: `main` is defined by a line
    that begins `int main(` and ends its parameters in `{`; a flag is named
    by ABSL_FLAG, ABSL_RETIRED_FLAG, ABSL_DECLARE_FLAG, absl::GetFlag or
    absl::SetFlag, a comment too. Not seen: a library no test reaches, a
    source of another repository or a generated one, a .cxx or .c++ file,
    and a main written another way (`auto main() -> int`)."""
    problems = []
    for label, (rule_class, lists) in sorted(graph.items()):
        if rule_class != "cc_library":
            continue
        for src in lists.get("srcs", []):
            if not (src.startswith("//") and src.endswith((".cc", ".cpp"))):
                continue
            path = src[2:].replace(":", "/", 1).lstrip("/")
            if not isfile(os.path.join(root, path)):
                continue
            text = read_bytes_text(root, path)
            if MAIN_DEFINITION_RE.search(text) and FLAG_NAME_RE.search(text):
                problems.append(problem(
                    path, "defines main and names a flag, and is a source "
                    "of the cc_library %s" % label,
                    "make that target a cc_binary or a cc_test, or take the "
                    "flag or main out of the file", FLAGS_RULE))
    return problems


# ---- approved_settings: every setting a shipped binary reads is approved ----

APPROVED_SETTINGS_LIST = ("tools", "approved_settings.txt")
SETTINGS_RULE = "docs/rules/design/knobless.md"
# An Abseil flag definition: ABSL_FLAG(type, name, default, help). The type
# may hold one level of parentheses or template arguments without a comma.
ABSL_FLAG_RE = re.compile(r"\bABSL_FLAG\s*\(\s*[^,]+?,\s*(\w+)\s*,")
# A flag defined as a plain global the flag parser sets: Abseil's usage
# flags (absl/flags/internal/usage.cc: `bool FLAGS_help = false;`), with any
# words before its type (`static`, `const`, `ABSL_CONST_INIT`). Group 1 is
# the first word, which says whether the line declares anything. A word is a
# name with optional template arguments, never an operator (`<<`, `<`).
FLAGS_GLOBAL_RE = re.compile(
    r"^[ \t]*([\w:]+(?:<[\w:, ]*>)?)(?:[ \t]+[\w:]+(?:<[\w:, ]*>)?)*"
    r"[ \t]+FLAGS_(\w+)[ \t]*[=;{]",
    re.MULTILINE)
# A statement that uses a FLAGS_ global, not a type that declares one.
NOT_A_TYPE = frozenset({
    "return", "delete", "throw", "case", "goto", "co_return", "co_yield",
    "else", "do", "sizeof", "typeid", "new", "not"})
# A read of the environment: getenv and the functions that wrap it (std::,
# secure_getenv, __secure_getenv, thread_safe_getenv, SQLite's osGetenv, and
# a Get...Env or Get...EnvVar such as Abseil's GetEnvVar and GetFromEnv; not
# GetEnvelope), matched in code with strings blanked. The name is the string
# literal that follows in the source, if one does, so a wrapper's callers
# name what they read; the wrapper's own definition reads a computed name.
GETENV_RE = re.compile(
    r"\b\w*[gG]etenv\s*\(|\b\w*Get\w*Env(?:Var)?\s*\(")
# The environment read whole, or getenv taken by address (SQLite's
# `(SYSCALL)getenv`): reads of computed names.
# glibc also names it __environ and _environ.
ENVIRON_RE = re.compile(
    r"\b_*environ\b|\b(?:__secure_|secure_)?getenv\b(?!\s*\()")
# The environment read as a file: a string naming a process's environ.
PROC_ENVIRON_RE = re.compile(r"\"/proc/(?:self|thread-self|\d+)/environ\"")
# main taking the environment as its third parameter (`char **envp`).
MAIN_ENVP_RE = re.compile(
    r"\bmain\s*\(\s*[^,()]+,\s*[^,()]+,\s*[^,()]+\)\s*\{")
# A macro that stands for getenv or a wrapper of it: `#define GETENV getenv`,
# `#define GETENV(name) ::getenv(name)` (a continued line included).
GETENV_ALIAS_RE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)")
GETENV_WORD_RE = re.compile(r"\b(?:\w*[gG]etenv|\w*Get\w*Env(?:Var)?)\b")
STRING_LITERAL_RE = re.compile(r"\s*(\"(?:\\.|[^\"\\\n])*\")")
# A name the file #defines as a string literal stands for that literal
# (libfuse: getenv(FUSE_KERN_DEVICE_ENV)).
NAME_ARGUMENT_RE = re.compile(r"\s*(\w+)\s*\)")
STRING_DEFINE_RE = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+\"((?:\\.|[^\"\\\n])*)\"[ \t]*$",
    re.MULTILINE)
# The parsers in dcfs/ of what a user or an administrator passes: the
# mount options (each `name == "x"` in the body is option x, and so is each
# name in the Abseil flags a mount may set), and the
# command lines of the helpers mount(8), umount(8) and fsck(8) run (each
# `case 'x':`, `flag == 'x'`, `name == "--x"` or `arg == "-x"` is an
# argument). A parser is the function named here and every function of its
# file that it calls, one call or more away (parser_spans). A rename makes
# every row of that parser stale, so the check fails rather than misses them.
MOUNT_OPTION_PARSER = "SplitHelperOptionsImpl"
MOUNT_OPTION_NAME_RE = re.compile(r"\bname\s*==\s*\"(\w+)\"")
# mount(8)'s generic flags the helper reads (russ, 2026-12-21: "the mount
# helper may apply mount's generic flags to make our mount stricter, yes."):
# each name GenericFlagRequest compares an option with is a setting, listed as
# `option NAME`, and so is every name SplitHelperOptionsImpl compares an
# option with (`ro`), except those that are mount(8)'s own word or
# a refusal, not settings.
GENERIC_FLAG_PARSER = "GenericFlagRequest"
GENERIC_FLAG_NAME_RE = re.compile(r"\boption\s*==\s*\"(\w+)\"")
NOT_SETTINGS = {
    "remount": "mount(8)'s request to remount, not a setting "
               "(docs/rules/design/knobless.md)",
    "allow_other": "read only to refuse it (dcfs always allows "
                   "other users); on a remount it is accepted as a "
                   "no-op, since libmount merges the fstab line into it",
    "rw": "mount(8)'s word for the absence of ro, which it always hands a "
          "helper; the setting is ro, which has its row",
}
SETTABLE_FLAGS_RE = re.compile(r"\bkSettableFlags\[\]\s*=\s*\{([^}]*)\}")
ARGUMENT_PARSERS = {
    "ParseHelperArgsImpl": "mount.dcfs",
    "ParseUmountArgs": "umount.fuse.dcfs",
    "ParseFsckArgs": "fsck.dcfs",
    "ParseStatsArgs": "dcfs",
}
SHORT_ARGUMENT_RE = re.compile(
    r"\bcase\s*'(\w)'\s*:|\bflag\s*==\s*'(\w)'")
LONG_ARGUMENT_RE = re.compile(r"\b(?:name|arg)\s*==\s*\"(-[\w-]+)\"")
PREPROCESSOR_RE = re.compile(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", re.MULTILINE)


def without_comments(text):
    """C and C++ text with comments blanked (newlines kept); strings stay."""
    return COMMENT_OR_STRING_RE.sub(
        lambda m: m.group(0) if m.group(0)[0] in "\"'" else blanked(m), text)


def body_after(code, start):
    """The span of the brace block that follows offset `start` in `code`
    (strings and comments blanked), or None."""
    open_at = code.find("{", start)
    if open_at < 0:
        return None
    depth = 0
    for pos in range(open_at, len(code)):
        if code[pos] == "{":
            depth += 1
        elif code[pos] == "}":
            depth -= 1
            if depth == 0:
                return open_at, pos
    return None


def parser_bodies(blank, name):
    """The spans of the bodies of the definitions of function `name` in
    `blank` (C++ with strings and comments blanked); a declaration or a call
    has a `;` before its next brace, so it is skipped."""
    spans = []
    for match in re.finditer(r"\b%s\s*\(" % name, blank):
        span = body_after(blank, match.end())
        if span is not None and ";" not in blank[match.end():span[0]]:
            spans.append(span)
    return spans


CALLED_NAME_RE = re.compile(r"\b([A-Za-z_]\w*)\s*\(")


def parser_spans(blank, name):
    """The spans of the bodies of function `name` and of every function of the
    same file that it calls, one call or more away: a parser cut into parts
    still reads each setting. A definition starts a line; what is indented (a
    call, an `if (`) is none. Not seen: a part in another file, and an option
    compared in another way than setting_sites looks for."""
    defined = set()
    for line in re.findall(r"^[^\s#}/].*", blank, re.MULTILINE):
        defined.update(CALLED_NAME_RE.findall(line))
    spans, seen, left = [], {name}, [name]
    while left:
        for span in parser_bodies(blank, left.pop()):
            spans.append(span)
            for called in CALLED_NAME_RE.findall(blank, *span):
                if called in defined and called not in seen:
                    seen.add(called)
                    left.append(called)
    return sorted(set(spans))


BANNED_SYMBOLS_LIST = ("tools", "banned_symbols.txt")


def pass_through_sources(root):
    """The sources whose `environ` is no setting: for each line `allow
    P/_objs/T/* environ | pass-through to a child's exec (russ, 2026-12-22)...`
    of tools/banned_symbols.txt, the source P/T.cc or P/T.c, the file of
    target T of package P (russ, 2026-12-22: "pass-through is permitted.
    Turning a different program's knob that's not part of dcfs is not a dcfs
    knob, even if the setting passes through dcfs"). One list serves the
    link-level ban and this scan; a line that no object needs any more is
    refused there (//tools:banned_symbols_test)."""
    if not exists(os.path.join(root, *BANNED_SYMBOLS_LIST)):
        return frozenset()
    _, allows = banned_symbols.parse_deny_list(
        read(root, *BANNED_SYMBOLS_LIST))
    sources = set()
    for origin, symbol, _, reason in allows:
        found = re.fullmatch(r"(.+)/_objs/([^/]+)/\*", origin)
        if (symbol == "environ" and found
                and reason.startswith(banned_symbols.PASS_THROUGH)):
            sources.update("%s/%s%s" % (found.group(1), found.group(2), ext)
                           for ext in (".cc", ".c"))
    return frozenset(sources)


def setting_sites(path, text, pass_through=False):
    """[(setting, line, computed)] of the settings one C or C++ source
    reads: `flag NAME` for an ABSL_FLAG definition (not the macro's own
    #define) or a FLAGS_NAME global, `env NAME` for a getenv (or a call of a
    wrapper) of a literal name or of a name the file #defines as one, `env *
    PATH` for one whose name is computed, for environ and for getenv taken
    by address, `option NAME` for a mount option of dcfs's own or one of
    mount(8)'s generic flags (nosuid, ro, ...) and `arg PROGRAM -X` for a
    helper's argument, as the parsers in dcfs/ take them. `computed`
    is True for a read under dcfs/ whose name no row can name: a getenv of
    a computed name, environ (or __environ, _environ), getenv taken by
    address and a string naming /proc/PID/environ. With `pass_through`, the
    first use of the word `environ` (not __environ, _environ, a getenv or
    main's envp) is no read: the source hands the environment to a child's
    exec (pass_through_sources); a second one is a read."""
    code = without_comments(text)
    blank = code_only(text)

    def line_of(offset):
        return code.count("\n", 0, offset) + 1

    sites = []
    no_directives = PREPROCESSOR_RE.sub(blanked, blank)
    for match in ABSL_FLAG_RE.finditer(no_directives):
        sites.append(("flag " + match.group(1), line_of(match.start()), False))
    for match in FLAGS_GLOBAL_RE.finditer(no_directives):
        if match.group(1) not in NOT_A_TYPE:
            sites.append(("flag " + match.group(2), line_of(match.start(2)),
                          False))
    defines = dict(STRING_DEFINE_RE.findall(code))
    aliases = set()
    for directive in PREPROCESSOR_RE.finditer(blank):
        text = directive.group(0)
        head = GETENV_ALIAS_RE.match(text)
        if head and GETENV_WORD_RE.search(text[head.end():]):
            aliases.add(head.group(1))
    calls = list(GETENV_RE.finditer(blank))
    if aliases:
        calls += re.finditer(
            r"\b(?:%s)\s*\(" % "|".join(map(re.escape, sorted(aliases))),
            blank)
    for match in sorted(calls, key=lambda m: m.start()):
        literal = STRING_LITERAL_RE.match(code, match.end())
        macro = NAME_ARGUMENT_RE.match(code, match.end())
        if literal:
            sites.append(("env " + literal.group(1)[1:-1],
                          line_of(match.start()), False))
        elif macro and macro.group(1) in defines:
            sites.append(("env " + defines[macro.group(1)],
                          line_of(match.start()), False))
        else:
            sites.append(("env * " + path, line_of(match.start()), True))
    whole = path.startswith(PRODUCT_TOPS)
    excused = pass_through
    for match in ENVIRON_RE.finditer(blank):
        if excused and match.group(0) == "environ":
            excused = False
            continue
        sites.append(("env * " + path, line_of(match.start()), whole))
    for match in MAIN_ENVP_RE.finditer(blank):
        sites.append(("env * " + path, line_of(match.start()), whole))
    for match in PROC_ENVIRON_RE.finditer(code):
        sites.append(("env * " + path, line_of(match.start()), whole))
    if not whole:
        return sites
    for span in parser_spans(blank, MOUNT_OPTION_PARSER):
        for name in MOUNT_OPTION_NAME_RE.finditer(code, span[0], span[1]):
            sites.append(("option " + name.group(1),
                          line_of(name.start()), False))
    for span in parser_bodies(blank, GENERIC_FLAG_PARSER):
        for name in GENERIC_FLAG_NAME_RE.finditer(code, span[0], span[1]):
            sites.append(("option " + name.group(1), line_of(name.start()),
                          False))
    for span in parser_spans(blank, MOUNT_OPTION_PARSER):
        for name in GENERIC_FLAG_NAME_RE.finditer(code, span[0], span[1]):
            if name.group(1) not in NOT_SETTINGS:
                sites.append(("option " + name.group(1),
                              line_of(name.start()), False))
    for match in SETTABLE_FLAGS_RE.finditer(code):
        for name in re.finditer(r"\"(\w+)\"", match.group(1)):
            sites.append(("option " + name.group(1),
                          line_of(match.start(1) + name.start()), False))
    for parser, program in ARGUMENT_PARSERS.items():
        for span in parser_spans(blank, parser):
            for match in SHORT_ARGUMENT_RE.finditer(code, span[0], span[1]):
                sites.append(("arg %s -%s" % (
                    program, match.group(1) or match.group(2)),
                    line_of(match.start()), False))
            for match in LONG_ARGUMENT_RE.finditer(code, span[0], span[1]):
                sites.append(("arg %s %s" % (program, match.group(1)),
                              line_of(match.start()), False))
    return sites


def shipped_sources(manifest):
    """[(display path, path to read)] of a manifest written by
    tools/shipped_sources.bzl, read from the runfiles directory the
    manifest's paths are relative to (an external repository's are under
    `../`, shown without it)."""
    with open(manifest, encoding="utf-8") as f:
        paths = [line.strip() for line in f if line.strip()]
    return [(p[3:] if p.startswith("../") else p, p) for p in paths]


def approved_settings(root, sources):
    """Every setting the shipped binaries can read (setting_sites over
    `sources`, the C and C++ files //dcfs:shipped_sources lists) has a row
    in tools/approved_settings.txt (setting | approver and date | reason),
    and every row but a `class` row names a setting that is still read
    (docs/rules/design/knobless.md: a setting exists only with russ's
    approval). Not seen: a file dcfs reads, a flag defined
    other than by ABSL_FLAG or as a FLAGS_ global, a name a
    wrapper's caller passes other than as a literal, and the C library
    linked into //dcfs:main, which is not among the sources: glibc
    reads GLIBC_TUNABLES, the MALLOC_ variables, TZ, LOCPATH, the LC_ and
    LD_ variables and others itself. A row listed twice is reported. A
    read of a computed name under dcfs/ is refused whatever the list says:
    dcfs reads each setting by its name, so that its row names it."""
    found = {}
    list_path = "/".join(APPROVED_SETTINGS_LIST)
    problems = []
    handed_on = pass_through_sources(root)
    for display, path in sources:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        for setting, line, computed in setting_sites(
                display, text, display in handed_on):
            found.setdefault(setting, "%s:%d" % (display, line))
            if computed and display.startswith(PRODUCT_TOPS):
                problems.append(problem(
                    "%s:%d" % (display, line),
                    "reads an environment variable whose name is computed, "
                    "which no row of %s can name" % list_path,
                    "read it by a literal name and list that name",
                    SETTINGS_RULE))
    rows = table_rows(root, APPROVED_SETTINGS_LIST)
    counts = {}
    for row in rows:
        counts[row[0]] = counts.get(row[0], 0) + 1
    for setting in sorted(s for s, n in counts.items() if n > 1):
        problems.append(problem(
            list_path,
            "lists `%s` %d times" % (setting, counts[setting]),
            "keep one row for it",
            SETTINGS_RULE))
    for row in rows:
        if len(row) < 3 or not all(row[:3]):
            problems.append(problem(
                row[0],
                "has a row in %s without three non-empty fields (setting | "
                "approver and date | reason)" % list_path,
                "write all three fields of its row in %s" % list_path,
                SETTINGS_RULE))
    listed = {row[0] for row in rows}
    for setting in sorted(set(found) - listed):
        problems.append(problem(
            found[setting],
            "reads the setting `%s`, which %s does not list" % (
                setting, list_path),
            "decide it from what dcfs observes instead, or ask russ to "
            "approve the setting and add its row to %s" % list_path,
            SETTINGS_RULE))
    for setting in sorted(s for s in listed - set(found)
                          if not s.startswith("class ")):
        problems.append(problem(
            list_path,
            "lists `%s`, which no shipped source reads" % setting,
            "remove its row from %s" % list_path,
            SETTINGS_RULE))
    return problems


# ---- fds_never_paths: no path after startup ----

FDS_NEVER_PATHS_LIST = ("tools", "repo_shape_fds_never_paths.txt")
FDS_NEVER_PATHS_RULE = "docs/rules/design/fds-never-paths.md"
# The headers whose wrappers are the only way dcfs makes a syscall
# (raw_syscall.query refuses a raw libc call anywhere else), and
# the files that define those wrappers, which are not read for calls.
PATH_WRAPPER_HEADERS = (("bedrock/syscalls.h", "syscalls"),
                        ("bedrock/backing_syscalls.h", "backing"))
PATH_WRAPPER_DEFINITIONS = frozenset({
    "bedrock/syscalls.cc", "bedrock/syscalls_process.cc",
    "dcfs/syscalls_flock.cc",
    "bedrock/backing_syscalls.cc"})
# A parameter the kernel resolves as a path: a string parameter of one of
# these names (path, pathname, from and to of rename, target of mount,
# linkpath, and the pattern mkdtemp and mkstemp create). A wrapper with a
# DirFd parameter is an *at call, which resolves from the current
# directory only when passed DirFd::Cwd() or an absolute path.
PATH_PARAMETER_RE = re.compile(
    r"(?:std::string_view|std::string\s*&|const\s+char\s*\*)\s*"
    r"(?:path|pathname|from|to|target|linkpath|oldpath|newpath|pattern)\b")
DIRFD_PARAMETER_RE = re.compile(r"\bDirFd\b")
# What makes an *at call's path absolute or its directory the current one:
# DirFd::Cwd() (AT_FDCWD), a string literal that starts with "/" (an
# absl::StrCat of one included) and the /proc/self/fd paths of bedrock/fd.h.
# An absolute path held in a variable and passed with a real directory is
# not seen.
FROM_CWD_OR_ROOT_RE = re.compile(
    r"\bDirFd::(?:kCwd\b|Cwd\s*\(\s*\))|\"/|\bProcFd(?:Info)?Path\s*\(")
# The owners of a `finding` row: a path call after startup that the rule
# does not allow and that is listed only until its owner fixes it (russ,
# 2026-12-11: "Agreed. FDs only.").
FINDING_OWNERS = frozenset({"owner: Product", "owner: Mechanization"})
# The sources whose bare calls of a backing wrapper's name are read as calls
# of the wrapper: a .cc file that includes the wrappers' header, and every
# header. Keyed on the include, not on a namespace: the wrappers are plain
# dcfs functions (the Backing* names). clang-tidy's misc-include-cleaner
# (.clang-tidy, misc-*) makes a .cc file that names a wrapper include that
# header itself, so no .cc caller escapes by reaching it through another
# header; a header is not a main file of clang-tidy (tools/style_checks.bzl
# tidies the headers of a target with no .cc file only), so headers are
# all read. A bare call of another function of the same name in such a
# file is read as the wrapper's: a false finding, never a missed one.
BACKING_WRAPPERS_INCLUDE_RE = re.compile(
    r'^[ \t]*#[ \t]*include[ \t]+"bedrock/backing_syscalls\.h"', re.MULTILINE)
# A function header's names that are not the function's: `requires(` of a
# constrained template, attributes and the rest.
NOT_A_FUNCTION_NAME = frozenset({
    "requires", "decltype", "alignas", "noexcept", "sizeof", "__attribute__",
    "if", "for", "while", "switch", "catch", "return"})
FUNCTION_NAME_RE = re.compile(r"(~?[A-Za-z_][\w:~]*)\s*\(")
NAMESPACE_HEADER_RE = re.compile(r"\b(?:namespace|extern)\b[^()]*$")
CLASS_HEADER_RE = re.compile(r"\b(?:class|struct|union)\s+(?:\w+\s+)*?(\w+)"
                             r"\s*(?:final\s*)?(?::[^{]*)?$")


def matching_paren(blank, open_at):
    """The offset of the `)` that closes the `(` at `open_at`, or -1."""
    depth = 0
    for pos in range(open_at, len(blank)):
        if blank[pos] == "(":
            depth += 1
        elif blank[pos] == ")":
            depth -= 1
            if depth == 0:
                return pos
    return -1


def path_wrappers(root):
    """(path-only syscalls, *at syscalls, path-only backing, *at backing):
    the names of the wrappers of PATH_WRAPPER_HEADERS that take a path, by
    their parameters (PATH_PARAMETER_RE). Read from the headers, so a new
    wrapper that takes a path is checked without a change here."""
    found = []
    for header, _ in PATH_WRAPPER_HEADERS:
        blank = code_only(read(root, *header.split("/")))
        path_only, at = set(), set()
        for match in re.finditer(r"\b([A-Za-z_]\w*)\s*\(", blank):
            close = matching_paren(blank, match.end() - 1)
            parameters = blank[match.end():close]
            if close < 0 or not PATH_PARAMETER_RE.search(parameters):
                continue
            if DIRFD_PARAMETER_RE.search(parameters):
                at.add(match.group(1))
            else:
                path_only.add(match.group(1))
        found.append((path_only, at))
    return (found[0][0], found[0][1], found[1][0], found[1][1])


def function_spans(blank):
    """[(start, end, name)] of the bodies of the functions defined in
    `blank` (C++ with strings and comments blanked), outermost only: a
    lambda's or a local class's body is inside its function's. `name` is
    the qualified name before the header's `(` (`Foo::Bar`), with the class
    a body is written inside prefixed (`Baz::Qux`); a constructor's
    member initializers in braces are part of its body. A preprocessor
    line is no header (`#if FUSE_MAKE_VERSION(3, 12)` before a namespace)."""
    blank = PREPROCESSOR_RE.sub(blanked, blank)
    spans = []
    scopes = []  # the class name, or None, of each brace open around here
    header_from = 0
    body = None  # [start, depth, name] of the function being read
    pending = None  # a constructor whose initializer list goes on
    for match in re.finditer(r"[{};]", blank):
        char, at = match.group(0), match.start()
        if body is not None:
            body[1] += {"{": 1, "}": -1, ";": 0}[char]
            if body[1] == 0:
                spans.append((body[0], at, body[2]))
                rest = blank[at + 1:].lstrip()
                pending = body[2] if rest[:1] in (",", "{") else None
                body = None
                header_from = at + 1
            continue
        if char in ";}":
            if char == "}" and scopes:
                scopes.pop()
            header_from = at + 1
            pending = None
            continue
        header = blank[header_from:at]
        name = pending
        if (name is None and "(" in header and
                not NAMESPACE_HEADER_RE.search(header)):
            name = next((m.group(1)
                         for m in FUNCTION_NAME_RE.finditer(header)
                         if m.group(1) not in NOT_A_FUNCTION_NAME), None)
            classes = [s for s in scopes if s]
            if name is not None and "::" not in name and classes:
                name = "::".join(classes + [name])
        if name is not None:
            body = [at, 1, name]
            pending = None
            continue
        cls = CLASS_HEADER_RE.search(header.strip())
        scopes.append(cls.group(1) if cls else None)
        header_from = at + 1
    return spans


def path_call_sites(display, text, wrappers):
    """[(line, function, call)] of the calls in one C++ source of a wrapper
    that resolves a path from the current directory or from /: a
    path-only wrapper always, an *at wrapper when FROM_CWD_OR_ROOT_RE
    matches its arguments. `call` is the call as written (syscalls::open, or
    the bare name of a backing wrapper, BackingOpenat, in a header or in a
    source that includes bedrock/backing_syscalls.h,
    BACKING_WRAPPERS_INCLUDE_RE; its namespace is not kept);
    `function` is its function's name (function_spans), or "(file
    scope)"."""
    path_only, at, backing_path_only, backing_at = wrappers
    blank = code_only(text)
    code = without_comments(text)
    patterns = [(re.compile(
        r"(?<![\w.:])(?<!->)(?:(?:::)?(?:dcfs|bedrock)::)?(syscalls)::(\w+)"
        r"\s*\("), True)]
    if (display.endswith(".h") or
            BACKING_WRAPPERS_INCLUDE_RE.search(code)):
        patterns.append((re.compile(
            r"(?<![\w.:])(?<!->)(?:(?:::)?(?:dcfs|bedrock)::)?()(\w+)\s*\("),
                         False))
    spans = None
    sites = []
    for pattern, qualified in patterns:
        for match in pattern.finditer(blank):
            space, name = match.group(1), match.group(2)
            kinds = ((path_only, at) if qualified else
                     (backing_path_only, backing_at))
            if name not in kinds[0] | kinds[1]:
                continue
            if spans is None:
                spans = function_spans(blank)
            inside = [s for s in spans if s[0] < match.start() < s[1]]
            if not qualified and not inside:
                continue  # a declaration or a definition, not a call
            if name in kinds[1]:
                close = matching_paren(blank, match.end() - 1)
                arguments = code[match.end():close if close >= 0 else None]
                if not FROM_CWD_OR_ROOT_RE.search(arguments):
                    continue
            sites.append((blank.count("\n", 0, match.start()) + 1,
                          inside[0][2] if inside else "(file scope)",
                          "%s::%s" % (space, name) if qualified else name))
    return sorted(sites)


def fds_never_paths(root, sources):
    """A shipped source (`sources`, the C and C++ files
    //dcfs:shipped_sources lists) calls a wrapper of bedrock/syscalls.h or
    bedrock/backing_syscalls.h that resolves a path from the current directory
    or from / (path_wrappers, path_call_sites) only in a function that
    tools/repo_shape_fds_never_paths.txt lists (path | function | reason,
    or, for a finding to be fixed, `finding | PATH:FUNCTION | owner:
    Product|Mechanization | ruling`), and every row names a function that
    still calls one, so a fix must take its rows away: the list only
    shrinks (docs/rules/design/fds-never-paths.md: after startup the daemon
    holds no path). Not seen: a call through a function pointer, an
    absolute path held in a variable and passed to an *at wrapper with a
    real directory, the calls of the wrappers of other headers
    (syscalls_process.h, syscalls_flock.h), and third-party code (SQLite,
    libfuse, Abseil), which calls libc itself; the guest test
    //test/qemu:fds_never_paths_test sees what the daemon really does.
    Whether a listed function runs only at startup is the row's claim, not
    checked here."""
    list_path = "/".join(FDS_NEVER_PATHS_LIST)
    problems = []
    wrappers = path_wrappers(root)
    for (header, _), names in zip(PATH_WRAPPER_HEADERS,
                                  (wrappers[0] | wrappers[1],
                                   wrappers[2] | wrappers[3])):
        if not names:
            problems.append(problem(
                header, "declares no wrapper that takes a path, so the "
                "check would pass every call (its parameters are named "
                "otherwise than PATH_PARAMETER_RE knows)",
                "name the path parameters of its wrappers `path` or "
                "`pathname`, or teach PATH_PARAMETER_RE the new name",
                FDS_NEVER_PATHS_RULE))
    found = {}
    for display, path in sources:
        if (not display.startswith(PRODUCT_TOPS) or
                display in PATH_WRAPPER_DEFINITIONS or
                not display.endswith((".cc", ".h"))):
            continue
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        for line, function, call in path_call_sites(display, text,
                                                    wrappers):
            found.setdefault((display, function), []).append((line, call))
    rows = []
    for row in table_rows(root, FDS_NEVER_PATHS_LIST):
        if row[0] != "finding":
            rows.append(row)
            continue
        where = row[1].split(":", 1) if len(row) > 1 else []
        if (len(row) != 4 or len(where) != 2 or not all(where) or
                row[2] not in FINDING_OWNERS or not row[3]):
            problems.append(problem(
                list_path,
                "has the finding row `%s`, not of the form `finding | "
                "PATH:FUNCTION | owner: Product|Mechanization | ruling`" %
                " | ".join(row),
                "write the row in that form", FDS_NEVER_PATHS_RULE))
            continue
        rows.append(where + [row[2]])
    counts = {}
    for row in rows:
        key = tuple(row[:2])
        counts[key] = counts.get(key, 0) + 1
    for key in sorted(k for k, n in counts.items() if n > 1):
        problems.append(problem(
            list_path, "lists %s | %s %d times" % (key + (counts[key],)),
            "keep one row for it", FDS_NEVER_PATHS_RULE))
    for row in rows:
        if len(row) < 3 or not all(row[:3]):
            problems.append(problem(
                list_path,
                "has the row `%s` without three non-empty fields (path | "
                "function | reason)" % " | ".join(row),
                "write all three fields of the row", FDS_NEVER_PATHS_RULE))
    listed = {tuple(row[:2]) for row in rows if len(row) >= 2}
    unlisted = sorted((key[0], line, key[1], call)
                      for key in set(found) - listed
                      for line, call in found[key])
    for path, line, function, call in unlisted:
        problems.append(problem(
            "%s:%d" % (path, line),
            "%s calls %s, which resolves a path from the current "
            "directory or from / (after startup the daemon reaches "
            "objects through descriptors and handles, never paths)" % (
                function, call),
            "reach the object through a held descriptor (an *at call "
            "on a directory fd, open_by_handle_at, /proc/self/fd/N of "
            "a held fd); a call that runs only at startup or in a "
            "helper process gets a row `%s | %s | reason` in %s" % (
                path, function, list_path),
            FDS_NEVER_PATHS_RULE))
    for key in sorted(listed - set(found)):
        problems.append(problem(
            list_path,
            "lists %s | %s, which calls no wrapper that resolves a path "
            "(the list only shrinks)" % key,
            "remove the row", FDS_NEVER_PATHS_RULE))
    return problems


# ---- host_tests_kernel_layer: a host test does not link the kernel layer ----

HOST_KERNEL_LIST = ("tools", "host_tests_kernel_layer.txt")
TESTS_IN_QEMU_RULE = "docs/rules/style/tests-in-qemu.md"
# The kernel layer: the source that opens /dev/fuse and mounts it (MountFuse
# in dcfs/main.cc, compiled only by cc_binary rules today), as a graph spells
# a source file in `srcs`; a library that lists it is caught. Not the syscall
# wrappers, nor ReadFuseDevice and DeviceMessageSource, which pure tests link
# (russ, 2026-12-14: a call lacking a privilege fails visibly with EPERM).
KERNEL_LAYER = ("//dcfs:main.cc",)
# A QEMU guest test (qemu_test, qemu_cc_test in test/qemu/) is an sh_test
# whose script is run-qemu.sh; every other test runs on the host.
QEMU_RUNNER = "//test/qemu:scripts/run-qemu.sh"
# The edges a C++ binary is linked along (as tools/shipped_sources.bzl): a
# binary in `data` is a file the test may run, not code it links. An alias
# stands for its `actual`, so that edge is followed on alias rules.
LINK_EDGES = ("deps", "implementation_deps")
ALIAS_EDGE = "actual"


def query_graph(path):
    """{label: (rule class, {attribute: [label]})} of the rules in a
    `bazel query --output=xml` graph (//tools:test_graph: every rule of ours
    the tests reach), with each rule's label-list attributes and its single
    label attributes (an alias's `actual`) as lists of one."""
    rules = {}
    for rule in ElementTree.parse(path).getroot().iter("rule"):
        lists = {}
        for attr in rule.findall("label"):
            if attr.get("name") and attr.get("value"):
                lists[attr.get("name")] = [attr.get("value")]
        for attr in rule.findall("list"):
            labels = [l.get("value") for l in attr.findall("label")]
            if labels:
                lists[attr.get("name")] = labels
        rules[rule.get("name")] = (rule.get("class"), lists)
    return rules


def host_tests_kernel_layer(root, graph):
    """Every host test in `graph` (a test rule, which Bazel names `*_test`,
    whose script is not run-qemu.sh) that links the kernel layer (reaches
    KERNEL_LAYER along LINK_EDGES, and through an alias to its
    `actual`) has a row in
    tools/host_tests_kernel_layer.txt (target | approver and date | reason),
    and every row names such a test: the list only shrinks. Such a test
    needs root and the kernel, so it belongs in a guest
    (docs/rules/style/tests-in-qemu.md). Not seen: a host test that runs a
    binary linking the layer (a `data` edge), a test outside
    //tools:test_graph's scope, a link chosen by a select() branch the
    graph does not show, and a layer file moved to another file."""
    reached = {}

    def layer_of(label):
        if label not in reached:
            reached[label] = set()  # a cycle adds nothing
            found = {label} if label in KERNEL_LAYER else set()
            rule_class, lists = graph.get(label, ("", {}))
            found |= {src for src in lists.get("srcs", [])
                      if src in KERNEL_LAYER}
            edges = LINK_EDGES + (
                (ALIAS_EDGE,) if rule_class == "alias" else ())
            for edge in edges:
                for dep in lists.get(edge, []):
                    found |= layer_of(dep)
            reached[label] = found
        return reached[label]

    offenders = {}
    for label, (rule_class, lists) in sorted(graph.items()):
        if not rule_class.endswith("_test"):
            continue
        if QEMU_RUNNER in lists.get("srcs", []):
            continue
        layer = layer_of(label)
        if layer:
            offenders[label] = sorted(layer)
    list_path = "/".join(HOST_KERNEL_LIST)
    rows = table_rows(root, HOST_KERNEL_LIST)
    problems = []
    counts = {}
    for row in rows:
        counts[row[0]] = counts.get(row[0], 0) + 1
    for target in sorted(t for t, n in counts.items() if n > 1):
        problems.append(problem(
            list_path, "lists %s %d times" % (target, counts[target]),
            "keep one row for it", TESTS_IN_QEMU_RULE))
    for row in rows:
        if len(row) < 3 or not all(row[:3]):
            problems.append(problem(
                row[0],
                "has a row in %s without three non-empty fields (target | "
                "approver and date | reason)" % list_path,
                "write all three fields of its row in %s" % list_path,
                TESTS_IN_QEMU_RULE))
    listed = {row[0] for row in rows}
    for target in sorted(set(offenders) - listed):
        problems.append(problem(
            target,
            "is a host test and links %s, which need root and the kernel" %
            ", ".join(offenders[target]),
            "make it a qemu_cc_test (test/qemu/qemu_cc_test.bzl), or drop "
            "the dependency",
            TESTS_IN_QEMU_RULE))
    for target in sorted(listed - set(offenders)):
        problems.append(problem(
            list_path,
            "lists %s, which is not a host test that links the kernel "
            "layer" % target,
            "remove its row from %s" % list_path,
            TESTS_IN_QEMU_RULE))
    return problems


# ---- mechanized_labels: a rule's `mechanized:` names checks that exist ----

MECHANIZE_RULE = "docs/rules/style/mechanize-rules.md"
STYLE_MATCHERS_DIR = "tools/style_matchers"
MECHANIZED_LINE_RE = re.compile(r"^[ \t]*mechanized:\s*(.*?)\s*$", re.MULTILINE)


def repo_shape_check_names(root):
    """The checks a `repo_shape:NAME` label may name: CHECKS, those that read a
    Bazel output and so run apart from it, and those that are C++."""
    cpp = read_text_or_none(root, "tools/repo_shape/checks.cc") or ""
    return (set(re.findall(r'\{\.name = "(\w+)"', cpp)) |
            {check.__name__ for check in CHECKS} |
            {approved_settings.__name__, host_tests_kernel_layer.__name__,
             mechanized_labels.__name__, fds_never_paths.__name__,
             library_defines_main.__name__})


RULES_DIR = "docs/rules"
# The keys of a rule file that hold a list (tools/rules_gen.h).
RULE_LIST_KEYS = ("mechanized", "audience", "waits_for", "who",
                  "exception_to")


def rule_topics(root):
    base = os.path.join(root, RULES_DIR)
    if not os.path.isdir(base):
        return []
    return sorted(name for name in os.listdir(base)
                  if os.path.isdir(os.path.join(base, name)))


def parse_front_matter(text):
    """(fields, body) of a rule file; ValueError if it has no front matter.

    A value is a string, or for the RULE_LIST_KEYS a list of strings (`none` is
    the empty list for `mechanized`).
    """
    if not text.startswith("---\n"):
        raise ValueError("has no front matter")
    end = text.find("\n---\n", 3)
    if end < 0:
        raise ValueError("has no front matter")
    fields = {}
    for line in text[4:end].splitlines():
        key, separator, value = line.partition(": ")
        if not separator:
            key, separator, value = line.partition(":")
        key, value = key.strip(), value.strip()
        if not key or not separator:
            raise ValueError("has a front matter line %r that is not "
                             "'key: value'" % line)
        if key in fields:
            raise ValueError("has the front matter key %s twice" % key)
        if key in RULE_LIST_KEYS:
            if value.startswith("[") and value.endswith("]"):
                value = [v.strip() for v in value[1:-1].split(",")
                         if v.strip()]
            else:
                value = [] if value == "none" else [value]
        fields[key] = value
    body = text[end + len("\n---\n"):]
    return fields, body[1:] if body.startswith("\n") else body


def rule_files(root):
    """(path, text, fields) of every rule file, a docs/rules/<topic>/*.md not
    starting with `_`, as //tools:rules_gen reads them; `fields` is empty
    for one it cannot parse, which is rules_gen's to report."""
    for topic in rule_topics(root):
        directory = os.path.join(root, RULES_DIR, topic)
        for name in sorted(listdir(directory)):
            if not name.endswith(".md") or name.startswith("_"):
                continue
            path = "%s/%s/%s" % (RULES_DIR, topic, name)
            text = read(root, path)
            try:
                fields, _ = parse_front_matter(text)
            except ValueError:
                fields = {}
            yield path, text, fields


# A fenced code block, whose text is no link, and the target of a reference
# link's definition: `[name]: target`.
FENCED_BLOCK_RE = re.compile(r"^```.*?^```", re.MULTILINE | re.DOTALL)
LINK_DEFINITION_RE = re.compile(r"^\[[^\]]+\]:\s+(\S+)", re.MULTILINE)


def rule_links(root):
    """Every link of a rule file to this repository names a file that exists,
    so a rule that is renamed or deleted fails the build where another still
    points at it. A URL and an in-page `#anchor` are not checked, and an
    anchor after a path is dropped."""
    problems = []
    for path, text, _ in rule_files(root):
        # Blanked, not removed, so that the line numbers stay.
        text = FENCED_BLOCK_RE.sub(
            lambda m: "\n" * m.group(0).count("\n"), text)
        for match in itertools.chain(MARKDOWN_LINK_RE.finditer(text),
                                     LINK_DEFINITION_RE.finditer(text)):
            target = match.group(1)
            if (target.startswith("#") or
                    re.match(r"[a-z][a-z0-9+.-]*:", target)):
                continue
            target = target.split("#", 1)[0]
            target = os.path.normpath(
                target.lstrip("/") if target.startswith("/")
                else os.path.join(os.path.dirname(path), target))
            if not exists(os.path.join(root, target)):
                line = text.count("\n", 0, match.start(1)) + 1
                problems.append(problem(
                    "%s:%d" % (path, line),
                    "links %s, which does not exist" % target,
                    "link the file's new path, or drop the link",
                    MECHANIZE_RULE))
    return problems


def agents_md_rules_say_when(root):
    """Every rule file AGENTS.md links says when it applies: each session
    starts at AGENTS.md, and docs/rules/when.md lists only such rules.
    //tools:rules_gen checks the field, and that `purpose` and `who` come
    with it."""
    agents = os.path.join(root, "AGENTS.md")
    if not isfile(agents):
        return []
    with open(agents, encoding="utf-8") as f:
        linked = {target.split("#", 1)[0].lstrip("/")
                  for target in MARKDOWN_LINK_RE.findall(f.read())}
    return [problem(path, "has no applies_when, and AGENTS.md links it",
                    "add purpose, who and applies_when to its front matter "
                    "(tools/rules_gen.h says what each holds)",
                    MECHANIZE_RULE)
            for path, _, fields in rule_files(root)
            if path in linked and "applies_when" not in fields]


def rule_waits(root):
    """Each row a rule file's `waits_for:` names is an open row of
    docs/plan/followups/ (F4031): a rule says there that its text changes
    when the row's work lands, so a row closed under it would leave a
    promise nobody keeps. Not seen: a rule whose prose waits for a row that
    `waits_for:` does not name."""
    rows = {row["id"]: row for row in followup_rows(root)[0]}
    problems = []
    for path, _, fields in rule_files(root):
        if "waits_for" not in fields:
            continue
        if not fields["waits_for"]:
            problems.append(problem(
                path, "waits_for: is an empty list",
                "name the rows, or drop the line", MECHANIZE_RULE))
        for name in fields["waits_for"]:
            if name not in rows:
                what = "which is no file of docs/plan/followups/"
            elif not followups.is_open(rows[name]):
                what = "which is closed"
            else:
                continue
            problems.append(problem(
                path, "waits_for names %s, %s" % (name, what),
                "make the rule say what holds now and drop the row, or "
                "reopen the row if its work is still owed", MECHANIZE_RULE))
    return problems


def mechanized_label_problem(root, graph, label):
    """(what, fix) if `label` names no check, else None. A `//pkg:target` is
    a test rule of `graph` (Bazel names every test rule class `*_test`)."""
    if label.startswith("//"):
        if graph.get(label, ("", {}))[0].endswith("_test"):
            return None
        return ("which is no test target of //tools:test_graph",
                "name the test that fails when the rule is broken")
    kind, _, name = label.partition(":")
    if kind == "repo_shape" and name:
        if name in repo_shape_check_names(root):
            return None
        return ("which is no check of tools/repo_shape.py",
                "name the check by its function's name")
    if kind == "style_matcher" and name:
        query = "%s/%s.query" % (STYLE_MATCHERS_DIR, name)
        if isfile(os.path.join(root, query)):
            return None
        return ("which has no %s" % query,
                "name a matcher of %s/ by its file's stem" %
                STYLE_MATCHERS_DIR)
    return ("which is neither //pkg:target, repo_shape:NAME nor "
            "style_matcher:NAME", "name the check in one of those forms")


def mechanized_labels(root, graph):
    """Every check a rule file's `mechanized:` names exists (AGENTS.md: a
    rule is a check that fails the build): a `//pkg:target` is a test of
    `graph` (//tools:test_graph), a `repo_shape:NAME` a check of this file
    and a `style_matcher:NAME` a tools/style_matchers/NAME.query; each item
    of a list is checked. A rule file is a docs/rules/<topic>/*.md not
    starting with `_`, as //tools:rules_gen reads them; one it cannot parse
    is rules_gen's to report. An empty bracket list, which rules_gen reads
    as `none`, is refused. Not seen: whether the check covers the whole
    rule, and whether a matcher is report only."""
    problems = []
    for topic in rule_topics(root):
        directory = os.path.join(root, RULES_DIR, topic)
        for name in sorted(listdir(directory)):
            if not name.endswith(".md") or name.startswith("_"):
                continue
            path = "%s/%s/%s" % (RULES_DIR, topic, name)
            text = read(root, path)
            try:
                fields, _ = parse_front_matter(text)
            except ValueError:
                continue
            # rules_gen reads `[]` as the empty list, the same as `none`; a
            # bracket list must name a check.
            raw = MECHANIZED_LINE_RE.search(text.split("\n---\n", 1)[0])
            if (raw and raw.group(1).startswith("[") and
                    not fields.get("mechanized")):
                problems.append(problem(
                    path, "mechanized: is an empty list",
                    "name the checks, or set `mechanized: none`",
                    MECHANIZE_RULE))
            for label in fields.get("mechanized", []):
                found = mechanized_label_problem(root, graph, label)
                if found:
                    problems.append(problem(
                        path, "mechanized: names %s, %s" % (label, found[0]),
                        found[1] + ", or set `mechanized: none`",
                        MECHANIZE_RULE))
    return problems


WAITING_LOOPS_ANCHOR = "docs/rules/style/no-retry-loops.md"
WAITING_LOOPS_LIST = ("tools", "repo_shape_waiting_loops.txt")
WAITING_LOOPS_LIST_PATH = "/".join(WAITING_LOOPS_LIST)
WAITING_LOOPS_FIX = (
    "wait on the event instead; a loop that must stay says why in a comment "
    "on it: 'retry loop approved, russ, YYYY-MM-DD: why' (russ's words) or "
    "'unknowable: the source that shows no authoritative model exists' "
    "(docs/style.md 1.12), and a sleep for something that cannot signal "
    "says so: 'cannot signal: what, and what the interval bounds' "
    "(docs/style.md 1.11)")
SLEEPS = "sleeps (a timer)"
COUNTS = "counts attempts (a retry budget)"
APPROVED_RE = re.compile(r"retry loop approved,\s*russ,\s*20\d\d-\d\d-\d\d")
UNKNOWABLE_RE = re.compile(r"\bunknowable:\s*\S")
CANNOT_SIGNAL_RE = re.compile(r"\bcannot signal:\s*\S")
ATTEMPT_WORDS = frozenset({"attempt", "attempts", "retry", "retries", "tries"})
# Every sleep call and attempt name has one of these in its text, whatever its
# case (lowercase `tries` only at a word start, so `entries` does not match):
# a file without any has no loop to report and its loops are not looked at.
TRIES_RE = re.compile(r"(?<![a-z])tries|Tries|TRIES")


def has_waiting_words(text):
    lower = text.lower()
    return (any(word in lower
                for word in ("sleep", "attempt", "retry", "retries")) or
            ("tries" in lower and TRIES_RE.search(text) is not None))


# One word of a camelCase or snake_case identifier: `kMaxAttempts` is k, Max,
# Attempts; a digit stays with its word.
WORD_RE = re.compile(r"[A-Z]?[a-z0-9]+|[A-Z]+(?![a-z])")
IDENTIFIER_RE = re.compile(r"[A-Za-z_]\w*")
SHELL_INIT = "test/qemu/guest/init"
# A sleep of libc, or a function whose name has the word sleep: a helper that
# sleeps (BenchSleepMicros, F82) hid a polling loop from this check.
CXX_SLEEP_RE = re.compile(
    r"\b(?:usleep|nanosleep|clock_nanosleep|(?:\w*_)?sleep(?:_\w*)?|"
    r"\w*Sleep(?![a-z])\w*)\s*\(")
CXX_LOOP_RE = re.compile(r"\b(for|while|do)\b")
CXX_COUNTING_RE = re.compile(r"[<>]=?|==|!=|\+\+|--")
SHELL_COMPARISON_RE = re.compile(r"-lt|-le|-gt|-ge|-eq|-ne|[<>]|==|!=")
# Candidate words: a loop keyword or `sleep` between whitespace or one of
# ; & | ( ) { } ` and a word end, so `asleep` is not one. shell_loops keeps
# only those at the start of a command (after a separator or after then, else,
# elif, do, ! or {), so `echo sleep` is not an event.
SHELL_EVENT_RE = re.compile(
    r"(?:^|(?<=[\s;&|({`]))(while|until|for|select|do|done|sleep)"
    r"(?=[\s\"';&|)}`]|$)")
SHELL_COMMAND_START = (";", "&", "|", "(", "{", "`")
# Words after which a command starts, so `then sleep 1` and `! sleep 1` count
# although the word before `sleep` is not a separator; `!` and `{` are the
# two that are words rather than letters.
SHELL_COMMAND_WORDS = frozenset({"then", "else", "elif", "do", "!", "{"})


def attempt_name(identifier):
    """Whether a word of the identifier says attempt or retry: `attempt`,
    `max_retries`, `kMaxAttempts`, but not `entries`."""
    return any(word.lower() in ATTEMPT_WORDS
               for word in WORD_RE.findall(identifier))


def excused(comments, first, last, sleeps_only):
    """Whether the loop on lines first..last carries the approval or an
    unknowable comment, or (when it only sleeps) a cannot-signal comment:
    inside it (the header, or the body above the sleep it explains) or in the
    comment lines directly above it. `comments` is
    {line: (text, the line holds nothing else)}."""
    forms = [APPROVED_RE, UNKNOWABLE_RE]
    if sleeps_only:
        forms.append(CANNOT_SIGNAL_RE)

    def form(line):
        return any(f.search(comments[line][0]) for f in forms)

    if any(form(n) for n in range(first, last + 1) if n in comments):
        return True
    n = first - 1
    while n in comments and comments[n][1]:
        if form(n):
            return True
        n -= 1
    return False


def call_name(call):
    """The name a call calls: `sleep` for `sleep()` and for `time.sleep()`."""
    return getattr(call.func, "id", None) or getattr(call.func, "attr", None)


def node_names(node):
    """The names and attributes read or written anywhere under node."""
    for n in ast.walk(node):
        if isinstance(n, ast.Name):
            yield n.id
        elif isinstance(n, ast.Attribute):
            yield n.attr


def own_nodes(body):
    """The nodes of a loop body that belong to it: those of a nested loop,
    function or class are left out (the innermost loop claims them)."""
    stack = list(body)
    while stack:
        n = stack.pop()
        yield n
        if not isinstance(n, (ast.For, ast.AsyncFor, ast.While,
                              ast.FunctionDef, ast.AsyncFunctionDef,
                              ast.Lambda, ast.ClassDef)):
            stack.extend(ast.iter_child_nodes(n))


def python_sleeps(loop):
    """Whether the own body of the loop calls a function named sleep."""
    return any(isinstance(n, ast.Call) and call_name(n) == "sleep"
               for n in own_nodes(loop.body + loop.orelse))


def python_counts_attempts(loop):
    """Whether a while compares an attempt-named variable, or a for runs
    over range or count with one."""
    if isinstance(loop, ast.While):
        return any(isinstance(n, ast.Compare) and
                   any(attempt_name(w) for w in node_names(n))
                   for n in ast.walk(loop.test))
    return (isinstance(loop.iter, ast.Call) and
            call_name(loop.iter) in ("range", "count") and
            any(attempt_name(w) for w in
                list(node_names(loop.target)) + list(node_names(loop.iter))))


def python_loops(text):
    """[(line, last line, reasons)] of the loops of Python source,
    from the ast: the loops whose own body (not a nested loop's, nor a nested
    function's) calls a function named sleep, or that count attempts (a while
    whose test compares an attempt-named variable; a for over range or
    count with one). Raises SyntaxError."""
    tree = ast.parse(text)
    if not has_waiting_words(text):
        return []
    found = []
    for node in ast.walk(tree):
        if not isinstance(node, (ast.For, ast.AsyncFor, ast.While)):
            continue
        reasons = ([SLEEPS] if python_sleeps(node) else []) + (
            [COUNTS] if python_counts_attempts(node) else [])
        if reasons:
            found.append((node.lineno, node.end_lineno, reasons))
    return sorted(found)


def shell_code_lines(text):
    """[(line, the same with the text inside quotes blanked)] of a shell
    script, comments cut and the quotes kept, so a word in a message is not
    a command. A scan, not a parser, as shell_comment_lines is: no shell
    parser we run exposes loops. A heredoc's text is read as code."""
    comments = {n: piece for n, piece, _ in shell_comment_lines(text)}
    lines = []
    quote = None
    for number, line in enumerate(text.split("\n"), 1):
        if number in comments:
            line = line[:len(line) - len(comments[number])]
        out = []
        pos = 0
        while pos < len(line):
            char = line[pos]
            if char == "\\" and quote != "'":
                # A backslash and the character it escapes become two blanks
                # (one at the end of the line), so an escaped quote opens
                # no string.
                out.append("  "[:len(line) - pos])
                pos += 2
                continue
            if quote:
                out.append(char if char == quote else " ")
                quote = None if char == quote else quote
            else:
                out.append(char)
                if char in "'\"":
                    quote = char
            pos += 1
        lines.append((line, "".join(out)))
    return lines


def shell_loops(text):
    """[(line, last line, reasons)] of the loops of a shell script:
    a while, until, for or select whose own body (not a nested loop's) runs
    sleep, or whose header counts attempts (a comparison of an attempt-named
    variable, or `for attempt in ...`)."""
    if not has_waiting_words(text):
        return []
    stack = []
    found = []
    for number, (raw, line) in enumerate(shell_code_lines(text), 1):
        events = []
        for match in SHELL_EVENT_RE.finditer(line):
            before = line[:match.start()].rstrip()
            if before and not (before.endswith(SHELL_COMMAND_START) or
                               before.split()[-1] in SHELL_COMMAND_WORDS):
                continue
            events.append((match.start(), match.end(), match.group(1)))
        pos = 0
        for start, end, word in events:
            if stack and not stack[-1]["body"]:
                stack[-1]["header"] += raw[pos:start]
            pos = end
            if word in ("while", "until", "for", "select"):
                stack.append({"line": number, "word": word, "header": "",
                              "body": False, "sleeps": False})
            elif word == "do" and stack and not stack[-1]["body"]:
                stack[-1]["body"] = True
            elif word == "sleep" and stack:
                stack[-1]["sleeps"] = True
            elif word == "done" and stack:
                loop = stack.pop()
                words = IDENTIFIER_RE.findall(loop["header"])
                if loop["word"] == "for":
                    counted = bool(words) and attempt_name(words[0])
                else:
                    counted = (bool(SHELL_COMPARISON_RE.search(loop["header"]))
                               and any(attempt_name(w) for w in words))
                reasons = ([SLEEPS] if loop["sleeps"] else []) + (
                    [COUNTS] if counted else [])
                if reasons:
                    found.append((loop["line"], number, reasons))
        if stack and not stack[-1]["body"]:
            stack[-1]["header"] += raw[pos:] + " "
    return sorted(found)


def matching(code, start, opening, closing):
    """The index of the bracket that closes the one at `start`."""
    depth = 0
    for pos in range(start, len(code)):
        if code[pos] == opening:
            depth += 1
        elif code[pos] == closing:
            depth -= 1
            if depth == 0:
                return pos
    return len(code) - 1


def statement_end(code, start):
    """The index at which the statement that begins at or after `start` ends:
    its `;`, or the `}` that closes its block (unless an `else` follows)."""
    depth = 0
    for pos in range(start, len(code)):
        char = code[pos]
        if char in "({[":
            depth += 1
        elif char in ")}]":
            depth -= 1
            if depth < 0:
                return pos
            if depth == 0 and char == "}" and not (
                    code[pos + 1:].lstrip().startswith("else")):
                return pos
        elif char == ";" and depth == 0:
            return pos
    return len(code)


def cxx_loop_shape(code, match):
    """(header, body start, end, the `while` of a do-while's tail or None)
    of the for, while or do at `match`, or None for a `for` or `while` with
    no parenthesis."""
    if match.group(1) == "do":
        body = match.end()
        while code[body].isspace():
            body += 1
        end = (matching(code, body, "{", "}") if code[body] == "{"
               else statement_end(code, body))
        tail = re.compile(r"\s*(while)\s*\(").match(code, end + 1)
        if not tail:
            return "", body, end, None
        return (code[tail.end():matching(code, tail.end() - 1, "(", ")")],
                body, end, tail.start(1))
    paren = re.compile(r"\s*\(").match(code, match.end())
    if not paren:
        return None
    close = matching(code, paren.end() - 1, "(", ")")
    body = close + 1
    while body < len(code) and code[body].isspace():
        body += 1
    end = (matching(code, body, "{", "}") if body < len(code) and
           code[body] == "{" else statement_end(code, body))
    return code[paren.end():close], body, end, None


def cxx_loops(text):
    """[(line, last line, reasons)] of the loops of C or C++ source:
    a for, while or do whose own body (the innermost loop around a call
    claims it) calls a sleep function, or whose header counts attempts (an
    attempt-named identifier compared or stepped). A scan of the text with
    comments and strings blanked (code_only): the clang-query matchers see no
    comments, and the approval is a comment."""
    if not has_waiting_words(text):
        return []
    code = code_only(text)
    loops = []
    tails = set()
    for match in CXX_LOOP_RE.finditer(code):
        shape = None if match.start() in tails else cxx_loop_shape(
            code, match)
        if shape is None:
            continue
        header, body, end, tail = shape
        if tail is not None:
            tails.add(tail)
        loops.append({
            "start": match.start(), "body": body, "end": end,
            "reasons": [COUNTS] if (
                any(attempt_name(w) for w in IDENTIFIER_RE.findall(header)) and
                CXX_COUNTING_RE.search(header)) else []})
    for sleep in CXX_SLEEP_RE.finditer(code):
        around = [lp for lp in loops
                  if lp["body"] <= sleep.start() <= lp["end"]]
        if around:
            innermost = min(around, key=lambda lp: lp["end"] - lp["body"])
            if SLEEPS not in innermost["reasons"]:
                innermost["reasons"].insert(0, SLEEPS)
    return sorted(
        (code.count("\n", 0, lp["start"]) + 1,
         code.count("\n", 0, lp["end"]) + 1, lp["reasons"])
        for lp in loops if lp["reasons"])


def loop_scanner(path):
    """The loop and comment readers for a Python, shell or C or C++ file, or
    None for any other: by its name, so no other file is opened."""
    if path.endswith(".py"):
        return python_loops, python_comment_lines
    if path.endswith((".sh", ".sh.tpl")) or path == SHELL_INIT:
        return shell_loops, shell_comment_lines
    if path.endswith((".c", ".cc", ".h")):
        return cxx_loops, cxx_comment_lines
    return None


def waiting_loop_scan(path, text):
    """([(line, last line, reasons)], {line: (comment, alone)}) for
    a Python, shell or C or C++ file, or None for any other."""
    scan = loop_scanner(path)
    if scan is None:
        return None
    loops, comment_lines_of = scan
    found = loops(text)
    if not found:
        return [], {}
    return found, {number: (piece, alone) for number, piece, alone in
                   comment_lines_of(text)}


def waiting_loops(root, tracked=None):
    """A loop that sleeps or counts attempts is a timer or a retry budget
    (docs/style.md 1.11 and 1.12): reported unless it carries the approval
    comment or an `unknowable:` comment, or, when it only sleeps, a
    `cannot signal:` comment. A sleep in a guest script that
    tools/repo_shape_sleeps.txt counts belongs to that list, which only
    shrinks and which guest_sleeps keeps from growing; it is not reported
    again, but a retry budget in the same script is. The loops that existed
    when the check was switched on are counted per file in
    tools/repo_shape_waiting_loops.txt, a list that only shrinks: a file with
    more than its count has every one of its loops reported. An unmodified
    carried copy is exempt."""
    exempt = unmodified_copies(root)
    listed = known_sleeps(root)
    known = known_counts(root, WAITING_LOOPS_LIST)
    found = {}
    problems = []
    for path in sorted(tracked_files(root, tracked)):
        if path in exempt or loop_scanner(path) is None:
            continue
        try:
            scanned = waiting_loop_scan(path, read(root, path))
        except SyntaxError as error:
            problems.append(problem(
                path, "cannot be parsed (%s)" % error.msg,
                "fix the syntax error", WAITING_LOOPS_ANCHOR))
            continue
        if scanned is None:
            continue
        loops, comments = scanned
        for line, last, reasons in loops:
            if path in listed:
                reasons = [r for r in reasons if r != SLEEPS]
            if reasons and not excused(comments, line, last,
                                       COUNTS not in reasons):
                found.setdefault(path, []).append((line, reasons))
    for path, sites in sorted(found.items()):
        allowed = known.get(path, 0)
        if len(sites) <= allowed:
            continue
        beyond = ("" if not allowed else
                  ", one of %d in the file, %d known (the list %s does not "
                  "grow)" % (len(sites), allowed, WAITING_LOOPS_LIST_PATH))
        for line, reasons in sites:
            problems.append(problem(
                "%s:%d" % (path, line),
                "loop " + " and ".join(reasons) + beyond,
                WAITING_LOOPS_FIX, WAITING_LOOPS_ANCHOR))
    for path in sorted(known):
        actual = len(found.get(path, ()))
        if actual < known[path]:
            problems.append(problem(
                WAITING_LOOPS_LIST_PATH,
                "lists %d for %s, which has %d (the list only shrinks)" %
                (known[path], path, actual),
                "set the count for %s to %d, or take the entry off" %
                (path, actual), WAITING_LOOPS_ANCHOR))
    return problems


# The openings that make a question one a yes answers well, so that a no is
# a finding on every question of every checklist.
# A checklist link, label and target: a follow-up link must name the row it
# points to, so the check needs the label, not only the target.


# A fact-checker reports a verdict and changes nothing, as a reviewer does.


# Chosen: the head of a note is a title, a few lines of provenance and the
# two model lines.
# A name's family is the first family below with a key that starts one of the
# name's words (`max/claude-sonnet-5-5#high`, `agy/gemini-3.8-flash-high`,
# `opencode-go/glm-5`): a model checks its own family's claims no better than
# its own.


FOLLOWUPS_DIR = followups.FOLLOWUPS_DIR_PATH
FOLLOWUPS_README = FOLLOWUPS_DIR + "/README.md"
FOLLOWUPS_NO_ROWS = ("README.md", "BUILD.bazel")


def followup_rows(root):
    """(rows, problems) of docs/plan/followups/, one file per row; none of
    either for a tree without the directory."""
    files = followups.read_dir(os.path.join(root, FOLLOWUPS_DIR))
    if files is None:
        return [], []
    return followups.parse_files(
        {name: text for name, text in files.items()
         if name not in FOLLOWUPS_NO_ROWS})


def followup_defects(root):
    """Each file of docs/plan/followups/ but its README and BUILD file is a
    row tools/agents/followups.py can read, and an open row has one owner who
    exists (F4086)."""
    problems = []
    for found in followup_rows(root)[1]:
        name, what = found.split(": ", 1)
        problems.append(problem(
            "%s/%s" % (FOLLOWUPS_DIR, name), what,
            "write the row as %s says" % FOLLOWUPS_README, MECHANIZE_RULE))
    return problems


def xfstests_slow_shards(root):
    """Keep slow shards small enough that a timeout cannot strand a mate."""
    build = "test/qemu/BUILD.bazel"
    # BUILD's assignment and dict literal use Python-compatible Starlark.
    # Parse that literal with ast, not the evaluated graph: the table itself
    # is the source used by both target and suite comprehensions.
    tree = ast.parse(read(root, build))
    table = next(ast.literal_eval(node.value) for node in tree.body
                 if isinstance(node, ast.Assign) and any(
                     isinstance(target, ast.Name) and
                     target.id == "XFSTESTS_SLOW_SHARDS"
                     for target in node.targets))
    guest = "test/qemu/guest/xfstests"
    common = len(re.findall(r"^generic/", read(root, guest + ".slow"), re.M))
    problems = []
    for fstype in ("ext4", "xfs", "btrfs"):
        count = common + len(re.findall(
            r"^generic/", read(root, guest + "." + fstype + ".slow"), re.M))
        # Two 1500 s tests fit the existing 3400 s run budget.
        expected = (count + 1) // 2
        if table[fstype] != expected:
            problems.append(problem(
                build, "%s: %d slow shards, need %d for %d tests" %
                (fstype, table[fstype], expected, count),
                "set XFSTESTS_SLOW_SHARDS[%r] to %d and re-derive the "
                "cost order in xfstests*.slow" % (fstype, expected),
                "docs/rules/style/load-agnostic-tests.md"))
    return problems


# The timeout classes of Bazel 9 and the limit the guest has under each
# (scripts/run-qemu.sh: the limit less the smaller of 60 s and a quarter of
# it); a `_uml` test has the same share: uml_runner takes its limit from
# the same rule (test/qemu/sysrq_dump.h, GuestLimitSeconds).
GUEST_LIMIT_BUILDS = ("plain", "asan", "ubsan", "msan", "tsan", "coverage")
BAZEL_CLASS_SECONDS = {"short": 60, "moderate": 300, "long": 900,
                       "eternal": 3600}


def guest_limit_table(root):
    """test/qemu/guest_limits.bzl's tables agree with their list and with
    their measurements."""
    bzl = "test/qemu/guest_limits.bzl"
    listing = "test/qemu/guest_limits_unmeasured.txt"
    text = read(root, bzl)
    rule = "docs/rules/style/test-tiers.md"
    row_form = re.compile(
        r'    "(//[^"]+)": \("(\w+)", (\d+), ([\d.]+), ([\d.]+), "[^"]+", '
        r'"(\w+)"\),')
    table = re.search(r"^GUEST_LIMITS = \{\n(.*?)^\}", text, re.M | re.S)
    measured, problems = [], []
    for line in (table.group(1) if table else "").splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        row = row_form.fullmatch(line)
        if row:
            measured.append(row.groups())
            continue
        label = re.match(r'\s*"([^"]*)"', line)
        problems.append(problem(
            bzl, "the row of %s is not of the form `    \"LABEL\": "
            "(\"CLASS\", RUNS, MEDIAN, MAX, \"DATE\", \"BUILD\"),` on one "
            "line, with nothing after the comma, so it is not checked: %r" % (
                label.group(1) if label else "?", line.strip()),
            "write the row in that form, six fields, the build (plain, "
            "asan, ubsan, msan, tsan or coverage) last; a comment goes on a "
            "line of its own", rule))
    block = re.search(r"^UNMEASURED = \[\n(.*?)^\]", text, re.M | re.S)
    unmeasured = set(re.findall(r'^    "(//[^"]+)",$',
                                block.group(1) if block else "", re.M))
    listed = {line.strip() for line in read(root, listing).splitlines()
              if line.strip() and not line.startswith("#")}
    for label in sorted(unmeasured - listed):
        problems.append(problem(
            bzl, "%s is in UNMEASURED and not in %s" % (label, listing),
            "a test enters the list of tests with no measurement only by a "
            "Grows: trailer: add the row to the list, or measure the test "
            "and give it a row of GUEST_LIMITS", rule))
    for label in sorted(listed - unmeasured):
        problems.append(problem(
            listing, "%s is listed and not in UNMEASURED" % label,
            "delete the row (a test that has a measured class has left the "
            "list), or put the label back in UNMEASURED", rule))
    for label, name, _runs, _median, longest, build in measured:
        if build not in GUEST_LIMIT_BUILDS:
            problems.append(problem(
                bzl, "%s names the build %s for its longest run, which is "
                "none of plain, asan, ubsan, msan, tsan and coverage" % (
                    label, build),
                "name the build that gave the longest run", rule))
        if label in unmeasured:
            problems.append(problem(
                bzl, "%s is in GUEST_LIMITS and in UNMEASURED" % label,
                "delete it from UNMEASURED and from " + listing, rule))
        limit = BAZEL_CLASS_SECONDS.get(name)
        if limit is None:
            problems.append(problem(
                bzl, "%s has the class %s, which is none of short, "
                "moderate, long and eternal" % (label, name),
                "set one of the four classes", rule))
            continue
        limit -= min(60, limit // 4)
        if 2 * float(longest) > limit:
            problems.append(problem(
                bzl, "%s has the class %s, whose guest limit %d s is under "
                "twice its longest run, %s s" % (label, name, limit, longest),
                "raise the class to the smallest whose guest limit is at "
                "least twice the longest run (short 45 s, moderate 240 s, "
                "long 840 s, eternal 3540 s; a _uml test has the same), with "
                "the new observation", rule))
    return problems


NOT_A_LITERAL = object()


def build_calls(tree, function, name):
    """The calls of `function` in a parsed BUILD file whose name is `name`,
    with their keyword arguments: a literal's value, NOT_A_LITERAL for an
    expression (a glob, a variable, `**kwargs` under the key "**"), and no
    key for an argument not written."""
    found = []
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Call) and
                isinstance(node.func, ast.Name) and node.func.id == function):
            continue
        keywords = {}
        for keyword in node.keywords:
            try:
                value = ast.literal_eval(keyword.value)
            except ValueError:
                value = NOT_A_LITERAL
            keywords[keyword.arg or "**"] = value
        if keywords.get("name") == name:
            found.append(keywords)
    return found


LTP_BUILD = "third_party/ltp/BUILD.ltp"
LTP_README = "third_party/ltp/README.md"
LTP_STUB_BUILD = "third_party/ltp/BUILD.bazel"
LTP_STUB_LABEL = "@dircachefs//third_party/ltp:pkg_config"
LTP_STUB_DIR = "third_party/ltp/"
LTP_WRAP_RULE = "docs/rules/style/bazel-style.md"
LTP_STUB_RULE = "docs/rules/style/cpp-over-shell.md"
LTP_MAP_RULE = "docs/rules/style/comments-are-facts.md"
LTP_PIN_RULE = "docs/rules/style/third-party-by-bazel.md"
# What fcntl15.c asserts, and what the README's fcntl15 MAP entry must
# say: after the parent closes only fd[0], before fd[1] closes, both
# regions are re-lockable in the DUP and OPEN cases (the POSIX any-close
# rule drops both locks at the first close), while in the FORK case
# region two stays locked while the locking child lives.
LTP_FCNTL15_FACTS = (
    ("closes only `fd[0]`",
     "that the parent closes only fd[0] before the re-locking"),
    ("re-lockable before `fd[1]` closes",
     "that in the DUP and OPEN cases both regions are re-lockable "
     "before fd[1] closes"),
    ("region two stays locked",
     "that in the FORK case region two stays locked"),
)


def ltp_read_build(root, path, rule, fix):
    """The text and parse tree of the Bazel file `path` of the LTP overlay,
    and the problems that stop it: a file the check cannot read, or that
    does not parse, is a problem, not a pass (`fix` says what to do)."""
    text = read_text_or_none(root, path)
    if text is None:
        return None, None, [problem(
            path, "is missing or unreadable, so the LTP overlay cannot be "
            "read", fix, rule)]
    try:
        return text, ast.parse(text), []
    except (SyntaxError, ValueError) as error:
        return None, None, [problem(
            path, "does not parse, so the overlay cannot be read: %s" % error,
            "make it parse", rule)]


def ltp_overlay(root):
    """F1131: the LTP pin's overlay (third_party/ltp/) is well formed: its
    BUILD file wraps at 80 columns, its pkg-config stub is an in-tree C++
    cc_binary that the configure genrule copies from its tools (no C
    written and compiled in the genrule), and the README's fcntl15 MAP
    entry says what fcntl15.c asserts; a file the check cannot read is a
    problem, not a pass."""
    build, tree, problems = ltp_read_build(
        root, LTP_BUILD, LTP_PIN_RULE, "restore it, or change ltp_overlay in "
        "tools/repo_shape.py with the new shape")
    if problems:
        return problems
    for number, line in enumerate(build.splitlines(), 1):
        if len(line) > 80:
            problems.append(problem(
                LTP_BUILD,
                "line %d is %d columns, over the 80-column limit" % (
                    number, len(line)),
                "wrap it to 80 columns", LTP_WRAP_RULE))
    problems.extend(ltp_stub_target(root))
    problems.extend(ltp_stub_genrule(tree))
    problems.extend(ltp_map_entry(read_text_or_none(root, LTP_README)))
    return problems


def ltp_stub_target(root):
    """The pkg-config stub of the LTP overlay is an in-tree C++ cc_binary
    named pkg_config whose .cc srcs are in the tree."""
    _, stub_tree, problems = ltp_read_build(
        root, LTP_STUB_BUILD, LTP_STUB_RULE,
        "restore the in-tree pkg_config target")
    if problems:
        return problems
    stubs = build_calls(stub_tree, "cc_binary", "pkg_config")
    if len(stubs) != 1:
        problems.append(problem(
            LTP_STUB_BUILD,
            "%d cc_binary calls named pkg_config, want 1 (the pkg-config "
            "stub)" % len(stubs),
            "make the stub a cc_binary named pkg_config with a .cc src",
            LTP_STUB_RULE))
    else:
        if not stubs[0].get("testonly"):
            problems.append(problem(
                LTP_STUB_BUILD, "the pkg_config stub is not testonly",
                "mark the stub testonly", LTP_STUB_RULE))
        srcs = stubs[0].get("srcs")
        if not (isinstance(srcs, (list, tuple)) and srcs and
                all(isinstance(src, str) and src.endswith(".cc")
                    for src in srcs)):
            problems.append(problem(
                LTP_STUB_BUILD,
                "the pkg_config stub's srcs is %s, not a literal list of "
                ".cc files" % ("missing" if srcs is None else "an "
                               "expression"),
                "give it a literal list of the .cc files it compiles",
                LTP_STUB_RULE))
        else:
            for src in srcs:
                if read_text_or_none(root, LTP_STUB_DIR + src) is None:
                    problems.append(problem(
                        LTP_STUB_DIR + src,
                        "is named by the pkg_config stub but missing",
                        "add the stub's .cc source", LTP_STUB_RULE))
    return problems


def ltp_stub_genrule(tree):
    """The configure genrule of the LTP overlay names the pkg-config stub in
    its tools and copies it from there into the configure tree's bin/."""
    problems = []
    rules = build_calls(tree, "genrule", "configure_run")
    if len(rules) != 1:
        problems.append(problem(
            LTP_BUILD,
            "%d genrule calls named configure_run, want 1" % len(rules),
            "keep the configure genrule named configure_run",
            LTP_PIN_RULE))
    else:
        tools = rules[0].get("tools")
        if not (isinstance(tools, (list, tuple)) and
                LTP_STUB_LABEL in tools):
            problems.append(problem(
                LTP_BUILD,
                "the configure genrule's tools do not name %s, "
                "so the stub is not a declared tool" % LTP_STUB_LABEL,
                "add %s to the genrule's tools" % LTP_STUB_LABEL,
                LTP_STUB_RULE))
        cmd = rules[0].get("cmd")
        if not (isinstance(cmd, str) and "location " + LTP_STUB_LABEL in cmd):
            problems.append(problem(
                LTP_BUILD,
                "the configure genrule's cmd does not copy the stub from "
                "$(location %s), so the stub is written or "
                "compiled in the genrule" % LTP_STUB_LABEL,
                "copy the stub from its tools into the configure tree",
                LTP_STUB_RULE))
    return problems


def ltp_map_entry(readme):
    """The fcntl15 MAP entry of the LTP README says what fcntl15.c
    asserts: each fact of LTP_FCNTL15_FACTS, in the entry's parenthesis
    (from "fcntl15 (" to the first ");")."""
    if readme is None:
        return [problem(
            LTP_README, "is missing or unreadable, so the MAP cannot be "
            "read", "restore it, or change ltp_overlay in "
            "tools/repo_shape.py with the new shape", LTP_PIN_RULE)]
    start = readme.find("fcntl15 (")
    if start < 0:
        return [problem(
            LTP_README, "has no fcntl15 MAP entry",
            "add the entry, read from fcntl15.c", LTP_MAP_RULE)]
    end = readme.find(");", start)
    if end < 0:
        return [problem(
            LTP_README, "the fcntl15 MAP entry is not closed",
            "close the entry's parenthesis", LTP_MAP_RULE)]
    entry = readme[start:end]
    return [problem(
        LTP_README, "the fcntl15 MAP entry does not say %s" % fact,
        "correct the entry to what fcntl15.c asserts", LTP_MAP_RULE)
        for phrase, fact in LTP_FCNTL15_FACTS if phrase not in entry]


MODELS_LIST = ("tools", "repo_shape_models.txt")
MODELS_LIST_PATH = "/".join(MODELS_LIST)
MODELS_RULE = "docs/rules/process/formal-model-everything.md"
MODELS_GAP = "gap:"
MODELS_NONE = "-"


def strip_tla(text):
    """A TLA+ file without its comments (nested (* ... *), \\* lines) and
    string literals, so an EXTENDS in a comment cannot count."""
    out = []
    i, n = 0, len(text)
    depth = 0
    while i < n:
        c = text[i]
        if depth > 0:
            if text.startswith("(*", i):
                depth += 1
                i += 2
                continue
            if text.startswith("*)", i):
                depth -= 1
                i += 2
                continue
            i += 1
            continue
        if text.startswith("(*", i):
            depth = 1
            i += 2
            continue
        if text.startswith("\\*", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
            continue
        if c == '"':
            j = text.find('"', i + 1)
            i = n if j < 0 else j + 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def tla_extends(text):
    """The EXTENDS line of a TLA+ file, empty if it has none."""
    match = re.search(r"(?m)^\s*EXTENDS\s+(.+)$", strip_tla(text))
    return match.group(1).strip() if match else ""


def registry_problem(what, fix):
    return problem(MODELS_LIST_PATH, what, fix, MODELS_RULE)


def model_registry(root):
    """(components, gaps, problems) of tools/repo_shape_models.txt: the rows
    `component | sources | model | trace spec` in order as {name: (sources,
    model, trace)}, the `gap: component | reason` lines as {name: reason}
    (a gap with no reason is a problem and excuses nothing), and the rows
    and lines that do not parse."""
    components, gaps, problems = {}, {}, []
    if not isfile(os.path.join(root, *MODELS_LIST)):
        return components, gaps, [registry_problem(
            "is missing, so no component is known to have a model or a "
            "gap (no answer)",
            "write it: one `component | sources | model | trace spec` row "
            "per stateful or concurrent component")]
    for number, line in enumerate(read(root, *MODELS_LIST).splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith(MODELS_GAP):
            name, _, reason = line[len(MODELS_GAP):].partition("|")
            name, reason = name.strip(), reason.strip()
            if name in gaps:
                problems.append(registry_problem(
                    "has a gap for %s twice (line %d)" % (name, number),
                    "keep one `gap:` line per component"))
            elif not reason:
                problems.append(registry_problem(
                    "has a gap for %s with no reason (line %d)" %
                    (name, number),
                    "write `gap: %s | <one line: why it has no model or no "
                    "trace spec, with its evidence>`" % name))
            else:
                gaps[name] = reason
            continue
        fields = [field.strip() for field in line.split("|")]
        name = fields[0] or "?"
        if len(fields) != 4 or not all(fields):
            problems.append(registry_problem(
                "row for %s (line %d) is not `component | sources | model | "
                "trace spec`" % (name, number),
                "write four non-empty fields, `-` for none"))
        elif name in components:
            problems.append(registry_problem(
                "lists %s twice (line %d)" % (name, number),
                "keep one row per component"))
        else:
            components[name] = tuple(fields[1:])
    return components, gaps, problems


def registry_source_problems(root, name, sources):
    """The paths or globs of `sources` (comma-separated) that match nothing."""
    problems = []
    for source in (part.strip() for part in sources.split(",")):
        matches = glob_files(root, source)
        if not source or not matches:
            problems.append(registry_problem(
                "lists %s with the source path %s, which does not exist" %
                (name, source),
                "name the component's real files, as a path or a glob that "
                "matches"))
    return problems


def registry_model_file(root, name, kind, path, problems):
    """Whether `path` is an existing formal/<name>.tla; if it names a file
    and is not one, a problem is added."""
    if path == MODELS_NONE:
        return False
    if not (path.startswith("formal/") and path.endswith(".tla") and
            path.count("/") == 1):
        problems.append(registry_problem(
            "lists %s with the %s %s, which is not a formal/<module>.tla" %
            (name, kind, path),
            "name a TLA+ module of formal/, or `-` and a `gap:` line"))
        return False
    if not isfile(os.path.join(root, path)):
        problems.append(registry_problem(
            "lists %s with the %s %s, which does not exist" %
            (name, kind, path),
            "write %s, or name the file that exists, or `-` and a `gap:` "
            "line" % path))
        return False
    return True


def formal_model_registry(root):
    """Every stateful or concurrent component of tools/repo_shape_models.txt
    has a formal/ model and a trace spec that EXTENDs it, or a `gap:` line
    with its reason; the files and source paths it names exist; a gap for a
    component that has both is stale (the list only shrinks); a registry of
    no component is no answer (docs/rules/process/formal-model-everything.md).
    A trace spec covers a model if its EXTENDS line names it (the same reading
    as the trace specs of formal/)."""
    components, gaps, problems = model_registry(root)
    if not isfile(os.path.join(root, *MODELS_LIST)):
        return problems
    if not components:
        problems.append(registry_problem(
            "lists no component, so it says nothing about which models "
            "cover what (no answer)",
            "list every stateful or concurrent component"))
    complete = set()
    for name, (sources, model, trace) in components.items():
        problems += registry_source_problems(root, name, sources)
        has_model = registry_model_file(root, name, "model", model, problems)
        has_trace = registry_model_file(root, name, "trace spec", trace,
                                        problems)
        gap = "has a gap line" if name in gaps else None
        fix = ("add the %s to formal/ (in the same change as the code or in "
               "an earlier model step), or give it a `gap:` line with the "
               "reason it has none")
        if model == MODELS_NONE and trace != MODELS_NONE:
            problems.append(registry_problem(
                "lists %s with the trace spec %s but no model, which it "
                "cannot EXTEND" % (name, trace),
                "name the model, or drop the trace spec"))
        elif model == MODELS_NONE and not gap:
            problems.append(registry_problem(
                "lists %s with no model and no gap" % name,
                fix % "model and its trace spec"))
        elif has_model and trace == MODELS_NONE and not gap:
            problems.append(registry_problem(
                "lists %s with the model %s but no trace spec and no gap" %
                (name, model), fix % "trace spec"))
        elif has_model and has_trace:
            module = os.path.basename(model)[:-len(".tla")]
            extends = tla_extends(read(root, trace))
            if re.search(r"\b%s\b" % re.escape(module), extends):
                complete.add(name)
            else:
                problems.append(registry_problem(
                    "lists %s with the trace spec %s, whose EXTENDS line "
                    "(%s) does not name the model %s" %
                    (name, trace, extends or "none", module),
                    "make %s EXTEND %s, or name the trace spec that does" %
                    (trace, module)))
    for name in gaps:
        if name not in components:
            problems.append(registry_problem(
                "has a gap for %s, which is no listed component" % name,
                "take the `gap:` line off, or list the component"))
        elif name in complete:
            problems.append(registry_problem(
                "has a gap for %s, which now has a model and a trace spec "
                "(the list only shrinks)" % name,
                "take the `gap:` line off %s" % MODELS_LIST_PATH))
    return problems


BAZEL_CLIENTS_LIST = ("tools", "repo_shape_bazel_clients.txt")
BAZEL_CLIENTS_LIST_PATH = "/".join(BAZEL_CLIENTS_LIST)
BAZEL_GATE_RULE = "docs/rules/process/parallelism-and-budget.md"
BAZEL_CLIENT_DIRECTORIES = ("tools/", ".github/", "test/", "bench/")
SHELL_SUFFIXES = (".sh", ".bash", ".yml", ".yaml")
BAZEL_PROGRAMS = ("bazel", "bazelisk")
# The commands that the pinned Bazel's `bazel help` lists: the word after the
# program that makes a line a call.
BAZEL_COMMANDS = frozenset((
    "aquery", "build", "canonicalize-flags", "clean", "coverage", "cquery",
    "dump", "fetch", "help", "info", "license", "mobile-install", "mod",
    "print_action", "query", "run", "shutdown", "test", "vendor", "version"))
# The startup options that take a value, as `bazel help startup_options` of
# Bazel 9.2.0 lists them (the options typed as a string, integer, path or hash
# function, not the booleans). That text says an option and its value "must not
# contain any space", yet the client also reads `--output_base /o` with the
# value as the next word, which the gate refuses (bazel_gate.startup_end): so
# the scan skips the value, to see the call and tell the author to route it.
BAZEL_STARTUP_OPTIONS_WITH_VALUE = frozenset((
    "--bazelrc", "--connect_timeout_secs", "--digest_function",
    "--experimental_cgroup_parent", "--extra_classpath",
    "--failure_detail_out", "--host_jvm_args", "--io_nice_level",
    "--local_startup_timeout_secs", "--macos_qos_class", "--max_idle_secs",
    "--output_base", "--output_user_root", "--server_javabase",
    "--server_jvm_out"))
# Words that come before the program of a command and are not another one.
SHELL_PREFIX_WORDS = frozenset((
    "if", "then", "do", "else", "elif", "while", "until", "!", "{", "exec",
    "time", "sudo", "command", "env", "nohup", "-", "run:"))
ENV_ASSIGNMENT_RE = re.compile(r"^[A-Za-z_]\w*=")
# A list that begins with the program, as a string: `["bazel", "build",
# ...]`, `["bazel", *args]` or `["bazel"] + rest`; or begins with a name that
# holds it and a command: `[bazel_bin, "run", ...]`. Not a call's arguments
# (`add("bazelisk", ...)`), a tuple of names or a set.
PYTHON_LITERAL_ARGV_RE = re.compile(
    r"""\[\s*["']bazel(?:isk)?["']\s*(?:,|\]\s*\+)"""
    r"""(?:\s*["'](?P<command>[\w-]+)["'])?""")
PYTHON_NAMED_ARGV_RE = re.compile(
    r"""\[\s*[\w.]*bazel\w*\s*,\s*["'](?P<command>[\w-]+)["']""")
CXX_LITERAL_ARGV_RE = re.compile(
    r"""\{\s*"bazel(?:isk)?"\s*,(?:\s*"(?P<command>[\w-]+)")?""")
CXX_NAMED_ARGV_RE = re.compile(
    r"""\{\s*[\w.]*bazel\w*\s*,\s*"(?P<command>[\w-]+)\"""")
BAZEL_UNKNOWN_COMMAND = "..."


def shell_commands(line):
    """The simple commands of one line of shell or of a workflow, each as its
    words, cut at `;`, `&`, `|`, `(`, `)`, `$(` and a backtick (a command
    substitution starts a command also inside double quotes, and its end
    returns to them); a comment is left off. Quoting is read, not
    interpreted: a word keeps its quotes."""
    commands, command, word = [], [], []
    quote = None
    # The closer of each open command substitution, and the quote to return to.
    nested = []
    i = 0

    def end_word():
        if word:
            command.append("".join(word))
            word.clear()

    def end_command():
        end_word()
        if command:
            commands.append(command[:])
            command.clear()

    while i < len(line):
        c = line[i]
        closer = nested[-1][0] if nested else None
        if quote == "'":
            word.append(c)
            quote = None if c == "'" else quote
        elif c == "\\":
            word.append(line[i:i + 2])
            i += 1
        elif line.startswith("$(", i) or (c == "`" and closer != "`"):
            end_command()
            nested.append(("`" if c == "`" else ")", quote))
            quote = None
            i += 0 if c == "`" else 1
        elif quote is None and c == closer:
            end_command()
            quote = nested.pop()[1]
        elif quote == '"':
            word.append(c)
            quote = None if c == '"' else quote
        elif c in "'\"":
            word.append(c)
            quote = c
        elif c == "#" and not word:
            break
        elif c in ";&|()":
            end_command()
        elif c.isspace():
            end_word()
        else:
            word.append(c)
        i += 1
    end_command()
    return commands


def shell_bazel_command(words):
    """The Bazel command that the simple command `words` runs (the first
    word after the program that is not a startup option), or None."""
    start = 0
    while start < len(words) and (words[start] in SHELL_PREFIX_WORDS or
                                  ENV_ASSIGNMENT_RE.match(words[start])):
        start += 1
    if start >= len(words) or words[start] not in BAZEL_PROGRAMS:
        return None
    value_next = False
    for word in words[start + 1:]:
        if value_next:
            value_next = False
        elif word.startswith("-"):
            value_next = word in BAZEL_STARTUP_OPTIONS_WITH_VALUE
        else:
            return word if word in BAZEL_COMMANDS else None
    return None


def argv_command(match):
    """The command a Python or C++ argv match names, else "..." (`*args`,
    or a list that goes on with a variable)."""
    command = match.groupdict().get("command")
    return command if command in BAZEL_COMMANDS else BAZEL_UNKNOWN_COMMAND


def line_bazel_commands(path, line):
    """The Bazel commands that one line of the file `path` runs."""
    stripped = line.strip()
    if path.endswith(SHELL_SUFFIXES):
        found = [shell_bazel_command(words) for words in shell_commands(line)]
        return [command for command in found if command]
    if path.endswith(".py") and not stripped.startswith("#"):
        patterns = (PYTHON_LITERAL_ARGV_RE, PYTHON_NAMED_ARGV_RE)
    elif path.endswith((".cc", ".h")) and not stripped.startswith(
            ("//", "*", "/*")):
        patterns = (CXX_LITERAL_ARGV_RE, CXX_NAMED_ARGV_RE)
    else:
        return []
    return [argv_command(match) for pattern in patterns
            for match in pattern.finditer(line)]


def bazel_calls(path, text):
    """[(line number, command)] of the lines of a script or tool that run
    Bazel: at the command position of a shell or workflow line, or as the
    first element of a Python or C++ argv. Text in prose or in a comment is
    not a call."""
    return [(number, command)
            for number, line in enumerate(text.splitlines(), 1)
            for command in line_bazel_commands(path, line)]


def bazel_client_files(tracked):
    """The files the check reads: scripts and tools under tools/, .github/,
    test/ and bench/. A test's `bazel` is a stand-in or text under test."""
    return [path for path in sorted(tracked)
            if path.startswith(BAZEL_CLIENT_DIRECTORIES) and
            path.endswith(SHELL_SUFFIXES + (".py", ".cc", ".h")) and
            not re.search(r"_test\.[a-z]+$", path)]


def bazel_clients_problem(what, fix):
    return problem(BAZEL_CLIENTS_LIST_PATH, what, fix, BAZEL_GATE_RULE)


def bazel_clients_list(root):
    """({path: reason}, problems) of tools/repo_shape_bazel_clients.txt: the
    rows `path | reason`. A row with no reason is a problem and excuses
    nothing."""
    listed, problems = {}, []
    if not isfile(os.path.join(root, *BAZEL_CLIENTS_LIST)):
        return listed, [bazel_clients_problem(
            "is missing, so no file is known to run Bazel outside the gate "
            "(no answer)",
            "write it: one `path | reason` row per file that runs Bazel "
            "and is not run through the gate")]
    for number, line in enumerate(
            read(root, *BAZEL_CLIENTS_LIST).splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        path, _, reason = (part.strip() for part in line.partition("|"))
        if path in listed:
            problems.append(bazel_clients_problem(
                "lists %s twice (line %d)" % (path, number),
                "keep one row per file"))
        elif not reason:
            problems.append(bazel_clients_problem(
                "has a row for %s with no reason (line %d)" %
                (path, number),
                "write `%s | <why it runs Bazel outside the gate>`" % path))
        else:
            listed[path] = reason
    return listed, problems


def bazel_through_the_gate(root, tracked=None):
    """Every Bazel client goes through the gate, tools/agents/bazel_gate.py
    (docs/rules/process/parallelism-and-budget.md). A script or tool of
    tools/, .github/, test/ or bench/ that runs `bazel` or `bazelisk`
    otherwise than as `python3 -I tools/agents/bazel_gate.py bazel ...` (the
    gate runs it, so a name that holds the gate is no call) is reported with
    its file and line, unless tools/repo_shape_bazel_clients.txt lists the
    file with a reason; a row for a file that runs no Bazel outside the gate
    is stale (the list only shrinks). The scan reads the program as a literal
    or as a name with `bazel` in it, at the command position of a line: not
    a program held in another variable, and not a test file."""
    tracked = set(tracked_files(root, tracked))
    listed, problems = bazel_clients_list(root)
    if not isfile(os.path.join(root, *BAZEL_CLIENTS_LIST)):
        return problems
    calls = {}
    for path in bazel_client_files(tracked):
        found = bazel_calls(path, read(root, path))
        if found:
            calls[path] = found
    for path, found in calls.items():
        if path in listed:
            continue
        for number, command in found:
            problems.append(problem(
                "%s:%d" % (path, number),
                "runs `bazel %s` outside the gate" % command,
                "put `python3 -I tools/agents/bazel_gate.py` in front of "
                "it, or list the file in %s with the reason it needs none" %
                BAZEL_CLIENTS_LIST_PATH,
                BAZEL_GATE_RULE))
    for path in listed:
        if path not in tracked:
            problems.append(bazel_clients_problem(
                "lists %s, which does not exist" % path,
                "take the row off"))
        elif path not in calls:
            problems.append(bazel_clients_problem(
                "lists %s, which runs no bazel outside the gate (the list "
                "only shrinks)" % path,
                "take the row for %s off" % path))
    return problems


LIBRARIES_LIST = ("tools", "repo_shape_libraries.txt")
LIBRARIES_LIST_PATH = "/".join(LIBRARIES_LIST)
ONE_COPY_LIST = ("tools", "repo_shape_one_copy.txt")
ONE_COPY_LIST_PATH = "/".join(ONE_COPY_LIST)
ONE_COPY_RULE = "docs/rules/style/one-copy-of-each-library.md"
ONE_COPY_CLOSURE = ("dcfs", "shipped_deps.txt")
ONE_COPY_CLOSURE_PATH = "/".join(ONE_COPY_CLOSURE)
# The inputs the providers are read from, all offline: the module graph
# (MODULE.bazel.lock lists the version Bazel selected of every module,
# transitive ones included), MODULE.bazel's own pins, tools/sbom/pins.json
# and the Debian tables the SBOM reads before it merges equal purls.
ONE_COPY_INPUTS = (
    "MODULE.bazel", "MODULE.bazel.lock", "tools/sbom/pins.json",
    "tools/sbom/debian_sources.tsv", "third_party/debian/debs.lock",
    "third_party/debian/trixie_host.lock",
    "third_party/debian/trixie_guest.lock",
    "third_party/debian/trixie_python.lock",
    "third_party/debian/trixie_xfstests.lock",
    "third_party/debian/trixie_xfstests_build.lock", ONE_COPY_CLOSURE_PATH)
# The .deb locks of the rootfs and of the trixie sets (F1338): each source
# package is one provider, at one version across all of them.
ONE_COPY_DEB_LOCKS = (
    "third_party/debian/debs.lock", "third_party/debian/trixie_host.lock",
    "third_party/debian/trixie_guest.lock",
    "third_party/debian/trixie_python.lock",
    "third_party/debian/trixie_xfstests.lock",
    "third_party/debian/trixie_xfstests_build.lock")
LINKED = "linked"
OUTSIDE = "outside"
UNIVERSES = (LINKED, OUTSIDE)
PROVIDER_KINDS = ("module", "repository", "toolchain", "toolchain-deb",
                  "rootfs-deb")
NO_LIBRARY = "-"
# MODULE.bazel calls that make a repository with no sources of its own: a stub
# (empty_libraries, for a dependency that a switched-off overlay still
# names) and an overlay (llvm_configure, which lays BUILD files over another
# pin's source). Each is a provider that needs a row, and none supplies a
# library: the library is the pin whose source it is, or nothing.
SOURCELESS_CALLS = {"empty_libraries": "a stub",
                    "llvm_configure": "an overlay"}
PLAN_PHASES_GLOB = "docs/plan/phases/*.md"
PLAN_STEP_RE = re.compile(r"^\d+(?:\.\d+)?[0-9a-z]*$")
PLAN_HEADING_RE = re.compile(r"(?m)^##+ (\d+(?:\.\d+)?[0-9a-z]*)\s")
FOLLOWUP_ID_RE = re.compile(r"^F\d+$")


def one_copy_problem(path, what, fix):
    return problem(path, what, fix, ONE_COPY_RULE)


def sourceless_pins(module):
    """{provider: (what it is, call)} of the stubs and overlays in the text of
    MODULE.bazel (SOURCELESS_CALLS), by the `name` of each call."""
    found = {}
    for node in ast.parse(module).body:
        if not (isinstance(node, ast.Expr) and isinstance(node.value, ast.Call)
                and isinstance(node.value.func, ast.Name)
                and node.value.func.id in SOURCELESS_CALLS):
            continue
        call = node.value.func.id
        for keyword in node.value.keywords:
            if keyword.arg == "name":
                found["repository:" + ast.literal_eval(keyword.value)] = (
                    SOURCELESS_CALLS[call], call)
    return found


def one_copy_providers(root):
    """({provider: version}, problems) of every pin the check classifies.

    A provider is `kind:name`: a module the lock selects (a module selected
    in two versions is reported: it is two copies), an http_archive or
    http_file, the toolchain's runtime pin, a Debian source package of the
    toolchain or of the NFS rootfs (the binary packages of one source are one
    copy).
    """
    providers, duplicates = {}, []
    module = read(root, "MODULE.bazel")
    pins = json.loads(read(root, "tools/sbom/pins.json"))
    table = read(root, "tools/sbom/debian_sources.tsv")

    def modules():
        lock = sbom.parse_lock_versions(read(root, "MODULE.bazel.lock"))
        for name, version in lock.items():
            providers["module:" + name] = version

    def repositories():
        for name, kwargs in sbom.parse_module(module)[1].items():
            how = pins.get("repository", {}).get(name, {}).get("version")
            providers["repository:" + name] = (
                sbom.repo_version(name, kwargs, how) if how else "unknown")
        for provider, (_, call) in sourceless_pins(module).items():
            providers[provider] = call

    def toolchain_debs():
        for _, source, _, source_version, _ in sbom.parse_debs(
                sbom.parse_toolchain_debs(module), table):
            providers["toolchain-deb:" + source] = source_version

    def rootfs_debs():
        # The NFS rootfs's packages and the trixie sets': a source package at
        # two versions is two copies of a library in the tree.
        versions = {}
        for path in ONE_COPY_DEB_LOCKS:
            for _, source, _, source_version, _ in sbom.parse_debs(
                    read(root, path), table):
                versions.setdefault(source, {}).setdefault(
                    source_version, []).append(os.path.basename(path))
        for source, found in sorted(versions.items()):
            providers["rootfs-deb:" + source] = max(found)
            if len(found) > 1:
                where = "; ".join(
                    "%s in %s" % (version, ", ".join(locks))
                    for version, locks in sorted(found.items()))
                duplicates.append(one_copy_problem(
                    "third_party/debian",
                    "has %s at %d versions (%s)" % (source, len(found),
                                                    where),
                    "move every lock to one snapshot version of %s" % source))

    for path, step in (("MODULE.bazel.lock", modules),
                       ("MODULE.bazel", repositories),
                       ("MODULE.bazel", toolchain_debs),
                       ("third_party/debian/debs.lock", rootfs_debs)):
        try:
            step()
        except sbom.SbomError as error:
            return providers, [one_copy_problem(
                path, str(error),
                "keep one selected version of each module, and give every "
                "pin the entry //tools/sbom:sbom_test asks for")]
    for name, pin in pins.get("toolchain_runtime", {}).items():
        providers["toolchain:" + name] = pin["version"]
    return providers, duplicates


def pipe_rows(root, parts, path, what, width):
    """([(line number, [fields])], problems) of a list of `a | b | c` rows."""
    rows, problems = [], []
    for number, line in enumerate(read(root, *parts).splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split("|")]
        if len(fields) != width:
            problems.append(one_copy_problem(
                path, "has %d fields on line %d, want %d (%s)" %
                (len(fields), number, width, what),
                "write the row as `%s`" % what))
        else:
            rows.append((number, fields))
    return rows, problems


def library_rows(root):
    """({provider: [(library, universe)]}, {kind: (library, universe)},
    problems) of tools/repo_shape_libraries.txt. A provider ending in `:*`
    covers every provider of that kind that has no row of its own."""
    exact, wildcard = {}, {}
    rows, problems = pipe_rows(
        root, LIBRARIES_LIST, LIBRARIES_LIST_PATH,
        "provider | library | universe | why", 4)
    for number, (provider, library, universe, why) in rows:
        kind, _, name = provider.partition(":")
        if kind not in PROVIDER_KINDS or not name:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "has a row for %s (line %d) of an unknown kind (kinds: %s)" %
                (provider, number, ", ".join(PROVIDER_KINDS)),
                "write the provider as kind:name"))
        elif universe not in UNIVERSES:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "has a row for %s (line %d) with the universe %s, which is "
                "not %s" % (provider, number, universe, " or ".join(UNIVERSES)),
                "write linked (linked into or loaded by what we build) or "
                "outside (host tool, guest userland, unused)"))
        elif not why:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "has a row for %s (line %d) with no reason" % (provider,
                                                               number),
                "say in the last field why the provider is in that universe"))
        elif library == NO_LIBRARY and universe == LINKED:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "has a row for %s (line %d) that is linked and names no "
                "library (a linked provider names its library)" % (provider,
                                                                  number),
                "name the library the provider supplies"))
        elif name == "*" and library != NO_LIBRARY:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "has the wildcard row %s (line %d) naming the library %s" %
                (provider, number, library),
                "write - for the library of a wildcard row"))
        elif name == "*":
            if kind in wildcard:
                problems.append(one_copy_problem(
                    LIBRARIES_LIST_PATH,
                    "has the wildcard row %s twice (line %d)" % (provider,
                                                                number),
                    "keep one wildcard row per kind"))
            wildcard.setdefault(kind, (library, universe))
        elif (library, universe) in exact.get(provider, []):
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "has the row %s | %s twice (line %d)" % (provider, library,
                                                         number),
                "keep one row per provider and library"))
        else:
            exact.setdefault(provider, []).append((library, universe))
    return exact, wildcard, problems


def plan_ids(root):
    """(open follow-up rows, all follow-up rows, plan steps): what an
    exception may name as the work that removes it."""
    rows = followup_rows(root)[0]
    steps = set()
    for path in sorted(glob_files(root, PLAN_PHASES_GLOB)):
        with open(path, encoding="utf-8") as f:
            steps.update(PLAN_HEADING_RE.findall(f.read()))
    return ({row["id"] for row in rows if followups.is_open(row)},
            {row["id"] for row in rows}, steps)


def closes_problem(closes, ids):
    """Why `closes` is not an open row or a plan step, else None."""
    open_rows, rows, steps = ids
    if FOLLOWUP_ID_RE.match(closes):
        if closes not in rows:
            return "%s, which is no row of %s/" % (closes, FOLLOWUPS_DIR)
        if closes not in open_rows:
            return "%s, which is not open" % closes
    elif PLAN_STEP_RE.match(closes):
        if closes not in steps:
            return "%s, which is no plan step of %s" % (closes,
                                                         PLAN_PHASES_GLOB)
    else:
        return "%s, which is no row or plan step" % closes
    return None


def exception_rows(root):
    """({library: [providers]}, problems) of tools/repo_shape_one_copy.txt."""
    listed = {}
    rows, problems = pipe_rows(
        root, ONE_COPY_LIST, ONE_COPY_LIST_PATH,
        "library | providers | closed by | reason", 4)
    ids = plan_ids(root)
    for number, (library, providers, closes, reason) in rows:
        if library in listed:
            problems.append(one_copy_problem(
                ONE_COPY_LIST_PATH,
                "lists %s twice (line %d)" % (library, number),
                "keep one row per library, with all its providers"))
            continue
        listed[library] = sorted(providers.split())
        if not reason:
            problems.append(one_copy_problem(
                ONE_COPY_LIST_PATH,
                "lists %s with no reason (line %d)" % (library, number),
                "say in the last field why the second copy exists"))
        wrong = closes_problem(closes, ids)
        if wrong:
            problems.append(one_copy_problem(
                ONE_COPY_LIST_PATH,
                "lists %s as closed by %s (line %d)" % (library, wrong,
                                                        number),
                "name the open row of %s/ or the plan step that removes "
                "the copy" % FOLLOWUPS_DIR))
    return listed, problems


def sourceless_rows(provider, found, rows):
    """The problems of a stub's or an overlay's rows: it names no library."""
    what, call = found
    named = [library for library, _ in rows if library != NO_LIBRARY]
    if not named:
        return []
    return [one_copy_problem(
        LIBRARIES_LIST_PATH,
        "%s is %s (%s) and supplies no library, but its row names %s" %
        (provider, what, call, ", ".join(named)),
        "write - for its library: the source of an overlay is another pin's, "
        "and a stub has none")]


def one_copy_classified(root):
    """(copies, problems): copies maps a library to [(provider, version,
    universe)] over every classified pin, or is None when the pins cannot be
    read; problems are the unclassified pins, the rows of pins that are gone
    and the dcfs closure's."""
    providers, problems = one_copy_providers(root)
    if problems:
        return None, problems
    exact, wildcard, problems = library_rows(root)
    copies, linked = {}, set()
    sourceless = sourceless_pins(read(root, "MODULE.bazel"))
    for provider, version in sorted(providers.items()):
        kind = provider.partition(":")[0]
        rows = exact.get(provider) or (
            [wildcard[kind]] if kind in wildcard else [])
        if not rows:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "%s has no row (which library is it, and is it linked or "
                "outside?)" % provider,
                "add `%s | <library> | linked or outside | <why>` (or `-` "
                "for no library)" % provider))
        if provider in sourceless:
            problems += sourceless_rows(provider, sourceless[provider], rows)
            rows = [row for row in rows if row[0] == NO_LIBRARY]
        for library, universe in rows:
            if universe == LINKED:
                linked.add(provider)
            if library != NO_LIBRARY:
                copies.setdefault(library, []).append(
                    (provider, version, universe))
    for provider in sorted(set(exact) - set(providers)):
        problems.append(one_copy_problem(
            LIBRARIES_LIST_PATH,
            "has a row for %s, which is no pin (the list only shrinks)" %
            provider,
            "take the rows of %s off" % provider))
    problems += one_copy_closure(root, providers, linked)
    return copies, problems


def one_copy_closure(root, providers, linked):
    """The repositories of dcfs/shipped_deps.txt (the golden of
    //dcfs:linked_deps, which the shipped binaries link) are pins whose row
    says linked."""
    problems = []
    lines = (line.split("#", 1)[0].strip()
             for line in read(root, *ONE_COPY_CLOSURE).splitlines())
    for name in sorted(line for line in lines if line):
        repository_kind = next(
            (kind for kind in ("+http_archive+", "+http_file+")
             if name.startswith(kind)), None)
        if repository_kind is not None:
            provider = "repository:" + name[len(repository_kind):]
        else:
            provider = "module:" + name.rstrip("+")
        if provider not in providers:
            problems.append(one_copy_problem(
                ONE_COPY_CLOSURE_PATH,
                "names %s, which is no pin the check knows" % name,
                "classify the repository in %s as a pin of MODULE.bazel" %
                LIBRARIES_LIST_PATH))
        elif provider not in linked:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "%s is linked into the dcfs binaries (%s) but its row says "
                "outside" % (provider, ONE_COPY_CLOSURE_PATH),
                "classify %s as linked, or stop linking it" % provider))
    return problems


def library_copies(root):
    """{library: [(provider, version, universe)]} for the libraries with more
    than one provider, linked or not: the inventory of copies. A library
    nothing names does not appear."""
    copies, _ = one_copy_classified(root)
    return {library: sorted(found) for library, found in (copies or {}).items()
            if len(found) > 1}


def one_copy_of_each_library(root):
    """A library that is linked into or loaded by what we build has one
    provider (docs/rules/style/one-copy-of-each-library.md, russ,
    2026-10-24: "Our repository should have at most one copy of any
    library"), counting a module version the lock selects twice, an
    http_archive, and the library a provider bundles. Providers outside
    (host tools, guest userlands, unused modules) are not counted until
    they are linked (russ, 2026-10-24: "Linked/loaded only"). Every pin has
    a row in tools/repo_shape_libraries.txt; a library with more than one
    linked provider needs a row in tools/repo_shape_one_copy.txt naming
    exactly those providers, its reason and the open row or plan step that
    removes the copy; an exception that no longer matches is stale (the list
    only shrinks)."""
    problems = []
    for path in ONE_COPY_INPUTS + ("/".join(LIBRARIES_LIST),
                                   "/".join(ONE_COPY_LIST)):
        if not isfile(os.path.join(root, path)):
            problems.append(one_copy_problem(
                path, "is missing, so the copies of a library cannot be "
                "counted (no answer)",
                "write it (tools/repo_shape.py, one_copy_of_each_library, "
                "says what it holds)"))
    if problems:
        return problems
    copies, problems = one_copy_classified(root)
    if copies is None:
        return problems
    listed, found = exception_rows(root)
    problems += found
    for library, rows in sorted(copies.items()):
        linked = sorted(p for p, _, universe in rows if universe == LINKED)
        if len(linked) < 2:
            continue
        if library not in listed:
            problems.append(one_copy_problem(
                LIBRARIES_LIST_PATH,
                "%s has %d linked copies (%s) and no exception" % (
                    library, len(linked), ", ".join(
                        "%s@%s" % (p, v) for p, v, u in rows
                        if u == LINKED)),
                "keep one provider of %s, or list it in %s with the reason "
                "and the open row or plan step that removes the copy" %
                (library, ONE_COPY_LIST_PATH)))
        elif listed[library] != linked:
            problems.append(one_copy_problem(
                ONE_COPY_LIST_PATH,
                "lists %s with %s, but its linked providers are %s" % (
                    library, " ".join(listed[library]), ", ".join(linked)),
                "list exactly the providers that link %s, or remove the "
                "copy that is new" % library))
    for library in listed:
        count = len([1 for _, _, u in copies.get(library, [])
                     if u == LINKED])
        if count < 2:
            problems.append(one_copy_problem(
                ONE_COPY_LIST_PATH,
                "lists an exception for %s, which has %d linked cop%s (the "
                "list only shrinks)" % (library, count,
                                        "y" if count == 1 else "ies"),
                "take the row for %s off" % library))
    return problems


# A command that runs Bazel tests (`bazel test`, `bazel coverage`, through the
# gate or by path), whose per-target lines say whether each test ran or was
# cached; a build, a query or a run has none. The verb is the first `test` or
# `coverage` word after `bazel`, so a flag's value (`--output_base /x test`)
# does not hide it, and an argument named `test` would be taken for it.


PYTHON_FILES_LIST = ("tools", "repo_shape_python_files.txt")
PYTHON_FILES_RULE = "docs/rules/style/freeze-python.md"
PYTHON_TOOL_RULES = ("py_binary", "py_library")


def python_is_test(path):
    """A Python test: a *_test.py file or a file under testonly/."""
    return (os.path.basename(path).endswith("_test.py") or
            "/testonly/" in "/" + path)


def python_resolve(files, parts, base, is_test, ancestors):
    """The tracked files a dotted name `parts` is, as Python finds it: a
    .py file or a package's __init__.py, from `base` and, if `ancestors`,
    each directory above it (a test also tries the testonly/ of each)."""
    above = [base]
    while ancestors and above[-1]:
        above.append(os.path.dirname(above[-1]))
    directories = []
    for directory in above:
        directories.append(directory)
        if ancestors and is_test:
            directories.append(os.path.join(directory, "testonly"))
    rel = "/".join(parts)
    names = (os.path.normpath(os.path.join(directory, form))
             for directory in directories
             for form in (rel + ".py", rel + "/__init__.py"))
    return {name for name in names if name in files}


def python_imports(root, path, files):
    """The tracked Python files `path` imports, as a set of paths, resolved
    by path and never by a bare file stem (docs/rules/style/freeze-python.md).
    A file that does not parse raises SyntaxError or ValueError."""
    package = os.path.dirname(path)
    is_test = python_is_test(path)
    found = set()
    for node in ast.walk(ast.parse(read(root, path))):
        if isinstance(node, ast.Import):
            for alias in node.names:
                parts = alias.name.split(".")
                for i in range(1, len(parts) + 1):
                    found |= python_resolve(
                        files, parts[:i], package, is_test, True)
        elif isinstance(node, ast.ImportFrom):
            base = package
            for _ in range(node.level - 1):
                base = os.path.dirname(base)
            module = node.module.split(".") if node.module else []
            names = [module[:i] for i in range(1, len(module) + 1)]
            names += [module + [alias.name] for alias in node.names]
            for parts in names:
                found |= python_resolve(
                    files, parts, base, is_test, node.level == 0)
    return found


def python_allowed(files, listed, imports):
    """The files that may exist: the listed ones, every file a listed file
    imports (a new helper, and what it imports in turn), and each test (a
    *_test.py or a testonly/ file) that imports an allowed file. A new
    test, let in by a listed test or by that import, lets in only the test
    files it imports: a new module it imports could be a tool. `imports`
    maps each file to the files it imports."""
    allowed = set()
    todo = [path for path in listed if path in imports]
    while todo:
        path = todo.pop()
        if path not in allowed:
            allowed.add(path)
            todo.extend(g for g in imports[path]
                        if path in listed or not python_is_test(path) or
                        python_is_test(g))
    tests = set()
    while True:
        before = len(allowed)
        for path in files:
            if path not in allowed and python_is_test(path) and (
                    imports[path] & allowed):
                allowed.add(path)
                tests.add(path)
        for path in sorted(tests):
            allowed.update(g for g in imports[path] if python_is_test(g))
            tests.update(g for g in imports[path] if python_is_test(g))
        if len(allowed) == before:
            return allowed


def python_tool_targets(path, tree):
    """The py_binary and py_library calls of a parsed BUILD or .bzl file, as
    `//package:name`, or `path:rule` when the name is no string literal (a
    macro)."""
    package = os.path.dirname(path)
    targets = set()
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        func = node.func
        rule = None
        if isinstance(func, ast.Name):
            rule = func.id
        elif (isinstance(func, ast.Attribute) and
              isinstance(func.value, ast.Name) and
              func.value.id == "native"):
            rule = func.attr
        if rule not in PYTHON_TOOL_RULES:
            continue
        name = next((kw.value.value for kw in node.keywords
                     if kw.arg == "name" and
                     isinstance(kw.value, ast.Constant) and
                     isinstance(kw.value.value, str)), None)
        targets.add("//%s:%s" % (package, name) if name is not None
                    else "%s:%s" % (path, rule))
    return targets


def python_listed(root, problems):
    """The lines of the Python list, as a set; a line twice is a problem."""
    list_name = "/".join(PYTHON_FILES_LIST)
    listed = set()
    for line in read(root, *PYTHON_FILES_LIST).splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if line in listed:
            problems.append(problem(
                list_name, "lists %s twice" % line,
                "remove the second line for %s" % line, PYTHON_FILES_RULE))
        listed.add(line)
    return listed


def python_read_tree(root, tracked, problems):
    """The tracked .py files, what each imports, the Python tool targets of
    the BUILD and .bzl files, and whether one of those did not parse. A
    file that does not parse is a problem."""

    def unparsed(path):
        problems.append(problem(
            path, "does not parse, so its %s cannot be read" % (
                "imports" if path.endswith(".py") else "targets"),
            "make it valid %s" % (
                "Python" if path.endswith(".py") else "Starlark"),
            PYTHON_FILES_RULE))

    files = sorted(path for path in tracked if path.endswith(".py"))
    known, imports = set(files), {}
    for path in files:
        try:
            imports[path] = python_imports(root, path, known)
        except (SyntaxError, ValueError):
            unparsed(path)
            imports[path] = set()
    targets, build_unread = set(), False
    for path in tracked:
        if (path.endswith(".bzl") or
                os.path.basename(path) in ("BUILD", "BUILD.bazel")):
            try:
                targets |= python_tool_targets(
                    path, ast.parse(read_bytes_text(root, path)))
            except (SyntaxError, ValueError):
                unparsed(path)
                build_unread = True
    return files, imports, targets, build_unread


def python_frozen(root, tracked=None):
    """The Python tools are frozen (docs/rules/style/freeze-python.md): a
    tracked .py file is listed in tools/repo_shape_python_files.txt, is
    imported by a listed file or is a test of one, and a py_binary or
    py_library target is listed too. The list only shrinks. A missing
    list, a line twice in it and a file that does not parse are reported,
    so that a missing list does not read as a clean tree."""
    exempt = unmodified_copies(root)
    tracked = [path for path in tracked_files(root, tracked)
               if path not in exempt and
               isfile(os.path.join(root, path))]
    list_name = "/".join(PYTHON_FILES_LIST)
    if not isfile(os.path.join(root, *PYTHON_FILES_LIST)):
        return [problem(
            list_name, "is missing, so no Python file or target can be "
            "judged", "restore the list of the Python files and targets "
            "(git show main:%s)" % list_name, PYTHON_FILES_RULE)]
    problems = []
    listed = python_listed(root, problems)
    files, imports, targets, build_unread = python_read_tree(
        root, tracked, problems)
    allowed = python_allowed(files, listed, imports)
    for path in files:
        if path not in allowed:
            problems.append(problem(
                path, "is new Python that is no listed tool, no file a "
                "listed tool imports and no test of one",
                "write the tool in C++ (new tools are C++), or import this "
                "module from a listed tool", PYTHON_FILES_RULE))
    for target in sorted(targets - listed):
        problems.append(problem(
            target, "is a new py_binary or py_library",
            "write the tool in C++ (new tools are C++)", PYTHON_FILES_RULE))
    for entry in sorted(listed - allowed - targets):
        if build_unread and entry.startswith("//"):
            continue  # its BUILD file is reported; the target is unread
        problems.append(problem(
            list_name,
            "lists %s, which is no tracked Python file or target (the "
            "list only shrinks)" % entry,
            "remove the line for %s" % entry, PYTHON_FILES_RULE))
    return problems


# A Markdown inline link's target: `[text](target)`, the text possibly
# spanning lines.
MARKDOWN_LINK_RE = re.compile(r"\[[^\]]*\]\(([^)\s]+)\)")


REFUSALS_BZL = "test/qemu/refusals.bzl"
# The packages whose refusals are forced through refusal(): (the directory
# of the .bzl files whose fail() is read, the package's refusals file). The
# constructor refusal() is in the first file; a package is added to this
# table when its fail() sites are all refusals a person acts on.
REFUSAL_PACKAGES = (
    ("test/qemu", REFUSALS_BZL),
    ("formal", "formal/refusals.bzl"),
    ("third_party/tlaplus", "third_party/tlaplus/refusals.bzl"),
    ("third_party/linux", "third_party/linux/refusals.bzl"),
    ("tools", "tools/refusals.bzl"),
)
REFUSAL_RULE = "docs/rules/style/bazel-style.md"


def md_headings_of(text):
    """The titles of the headings of Markdown `text`, outside code fences."""
    return [re.sub(r"\s+#+$", "", line.lstrip("#").strip())
            for _, line, in_prose in unfenced_lines(text, True)
            if in_prose and re.match(r"#{1,6} ", line)]


def md_anchors_of(text):
    """The anchors of Markdown `text`: the one GitHub gives each heading
    (lowercase, punctuation dropped, spaces as hyphens, and on a repeat the
    next of `-1`, `-2`, ... that no heading has taken) and each <a id=>
    outside code fences, which the tree's own pages use."""
    anchors, seen = set(), {}
    for title in md_headings_of(text):
        slug = re.sub(r"[^\w\- ]", "", title.lower()).replace(" ", "-")
        candidate, count = slug, seen.get(slug, 0)
        while candidate in anchors:
            count += 1
            candidate = "%s-%d" % (slug, count)
        anchors.add(candidate)
        seen[slug] = count
    for _, line, in_prose in unfenced_lines(text, True):
        if in_prose:
            anchors.update(re.findall(r'<a id="([^"]+)"', line))
    return anchors


def documented_args(text, macro):
    """The names of the entries of the Args section of the docstring of the
    function `macro` of Starlark `text` (an entry is `name:` at the indent of
    the first one); empty if there is no such function or it does not
    parse."""
    try:
        tree = ast.parse(text)
    except (SyntaxError, ValueError):
        return set()
    names, indent = set(), None
    for node in tree.body:
        if not (isinstance(node, ast.FunctionDef) and node.name == macro):
            continue
        lines = (ast.get_docstring(node) or "").splitlines()
        args = lines[lines.index("Args:") + 1:] if "Args:" in lines else []
        for line in args:
            if not line.strip():
                continue
            here = len(line) - len(line.lstrip())
            indent = here if indent is None else indent
            if here < indent:
                break
            entry = re.match(r"(\w+):", line.strip())
            if here == indent and entry:
                names.add(entry.group(1))
    return names


def refusal_rule_problems(root, refusals, function, line, rule):
    """The problems of one `rule` string a refusal() call passes: the file it
    starts with exists; a #anchor after it is a heading's anchor or an
    <a id=> of that Markdown file; a quoted section after a comma is a
    heading of a Markdown file, or `macro: arg`, an entry of the Args
    section of the docstring of that function of a .bzl file."""
    path, _, anchor = rule.split(" ")[0].rstrip(",").partition("#")
    where = "%s:%d" % (refusals, line)
    cite = "%s cites %s" % (function, path)
    if not (path.endswith((".md", ".bzl")) and
            isfile(os.path.join(root, path))):
        return [problem(
            where, "%s, which is not a .md or .bzl file of the tree" % cite,
            "cite a file of the tree that states the requirement",
            REFUSAL_RULE)]
    text = read(root, path)
    headings = md_headings_of(text)
    if anchor and anchor not in md_anchors_of(text):
        return [problem(
            where, "%s#%s, which names no heading or anchor" % (cite, anchor),
            "cite an anchor the file has", REFUSAL_RULE)]
    section = rule.partition(', "')[2].rstrip('"')
    macro, _, arg = section.partition(": ")
    if section and (
            (arg not in documented_args(text, macro)) if path.endswith(".bzl")
            else not any(title == section or title.startswith(section + " (")
                         for title in headings)):
        return [problem(
            where, '%s, which has no "%s" %s' % (
                cite, section, "documented as macro: arg"
                if path.endswith(".bzl") else "heading"),
            "quote a heading of the Markdown file, or `macro: arg` of an "
            "argument its docstring documents", REFUSAL_RULE)]
    return []


def refusal_return_problems(root, refusals, function, value):
    """The problems of one return of a *_refusal function: it returns None
    or refusal(what, fix, rule) with a literal rule."""
    if value is None or (isinstance(value, ast.Constant) and
                         value.value is None):
        return []
    where = "%s:%d" % (refusals, value.lineno)
    if not (isinstance(value, ast.Call) and
            isinstance(value.func, ast.Name) and value.func.id == "refusal"):
        return [problem(
            where,
            "%s returns something other than a refusal() call" % function,
            "return refusal(what, fix, rule) with what is wrong, what the "
            "author changes and the file that states the requirement",
            REFUSAL_RULE)]
    if len(value.args) != 3 or value.keywords:
        return [problem(
            where, "%s passes refusal() other than three positional "
            "arguments" % function,
            "pass what, fix and rule, in that order", REFUSAL_RULE)]
    rule = value.args[2]
    if not (isinstance(rule, ast.Constant) and isinstance(rule.value, str)):
        return [problem(
            where, "%s passes a rule that is not a string literal" % function,
            "write the rule as a string literal, so this check can read it",
            REFUSAL_RULE)]
    return refusal_rule_problems(
        root, refusals, function, value.lineno, rule.value)


def refusal_clause(root):
    """Every *_refusal function of the refusals file of each package of
    REFUSAL_PACKAGES returns None or a refusal(what, fix, rule) call with a
    literal rule that names a file of the tree (and the quoted section that
    file holds), so a refusal says how to fix it and cites its rule (russ,
    2026-12-17). The file is read as Python reads Starlark. Not seen: a
    function not named *_refusal that makes a message, and the fail() calls
    of the macros."""
    problems = []
    for _, refusals in REFUSAL_PACKAGES:
        if not isfile(os.path.join(root, refusals)):
            continue
        try:
            tree = ast.parse(read(root, refusals))
        except (SyntaxError, ValueError):
            problems.append(problem(
                refusals, "does not parse, so its refusals cannot be read",
                "make it valid Starlark", REFUSAL_RULE))
            continue
        for node in tree.body:
            if isinstance(node, ast.FunctionDef) and node.name.endswith(
                    "_refusal"):
                for found in ast.walk(node):
                    if isinstance(found, ast.Return):
                        problems += refusal_return_problems(
                            root, refusals, node.name, found.value)
    return problems


def refusal_package_of(root, path):
    """The directory of REFUSAL_PACKAGES whose Bazel package holds the file
    `path`, or None: the nearest directory up from the file that is in the
    table or has its own BUILD or BUILD.bazel, if it is in the table. A
    nested package that is not in the table (tools/warnings) is not read,
    a nested directory with no BUILD (test/qemu/sub) is."""
    directory = os.path.dirname(path)
    while directory:
        if directory in dict(REFUSAL_PACKAGES):
            return directory
        if any(isfile(os.path.join(root, directory, build))
               for build in ("BUILD", "BUILD.bazel")):
            return None
        directory = os.path.dirname(directory)
    return None


def refusals_labels(root, path):
    """The labels a .bzl file of a package of REFUSAL_PACKAGES loads a
    refusals file by: each package's absolute label, and the relative one
    (the file's own Bazel package, a table directory, whatever the depth of
    the file below it)."""
    labels = {"//%s:refusals.bzl" % os.path.dirname(refusals)
              for _, refusals in REFUSAL_PACKAGES}
    if refusal_package_of(root, path):
        labels.add(":refusals.bzl")
    return labels


def refusal_loads(root, tree, path):
    """(the names a .bzl file loads from a refusals file, the problems of
    how it loads them): a name is a call `fail` may take if it ends in
    _refusal; an alias hides which function is called, so it is a problem."""
    labels = refusals_labels(root, path)
    names, problems = set(), []
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Call) and
                isinstance(node.func, ast.Name) and node.func.id == "load" and
                node.args and isinstance(node.args[0], ast.Constant) and
                node.args[0].value in labels):
            continue
        names.update(
            arg.value for arg in node.args[1:]
            if isinstance(arg, ast.Constant) and
            str(arg.value).endswith("_refusal"))
        for keyword in node.keywords:
            problems.append(problem(
                "%s:%d" % (path, node.lineno),
                "loads %s from refusals.bzl under the alias %s" % (
                    keyword.value.value, keyword.arg),
                "load it by its own name, so a reader sees which refusal "
                "fail() takes", REFUSAL_RULE))
    return names, problems


def is_refusal_call(node, names):
    """node is a call of a function loaded from refusals.bzl by its name."""
    return (isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and
            node.func.id in names)


def fail_scopes(tree):
    """[(fail call, the def or module it is in)] of a parsed .bzl file, and
    the line of each use of `fail` that is not a call of it."""
    calls, values = [], []

    def visit(node, scope):
        if isinstance(node, ast.FunctionDef):
            scope = node
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Name)
                and node.func.id == "fail"):
            calls.append((node, scope))
        for child in ast.iter_child_nodes(node):
            if (isinstance(child, ast.Name) and child.id == "fail" and
                    not (isinstance(node, ast.Call) and child is node.func)):
                values.append(child.lineno)
            visit(child, scope)

    visit(tree, tree)
    return calls, values


def name_is_only_refusals(name, scope, names):
    """Every binding of `name` in `scope` is `name = <loaded refusal call>`:
    no parameter, loop variable, tuple target or augmented assignment."""
    good = {
        id(node.targets[0]) for node in ast.walk(scope)
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and
        isinstance(node.targets[0], ast.Name) and
        is_refusal_call(node.value, names)}
    stores = [node for node in ast.walk(scope)
              if isinstance(node, ast.Name) and node.id == name and
              isinstance(node.ctx, ast.Store)]
    params = [node for node in ast.walk(scope)
              if isinstance(node, ast.arg) and node.arg == name]
    return bool(stores) and not params and all(
        id(node) in good for node in stores)


def fail_problems(root, tree, path):
    """The problems of the fail() calls of one .bzl file of test/qemu: fail
    takes one call of a function loaded from refusals.bzl by its *_refusal
    name, or a name every binding of which, in its function, is such a call.
    In test/qemu/refusals.bzl fail is only in refusal(), the constructor; in
    another package's refusals file it is not called."""
    names, problems = refusal_loads(root, tree, path)
    calls, values = fail_scopes(tree)
    for node in ast.walk(tree):
        bound = (node.arg if isinstance(node, ast.arg) else
                 node.name if isinstance(node, ast.FunctionDef) else
                 node.id if isinstance(node, ast.Name) and
                 isinstance(node.ctx, ast.Store) else None)
        if bound in names:
            problems.append(problem(
                "%s:%d" % (path, node.lineno),
                "rebinds %s, which it loads from refusals.bzl" % bound,
                "give the parameter, variable or function another name",
                REFUSAL_RULE))
    fix = ("pass fail() a *_refusal function of the package's refusals.bzl "
           "(`r = x_refusal(...)`, `if r: fail(r)`), so the message "
           "says how to fix it")
    for line in values:
        problems.append(problem(
            "%s:%d" % (path, line), "uses fail as a value, not a call",
            "call fail() directly with a refusal", REFUSAL_RULE))
    for call, scope in calls:
        where = "%s:%d" % (path, call.lineno)
        if path == REFUSALS_BZL:
            if getattr(scope, "name", None) != "refusal":
                problems.append(problem(
                    where, "calls fail() outside refusal()", fix,
                    REFUSAL_RULE))
            continue
        if path in dict(REFUSAL_PACKAGES).values():
            problems.append(problem(
                where, "calls fail() in a refusals file", fix,
                REFUSAL_RULE))
            continue
        argument = call.args[0] if len(call.args) == 1 else None
        if call.keywords or argument is None or not (
                is_refusal_call(argument, names) or
                (isinstance(argument, ast.Name) and
                 name_is_only_refusals(argument.id, scope, names))):
            problems.append(problem(
                where, "calls fail() with something but a refusal", fix,
                REFUSAL_RULE))
    return problems


def fail_takes_refusals(root, tracked=None):
    """In the .bzl files of each directory of REFUSAL_PACKAGES, fail() takes
    only a refusal of a refusals file (see fail_problems), so no refusal is
    made outside
    refusal() and none lacks its fix. Not seen: a function that fails through
    a loaded macro or a rule, and whether `if r:` guards the fail(r)."""
    problems = []
    for path in sorted(tracked_files(root, tracked)):
        if not (path.endswith(".bzl") and
                refusal_package_of(root, path) and
                isfile(os.path.join(root, path))):
            continue
        try:
            tree = ast.parse(read(root, path))
        except (SyntaxError, ValueError):
            problems.append(problem(
                path, "does not parse, so its fail() calls cannot be read",
                "make it valid Starlark", REFUSAL_RULE))
            continue
        problems += fail_problems(root, tree, path)
    return problems


NOT_REPRODUCIBLE_PREFIX = "# not reproducible:"


def returns_reproducible_metadata(function):
    """Whether the function's last statement is `return
    CTX.repo_metadata(reproducible = True)`, CTX being its first parameter,
    and it has no other return (an earlier one would end it first)."""
    last = function.body[-1]
    returns = [n for n in ast.walk(function) if isinstance(n, ast.Return)]
    return (
        returns == [last] and
        bool(function.args.args) and
        isinstance(last, ast.Return) and
        isinstance(last.value, ast.Call) and
        isinstance(last.value.func, ast.Attribute) and
        last.value.func.attr == "repo_metadata" and
        isinstance(last.value.func.value, ast.Name) and
        last.value.func.value.id == function.args.args[0].arg and
        any(k.arg == "reproducible" and
            isinstance(k.value, ast.Constant) and k.value.value is True
            for k in last.value.keywords))


def excused_above(lines, lineno):
    """Whether a `# not reproducible: REASON` comment is in the run of
    comment lines directly above the 1-based line."""
    index = lineno - 2
    while index >= 0 and lines[index].strip().startswith("#"):
        stripped = lines[index].strip()
        if stripped.startswith(NOT_REPRODUCIBLE_PREFIX) and \
                stripped[len(NOT_REPRODUCIBLE_PREFIX):].strip():
            return True
        index -= 1
    return False


def repository_rules_reproducible(root, tracked=None):
    problems = []
    for path in sorted(tracked_files(root, tracked)):
        if not (path.endswith(".bzl") and
                isfile(os.path.join(root, path))):
            continue
        text = read(root, path)
        if "repository_rule" not in text:
            continue
        try:
            tree = ast.parse(text)
        except (SyntaxError, ValueError):
            problems.append(problem(
                path, "does not parse, so its repository rules cannot be "
                "read", "make it valid Starlark",
                "docs/rules/style/bazel-style.md"))
            continue
        functions = {n.name: n for n in tree.body
                     if isinstance(n, ast.FunctionDef)}
        lines = text.splitlines()
        for call in ast.walk(tree):
            if not (isinstance(call, ast.Call) and
                    isinstance(call.func, ast.Name) and
                    call.func.id == "repository_rule"):
                continue
            implementation = next(
                (k.value for k in call.keywords
                 if k.arg == "implementation"), None)
            function = functions.get(
                implementation.id
                if isinstance(implementation, ast.Name) else None)
            if function and returns_reproducible_metadata(function):
                continue
            if excused_above(lines, call.lineno):
                continue
            problems.append(problem(
                "%s:%d" % (path, call.lineno),
                "defines a repository rule whose implementation does not "
                "return repo_metadata(reproducible = True)",
                "return rctx.repo_metadata(reproducible = True) from it, or "
                "put `# not reproducible: REASON` (what it reads of the "
                "host) directly above the repository_rule call",
                "docs/rules/style/bazel-style.md"))
    return problems


# Every rule, once: `all_problems` runs them, `//tools:repo_shape_test`
# asserts each is clean and the command line (`python3 -I
# tools/repo_shape.py`) prints their problems, so the three cannot differ
# (step 25.51).
CHECKS = (
    explicit_test_tier, style_findings_last, xfstests_slow_shards,
    guest_limit_table, ltp_overlay,
    formal_model_registry, bazel_through_the_gate, one_copy_of_each_library,
    python_frozen, rule_links, rule_waits,
    followup_defects,
    agents_md_rules_say_when,
    waiting_loops,
    refusal_clause,
    fail_takes_refusals, repository_rules_reproducible,
    code_after_main)


def all_problems(root):
    """Every problem of the tree."""
    problems = []
    for check in CHECKS:
        problems += check(root)
    return problems


def main(argv):
    """Print every problem of the tree at the argument (default: the one
    this file is in); exit status 1 if there are any."""
    parser = argparse.ArgumentParser(prog="repo_shape")
    parser.add_argument("root", nargs="?", default=os.path.dirname(
        os.path.dirname(os.path.realpath(__file__))))
    parser.add_argument(
        "--shipped-sources", metavar="MANIFEST",
        help="also run approved_settings and fds_never_paths over the "
        "sources this manifest "
        "(bazel-bin/dcfs/shipped_sources.txt) lists, read from the current "
        "directory: run it from bazel-bin/dcfs/shipped_sources.runfiles/_main "
        "(built with --build_runfile_links)")
    parser.add_argument(
        "--test-graph", metavar="GRAPH",
        help="also run host_tests_kernel_layer and mechanized_labels over "
        "this graph of the tests (bazel-bin/tools/test_graph)")
    args = parser.parse_args(argv[1:])
    problems = all_problems(args.root)
    if args.shipped_sources:
        sources = shipped_sources(args.shipped_sources)
        problems += approved_settings(args.root, sources)
        problems += fds_never_paths(args.root, sources)
    if args.test_graph:
        graph = query_graph(args.test_graph)
        problems += host_tests_kernel_layer(args.root, graph)
        problems += mechanized_labels(args.root, graph)
        problems += library_defines_main(args.root, graph)
    for message in problems:
        print(message)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
