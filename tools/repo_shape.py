# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository-shape rules (plan step 26.13).

Each function takes the root of a source tree and returns a list of problems
(empty: the rule holds):

- third_party_readmes: every third_party/<name>/ directory has a README.md;
- guest_scripts_used: every test/qemu/guest/*.sh is used by a test in
  test/qemu/BUILD.bazel, unless it is `lib.sh`, `pjdfstest_lib.sh`,
  `init`, `systemd_install.sh` or `systemd_run.sh` (the last two are run
  by `init` and by the systemd guest's unit, not by a test target), or
  another guest script sources it (a helper library);
- guest_sleeps: a bare `sleep` in a test/qemu/guest script waits for a
  timer, not for the event it is after (docs/style.md, "No timers"): none
  outside `justified_sleep` in lib.sh, except the known ones counted per file
  in tools/repo_shape_sleeps.txt, a list that only shrinks (a count there
  that is higher than the file's, or lower, is a problem: new sleeps are
  refused, removed ones must be taken off);
- disabled_checks_listed: every `disabled NAME ...` check of the guest
  scripts is named in README.md's Limitations section;
- fixed_arrays: a local buffer sized once (`std::vector<T> v(n);`,
  `std::string s(n, '\0');`) in dcfs/*.h, dcfs/*.cc and tools/*.cc is an
  absl::FixedArray (docs/style.md, 1.2), except the known ones counted per
  file in tools/repo_shape_fixed_arrays.txt, a list that only shrinks;
- no_new_guest_shell: every `*.sh` under test/qemu/ is listed in
  tools/repo_shape_guest_shell.txt, a list that only shrinks (step 25.34:
  guest tests are C++, test/qemu/guest/guest.h; shell is thin glue);
- guest_shell_lines: every shell file under test/qemu/ (every `*.sh`, and
  any other file whose first line is a shell shebang, the guest's init
  among them) holds no more code lines than
  tools/repo_shape_guest_shell_lines.txt counts, a list that only shrinks
  (docs/plan/followups/, the 2026-10-25 no-new-shell row: a worker grew
  cost_lib.sh by 127 lines, guest/init and scripts/mkinitramfs.sh with it);
- shell_in_the_tree: the C++-over-shell rule over the whole tree
  (docs/rules/style/cpp-over-shell.md): a `.sh`, `.sh.tpl` or `.bash` file (or
  a file whose first line is a shell shebang) outside test/qemu/ is listed in
  tools/repo_shape_shell_files.txt, and a shell shebang literal written into
  any file (a script generated as a string in a Python or C++ test) is
  counted per file in tools/repo_shape_shell_shebangs.txt; both lists only
  shrink (russ, 2026-10-31);
- xfstests_slow_shards: BUILD's per-backing counts match ceil(slow tests / 2),
  keeping two per-test limits inside the run budget;
- gate_trace_timeout: the hang guard of //formal:trace_gate_test covers its
  traces at ten seconds each, sized from the work and not the host (F963);
- new_guest_script_thin_glue: a guest script the guest-shell list does not
  name, whether its name ends in .sh or only in a shell shebang, sources
  lib.sh, defines no functions and ends by running one C++ binary
  (docs/rules/style/new-guest-script-thin-glue.md);
- no_test_only_comments: no production source (dcfs/ and bench/, not
  *_test.cc and not testonly/) has a comment that gives tests as the reason
  for code, or a ForTest / _for_test name (docs/style.md, "No test-only
  things in production code", step 25.7);
- rule_index: no rule is left in a document as a marker
  `<a id="rule-NAME"></a>` (AGENTS.md, docs/style.md, docs/design.md,
  docs/licenses.md, docs/plan/process.md, CLAUDE.md, OPENCODE.md and
  docs/plan/orchestrator.md are generated from the rule files, or have none:
  a rule is a file under docs/rules/), the topic indexes link existing rule
  files, and AGENTS.md links to every index (russ, 2026-10-18);
- rule_anchor_links: no Markdown file links a rule by anchor
  (`doc.md#rule-NAME`), recorded model outputs aside: the link names the
  rule file;
- rule_front_matter: every rule file under docs/rules/<topic>/ has front
  matter with the required keys and allowed values, and its section has a
  slot in the topic's _sections.md (tools/rules_gen.py);
- rule_mechanized: a `mechanized:` entry of a rule file names a real check (a
  Bazel target of a BUILD file, a repo_shape check or a style matcher);
- rule_in_no_index: every rule file is linked from a topic index,
  docs/rules/index-*.md (the generated guides link them all and do not
  count);
- rule_indexes_stale: the files tools/rules_gen.py generates (the guide pages,
  the authors' guide, the reviewer indexes, the topic indexes and the table
  of checked rules) are what it writes now from the rule files;
- rule_slices: every slice template, docs/rules/slices/_NAME.md, has
  `applies_to` and a valid `screen`, and every slice has 1 to 13 rules
  (SLICE_RULES; F577);
- stub_audience: every stub rule file under docs/rules/google/ (a rule file
  with a `source:` into a pinned Google guide) has an audience; a re-pin
  that adds sections writes stubs with none, until the one reviewed table,
  docs/rules/google/audience.tsv, lists them (tools/google_stubs.py);
- stub_source_anchor: the `source: <guide>#<anchor>` of every stub names a
  section of the pinned copy of the guide (tools/pinned_guides.py);
- agent_file_attributions: .claude/agents/*.md, .claude/skills/**/*.md and
  CLAUDE.md restate no rule with a "russ, 20NN-" attribution beyond the
  role-only ones counted in tools/repo_shape_attributions.txt.
- skill_links: every link in .claude/skills/**/*.md names a file of the tree,
  and an #anchor into a Markdown file names an `<a id>` in it.
- agent_rule_indexes: every docs/rules/ file that AGENTS.md,
  .claude/agents/*.md, .opencode/agents/*.md or .claude/skills/**/*.md names
  is a file of the tree; a reviewer role (.claude/agents/*reviewer.md) names
  a generated docs/rules/reviewer-*.md; AGENTS.md names the authors' guide
  and every generated reviewer index, so each reader has its index (step
  25.61);
- long_lines: no line over 80 columns in *.md, *.py, *.sh, *.bzl,
  BUILD.bazel or .bazelrc (not third_party/; C++ is clang-format's), except
  fenced code and table rows in Markdown, link definitions, a line made long
  by one unbreakable token, and the known ones counted per file in
  tools/repo_shape_long_lines.txt, a list that only shrinks (step 25.45);
- approved_binaries: every tracked file git classifies as binary
  (`git ls-files --eol`, `i/-text`) is listed in
  tools/approved_binaries.txt, and every listed file still is one (russ,
  2026-10-21, step 25.86);
- split_code_spans: no Markdown backtick code span runs over a line break
  (it renders with a space), except those counted in
  tools/repo_shape_split_spans.txt, a list that only shrinks;
- carried_copies: every row of tools/carried_copies.txt names a tracked file,
  a known status and, for a carried copy, its upstream, pin and sha256; an
  `unmodified` copy hashes to its recorded sha256; every `.c` file under
  tools/ and test/qemu/, and every `.c`, `.cc` and `.h` file under
  third_party/, has a row (russ, 2026-10-19; step 25.63).
  The unmodified copies are exempt from the other checks that read files.
- ascii_only: ASCII only in every tracked text file (docs/rules/style/
  ascii-only.md), except the known lines counted per file in
  tools/repo_shape_non_ascii.txt, a list that only shrinks. Not read:
  unmodified carried copies, generated pages (their rule files are), approved
  binaries and captured outputs;
- kernel_citation_form: a kernel path (fs/, mm/, kernel/, net/, ipc/,
  security/, block/, arch/, drivers/, io_uring/, init/, crypto/, virt/,
  include/linux, include/uapi, include/trace, include/net,
  include/asm-generic, or Documentation/*.rst) in prose, in a comment, in
  a Python docstring or in a TLA+ comment (a nested one ends at the first
  `*)`) is not followed by a `:line` or a range, and a path on a
  developer's machine into the kernel tree is never a citation, except
  those counted in tools/repo_shape_kernel_citations.txt, a list that only
  shrinks; docs/rules/style/kernel-citation-form.md says which line
  citations pass (QEMU's, a review's and a report's). lib/ and tools/ are
  not kernel paths on purpose: they are libfuse's lib/ and this
  repository's tools/. It does not check the symbol or the kernel version;
  a reviewer does;
- explicit_test_tier: every test target of a BUILD file, and every named
  test call in a .bzl file, sets a size and a timeout explicitly
  (docs/rules/style/test-tiers.md; Bazel fills a missing timeout from the
  size, so only the text tells), except the known ones counted per file in
  tools/repo_shape_test_tiers.txt, a list that only shrinks. A BUILD call
  of a macro that takes no size is not read (the test inside the macro
  is). Whether the tier fits the measured duration is not checked;
- repo_line_citations: prose, a comment or a docstring that cites a tracked
  file of this repository as path:LINE (a range, or a tail of the path too)
  is reported (docs/rules/style/cite-by-symbol.md), except the known lines
  counted per file in tools/repo_shape_line_citations.txt, a list that only
  shrinks. Not read: reviews and reports (docs/plan/review-fixes.md,
  audits/, notes named *report*, *audit* or *review-*, run logs), generated
  pages, unmodified carried copies, captures/ files (recorded output) and
  third_party/ (upstream's text). An external pin keeps its line;
- step_numbers_in_comments: no `step N.M` in a comment (not a Python
  docstring) of a *.cc, *.h, *.py, *.sh, *.bzl or BUILD file, except the known
  ones counted per file in tools/repo_shape_step_numbers.txt, a list that only
  shrinks (step 25.45, docs/style.md 1.9);
- long_comment_blocks: no run of comment lines over 10 lines directly above
  code in those files, except the known ones counted per file in
  tools/repo_shape_comment_blocks.txt, a list that only shrinks (step 25.45);
- first_person_in_docs: no I, we, our or us in docs/style.md and the other
  Markdown files directly under docs/ (the reference docs; not docs/plan/ nor
  docs/rules/), outside code, fences and double quotes, except the known
  lines counted per file in tools/repo_shape_first_person.txt, a list that
  only shrinks (step 25.45);
- checklists: the end-of-work checklists docs/rules/checklist-coder.md,
  -reviewer.md and -orchestrator.md have 8 to 13 questions each, every
  question starts with Is, Does, Did, Do, Are, Was or Were and links to a
  rule file that exists (repo-absolute, no anchor), and
  docs/plan/orchestrator.md names the orchestrator's checklist
  (step 25.99);
- checklist_briefs: every agent brief
  (.claude/agents and .opencode/agents) names the checklist of its role (a
  fact-checker's is the reviewer's);
- research_notes_fact_checked: a note under docs/plan/notes/ with a
  `Researched by: MODEL` line in its first 20 lines has a `Fact-checked by:
  MODEL` line there too, naming a model of another family;
- followups_shape: docs/plan/followups/ holds one file per row, named by its
  id (F853), each the row's one line of six fields with a real date and, for
  a trigger, merged:STEP, closed:ID (a row's id), date:YYYY-MM-DD or free
  text, each as tools/agents/followups.py reads it;
- waiting_loops (pending): in Python, shell and C++ (*.py, *.sh, *.sh.tpl,
  the guest `init`, *.c, *.cc, *.h), a loop that sleeps or counts attempts is
  a timer or a retry budget (docs/style.md 1.11 and 1.12) and is reported
  unless it carries the approval comment ("retry loop approved, russ,
  YYYY-MM-DD: ...") or an "unknowable:" comment naming the source that shows
  the behaviour has no authoritative model, or, if it only sleeps, a
  "cannot signal:" comment saying what cannot signal; a sleep in a guest
  script that tools/repo_shape_sleeps.txt counts is that list's (it only
  shrinks) and is not reported again (step 25.99);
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
  the rootfs's Debian packages and the Alpine repositories has a row in
  tools/repo_shape_libraries.txt, which names the library it supplies and
  says linked or outside (host tools and guest userlands are outside until we
  link against them); a library with more than one linked provider needs a
  row in tools/repo_shape_one_copy.txt naming exactly those providers, its
  reason and the open row or plan step that removes the copy, and a row that
  no longer matches is stale (the list only shrinks). A repository of
  dcfs/shipped_deps.txt, the golden of the shipped binaries' closure, must be
  linked in the first list.
- model_ids: a top-level tools/agents source (not a test, not model_chain.py,
  not the cost and price tables or a meter) names no model id (a gemini-N,
  claude-<family>-N, kimi-k, qwen, glm-, deepseek- or gpt-N literal): the
  route a job runs on is the one model_chain.py pick names
  (docs/rules/process/route-before-dispatch.md), except the known ones
  counted per file in tools/repo_shape_model_ids.txt, a list that only
  shrinks;
- python_frozen: no new Python tool (russ, 2026-10-25): a tracked .py file
  outside the unmodified carried copies is listed in
  tools/repo_shape_python_files.txt, a module a listed file imports, or a
  test of one, and a py_binary or py_library target is listed too; a listed
  tool may grow, and the list only shrinks
  (docs/rules/style/freeze-python.md);
- evidence_from_captures: a fenced block in a tracked Markdown file under
  docs/ (not a generated page or an unmodified carried copy) whose info
  string is `capture=PATH` quotes one consecutive, byte-identical run of
  lines from the tracked capture file PATH, whose header before `---` has
  `command:`, `cwd:`, `exit:` and `date:` fields, and whose body, when the
  command runs `bazel test` or `bazel coverage`, has a line containing
  PASSED, FAILED or Executed (docs/rules/process/evidence-from-captures.md).

`python3 -I tools/repo_shape.py [--pinned-guides=DIR] [root]` prints the
problems of every check in `CHECKS` (the list //tools:repo_shape_test runs)
and exits 1 if there are any. DIR is the directory of the pinned
Google guides (the google_styleguide archive), which Bazel gives as data:
//tools:repo_shape_test and merge_lane pass it. stub_source_anchor needs it
and nothing looks for it; a tree with stubs and no usable DIR is a problem.
Commit subjects are checked by .github/ci/commit_subjects.sh, not here.
"""

import argparse
import ast
import collections
import fnmatch
import functools
import glob
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tokenize

# The generator is a sibling file; `python3 -I` does not put this directory
# on the path. followups is in tools/agents, sbom in tools/sbom.
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.realpath(__file__)), "agents"))
sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.realpath(__file__)), "sbom"))
import followups  # noqa: E402
import pinned_guides  # noqa: E402
import rules_gen  # noqa: E402
import sbom  # noqa: E402
import shipped_deps  # noqa: E402

NOT_TESTS = frozenset({
    "lib.sh", "pjdfstest_lib.sh", "init", "systemd_install.sh",
    "systemd_run.sh"
})


def read(root, *parts):
    with open(os.path.join(root, *parts), encoding="utf-8") as f:
        return f.read()


def problem(path, what, fix, rule_file):
    """One error message: what is wrong, one imperative fix, and the file of
    the rule it enforces."""
    return "%s: %s; fix: %s; see %s" % (path, what, fix, rule_file)


def guest_scripts(root):
    guest = os.path.join(root, "test", "qemu", "guest")
    return sorted(n for n in os.listdir(guest) if n.endswith(".sh"))


def third_party_readmes(root):
    problems = []
    base = os.path.join(root, "third_party")
    for name in sorted(os.listdir(base)):
        if (os.path.isdir(os.path.join(base, name)) and
                not os.path.isfile(os.path.join(base, name, "README.md"))):
            problems.append(problem(
                "third_party/%s/" % name,
                "has no README.md (a pin's README says what it is and how "
                "to update it)",
                "add a README.md with a Pin section (version, URL, sha256, "
                "how obtained, date) and an 'Updating the pin' procedure",
                "docs/rules/style/third-party-by-bazel.md"))
    return problems


def guest_scripts_used(root):
    build = read(root, "test", "qemu", "BUILD.bazel")
    used = set()
    templates = []
    for path in re.findall(r'guest_script\s*=\s*"guest/([^"]+\.sh)"', build):
        used.add(path)
    for template in re.findall(r'guest_script\s*=\s*"guest/([^"]*%s[^"]*\.sh)"',
                               build):
        templates.append(re.compile(
            "^" + re.escape(template).replace("%s", "[a-z0-9_]+") + "$"))
    scripts = guest_scripts(root)
    sourced = set()
    for name in scripts:
        text = read(root, "test", "qemu", "guest", name)
        sourced.update(re.findall(
            r'^\s*\.\s+"\$\(dirname "\$0"\)/([A-Za-z0-9_.]+\.sh)"', text,
            re.MULTILINE))
    problems = []
    for name in scripts:
        if (name in NOT_TESTS or name in used or name in sourced or
                any(t.match(name) for t in templates)):
            continue
        problems.append(problem(
            "test/qemu/guest/" + name,
            "is used by no test in test/qemu/BUILD.bazel (a guest_script, or "
            "a library another guest script sources)",
            "make it a guest_script of a test, source it from a guest "
            "script, or delete it",
            "docs/rules/style/guest-scripts-used.md"))
    return problems


SLEEPS_LIST = ("tools", "repo_shape_sleeps.txt")
SLEEPS_LIST_PATH = "/".join(SLEEPS_LIST)
# `sleep` as a command with an argument (a number, or an expansion or a
# quoted one), not the word in a list of commands or in a message.
SLEEP_RE = re.compile(r'(^|[\s;&|(`])sleep\s+["$0-9]')


def count_sleeps(text):
    """The bare sleeps of a shell script: not comments, not justified_sleep."""
    count = 0
    in_helper = False
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("justified_sleep()"):
            in_helper = True
        elif in_helper and line.startswith("}"):
            in_helper = False
            continue
        if in_helper or stripped.startswith("#"):
            continue
        if SLEEP_RE.search(line.split(" #", 1)[0]):
            count += 1
    return count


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


def guest_sleeps(root):
    known = known_sleeps(root)
    problems = []
    guest = os.path.join(root, "test", "qemu", "guest")
    actual = {}
    for name in sorted(os.listdir(guest)):
        if not (name.endswith(".sh") or name == "init"):
            continue
        path = "test/qemu/guest/" + name
        count = count_sleeps(read(root, "test", "qemu", "guest", name))
        if count:
            actual[path] = count
    for path, count in actual.items():
        allowed = known.get(path, (0, ""))[0]
        if count > allowed:
            problems.append(problem(
                path,
                "has %d bare sleep(s), %d known" % (count, allowed),
                "wait on the event (a pidfd, a lock, a blocking read on a "
                "fifo, `wait`), not on a timer",
                "docs/rules/style/no-timers.md"))
    for path, (count, _) in known.items():
        if actual.get(path, 0) < count:
            problems.append(problem(
                SLEEPS_LIST_PATH,
                "lists %d sleep(s) for %s, which has %d (the list only "
                "shrinks)" % (count, path, actual.get(path, 0)),
                "set the count for %s to %d, or take the entry off" %
                (path, actual.get(path, 0)),
                "docs/rules/style/no-timers.md"))
    return problems


GUEST_SHELL_LIST = ("tools", "repo_shape_guest_shell.txt")
GUEST_SHELL_LIST_PATH = "/".join(GUEST_SHELL_LIST)


def guest_shell_files(root):
    """The *.sh files under test/qemu/, as paths relative to the root."""
    found = []
    base = os.path.join(root, "test", "qemu")
    for directory, _, names in os.walk(base):
        for name in names:
            if name.endswith(".sh"):
                found.append(
                    os.path.relpath(os.path.join(directory, name), root))
    return sorted(found)


def no_new_guest_shell(root):
    listed = listed_guest_shell(root)
    actual = set(guest_shell_files(root))
    problems = []
    for path in sorted(actual - listed):
        problems.append(problem(
            path,
            "is new shell under test/qemu/ (the list "
            "tools/repo_shape_guest_shell.txt does not grow)",
            "write the test in C++ with the helpers of "
            "test/qemu/guest/guest.h",
            "docs/rules/style/cpp-over-shell.md"))
    for path in sorted(listed - actual):
        problems.append(problem(
            GUEST_SHELL_LIST_PATH,
            "lists %s, which is gone (the list only shrinks)" % path,
            "take that line off",
            "docs/rules/style/cpp-over-shell.md"))
    return problems


def listed_guest_shell(root):
    """The paths tools/repo_shape_guest_shell.txt lists."""
    return set(
        line.strip()
        for line in read(root, *GUEST_SHELL_LIST).splitlines()
        if line.strip() and not line.startswith("#"))


GUEST_SHELL_LINES_LIST = ("tools", "repo_shape_guest_shell_lines.txt")
GUEST_SHELL_LINES_LIST_PATH = "/".join(GUEST_SHELL_LINES_LIST)
# Both guest-shell checks enforce one rule (docs/plan/followups/, the
# 2026-10-25 no-new-shell row): no new shell logic in guest code, a new
# script or an existing one.
THIN_GLUE_RULE = "docs/rules/style/new-guest-script-thin-glue.md"
# A shell shebang: `#!` naming one of the shell interpreters (sh, bash, ash,
# dash, ksh, zsh, busybox sh) by its whole word, so an extensionless shell
# file is counted too; a python or awk shebang is not shell, and neither is
# an interpreter whose name merely ends in sh (tclsh, wish are not shell).
SHELL_SHEBANG_RE = re.compile(
    r"\b(?:busybox[ \t]+sh|zsh|ksh|dash|ash|bash|sh)\b")


def test_qemu_shell_files(root):
    """The shell files under test/qemu/: every *.sh, and every other file
    whose first line is a shell shebang (the guest's init among them), so an
    extensionless shell file added anywhere under test/qemu/ is counted."""
    files = guest_shell_files(root)
    for directory, _, names in os.walk(os.path.join(root, "test", "qemu")):
        for name in names:
            if name.endswith(".sh"):
                continue
            path = os.path.join(directory, name)
            try:
                with open(path, encoding="utf-8") as f:
                    first = f.readline()
            except (OSError, UnicodeDecodeError):
                continue
            if first.startswith("#!") and SHELL_SHEBANG_RE.search(first):
                files.append(os.path.relpath(path, root))
    return sorted(set(files))


def count_shell_code(text):
    """The code lines of a shell script: neither blank nor a comment (the
    first non-blank character is #); a comment says nothing the code does
    not."""
    return sum(1 for line in text.splitlines()
               if line.strip() and not line.lstrip().startswith("#"))


def guest_shell_lines(root):
    """Every shell file under test/qemu/ holds no more code lines than
    tools/repo_shape_guest_shell_lines.txt counts, a list that only shrinks:
    the shell of the guest tests moves to the C++ helpers of
    test/qemu/guest/guest.h, so no script grows, and a new one has no entry
    to grow into (docs/plan/followups/, the 2026-10-25 no-new-shell
    row)."""
    actual = {path: count_shell_code(read(root, *path.split("/")))
              for path in test_qemu_shell_files(root)}
    return compare_counts(
        actual, known_counts(root, GUEST_SHELL_LINES_LIST),
        GUEST_SHELL_LINES_LIST_PATH, "shell code line(s)",
        "write the new logic in C++ (a qemu_cc_test or the helpers of "
        "test/qemu/guest/guest.h), not in the script; the shell of "
        "test/qemu/ only shrinks",
        lambda path: THIN_GLUE_RULE)


SHELL_FILES_LIST = ("tools", "repo_shape_shell_files.txt")
SHELL_FILES_LIST_PATH = "/".join(SHELL_FILES_LIST)
SHELL_SHEBANGS_LIST = ("tools", "repo_shape_shell_shebangs.txt")
SHELL_SHEBANGS_LIST_PATH = "/".join(SHELL_SHEBANGS_LIST)
CPP_OVER_SHELL_RULE = "docs/rules/style/cpp-over-shell.md"
# A shell shebang written anywhere in a file: `#!`, optionally spaced, then a
# shell interpreter by its whole word, directly (`#!/bin/sh`, `#! /bin/sh`,
# `#!/usr/local/bin/bash`) or through env (`#!/usr/bin/env bash`, with
# options such as `-S`), or busybox's sh. A python or tcl interpreter is not
# shell, and neither is a word that only starts with sh (shellcheck).
SHEBANG_LITERAL_RE = re.compile(
    r"#![ \t]*(?:(?:/[\w.+-]+)*/env[ \t]+"
    r"(?:[^ \t\"'\\\n]+[ \t]+)*?(?:(?:/[\w.+-]+)*/)?"
    r"|(?:/[\w.+-]*)*/)?"
    r"(?:busybox[ \t]+a?sh|zsh|ksh|dash|ash|bash|sh)\b(?![-\w])")
# Markdown shows shebangs as documentation, and the data notes (.jsonl, .tsv)
# quote them; none of these is a source file.
SHEBANG_SKIPPED_SUFFIXES = (".md", ".jsonl", ".tsv")
# A file that is shell by its name, whatever its first line says.
SHELL_NAME_SUFFIXES = (".sh", ".sh.tpl", ".bash")


def read_text_or_none(root, path):
    """The file's text, or None for a file that is gone or not text."""
    try:
        return read(root, *path.split("/"))
    except (OSError, UnicodeDecodeError):
        return None


def shell_in_the_tree(root, tracked=None):
    """The C++-over-shell rule (docs/rules/style/cpp-over-shell.md) over the
    whole tree. The guest-shell checks only see test/qemu/; a script that is
    written as a string into a Python or C++ test, or a new `.sh` elsewhere,
    got past them (russ, 2026-10-31). So:

    - a shell file outside test/qemu/ (a `.sh`, `.sh.tpl` or `.bash` file, or
      a file whose first line is a shell shebang) is listed in
      tools/repo_shape_shell_files.txt,
      a list that only shrinks; test/qemu/ stays with no_new_guest_shell and
      guest_shell_lines;
    - a shell shebang literal anywhere else in a file's text (not its own
      first line when that is its shebang; not Markdown or the .jsonl and
      .tsv data) is counted per file
      in tools/repo_shape_shell_shebangs.txt, a list that only shrinks.

    A list that is missing is a problem, never a pass: the check did not
    run. A regexp cannot see a shebang built from pieces (`"#" + "!"`, adjacent
    string literals, a formatted interpreter) or shell that has no shebang
    (`sh -c`, `system()`, which cpp-over-shell-allowances.md permits to a C++
    test helper): the reviewer catches those."""
    problems = []
    for parts in (SHELL_FILES_LIST, SHELL_SHEBANGS_LIST):
        if not os.path.isfile(os.path.join(root, *parts)):
            problems.append(problem(
                "/".join(parts), "is missing, so the shell in the tree was "
                "not checked", "restore it from git (the lists only shrink)",
                CPP_OVER_SHELL_RULE))
    if problems:
        return problems
    shell_files = set()
    literals = {}
    for path in sorted(tracked_files(root, tracked)):
        text = read_text_or_none(root, path)
        if text is None:
            continue
        if path.endswith(SHEBANG_SKIPPED_SUFFIXES):
            continue
        lines = text.splitlines()
        own_shebang = bool(
            lines and lines[0].startswith("#!")
            and SHELL_SHEBANG_RE.search(lines[0]))
        is_shell = path.endswith(SHELL_NAME_SUFFIXES) or own_shebang
        if is_shell and not path.startswith("test/qemu/"):
            shell_files.add(path)
        count = sum(
            len(SHEBANG_LITERAL_RE.findall(line))
            for number, line in enumerate(lines)
            if not (number == 0 and own_shebang))
        if count:
            literals[path] = count
    listed = set(
        line.strip()
        for line in read(root, *SHELL_FILES_LIST).splitlines()
        if line.strip() and not line.startswith("#"))
    for path in sorted(shell_files - listed):
        problems.append(problem(
            path,
            "is a new shell file (the list %s does not grow)" %
            SHELL_FILES_LIST_PATH,
            "write it in C++ (a cc_binary or cc_test)", CPP_OVER_SHELL_RULE))
    for path in sorted(listed - shell_files):
        problems.append(problem(
            SHELL_FILES_LIST_PATH,
            "lists %s, which is gone (the list only shrinks)" % path,
            "take that line off", CPP_OVER_SHELL_RULE))
    problems += compare_counts(
        literals, known_counts(root, SHELL_SHEBANGS_LIST),
        SHELL_SHEBANGS_LIST_PATH, "shell shebang literal(s)",
        "write it in C++ (a script held in a string is shell all the same)",
        lambda path: CPP_OVER_SHELL_RULE)
    return problems


# The one form of sourcing guest_scripts_used tracks (guest_scripts), here
# for lib.sh: a thin script gets its helpers from there.
LIB_SH_SOURCED_RE = re.compile(
    r'^\s*\.\s+"\$\(dirname "\$0"\)/lib\.sh"', re.MULTILINE)
# A function definition: `name() {`, or bash's `function name` and
# `function name()` with the parens dropped, the brace on the same line or a
# later one. POSIX sh has no `function` word: the Shell Command Language
# spec's grammar defines a function as `fname() compound_command`
# (https://pubs.opengroup.org/onlinepubs/9699919799/utilities/V3_chap02.html,
# 2.9.5 Function Definition Command); the guest's scripts are POSIX sh and
# the guest has no bash (docs/rules/style/guest-scripts-busybox-sh.md), and
# a script that defines a function by either spelling is not thin glue.
FUNCTION_DEF_RE = re.compile(
    r"^[ \t]*(?:function[ \t]+[A-Za-z_][A-Za-z0-9_]*(?:[ \t]*\(\))?\s*\{"
    r"|[A-Za-z_][A-Za-z0-9_]*[ \t]*\(\)\s*\{)",
    re.MULTILINE)
# What would run a second command on a line: a separator, a subshell or a
# command substitution. A redirection's target runs to the next separator or
# subshell and is cut (`\S*` would eat a following `;` or `&` with it); the
# `&?` is a duplicated-fd target (`2>&1`), not a separator.
REDIRECTION_RE = re.compile(r"\d*[<>]&?[^\s;&|()]*")
COMMAND_SECOND_RE = re.compile(r"[;|&`]|\$\(|[()]")
# A command substitution's opening: `$(` or a backtick. The shell runs it
# even inside double quotes, so it survives the quoted-separator strip.
COMMAND_SUBSTITUTION_RE = re.compile(r"\$\(|`")


def without_quoted_separators(line):
    """The line with quoted strings cut to their literal characters: a
    separator inside quotes is argument text, not a command. Single quotes
    keep every character literal; in double quotes `;`, `|`, `&` and the
    parentheses are literal too, while a command substitution still runs,
    so `$(` and a backtick survive. An unquoted backslash keeps the next
    character literal (POSIX Shell Command Language, 2.2.1 Escape
    Character, 2.2.3 Double-Quotes, 2.6.3 Command Substitution -- the page
    the FUNCTION_DEF_RE comment cites). An unterminated quote leaves the
    rest of the line verbatim: the script does not parse, and the check
    stays conservative."""
    out = []
    i = 0
    while i < len(line):
        c = line[i]
        if c not in "'\"":
            if c == "\\" and i + 1 < len(line):
                i += 2          # the escaped character is literal
                continue
            out.append(c)
            i += 1
            continue
        quote = c
        i += 1
        segment = ""
        while i < len(line) and line[i] != quote:
            if quote == '"' and line[i] == "\\" and i + 1 < len(line):
                i += 1          # \" does not close the string
            segment += line[i]
            i += 1
        if i == len(line):      # unterminated: the rest stays verbatim
            out.append(segment)
            break
        i += 1                  # the closing quote
        if quote == "'":
            out.append("".join(c for c in segment if c not in ";|&`()$"))
            continue
        kept = []
        j = 0
        while j < len(segment):
            if segment[j:j + 2] == "$(":
                kept.append("$(")
                j += 2
                continue
            if segment[j] not in ";|&()":
                kept.append(segment[j])
            j += 1
        out.append("".join(kept))
    return "".join(out)


def last_code_line(text):
    """The last logical code line: comments and blank lines skipped, and a
    line that ends in an odd number of backslashes joined with the next --
    an unquoted <backslash> before a <newline> removes both, so the command
    continues on the next line (the POSIX Shell Command Language's 2.2.1
    Escape Character, the page the FUNCTION_DEF_RE comment cites), and a
    last command written across lines is still one command; an even count
    leaves the newline (the last backslash escapes the one before it), and
    a `#` that follows a continuation is a comment: the command ends before
    it."""
    last = ""
    pending = ""
    continuing = False
    for raw in text.splitlines():
        stripped = raw.strip()
        if continuing:
            if stripped.startswith("#"):
                # The `#` of a continued line's comment starts a comment on
                # the joined line: the command ends before it. A joined line
                # that stayed empty (a bare `\`) is not code.
                if pending:
                    last = pending
                pending = ""
                continuing = False
                continue
            pending += stripped
        elif not stripped or stripped.startswith("#"):
            continue
        else:
            pending = stripped
        if (len(raw) - len(raw.rstrip("\\"))) % 2 == 1:
            pending = pending[:-1]
            continuing = True
        else:
            if pending:
                last = pending
            pending = ""
            continuing = False
    return pending if continuing else last


def ends_by_running_one_binary(text):
    """Whether a script's last logical code line runs one binary: an
    optional `exec`, then one absolute path (the guest installs its
    binaries at fixed paths: mkinitramfs.sh copies the dcfs binary to
    /bin/dcfs) with arguments and redirections, and nothing that would run
    a second command. A separator inside quotes is argument text, not a
    command (without_quoted_separators); a command substitution runs even
    quoted and still counts as a second command."""
    line = without_quoted_separators(last_code_line(text))
    line = REDIRECTION_RE.sub(" ", line)
    words = line.split()
    if words and words[0] == "exec":
        words = words[1:]
    return (bool(words) and words[0].startswith("/") and
            not COMMAND_SECOND_RE.search(line))


def new_guest_script_thin_glue(root):
    """A new guest script (one tools/repo_shape_guest_shell.txt does not
    list, and not one of NOT_TESTS, the basenames of the helpers and
    wrappers the rule predates, `init` among them) is thin glue: it sources
    lib.sh, defines no functions and ends by running one C++ binary,
    whether its name ends in .sh or only in a shell shebang. A helper a
    listed script sources is not exempt: it is new shell under test/qemu/
    too (both this check and guest_shell_lines enforce the one no-new-shell
    rule), and guest_shell_lines already holds a new file to zero lines --
    this check reports it with the concrete fix. A known script is an old
    one; guest_shell_lines holds its growth."""
    listed = listed_guest_shell(root)
    problems = []
    for path in test_qemu_shell_files(root):
        if (not path.startswith("test/qemu/guest/") or path in listed or
                os.path.basename(path) in NOT_TESTS):
            continue
        text = read(root, *path.split("/"))
        clauses = []
        if not LIB_SH_SOURCED_RE.search(text):
            clauses.append(("does not source lib.sh",
                            "source lib.sh and use its helpers"))
        if FUNCTION_DEF_RE.search(text):
            clauses.append(("defines a function",
                            "move the function into lib.sh, or write the "
                            "test in C++"))
        if not ends_by_running_one_binary(text):
            clauses.append(("does not end by running one binary",
                            "end the script by running one C++ binary "
                            "(exec /bin/<the test>)"))
        for what, fix in clauses:
            problems.append(problem(
                path,
                "%s (a new guest script is thin glue: it sources lib.sh, "
                "defines no functions and ends by running one C++ binary)"
                % what, fix, THIN_GLUE_RULE))
    return problems


def disabled_check_names(root):
    names = set()
    for name in guest_scripts(root):
        names.update(re.findall(
            r"^[ \t]*disabled[ \t]+([A-Za-z0-9_.-]+)", read(
                root, "test", "qemu", "guest", name), re.MULTILINE))
    return sorted(names)


def limitations(readme):
    match = re.search(r"^## Limitations\n(.*?)(?=^## |\Z)", readme,
                      re.MULTILINE | re.DOTALL)
    return match.group(1) if match else ""


def disabled_checks_listed(root):
    section = limitations(read(root, "README.md"))
    return [
        problem("README.md",
                "DISABLED_%s (test/qemu/guest) is not named in the "
                "Limitations section" % name,
                "name DISABLED_%s in the Limitations section" % name,
                "docs/rules/style/disabled-checks-listed.md")
        for name in disabled_check_names(root)
        if name not in section
    ]


# Phrases that give tests as the reason for code. Matched case-insensitively
# against comments (and, for the names, against code too). "The test suite"
# and "the testonly builds" are sentences about the suite, not reasons.
TEST_REASON = re.compile(
    r"\bonly (?:in|for|by|used (?:in|by|for)) (?:the |unit |these |our )?tests?"
    r"\b"
    r"|\bfor (?:the |unit |these |our )?tests?\b(?!\s+suite)"
    r"|\btest[- ]only\b"
    r"|\bfor testing\b"
    r"|\b(?:so|in order) (?:that )?(?:a |the |unit )?tests? "
    r"(?:can|may|could|are|is)\b"
    r"|\ba tests? that\b"
    r"|ForTest|_for_test",
    re.IGNORECASE)

# (path, text of the comment line) -> why that comment is not a violation.
# An entry needs a reason; none is needed today.
TEST_REASON_ALLOWLIST = {}

PRODUCTION_DIRS = ("dcfs", "bench")


def production_sources(root):
    for top in PRODUCTION_DIRS:
        for dirpath, dirnames, names in os.walk(os.path.join(root, top)):
            dirnames[:] = sorted(d for d in dirnames if d != "testonly")
            for name in sorted(names):
                if (name.endswith((".h", ".cc")) and
                        not name.endswith("_test.cc")):
                    full = os.path.join(dirpath, name)
                    yield os.path.relpath(full, root), full


def comment_text(line, in_block):
    """Returns (comment part of `line`, still inside a /* */ block)."""
    parts = []
    pos = 0
    while pos < len(line):
        if in_block:
            end = line.find("*/", pos)
            parts.append(line[pos:end] if end >= 0 else line[pos:])
            if end < 0:
                break
            in_block = False
            pos = end + 2
            continue
        slashes = line.find("//", pos)
        block = line.find("/*", pos)
        if slashes >= 0 and (block < 0 or slashes < block):
            parts.append(line[slashes:])
            break
        if block < 0:
            break
        in_block = True
        pos = block + 2
    return " ".join(parts), in_block


def no_test_only_comments(root, allowlist=None):
    if allowlist is None:
        allowlist = TEST_REASON_ALLOWLIST
    for key, reason in allowlist.items():
        if not reason.strip():
            raise ValueError("allowlist entry %r needs a reason" % (key,))
    problems = []
    for rel, full in production_sources(root):
        in_block = False
        with open(full, encoding="utf-8") as f:
            for number, line in enumerate(f, 1):
                comment, in_block = comment_text(line, in_block)
                names = re.findall(r"\w*(?:ForTest|_for_test)\w*", line)
                found = TEST_REASON.search(comment) or (
                    TEST_REASON.search(" ".join(names)))
                if not found:
                    continue
                if any(rel == path and snippet in line
                       for (path, snippet) in allowlist):
                    continue
                problems.append(problem(
                    "%s:%d" % (rel, number),
                    "%r gives tests as the reason for code" % found.group(0),
                    "make the seam a feature of the class, with a production "
                    "default, described in production terms",
                    "docs/rules/style/no-test-only-things.md"))
    return problems


FRIEND_OF_TESTONLY = re.compile(
    r"\bfriend\b[^;{]*\btestonly\s*::")


def no_testonly_friends(root):
    problems = []
    for rel, full in production_sources(root):
        with open(full, encoding="utf-8") as f:
            for number, line in enumerate(f, 1):
                code = line.split("//", 1)[0]
                if FRIEND_OF_TESTONLY.search(code):
                    problems.append(problem(
                        "%s:%d" % (rel, number),
                        "a production class names a testonly class as a "
                        "friend",
                        "expose what the test reads through a real feature, "
                        "such as a ProtocolEvents hook",
                        "docs/rules/style/no-test-only-things.md"))
    return problems


FIXED_ARRAYS_LIST = ("tools", "repo_shape_fixed_arrays.txt")
FIXED_ARRAYS_LIST_PATH = "/".join(FIXED_ARRAYS_LIST)
# `std::vector<T> name(expr);` (one argument: a comma outside brackets
# refuses it, so iterator pairs do not match) and `std::string name(expr,
# '\0');`. Both are a local buffer sized once (docs/style.md, 1.2).
VECTOR_SIZED_RE = re.compile(r"std::vector<.+>\s+\w+\((.*)\);")
STRING_FILLED_RE = re.compile(r"std::string\s+\w+\(.*,\s*'\\0'\);")


def has_top_level_comma(args):
    depth = 0
    for ch in args:
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            return True
    return False


def fixed_array_sites(text):
    """Line numbers of the local buffers sized once in a C++ source."""
    sites = []
    for number, line in enumerate(text.splitlines(), 1):
        code = line.split("//", 1)[0]
        # A local is indented; a declaration at namespace scope is not one.
        if not code.startswith((" ", "\t")):
            continue
        vector = VECTOR_SIZED_RE.search(code)
        if ((vector and not has_top_level_comma(vector.group(1))) or
                STRING_FILLED_RE.search(code)):
            sites.append(number)
    return sites


def fixed_array_files(root):
    """dcfs/*.h, dcfs/*.cc and tools/*.cc, not *_test.cc (testonly/ is a
    subdirectory and is not listed)."""
    for top, exts in (("dcfs", (".h", ".cc")), ("tools", (".cc",))):
        for name in sorted(os.listdir(os.path.join(root, top))):
            if (name.endswith(exts) and not name.endswith("_test.cc") and
                    os.path.isfile(os.path.join(root, top, name))):
                yield "%s/%s" % (top, name)


def known_fixed_arrays(root):
    """{path: (count, reason)} from tools/repo_shape_fixed_arrays.txt."""
    known = {}
    for line in read(root, *FIXED_ARRAYS_LIST).splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        head, _, reason = line.partition("|")
        path, count = head.split()
        known[path] = (int(count), reason.strip())
    return known


FIXED_ARRAYS_ANCHOR = "docs/rules/style/fixed-arrays.md"


def fixed_arrays(root):
    known = known_fixed_arrays(root)
    problems = []
    actual = {}
    for path in fixed_array_files(root):
        count = len(fixed_array_sites(read(root, path)))
        if count:
            actual[path] = count
    for path, count in actual.items():
        allowed = known.get(path, (0, ""))[0]
        if count > allowed:
            problems.append(problem(
                path,
                "has %d local buffer(s) sized once, %d known (a buffer whose "
                "size is known when it is made)" % (count, allowed),
                "make it an absl::FixedArray, then set the file's count in "
                "%s to the buffers left, or take the entry off" %
                FIXED_ARRAYS_LIST_PATH,
                FIXED_ARRAYS_ANCHOR))
    for path, (count, _) in known.items():
        if actual.get(path, 0) != count:
            problems.append(problem(
                FIXED_ARRAYS_LIST_PATH,
                "lists %d buffer(s) for %s, which has %d (the list only "
                "shrinks)" % (count, path, actual.get(path, 0)),
                "set the count for %s to %d, or take the entry off" %
                (path, actual.get(path, 0)),
                FIXED_ARRAYS_ANCHOR))
    return problems


PROJECT_PREFIX_RE = re.compile(r"\bDcfs[A-Z]")
# Strings (with escapes), block comments and line comments, replaced by
# spaces (newlines kept, so line numbers hold). One pass, so a // inside a
# string is not a comment.
COMMENT_OR_STRING_RE = re.compile(
    r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|/\*.*?\*/|//[^\n]*', re.DOTALL)


def code_only(text):
    return COMMENT_OR_STRING_RE.sub(
        lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def project_prefix_sites(text):
    """Line numbers of identifiers that begin with `Dcfs` + capital, in code
    (not comments, not strings)."""
    return [number for number, line in enumerate(code_only(text).splitlines(), 1)
            if PROJECT_PREFIX_RE.search(line)]


def project_prefix(root):
    problems = []
    for dirpath, _, names in os.walk(os.path.join(root, "dcfs")):
        for name in sorted(names):
            if not name.endswith((".h", ".cc")):
                continue
            rel = os.path.relpath(os.path.join(dirpath, name), root)
            for number in project_prefix_sites(read(root, rel)):
                problems.append(problem(
                    "%s:%d" % (rel, number),
                    "an identifier begins with `Dcfs` (a name says what "
                    "distinguishes the thing and never repeats the namespace)",
                    "rename it without the Dcfs prefix; a project-name word "
                    "goes in a comment",
                    "docs/rules/style/name-never-repeats-namespace.md"))
    return problems


ABSL_MACRO_RE = re.compile(r"\bABSL_(RETURN_IF_ERROR|ASSIGN_OR_RETURN)\(")
ABSL_MACROS_LIST = ("tools", "repo_shape_absl_macros.txt")
ABSL_MACROS_LIST_PATH = "/".join(ABSL_MACROS_LIST)


def absl_macro_sites(text):
    """Line numbers of the long Status macros in code (not comments)."""
    return [number for number, line in enumerate(code_only(text).splitlines(), 1)
            if ABSL_MACRO_RE.search(line)]


def absl_macro_files(root):
    """Every .h and .cc under dcfs/, bench/, tools/ and test/qemu/guest/
    (fixtures included)."""
    for top in ("dcfs", "bench", "tools",
                os.path.join("test", "qemu", "guest")):
        for dirpath, _, names in os.walk(os.path.join(root, top)):
            for name in sorted(names):
                if name.endswith((".h", ".cc")):
                    yield os.path.relpath(os.path.join(dirpath, name), root)


def known_absl_macros(root):
    """{path: (count, reason)} from tools/repo_shape_absl_macros.txt."""
    known = {}
    for line in read(root, *ABSL_MACROS_LIST).splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        head, _, reason = line.partition("|")
        path, count = head.split()
        known[path] = (int(count), reason.strip())
    return known


def absl_prefixed_status_macros(root):
    """The long ABSL_ Status macros are refused (docs/style.md, 1.6): the
    short names come from //dcfs:status. A file's count must equal the list's
    count, and the list only shrinks."""
    known = known_absl_macros(root)
    problems = []
    for path in absl_macro_files(root):
        count = len(absl_macro_sites(read(root, path)))
        allowed = known.get(path, (0, ""))[0]
        if count != allowed:
            problems.append(problem(
                path,
                "has %d ABSL_RETURN_IF_ERROR / ABSL_ASSIGN_OR_RETURN use(s), "
                "%d listed in %s" % (count, allowed, ABSL_MACROS_LIST_PATH),
                "use the short RETURN_IF_ERROR / ASSIGN_OR_RETURN, then set "
                "the file's count in %s to the uses left, or take the entry "
                "off" % ABSL_MACROS_LIST_PATH,
                "docs/rules/style/propagate-with-macros.md"))
    return problems


NODISCARD_STATUS_RE = re.compile(
    r"(\[\[nodiscard\]\]|ABSL_MUST_USE_RESULT)\s+absl::Status(Or<|\s)")


def nodiscard_on_status(root):
    """`[[nodiscard]]` before absl::Status or StatusOr is refused: both types
    are must-use already (docs/style.md, 1.2; 25.17). A function returning an
    owned descriptor keeps its attribute: that type is not must-use."""
    problems = []
    for path in absl_macro_files(root):
        lines = code_only(read(root, path)).splitlines()
        for number, line in enumerate(lines, 1):
            if NODISCARD_STATUS_RE.search(line):
                problems.append(problem(
                    "%s:%d" % (path, number),
                    "[[nodiscard]] on a function returning absl::Status or "
                    "StatusOr is redundant (the type is already must-use)",
                    "remove the [[nodiscard]] attribute",
                    "docs/rules/style/nodiscard.md"))
    return problems


SPDX_EXTENSIONS = (".cc", ".h", ".c", ".py", ".sh", ".bzl", ".bazel", ".tla",
                   ".java", ".tpl", ".sql", ".yml", ".yaml")
SPDX_NAMES = frozenset({"BUILD", "BUILD.bazel", "MODULE.bazel", ".bazelrc",
                        ".clang-format", ".clang-tidy"})
SPDX_PATHS = frozenset({"test/qemu/guest/init"})
# Sample and known-bad inputs of the checks, not code of ours.
SPDX_FIXTURES = re.compile(
    r"(^|/)[^/]*(testdata|fixtures)[^/]*/|^tools/style_matchers/"
    r"|^tools/mutation/fixture")
# The whole licence expression: ids joined by AND, OR or WITH, so that
# "MIT OR GPL-2.0" is not read as its first id.
SPDX_ID_RE = re.compile(
    r"SPDX-License-Identifier:\s*(\S+(?:\s+(?:AND|OR|WITH)\s+\S+)*)")
SPDX_ALLOWED_LIST = ("tools", "licenses_allowed.txt")
THIRD_PARTY_LIST = ("tools", "third_party_files.txt")
COPYLEFT = ("GPL-", "LGPL-")
# The licence of the code russ owns (russ, 2026-11-18); every other id is
# copied code or one of the few files of ours kept under another licence,
# listed in tools/third_party_files.txt.
OURS_SPDX = "PolyForm-Noncommercial-1.0.0"


def spdx_wanted(path):
    """The files that carry an SPDX header (docs/licenses.md, step 7.8)."""
    if SPDX_FIXTURES.search(path):
        return False
    return (path.endswith(SPDX_EXTENSIONS) or
            os.path.basename(path) in SPDX_NAMES or path in SPDX_PATHS)


def spdx_header(text):
    """The licence expression on line 1 (line 2 after a shebang), or
    None."""
    lines = text.splitlines()
    if lines and lines[0].startswith("#!"):
        lines = lines[1:]
    match = SPDX_ID_RE.search(lines[0]) if lines else None
    return match.group(1) if match else None


def table_rows(root, parts):
    """The rows of a `a | b | ...` table; `#` lines and blanks are skipped."""
    rows = []
    for line in read(root, *parts).splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            rows.append([field.strip() for field in line.split("|")])
    return rows


SPDX_FILE = "docs/rules/licenses/spdx-licenses.md"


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
CARRIED_MODIFIED = "modified"
CARRIED_OURS = "ours"
CARRIED_STATUSES = (CARRIED_UNMODIFIED, CARRIED_MODIFIED, CARRIED_OURS)
# The trees whose sources must each have a row, and the extensions that
# need one in each.
CARRIED_INVENTORIED = {
    "tools/": (".c",),
    "test/qemu/": (".c",),
    "third_party/": (".c", ".cc", ".h"),
}


def carried_rows(root):
    """The manifest's rows, each the list of its fields; [] if there is no
    manifest (`carried_copies` reports that)."""
    if not os.path.exists(os.path.join(root, *CARRIED_MANIFEST)):
        return []
    return table_rows(root, CARRIED_MANIFEST)


def unmodified_copies(root):
    """The paths of the unmodified copies: exempt from every check."""
    return frozenset(row[0] for row in carried_rows(root)
                     if len(row) > 1 and row[1] == CARRIED_UNMODIFIED)


def spdx_licenses(root, tracked=None):
    """Every file we wrote has an SPDX header whose licence is allowed, and
    a licence other than PolyForm-Noncommercial-1.0.0 (OURS_SPDX; MIT
    included) is listed in tools/third_party_files.txt with the same
    licence; one with a GPL or LGPL id anywhere in its expression only
    with role test-only. The unmodified
    copies of tools/carried_copies.txt carry their upstream's
    header, if any, and are skipped. `tracked` is git's list (`git ls-files
    -co --exclude-standard`) unless given."""
    if tracked is None:
        tracked = subprocess.run(
            ["git", "ls-files", "-co", "--exclude-standard"], cwd=root,
            capture_output=True, text=True,
            check=True).stdout.splitlines()
    allowed = {row[0] for row in table_rows(root, SPDX_ALLOWED_LIST)}
    listed = {row[0]: (row[1], row[2])
              for row in table_rows(root, THIRD_PARTY_LIST)}
    carried = unmodified_copies(root)
    problems = []
    for path in sorted(p for p in tracked
                       if spdx_wanted(p) and p not in carried):
        licence = spdx_header(read(root, path))
        if licence is None:
            problems.append(problem(
                path,
                "has no SPDX-License-Identifier on line 1 (line 2 after a "
                "shebang)",
                "add the header, as docs/licenses.md (step 7.8) says",
                SPDX_FILE))
            continue
        if licence not in allowed:
            problems.append(problem(
                path,
                "is under %s, which tools/licenses_allowed.txt does not "
                "allow" % licence,
                "list the licence in tools/licenses_allowed.txt, or change "
                "the header",
                SPDX_FILE))
            continue
        if licence == OURS_SPDX:
            continue
        if path not in listed:
            problems.append(problem(
                path,
                "is %s but is not listed in tools/third_party_files.txt" %
                licence,
                "add a row for it to tools/third_party_files.txt",
                SPDX_FILE))
            continue
        listed_licence, role = listed[path]
        if listed_licence != licence:
            problems.append(problem(
                path,
                "is %s, listed as %s in tools/third_party_files.txt" %
                (licence, listed_licence),
                "make its row in tools/third_party_files.txt say %s" %
                licence,
                SPDX_FILE))
        elif role != "test-only" and any(
                i.strip("()").startswith(COPYLEFT)
                for i in re.split(r"\s+(?:AND|OR|WITH)\s+", licence)):
            problems.append(problem(
                path,
                "is %s and must have role test-only in "
                "tools/third_party_files.txt" % licence,
                "set its role to test-only in tools/third_party_files.txt",
                SPDX_FILE))
    return problems


RULE_FILES = ("AGENTS.md", "docs/style.md", "docs/design.md",
              "docs/licenses.md", "docs/plan/process.md", "CLAUDE.md",
              "OPENCODE.md", "docs/plan/orchestrator.md")
RULE_INDEX_FILE = "docs/rules/agents/rule-index.md"
RULE_MARKER = re.compile(r'<a id="rule-([a-z0-9-]+)"></a>')
RULE_INDEX_LINK = re.compile(r"\]\(/?(docs/rules/index-[a-z0-9-]+\.md)\)")
RULE_LINK = re.compile(r"\]\(([^)#\s]*)#rule-([a-z0-9-]+)\)")
RULE_FILE_LINK = re.compile(
    r"\]\((/?)(docs/rules/[a-z0-9-]+/[a-z0-9-]+\.md)\)")


def rule_index(root):
    """No rule is left in a document as a marker (a rule is a file under
    docs/rules/), and AGENTS.md links every topic index."""
    problems = []
    for path in RULE_FILES:
        for number, line in enumerate(read(root, path).splitlines(), 1):
            for name in RULE_MARKER.findall(line):
                problems.append(problem(
                    path,
                    "marks rule %s (line %d), but a rule is a file under "
                    "docs/rules/" % (name, number),
                    "move it to docs/rules/<topic>/%s.md (the front matter "
                    "is in tools/rules_gen.py)" % name,
                    RULE_INDEX_FILE))
    indexes = rule_indexes(root)
    problems += rule_file_links(root, indexes)
    linked_indexes = set(RULE_INDEX_LINK.findall(read(root, "AGENTS.md")))
    for index in indexes:
        if index not in linked_indexes:
            problems.append(problem(
                index,
                "is not linked from AGENTS.md",
                "add it to the table of what to read",
                RULE_INDEX_FILE))
    return problems


# Recorded model outputs keep the links they were written with.
ANCHOR_LINKS_EXEMPT = ("docs/plan/notes/model-trial-2026-10-21/",)


def rule_anchor_links(root, tracked=None):
    """No Markdown link names a rule by anchor (`doc.md#rule-NAME`): a rule
    is a file, so the link names the file."""
    problems = []
    for path in sorted(p for p in tracked_files(root, tracked)
                       if p.endswith(".md") and
                       not p.startswith(ANCHOR_LINKS_EXEMPT)):
        for target, name in RULE_LINK.findall(read(root, path)):
            problems.append(problem(
                path,
                "links to %s#rule-%s, but a rule is a file under "
                "docs/rules/" % (target, name),
                "link docs/rules/<topic>/%s.md" % name,
                RULE_INDEX_FILE))
    return problems


def rule_files(root):
    """The paths of the rule files: docs/rules/<topic>/<name>.md."""
    found = []
    for topic in rules_gen.topic_dirs(root):
        directory = os.path.join(root, "docs", "rules", topic)
        found += ["docs/rules/%s/%s" % (topic, name)
                  for name in sorted(os.listdir(directory))
                  if name.endswith(".md") and not name.startswith("_")]
    return found


def rule_file_links(root, indexes):
    """Problems of the links the topic indexes make to rule files: each is
    absolute, names a rule file, and no rule file is in two topic indexes."""
    problems = []
    existing = set(rule_files(root))
    in_indexes = {}
    for index in indexes:
        for slash, path in RULE_FILE_LINK.findall(read(root, index)):
            if not slash:
                problems.append(problem(
                    index,
                    "links to %s with a relative path" % path,
                    "use the repo-absolute /path of the file",
                    RULE_INDEX_FILE))
            elif path not in existing:
                problems.append(problem(
                    index,
                    "links to %s, which no rule file marks" % path,
                    "fix the link, or remove the entry",
                    RULE_INDEX_FILE))
            else:
                in_indexes.setdefault(path, set()).add(index)
    for path, found in sorted(in_indexes.items()):
        if len(found) > 1:
            name = os.path.basename(path)[:-len(".md")]
            problems.append(problem(
                path,
                "rule %s is in %d indexes (%s)" %
                (name, len(found), ", ".join(sorted(found))),
                "keep it in one index: delete the other lines",
                RULE_INDEX_FILE))
    return problems


def rule_problem(message, fix):
    """A problem of rules_gen, "path: what", with a fix line and the rule file
    of the rule index rule."""
    path, _, what = message.partition(": ")
    return problem(path, what, fix, RULE_INDEX_FILE)


def rule_front_matter(root):
    """Every rule file has valid front matter and a slot for its section."""
    return [
        rule_problem(message,
                     "write the front matter and slot keys as "
                     "tools/rules_gen.py describes")
        for message in rules_gen.read_rules(root)[1]
    ]


STYLE_MATCHER_DIR = ("tools", "style_matchers")
BAZEL_LABEL = re.compile(r"^//([A-Za-z0-9_./-]*):([A-Za-z0-9_.+-]+)$")


def is_check(root, spec):
    """Whether `spec` names a check that exists: a Bazel target declared in
    its package's BUILD file, a repo_shape check, or a style matcher."""
    label = BAZEL_LABEL.match(spec)
    if label:
        # Text matching, because `bazel query` needs a server and the
        # fixture trees of the self-check have no workspace; buildifier puts
        # a rule's name on a line of its own, so only such a line counts and
        # a name in a comment or a string does not.
        declared = re.compile(r'^\s+name = "%s",?\s*$' %
                              re.escape(label.group(2)), re.M)
        for build in ("BUILD.bazel", "BUILD"):
            path = os.path.join(root, label.group(1), build)
            if os.path.isfile(path):
                return bool(declared.search(read(root, label.group(1),
                                                 build)))
        return False
    kind, _, name = spec.partition(":")
    if kind == "repo_shape":
        return name in [check.__name__ for check in CHECKS]
    if kind == "style_matcher":
        return os.path.isfile(os.path.join(root, *STYLE_MATCHER_DIR,
                                           name + ".query"))
    return False


def rule_mechanized(root):
    """Each `mechanized:` entry of a rule file names a real check."""
    problems = []
    for rule in rules_gen.read_rules(root)[0]:
        for spec in rules_gen.checks(rule):
            if not is_check(root, spec):
                problems.append(problem(
                    rule.path,
                    "mechanized names %s, which is not a check" % spec,
                    "name a Bazel target of a BUILD file, repo_shape:<check> "
                    "or style_matcher:<name>, or write none",
                    RULE_INDEX_FILE))
    return problems


def stubs(root):
    """The stub rule files: those with a `source:` into a pinned guide."""
    return [rule for rule in rules_gen.read_rules(root)[0]
            if "source" in rule.fields]


def rule_in_no_index(root):
    """Every rule file is linked from a topic index (docs/rules/index-*.md).
    The generated guides link every rule, so they prove nothing here. A stub
    is the exception: it is in the generated reviewer indexes of its
    audience, and Google's guides as a whole are law."""
    linked = {rule.path for rule in stubs(root)}
    for index in rule_indexes(root):
        linked.update(path for _, path in
                      RULE_FILE_LINK.findall(read(root, index)))
    return [
        problem(path, "is in no index",
                "give it the index keys tools/rules_gen.py lists, then run "
                "`%s`" % rules_gen.WRITE_COMMAND,
                RULE_INDEX_FILE)
        for path in rule_files(root) if path not in linked
    ]


GOOGLE_LAW_ANCHOR = "docs/rules/style/google-is-law.md"
STUBS_COMMAND = "bazel run //tools:google_stubs -- --write"


def stub_audience(root):
    """Every stub has an audience."""
    return [
        problem(rule.path, "is a stub with no audience",
                "add a row for %s to docs/rules/google/audience.tsv and run "
                "`%s`" % (rule.fields["source"], STUBS_COMMAND),
                GOOGLE_LAW_ANCHOR)
        for rule in stubs(root) if not rule.fields["audience"]
    ]


PINNED_GUIDES_FIX = (
    "run it through Bazel, which gives it the pinned guides "
    "(`bazel test //tools:repo_shape_test`, or merge_lane), or pass "
    "--pinned-guides=DIR, the directory of the google_styleguide archive")


def stub_source_anchor(root, pinned=None):
    """Every stub's source is a section of the pinned copy of its guide.
    `pinned` is the directory of the archive, which the caller has as
    declared data (--pinned-guides; //tools:repo_shape_test passes the
    runfiles path of the archive). Nothing looks for it: none given, a path
    that is no directory and a guide that cannot be read are no answer, and
    a problem."""
    found = stubs(root)
    if not found:
        return []
    if not pinned:
        return [problem(
            "docs/rules/google", "no pinned Google guides were given",
            PINNED_GUIDES_FIX, GOOGLE_LAW_ANCHOR)]
    if not os.path.isdir(pinned):
        return [problem(
            "docs/rules/google",
            "the pinned Google guides path %s is not a directory" % pinned,
            PINNED_GUIDES_FIX, GOOGLE_LAW_ANCHOR)]
    anchors = {}
    problems = []
    for rule in found:
        guide, _, anchor = rule.fields["source"].partition("#")
        if guide not in anchors:
            try:
                anchors[guide] = {s.anchor for s in
                                  pinned_guides.sections(pinned, guide)}
            except KeyError:
                anchors[guide] = set()
            except OSError as error:
                anchors[guide] = None
                problems.append(problem(
                    "docs/rules/google",
                    "the pinned guide %s cannot be read: %s" % (
                        error.filename or pinned, error.strerror),
                    PINNED_GUIDES_FIX, GOOGLE_LAW_ANCHOR))
        if anchors[guide] is None:
            continue
        if anchor not in anchors[guide]:
            problems.append(problem(
                rule.path,
                "source %s is not a section of the pinned copy" %
                rule.fields["source"],
                "run `%s` after the re-pin, or delete the stub" %
                STUBS_COMMAND, GOOGLE_LAW_ANCHOR))
    return problems


def rule_indexes_stale(root):
    """The generated files are what tools/rules_gen.py writes now. A rule
    file that does not parse is reported by rule_front_matter alone."""
    if rules_gen.read_rules(root)[1] or rules_gen.read_slices(root)[1]:
        return []
    return [
        problem(path, reason,
                "run `%s` and commit the result" % rules_gen.WRITE_COMMAND,
                RULE_INDEX_FILE)
        for path, reason in rules_gen.stale(root)
    ]


# The fewest and the most rules of a slice. 13 is the design's starting B, the
# size of the largest end-of-work checklist (CHECKLIST_QUESTIONS), a limit on
# attention that Knuth's paired-size screens will measure
# (docs/plan/notes/review-without-sampling-2026-11-05.md, part 3, "B").
SLICE_RULES = (1, 13)


def rule_slices(root):
    """Every slice template (docs/rules/slices/_NAME.md) has `applies_to` and
    a valid `screen`, and every slice has SLICE_RULES rules. A slice name with
    no template is reported by rule_front_matter. TODO(F577): every
    unmechanized reviewer-audience rule is in some slice, once the whole
    style-review index is cut."""
    slices, found = rules_gen.read_slices(root)
    problems = [rule_problem(message, "write the template as "
                             "tools/rules_gen.py describes")
                for message in found]
    members = collections.Counter(
        name for rule in rules_gen.read_rules(root)[0]
        for name in rule.fields.get("slice", []))
    low, high = SLICE_RULES
    for name, one in slices.items():
        count = members[name]
        if not low <= count <= high:
            problems.append(problem(
                one.path, "slice %s has %d rules, %s than %d" %
                (name, count, "fewer" if count < low else "more",
                 low if count < low else high),
                "give the slice %d to %d rules (split it, or add the "
                "`slice: %s` key to a rule file)" % (low, high, name),
                RULE_INDEX_FILE))
    return problems


def rule_indexes(root):
    directory = os.path.join(root, "docs", "rules")
    if not os.path.isdir(directory):
        return []
    return sorted("docs/rules/" + name for name in os.listdir(directory)
                  if name.startswith("index-") and name.endswith(".md"))


ATTRIBUTIONS_LIST = ("tools", "repo_shape_attributions.txt")
ATTRIBUTIONS_LIST_PATH = "/".join(ATTRIBUTIONS_LIST)
RULES_HOMED_ONCE_FILE = "docs/rules/agents/rules-homed-once.md"
ATTRIBUTION_RE = re.compile(r"russ\s*[,(]\s*20\d\d-")


def agent_file_attributions(root):
    """A rule is homed once; agent files and CLAUDE.md point to it.

    A "russ, 20NN-" attribution in .claude/agents/*.md, .claude/skills/**/*.md
    or CLAUDE.md is a
    rule restated (or homed) outside style.md, design.md and process.md. The
    known ones are counted per file in tools/repo_shape_attributions.txt,
    each with the reason it is role-only; the list only shrinks.
    """
    known = {}
    problems = []
    for line in read(root, *ATTRIBUTIONS_LIST).splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        head, _, reason = line.partition("|")
        fields = head.split()
        if len(fields) != 2 or not fields[1].isdigit():
            problems.append(problem(
                ATTRIBUTIONS_LIST_PATH,
                "cannot read %r" % line,
                "write 'path count | reason'",
                RULES_HOMED_ONCE_FILE))
            continue
        known[fields[0]] = int(fields[1])
    paths = ["CLAUDE.md"]
    agents = os.path.join(root, ".claude", "agents")
    if os.path.isdir(agents):
        paths += [".claude/agents/" + name
                  for name in sorted(os.listdir(agents))
                  if name.endswith(".md")]
    skills = os.path.join(root, ".claude", "skills")
    for directory, _, names in sorted(os.walk(skills)):
        paths += [
            os.path.relpath(os.path.join(directory, name), root)
            for name in sorted(names) if name.endswith(".md")
        ]
    for path in sorted(set(known) - set(paths)):
        problems.append(problem(
            ATTRIBUTIONS_LIST_PATH,
            "lists %s, which is gone (the list only shrinks)" % path,
            "take that line off",
            RULES_HOMED_ONCE_FILE))
    for path in paths:
        count = len(ATTRIBUTION_RE.findall(read(root, path)))
        if count > known.get(path, 0):
            problems.append(problem(
                path,
                "has %d 'russ, 20NN-' attribution(s), %d known" %
                (count, known.get(path, 0)),
                "move the rule to docs/style.md, docs/design.md or "
                "docs/plan/process.md with a marker, and point to it here",
                RULES_HOMED_ONCE_FILE))
        elif count < known.get(path, 0):
            problems.append(problem(
                ATTRIBUTIONS_LIST_PATH,
                "lists %d for %s, which has %d (the list only shrinks)" %
                (known[path], path, count),
                "set the count for %s to %d, or take the entry off" %
                (path, count),
                RULES_HOMED_ONCE_FILE))
    return problems


INLINE_LINK_RE = re.compile(r"\]\(([^)\s]+)\)")


def skill_links(root):
    """A skill points to rules and files; every link must resolve.

    Each inline link in .claude/skills/**/*.md names a file or directory of
    the tree (a leading "/" is the tree's root, otherwise the skill's own
    directory), and a "#anchor" into a Markdown file names an
    `<a id="anchor">` in it. External links are not followed.
    """
    problems = []
    skills = os.path.join(root, ".claude", "skills")
    for directory, _, names in sorted(os.walk(skills)):
        for name in sorted(names):
            if not name.endswith(".md"):
                continue
            path = os.path.relpath(os.path.join(directory, name), root)
            for link in INLINE_LINK_RE.findall(read(root, path)):
                if re.match(r"[a-z][a-z0-9+.-]*:", link):
                    continue
                target, _, anchor = link.partition("#")
                if not target:
                    full = os.path.join(root, path)
                elif target.startswith("/"):
                    full = os.path.join(root, target.lstrip("/"))
                else:
                    full = os.path.join(directory, target)
                if not os.path.exists(full):
                    problems.append(problem(
                        path,
                        "links to %s, which is not a file" % link,
                        "fix the link, or remove it",
                        RULES_HOMED_ONCE_FILE))
                elif anchor and os.path.isfile(full) and (
                        full.endswith(".md")):
                    with open(full, encoding="utf-8") as f:
                        marked = ('id="%s"' % anchor) in f.read()
                    if not marked:
                        problems.append(problem(
                            path,
                            "links to %s, which has no such anchor" % link,
                            "fix the link, or remove it",
                            RULES_HOMED_ONCE_FILE))
    return problems


RULES_PATH_RE = re.compile(r"docs/rules/[a-z0-9_-]+(?:/[a-z0-9_-]+)*\.md")
READER_DIRS = (".claude/agents", ".opencode/agents", ".claude/skills")


def agent_rule_indexes(root):
    """Each reader is pointed at an index that exists, and at its own.

    The agent files, the skills and AGENTS.md name rule files and generated
    indexes under docs/rules/ in links and code spans; every such path is a
    file of the tree. A reviewer role (.claude/agents/*reviewer.md) names at
    least one generated reviewer index, docs/rules/reviewer-<audience>.md,
    and AGENTS.md names the authors' guide and every generated reviewer
    index, so that a new audience is read by someone. A path with a
    placeholder (`<audience>`, `NAME`) is not a path.
    """
    paths = ["AGENTS.md"] if os.path.isfile(
        os.path.join(root, "AGENTS.md")) else []
    for reader_dir in READER_DIRS:
        for directory, _, names in sorted(
                os.walk(os.path.join(root, reader_dir))):
            paths += [
                os.path.relpath(os.path.join(directory, name), root)
                for name in sorted(names) if name.endswith(".md")
            ]
    problems = []
    named = {}
    for path in paths:
        named[path] = set(RULES_PATH_RE.findall(read(root, path)))
        for target in sorted(named[path]):
            if not os.path.isfile(os.path.join(root, target)):
                problems.append(problem(
                    path,
                    "names %s, which is not a file" % target,
                    "name an index that exists (the generated ones are "
                    "written by `%s`), or remove it" %
                    rules_gen.WRITE_COMMAND,
                    RULE_INDEX_FILE))
        stem = os.path.basename(path)[:-len(".md")]
        if path.startswith(".claude/agents/") and stem.endswith("reviewer") \
                and not any(rules_gen.REVIEWER_RE.match(target)
                            for target in named[path]):
            problems.append(problem(
                path,
                "is a reviewer role and names no docs/rules/reviewer-*.md",
                "name the generated reviewer index of its audience, or "
                "propose an audience tag for it in tools/rules_gen.py",
                RULE_INDEX_FILE))
    rules_dir = os.path.join(root, "docs", "rules")
    generated = sorted(
        "docs/rules/" + name
        for name in (os.listdir(rules_dir) if os.path.isdir(rules_dir)
                     else [])
        if rules_gen.REVIEWER_RE.match("docs/rules/" + name) or
        "docs/rules/" + name == rules_gen.AUTHORS_GUIDE)
    for target in generated:
        if "AGENTS.md" in named and target not in named["AGENTS.md"]:
            problems.append(problem(
                "AGENTS.md",
                "does not name %s" % target,
                "add it to the table of what to read, for the readers it "
                "serves",
                RULE_INDEX_FILE))
    return problems


LONG_LINES_LIST = ("tools", "repo_shape_long_lines.txt")
SPLIT_SPANS_LIST = ("tools", "repo_shape_split_spans.txt")
MAX_COLUMNS = 80
# An unbreakable token (a URL, a path in backticks) this long is the only
# reason for a line to be long when the rest of the line fits.
UNBREAKABLE_TOKEN = 20
FENCE_RE = re.compile(r"^\s*(```|~~~)")
# An opening or closing fence line: the fence run, then the rest of the line.
FENCE_OPEN_RE = re.compile(r"^[ \t]*(`{3,}|~{3,})(.*)$")
LINK_DEFINITION_RE = re.compile(r"^\s*\[[^\]]+\]:\s")
RULE_FILE_PATH = re.compile(r"docs/rules/[^/]+/")


def wrapped_text(path):
    """The files whose lines are held to 80 columns (C and C++ are
    clang-format's; third_party/ is not ours; a rule file is read through the
    guide page built from it, which has the same lines)."""
    if path.startswith("third_party/") or RULE_FILE_PATH.match(path):
        return False
    return (path.endswith((".md", ".py", ".sh", ".bzl")) or
            os.path.basename(path) in ("BUILD.bazel", ".bazelrc"))


def tracked_files(root, tracked):
    if tracked is not None:
        return tracked
    return subprocess.run(
        ["git", "ls-files", "-co", "--exclude-standard"], cwd=root,
        capture_output=True, text=True,
        check=True).stdout.splitlines()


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


def long_line(line, markdown):
    """Over 80 columns and not excused by one unbreakable token."""
    if len(line) <= MAX_COLUMNS:
        return False
    if markdown and (line.startswith("|") or LINK_DEFINITION_RE.match(line)):
        return False
    longest = max(line.split(), key=len, default="")
    return not (len(longest) >= UNBREAKABLE_TOKEN and
                len(line) - len(longest) <= MAX_COLUMNS)


def count_long_lines(text, markdown):
    return sum(
        1 for _, line, prose in unfenced_lines(text, markdown)
        if (prose or not markdown) and long_line(line, markdown))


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


def is_generated_page(root, path):
    """Whether the file starts with the marker of a page rules_gen writes;
    read as bytes, so a file that is not UTF-8 is not a page and no crash."""
    with open(os.path.join(root, path), "rb") as f:
        return f.read(len(GENERATED_MARKER)) == GENERATED_MARKER.encode()


def generated_fix(root, path, fix):
    """The fix for a line of a page tools/rules_gen.py writes: nobody edits
    the page, so the fix names the rule file, or for a topic index the rule
    files and the template."""
    if root is None or not is_generated_page(root, path):
        return fix
    topics = [t for t, page in rules_gen.GUIDES.items() if page == path]
    if topics:
        where = "the rule file under docs/rules/%s/ that holds" % topics[0]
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


def long_lines(root, tracked=None):
    """No line over 80 columns in prose, Python, shell and Bazel files,
    except the known ones counted per file in tools/repo_shape_long_lines.txt
    (a list that only shrinks). Exempt: fenced code and tables in Markdown,
    link definitions, and a line made long only by one unbreakable token."""
    actual = {}
    for path in sorted(p for p in tracked_files(root, tracked)
                       if wrapped_text(p)):
        count = count_long_lines(read(root, path), path.endswith(".md"))
        if count:
            actual[path] = count
    return compare_counts(actual, known_counts(root, LONG_LINES_LIST),
                          "tools/repo_shape_long_lines.txt",
                          "line(s) over 80 columns",
                          "wrap the long lines to 80 columns",
                          long_line_rule, root)


def split_span_lines(text):
    """The first line numbers of the backtick code spans that run over a
    line break within a paragraph (such a span renders with a space)."""
    found = []
    paragraph = []
    for number, line, prose in list(unfenced_lines(text, True)) + [
            (0, "", True)]:
        if prose and line.strip() and not line.startswith("|"):
            paragraph.append((number, line))
            continue
        joined = "\n".join(line for _, line in paragraph)
        for match in re.finditer(r"(`+)(?!`)(.+?)(?<!`)\1(?!`)", joined,
                                 re.DOTALL):
            if "\n" in match.group(2):
                offset = joined.count("\n", 0, match.start())
                found.append(paragraph[offset][0])
        paragraph = []
    return found


def split_code_spans(root, tracked=None):
    """No Markdown backtick code span is split across a line break (it
    renders with a space), except the known ones in
    tools/repo_shape_split_spans.txt."""
    actual = {}
    for path in sorted(p for p in tracked_files(root, tracked)
                       if p.endswith(".md") and wrapped_text(p)):
        count = len(split_span_lines(read(root, path)))
        if count:
            actual[path] = count
    return compare_counts(actual, known_counts(root, SPLIT_SPANS_LIST),
                          "tools/repo_shape_split_spans.txt",
                          "split code span(s)",
                          "join each code span onto one line",
                          lambda path: "docs/rules/style/markdown-style.md")


MARKDOWN_FORM_LIST = ("tools", "repo_shape_markdown_form.txt")
MARKDOWN_FORM_RULE = "docs/rules/style/markdown-style.md"
BULLET_RE = re.compile(r"^[\s>]*([-*+])(?:[ \t]+\S|[ \t]*$)")
RULE_LINE_RE = re.compile(r"^[\s>]*([-*])([ \t]*\1){2,}\s*$")


def markdown_form_problem_lines(text):
    """The line numbers of the Markdown form problems of `text`: an opening
    code fence with no info string, and each bullet line whose marker is not
    `-`. A fence is closed by a line of the same character, at least as
    long, with nothing after it; what a fence holds, a closing fence and a
    fence inside a longer one are no opening fence. Emphasis, bold and a
    horizontal rule (`* * *`) are no bullet; a bullet in a blockquote
    counts. Known limits: BULLET_RE allows leading whitespace and `>`
    and FENCE_OPEN_RE allows leading whitespace but not `>`. So a
    bullet-looking line in an indented code block is flagged (a false
    positive); an indented fence is read as an opening fence, counted if
    it names no language, and hides the lines after it; a fence inside a
    blockquote is not seen, and a bullet inside one is flagged."""
    found = []
    fence = None
    for number, line in enumerate(text.splitlines(), 1):
        match = FENCE_OPEN_RE.match(line)
        if fence is not None:
            if (match and match.group(1)[0] == fence[0] and
                    len(match.group(1)) >= len(fence) and
                    not match.group(2).strip()):
                fence = None
            continue
        if match and not (match.group(1)[0] == "`" and
                          "`" in match.group(2)):
            fence = match.group(1)
            if not match.group(2).strip():
                found.append(number)
            continue
        bullet = BULLET_RE.match(line)
        if (bullet and bullet.group(1) != "-" and
                not RULE_LINE_RE.match(line)):
            found.append(number)
    return found


def markdown_form(root, tracked=None):
    """A tracked Markdown file (not a generated page or an unmodified
    carried copy) uses `-` bullets and gives every opening code fence a
    language (docs/rules/style/markdown-style.md). The known problems are
    counted per file in tools/repo_shape_markdown_form.txt (a list that only
    shrinks)."""
    exempt = unmodified_copies(root)
    actual = {}
    for path in sorted(p for p in tracked_files(root, tracked)
                       if p.endswith(".md") and p not in exempt and
                       os.path.isfile(os.path.join(root, p))):
        if is_generated_page(root, path):
            continue
        count = len(markdown_form_problem_lines(read_bytes_text(root, path)))
        if count:
            actual[path] = count
    return compare_counts(
        actual, known_counts(root, MARKDOWN_FORM_LIST),
        "tools/repo_shape_markdown_form.txt", "Markdown form problem(s)",
        "use `-` for a bullet and name the language "
        "of each opening code fence (`text` for output)",
        lambda path: MARKDOWN_FORM_RULE, root)


NON_ASCII_LIST = ("tools", "repo_shape_non_ascii.txt")
KERNEL_CITATIONS_LIST = ("tools", "repo_shape_kernel_citations.txt")
TEST_TIERS_LIST = ("tools", "repo_shape_test_tiers.txt")
LINE_CITATIONS_LIST = ("tools", "repo_shape_line_citations.txt")
STEP_NUMBERS_LIST = ("tools", "repo_shape_step_numbers.txt")
COMMENT_BLOCKS_LIST = ("tools", "repo_shape_comment_blocks.txt")
FIRST_PERSON_LIST = ("tools", "repo_shape_first_person.txt")
STEP_NUMBER_RE = re.compile(r"\b[Ss]teps?\s+\d+\.\d+[a-z]?\b")
MAX_COMMENT_BLOCK = 10
# A comment that lists citations (a path:line, or a kernel path:symbol) may
# run longer, when most of its lines hold one (docs/style.md 1.9).
MAX_CITATION_BLOCK = 20
# The top-level directories of the kernel tree. QEMU also has block/, net/,
# crypto/ and include/net/, so a citation of QEMU source there reads as a
# kernel one; the comment above QEMU_SHARED_RE says when such a citation
# is not reported.
KERNEL_SUBTREES = (r"(?:fs|mm|kernel|include/linux|include/uapi|net|ipc|"
                   r"security|block|arch|drivers|io_uring|init|crypto|virt|"
                   r"include/trace|include/net|include/asm-generic)")
KERNEL_PATH_RE = re.compile(
    r"(?<![\w/.-])(?:" + KERNEL_SUBTREES + r"/[A-Za-z0-9_./+-]*[A-Za-z0-9_]"
    r"\.[ch]|Documentation/[A-Za-z0-9_./+-]*[A-Za-z0-9_]\.rst)\b")
# A path of any tree with a line: the line half of CITATION_RE.
PATH_LINE = r"[\w./-]+\.[a-z]+:\d+"
PATH_LINE_RE = re.compile(PATH_LINE)
CITATION_RE = re.compile(PATH_LINE + r"|(?:" + KERNEL_PATH_RE.pattern +
                         r"):[A-Za-z_]")
# The kernel subtrees QEMU's tree has too (QEMU v11.0.3). A line citation
# of one of them is not reported when the first version after it, on its
# line or the next and before the next kernel path or line citation, is
# written `QEMU vX.Y.Z` (docs/rules/style/kernel-citation-form.md).
QEMU_SHARED_RE = re.compile(r"(?:block|net|crypto|include/net)/")
# Where a developer keeps the kernel tree: `linux` as a whole path segment.
HOST_ROOT = (r"(?:(?:~|\$HOME|/home/[a-z0-9_-]+)/(?:[\w.-]+/)*linux|"
             r"/usr/src/linux)(?:-[0-9][\w.]*)?(?![\w.-])")
# A host path cited into the tree, or a host path and a kernel path on one
# line. Naming the tree (`do not modify ~/Sources/linux`) cites nothing.
HOST_CITATION_RE = re.compile(
    HOST_ROOT + r"/(?:" + KERNEL_SUBTREES + r"|Documentation)/")
HOST_ROOT_RE = re.compile(HOST_ROOT)
LINE_NUMBER_RE = re.compile(r":\d+")
# A version after a citation; group 1 marks it QEMU's, group 2 its patch
# number (QEMU is cited at its exact tag, QEMU vX.Y.Z).
PIN_VERSION_RE = re.compile(r"(QEMU\W{0,3})?\bv\d+\.\d+(\.\d+)?")
# `I` and `we`, `our` and `us` as whole words; not I/O, I-node or us-ascii.
FIRST_PERSON_RE = re.compile(r"\b(?:I|[Ww]e|[Oo]ur|[Uu]s)\b(?![/-])")
CODE_SPAN_RE = re.compile(r"(`+)(?!`).+?(?<!`)\1(?!`)", re.DOTALL)
QUOTE_RE = re.compile(r'"[^"]*"')
BLOCK_START_RE = re.compile(r"^\s*(?:[-*+]|\d+\.)\s|^#|^\|")
REFERENCE_DOC_RE = re.compile(r"docs/[^/]+\.md$")


def comment_source(path):
    """The files whose comments the comment rules read: C and C++, Python,
    shell, Starlark and BUILD files (a third_party/ file we carried
    unmodified is exempt through carried_copies.txt, in comment_files)."""
    return (path.endswith((".c", ".cc", ".h", ".py", ".sh", ".bzl")) or
            os.path.basename(path) in ("BUILD", "BUILD.bazel"))


def blanked(match):
    return re.sub(r"[^\n]", " ", match.group(0))


def cxx_comment_lines(text):
    """[(line number, comment text, the line holds nothing else)] for each
    line a `//` or `/* */` comment touches. A regex, not a clang matcher:
    comments are text that no stock LLVM matcher exposes. One pass, so a //
    inside a string is not a comment (like code_only, a raw string with a
    quote in it is not understood)."""
    comments = {}
    for match in COMMENT_OR_STRING_RE.finditer(text):
        if match.group(0)[0] in "\"'":
            continue
        first = text.count("\n", 0, match.start()) + 1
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


def comment_files(root, tracked):
    exempt = unmodified_copies(root)
    return sorted(p for p in tracked_files(root, tracked)
                  if comment_source(p) and p not in exempt)


# Captured output is a record of what a tool printed, not text we wrote:
# the model-trial runs, the OSV scan, the five captured files of
# tools/agents/testdata/ (the rest of testdata/ is our fixtures) and the
# two F1103 captures of the Claude usage panel, whose bar is block
# characters.
ASCII_DATA_PATTERNS = ("docs/plan/notes/osv-scan-*.txt",
                       "docs/plan/notes/*/runs/*")
ASCII_DATA_FILES = frozenset({
    "docs/plan/notes/f983-release-completed-charges/captures/"
    "f1103-burst-probe.tsv",
    "docs/plan/notes/f983-release-completed-charges/captures/"
    "f1103-usage-panel.txt",
    "tools/agents/testdata/foreman_usage_after.txt",
    "tools/agents/testdata/guard_probe_agy_hook_badjson.jsonl",
    "tools/agents/testdata/guard_probe_opencode_refused.jsonl",
    "tools/agents/testdata/opencode_edit_probe_absolute_form.jsonl",
    "tools/agents/testdata/opencode_edit_probe_relative_form.jsonl",
})


def ascii_files(root, tracked):
    """The tracked files whose bytes are held to ASCII: all but the
    unmodified carried copies, the approved binaries (git's own call, listed
    in tools/approved_binaries.txt) and the captured outputs."""
    exempt = unmodified_copies(root)
    exempt |= {row[0] for row in table_rows(root, APPROVED_BINARIES_LIST)}
    return sorted(
        p for p in tracked_files(root, tracked)
        if p not in exempt and p not in ASCII_DATA_FILES and
        not any(fnmatch.fnmatch(p, pat) for pat in ASCII_DATA_PATTERNS))


def count_non_ascii_lines(data):
    """How many lines of `data` (bytes) hold a byte above 0x7F."""
    return sum(1 for line in data.split(b"\n")
               if any(byte > 0x7F for byte in line))


def ascii_only(root, tracked=None):
    """ASCII only in code and prose (docs/rules/style/ascii-only.md), except
    the known lines counted per file in tools/repo_shape_non_ascii.txt (a
    list that only shrinks). The bytes are read, so an undecodable byte
    counts as non-ASCII. A file that starts with the marker of a generated
    page is skipped: its rule files are read instead."""
    actual = {}
    for path in ascii_files(root, tracked):
        with open(os.path.join(root, path), "rb") as f:
            data = f.read()
        if data.startswith(GENERATED_MARKER.encode()):
            continue
        count = count_non_ascii_lines(data)
        if count:
            actual[path] = count
    return compare_counts(
        actual, known_counts(root, NON_ASCII_LIST),
        "tools/repo_shape_non_ascii.txt",
        "line(s) with a non-ASCII character",
        "replace each with ASCII (a comment's dash is ` -- `)",
        lambda path: "docs/rules/style/ascii-only.md", root)


def citation_files(root, tracked):
    """Tracked files whose comments or prose are checked for kernel citation
    form: Markdown, C/C++, Python, shell, Starlark, BUILD and TLA+ files,
    except unmodified carried copies."""
    exempt = unmodified_copies(root)
    return sorted(
        p for p in tracked_files(root, tracked)
        if (p.endswith((".md", ".c", ".cc", ".h", ".py", ".sh", ".bzl",
                        ".tla")) or
            os.path.basename(p) in ("BUILD", "BUILD.bazel")) and
        p not in exempt)


def citation_problem_line(line, after="", report=False):
    """Whether `line` holds a kernel path with a line number (or a range), or
    a path on a developer's machine cited into the kernel tree. A line
    citation of a path QEMU's tree also has is allowed under the condition
    stated above QEMU_SHARED_RE; `after` is the next line, where its
    version may stand. A `report` (a review or a report,
    KERNEL_LINE_EXEMPT) keeps its lines (docs/rules/style/cite-by-symbol.md
    item 3)."""
    if HOST_CITATION_RE.search(line):
        return True
    host = HOST_ROOT_RE.search(line)
    for match in KERNEL_PATH_RE.finditer(line):
        if host:
            return True
        if not report and LINE_NUMBER_RE.match(line, match.end()):
            rest = line[match.end():] + " " + after
            # A version names the citation it follows, not one before it.
            ends = [found.start() for found in (KERNEL_PATH_RE.search(rest),
                                                PATH_LINE_RE.search(rest))
                    if found]
            if ends:
                rest = rest[:min(ends)]
            version = PIN_VERSION_RE.search(rest)
            if not (version and version.group(1) and version.group(2) and
                    QEMU_SHARED_RE.match(match.group(0))):
                return True
    return False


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


def count_citation_problems(path, text):
    """How many lines of `path` hold a kernel path with a line number or a
    host path cited into the kernel tree."""
    if text.startswith(GENERATED_MARKER):
        return 0
    report = any(fnmatch.fnmatch(path, pattern)
                 for pattern in KERNEL_LINE_EXEMPT)
    lines = prose_lines(path, text)
    by_number = dict(lines)
    return len({number for number, line in lines
                if citation_problem_line(line,
                                         by_number.get(number + 1, ""),
                                         report)})


def kernel_citation_form(root, tracked=None):
    """Kernel citations in prose, comments and docstrings: see
    docs/rules/style/kernel-citation-form.md. The symbol and version are not
    checked, and the lines counted in tools/repo_shape_kernel_citations.txt (a
    list that only shrinks) are not reported. The bytes are read, so a file that
    is not UTF-8 is read too. A file that starts with the marker of a generated
    page is skipped: its rule files are read instead."""
    actual = {}
    for path in citation_files(root, tracked):
        with open(os.path.join(root, path), "rb") as f:
            text = f.read().decode("utf-8", errors="replace")
        count = count_citation_problems(path, text)
        if count:
            actual[path] = count
    return compare_counts(
        actual, known_counts(root, KERNEL_CITATIONS_LIST),
        "tools/repo_shape_kernel_citations.txt",
        "line(s) with a kernel citation by line or a path on a developer's "
        "machine",
        "cite path:symbol and the kernel version (Linux vX.Y.Z), no line; "
        "never a host path; a QEMU line citation is followed by its "
        "version, written QEMU vX.Y.Z",
        lambda path: "docs/rules/style/kernel-citation-form.md", root)


def sets_tier(function):
    """Whether a call in `function` sets `size` and `timeout` to literals."""
    for node in ast.walk(function):
        if isinstance(node, ast.Call):
            literal = {keyword.arg for keyword in node.keywords
                       if isinstance(keyword.value, ast.Constant) and
                       isinstance(keyword.value.value, str)}
            if {"size", "timeout"} <= literal:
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


def undeclared_test_tiers(path, tree, sizeless_macros=frozenset()):
    """How many test declarations of the BUILD or .bzl file `path` (its
    parsed `tree`) lack a size or a timeout: in a BUILD file each call of a
    `*_test` rule or macro, except one of `sizeless_macros`; in a .bzl file
    each call of a `*_test` function, or any call that passes a size, that
    has a `name`: a call without one declares no target. A call that
    forwards `**kwargs` is not read."""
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
        if not {"size", "timeout"} <= keywords:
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
            problems.append(
                "%s: does not parse, so its tests cannot be read; fix: make "
                "it valid Starlark; see docs/rules/style/test-tiers.md" %
                path)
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


# A review or a report describes one commit, so it keeps file:line
# (docs/rules/style/cite-by-symbol.md item 3; Church, 2026-11-06).
LINE_CITATION_EXEMPT = (
    "docs/plan/review-fixes.md",
    "docs/plan/audits/*", "docs/plan/notes/*/runs/*",
    "docs/plan/notes/*report*", "docs/plan/notes/*audit*",
    "docs/plan/notes/*review-*")
# The reviews and reports whose kernel line citations stand: those of
# LINE_CITATION_EXEMPT, but a review sits in a subdirectory of
# docs/plan/notes/, and a note at its top named review-* is a design note
# about reviews (row F1006 asks whether repo_line_citations should read
# them too).
KERNEL_LINE_EXEMPT = tuple(
    pattern for pattern in LINE_CITATION_EXEMPT
    if pattern != "docs/plan/notes/*review-*") + (
        "docs/plan/notes/*/*review-*",)
# Any name followed by a line: repo_line_citations keeps it only when it is a
# tail of a tracked path, so a dotfile, a name with a hyphen and a name with
# no dot are read like one with an extension.
LINE_CITATION_RE = re.compile(
    r"(?<![\w+-])([\w./+-]+)"
    r"(?::\d+(?:-\d+)?|#L\d+(?:-L?\d+)?)(?![\w-])")
PATH_PREFIX_RE = re.compile(r"^(?:\.{0,2}/)+")
# A checkout on a machine, as a path or a file:// link: the lane or main tree,
# from `/home/u/`, `~/` or `$HOME/` (the pattern above starts after `~` and
# `$`, so the prefix may begin at `/` or at `HOME/`).
CHECKOUT_PREFIX_RE = re.compile(
    r"^/*(?:home/[^/]+/|HOME/)?(?:[\w.-]+/)*?dircachefs/"
    r"(?:lanes/lane-\d+/)?")


def cited_path(text):
    """The path of the tree a citation names: without a checkout prefix
    (`file:///home/u/Sources/dircachefs/`, a lane's) or a `./`, `../`, `/`."""
    return PATH_PREFIX_RE.sub("", CHECKOUT_PREFIX_RE.sub("", text))


def path_suffixes(paths):
    """Every tail of each path from a `/` on, and the path itself: how a text
    names a file (`dcfs/backing.cc`, `backing.cc`)."""
    names = set()
    for path in paths:
        parts = path.split("/")
        names.update("/".join(parts[i:]) for i in range(len(parts)))
    return names


def repo_line_citations(root, tracked=None):
    """Durable text cites this repository by path and symbol, never by line
    (docs/rules/style/cite-by-symbol.md): a line of prose, a comment or a
    docstring that gives `path:LINE` (or a range) of a tracked file, by its
    path or by a tail of it, is reported, except the known lines counted per
    file in tools/repo_shape_line_citations.txt (a list that only shrinks).
    Read: the files of citation_files (Markdown, C/C++, Python, shell,
    Starlark, BUILD and TLA+; not the .tsv logs). The forms: `path:LINE`,
    `path:A-B`, `path#L12` and `path#L12-L20`, with a `./`, `../` or `/`
    prefix or a checkout path (`file:///home/u/.../dircachefs/`, `~/` and
    `$HOME/` too), and a tracked file with no extension or a dot first.
    Misses by design: `#L12C5` and a https link to a blob. Not read: a
    review or a report (LINE_CITATION_EXEMPT), generated pages, unmodified
    carried copies, files under captures/ and under third_party/ (Main,
    2026-11-14: the check guards citations we write; a capture is recorded tool
    output kept byte-exact as evidence, so a stale line number in it is
    history, and third_party/ holds upstream's text). A citation in our own
    prose or code that points into captures/ or third_party/ is ours and is
    checked. A file that is not tracked (an external pin: libfuse, QEMU, the
    kernel) keeps its lines."""
    names = path_suffixes(tracked_files(root, tracked))
    actual = {}
    for path in citation_files(root, tracked):
        if (any(fnmatch.fnmatch(path, pattern)
                for pattern in LINE_CITATION_EXEMPT) or
                path.startswith("third_party/") or
                "captures" in path.split("/")[:-1]):
            continue
        text = read_bytes_text(root, path)
        if text.startswith(GENERATED_MARKER):
            continue
        count = len({number for number, line in prose_lines(path, text)
                     if any(cited_path(match.group(1)) in names
                            for match in LINE_CITATION_RE.finditer(line))})
        if count:
            actual[path] = count
    return compare_counts(
        actual, known_counts(root, LINE_CITATIONS_LIST),
        "tools/repo_shape_line_citations.txt",
        "line(s) citing a line of a file of this repository",
        "cite the file and a symbol (path:Symbol, or path:heading-anchor for "
        "Markdown), not a line",
        lambda path: "docs/rules/style/cite-by-symbol.md", root)


def step_numbers_in_comments(root, tracked=None):
    """No plan-step number (`step 23.2`) in a comment of C, C++, Python,
    shell, Starlark or BUILD code, except the known ones counted per file in
    tools/repo_shape_step_numbers.txt (a list that only shrinks). A Python
    docstring is a string, not a comment."""
    actual = {}
    for path in comment_files(root, tracked):
        count = sum(1 for _, piece, _ in comment_lines(path, read(root, path))
                    if STEP_NUMBER_RE.search(piece))
        if count:
            actual[path] = count
    return compare_counts(
        actual, known_counts(root, STEP_NUMBERS_LIST),
        "tools/repo_shape_step_numbers.txt",
        "comment line(s) naming a plan step",
        "delete the step number from the comment; the commit names the step",
        lambda path: "docs/rules/style/no-step-numbers-in-comments.md", root)


def long_block_count(path, text):
    """How many runs of comment-only lines over MAX_COMMENT_BLOCK lines are
    directly followed by a line of code (a header comment, or one a blank
    line detaches, is not above a declaration). A line-1 shebang and an
    SPDX-License-Identifier line do not count, and a run of which most lines
    cite `path:line` may run to MAX_CITATION_BLOCK lines."""
    comments = {number: piece
                for number, piece, alone in comment_lines(path, text) if alone}
    lines = text.split("\n")
    count = 0
    number = 1
    while number <= len(lines):
        if number not in comments:
            number += 1
            continue
        end = number
        while end + 1 in comments:
            end += 1
        counted = [comments[n] for n in range(number, end + 1)
                   if not (n == 1 and comments[n].startswith("#!")) and
                   "SPDX-License-Identifier" not in comments[n]]
        limit = MAX_COMMENT_BLOCK
        if sum(1 for c in counted if CITATION_RE.search(c)) * 2 > len(counted):
            limit = MAX_CITATION_BLOCK
        if len(counted) > limit and end < len(lines) and lines[end].strip():
            count += 1
        number = end + 1
    return count


def long_comment_blocks(root, tracked=None):
    """No comment block of more than ten lines directly above code, except
    the known ones counted per file in tools/repo_shape_comment_blocks.txt (a
    list that only shrinks)."""
    actual = {}
    for path in comment_files(root, tracked):
        count = long_block_count(path, read(root, path))
        if count:
            actual[path] = count
    return compare_counts(
        actual, known_counts(root, COMMENT_BLOCKS_LIST),
        "tools/repo_shape_comment_blocks.txt",
        "comment block(s) over %d lines above code" % MAX_COMMENT_BLOCK,
        "cut the comment to the non-obvious why and move the longer "
        "reasoning to docs/design.md",
        lambda path: "docs/rules/style/comments-length.md")


def first_person_lines(text):
    """The numbers of the lines of Markdown prose that say I, we, our or us
    outside code, fences and double quotes (which are russ's words)."""
    found = []
    block = []

    def flush():
        masked = QUOTE_RE.sub(blanked, CODE_SPAN_RE.sub(
            blanked, "\n".join(line for _, line in block))).split("\n")
        found.extend(number for (number, _), line in zip(block, masked)
                     if FIRST_PERSON_RE.search(line))
        block.clear()

    for number, line, prose in unfenced_lines(text, True):
        if not prose or not line.strip() or BLOCK_START_RE.match(line):
            flush()
        if prose and line.strip():
            block.append((number, line))
    flush()
    return found


def first_person_in_docs(root, tracked=None):
    """No first person (I, we, our, us) in docs/style.md and the reference
    docs, the Markdown files directly under docs/ (not docs/plan/, which is
    the plan and its log, nor docs/rules/, the indexes of russ's words),
    except the known lines counted per file in
    tools/repo_shape_first_person.txt (a list that only shrinks)."""
    actual = {}
    for path in sorted(p for p in tracked_files(root, tracked)
                       if REFERENCE_DOC_RE.fullmatch(p)):
        count = len(first_person_lines(read(root, path)))
        if count:
            actual[path] = count
    return compare_counts(
        actual, known_counts(root, FIRST_PERSON_LIST),
        "tools/repo_shape_first_person.txt",
        "line(s) in the first person",
        "rewrite the sentence without I, we, our or us",
        lambda path: "docs/rules/style/no-first-person-in-reference-docs.md",
        root)


SCAN_DIRS = ("dcfs", "tools", "bench", "test/qemu")
SCAN_GROUP = "all_cxx_sources"


def nearest_package(root, rel):
    """The directory (relative to root, "" for root) of the nearest
    BUILD.bazel at or above the file `rel`, or None."""
    directory = os.path.dirname(rel)
    while True:
        if os.path.exists(os.path.join(root, directory, "BUILD.bazel")):
            return directory
        if not directory:
            return None
        directory = os.path.dirname(directory)


def scan_covers_cxx(root):
    """Every C++ file of dcfs/, tools/, bench/ and test/qemu/ (the matchers'
    fixtures, which hold deliberately bad macros, excepted) is read by
    //tools:approved_macros_test: its package defines the group
    all_cxx_sources, with a glob that reaches the file's subdirectory, and
    the test reads that group. Without this a new package would drop out of
    the macro scan silently (docs/style.md 1.2, rule-macros-discouraged)."""
    problems = []
    tools_build = ""
    path = os.path.join(root, "tools", "BUILD.bazel")
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            tools_build = f.read()
    start = tools_build.find('name = "approved_macros_test"')
    reader = tools_build[start:tools_build.find("\n)\n", start)]
    for top in SCAN_DIRS:
        for dirpath, dirnames, names in os.walk(os.path.join(root, top)):
            dirnames[:] = sorted(d for d in dirnames if d != "style_matchers")
            for name in sorted(names):
                if not name.endswith((".h", ".cc")):
                    continue
                rel = os.path.relpath(os.path.join(dirpath, name), root)
                package = nearest_package(root, rel)
                if package is None:
                    continue
                with open(os.path.join(root, package, "BUILD.bazel"),
                          encoding="utf-8") as f:
                    build = f.read()
                label = "//%s:%s" % (package, SCAN_GROUP)
                where = build.find('name = "%s"' % SCAN_GROUP)
                group = build[where:build.find("\n)", where)] if where >= 0 \
                    else ""
                nested = os.path.dirname(rel) != package
                pattern = "*" + os.path.splitext(rel)[1]
                if where < 0:
                    why = "its package defines no %s group" % SCAN_GROUP
                elif nested and "**" not in group:
                    why = "the glob of %s has no ** for its subdirectory" \
                        % label
                elif pattern not in group:
                    why = "the glob of %s has no %s" % (label, pattern)
                elif label not in reader and not (
                        package == "tools" and '":%s"' % SCAN_GROUP in reader):
                    why = "//tools:approved_macros_test does not read %s" \
                        % label
                else:
                    continue
                problems.append(problem(
                    rel,
                    "%s, so the macro scan of //tools:approved_macros_test "
                    "would not see it" % why,
                    "give the package's all_cxx_sources group a glob that "
                    "reaches the file, and have //tools:approved_macros_test "
                    "read the group",
                    "docs/rules/style/macros-discouraged.md"))
    return sorted(set(problems))


APPROVED_BINARIES_LIST = ("tools", "approved_binaries.txt")


def approved_binaries(root, tracked=None):
    """Every tracked file git classifies as binary is listed in
    tools/approved_binaries.txt (path | approver and date | reason), and
    every listed path is still tracked and still binary (docs/style.md,
    "no binary blobs", step 25.86). `tracked` is the entries of
    `git ls-files -z --eol -co --exclude-standard` unless given.

    The model is git's own (rule-authoritative-model): `--eol` shows
    `<eolinfo>`, "the file content identification used by Git"
    (git-ls-files(1)), and `i/-text` is that identification for the index
    side: content git's text statistics call binary (observed: a NUL, a
    lone CR, or control bytes). `git diff` uses a narrower NUL test, so a
    file can be `i/-text` and still diff as text. An empty file is
    `i/none` and a symlink or submodule `i/`, so neither counts."""
    if tracked is None:
        tracked = subprocess.run(
            ["git", "ls-files", "-z", "--eol", "-co", "--exclude-standard"],
            cwd=root, capture_output=True, text=True,
            check=True).stdout.split("\0")
    binaries = set()
    for entry in tracked:
        info, _, path = entry.partition("\t")
        cols = info.split()
        if not cols or not path:
            continue
        if cols[0] == "i/-text" or (len(cols) > 1 and cols[1] == "w/-text"):
            binaries.add(path)
    rows = table_rows(root, APPROVED_BINARIES_LIST)
    listed = {row[0] for row in rows}
    rule_file = "docs/rules/style/no-binary-blobs.md"
    problems = []
    for row in rows:
        if len(row) < 3 or not all(row[:3]):
            problems.append(problem(
                row[0],
                "has a row in tools/approved_binaries.txt without three "
                "non-empty fields (path | approver and date | reason)",
                "write all three fields of its row in "
                "tools/approved_binaries.txt",
                rule_file))
    for path in sorted(binaries - listed):
        problems.append(problem(
            path,
            "is a binary file (git: i/-text) and is not listed in "
            "tools/approved_binaries.txt",
            "remove it and add the artifact as a pinned Bazel external "
            "(sha256-checked, or signature-checked for an Alpine package), "
            "or ask russ to approve it and list it in "
            "tools/approved_binaries.txt",
            rule_file))
    for path in sorted(p for p in listed - binaries if p):
        problems.append(problem(
            path,
            "is listed in tools/approved_binaries.txt but is not a tracked "
            "binary file",
            "remove its row from tools/approved_binaries.txt",
            rule_file))
    return problems


CARRIED_ANCHOR = "docs/rules/style/carried-third-party.md"
SHA256_RE = re.compile(r"[0-9a-f]{64}")
MANIFEST_PATH = "/".join(CARRIED_MANIFEST)


def sha256_of(root, path):
    with open(os.path.join(root, path), "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def carried_row_problems(root, row, tracked):
    """The problems of one manifest row."""
    if len(row) != 5:
        return [problem(
            MANIFEST_PATH,
            "has the row %r, which is not path | status | upstream | pin | "
            "sha256" % " | ".join(row),
            "write all five fields of the row", CARRIED_ANCHOR)]
    path, status, upstream, pin, sha256 = row
    if status not in CARRIED_STATUSES:
        return [problem(
            path,
            "has status %r in %s, not one of %s" %
            (status, MANIFEST_PATH, ", ".join(CARRIED_STATUSES)),
            "set the status of its row", CARRIED_ANCHOR)]
    if path not in tracked:
        return [problem(
            path,
            "is listed in %s but is not a tracked file" % MANIFEST_PATH,
            "remove its row from %s" % MANIFEST_PATH, CARRIED_ANCHOR)]
    if status == CARRIED_OURS:
        return []
    for name, value in (("upstream", upstream), ("pin", pin)):
        if value in ("", "-"):
            return [problem(
                path,
                "is a carried copy and its row in %s has no %s" %
                (MANIFEST_PATH, name),
                "write the %s of the copy in its row" % name,
                CARRIED_ANCHOR)]
    if not SHA256_RE.fullmatch(sha256):
        return [problem(
            path,
            "has %r for the upstream sha256 in %s" % (sha256, MANIFEST_PATH),
            "write the 64 hex digits of the upstream file's sha256",
            CARRIED_ANCHOR)]
    actual = sha256_of(root, path)
    if status == CARRIED_UNMODIFIED and actual != sha256:
        return [problem(
            path,
            "is listed unmodified but its sha256 is %s, not the upstream's %s"
            % (actual, sha256),
            "restore the upstream bytes, or mark the row modified and make "
            "the file match every rule of ours", CARRIED_ANCHOR)]
    return []


def carried_copies(root, tracked=None):
    """The rows of tools/carried_copies.txt are well formed and the
    unmodified copies match their upstream hash; every `.c` file under tools/
    and test/qemu/ and every `.c`, `.cc` and `.h` file under third_party/ has
    a row (step 25.63). `tracked` is git's list unless given."""
    if not os.path.exists(os.path.join(root, *CARRIED_MANIFEST)):
        return [problem(
            MANIFEST_PATH, "is missing",
            "create it with a row for every carried third-party copy and "
            "every .c file of ours", CARRIED_ANCHOR)]
    tracked = frozenset(tracked_files(root, tracked))
    manifest = carried_rows(root)
    problems = []
    seen = set()
    for row in manifest:
        if row[0] in seen:
            problems.append(problem(
                row[0], "has two rows in %s" % MANIFEST_PATH,
                "remove one", CARRIED_ANCHOR))
        seen.add(row[0])
        problems.extend(carried_row_problems(root, row, tracked))
    for path in sorted(tracked - seen):
        if any(path.startswith(tree) and path.endswith(extensions)
               for tree, extensions in CARRIED_INVENTORIED.items()):
            problems.append(problem(
                path,
                "is a C or C++ source file with no row in %s" % MANIFEST_PATH,
                "add a row: unmodified, modified or ours", CARRIED_ANCHOR))
    return problems


WAITING_LOOPS_ANCHOR = "docs/rules/style/no-retry-loops.md"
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
WAITING_WORDS_RE = re.compile(
    r"(?i:sleep|attempt|retr(?:y|ies))|(?:(?<![a-z])tries|Tries|TRIES)")
# One word of a camelCase or snake_case identifier: `kMaxAttempts` is k, Max,
# Attempts; a digit stays with its word.
WORD_RE = re.compile(r"[A-Z]?[a-z0-9]+|[A-Z]+(?![a-z])")
IDENTIFIER_RE = re.compile(r"[A-Za-z_]\w*")
SHELL_INIT = "test/qemu/guest/init"
CXX_SLEEP_RE = re.compile(
    r"\b(?:sleep|usleep|nanosleep|clock_nanosleep|SleepFor|sleep_for|"
    r"sleep_until|SleepUntil)\s*\(")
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
    if not WAITING_WORDS_RE.search(text):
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
    if not WAITING_WORDS_RE.search(text):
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
    if not WAITING_WORDS_RE.search(text):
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


def waiting_loop_scan(path, text):
    """([(line, last line, reasons)], {line: (comment, alone)}) for
    a Python, shell or C or C++ file, or None for any other."""
    if path.endswith(".py"):
        scan = python_loops, python_comment_lines
    elif path.endswith((".sh", ".sh.tpl")) or path == SHELL_INIT:
        scan = shell_loops, shell_comment_lines
    elif path.endswith((".c", ".cc", ".h")):
        scan = cxx_loops, cxx_comment_lines
    else:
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
    again, but a retry budget in the same script is. An unmodified carried
    copy is exempt."""
    exempt = unmodified_copies(root)
    listed = known_sleeps(root)
    problems = []
    for path in sorted(tracked_files(root, tracked)):
        if path in exempt:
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
                problems.append(problem(
                    "%s:%d" % (path, line), "loop " + " and ".join(reasons),
                    WAITING_LOOPS_FIX, WAITING_LOOPS_ANCHOR))
    return problems


CHECKLIST_ANCHOR = "docs/rules/agents/end-of-work-checklists.md"
CHECKLIST_DIR = "docs/rules"
CHECKLIST_ROLES = ("coder", "reviewer", "orchestrator",
                   "rules-reviewer")
CHECKLIST_QUESTIONS = (8, 13)
ORCHESTRATOR_MOMENTS = (
    "before-dispatch", "before-merge", "run-ended", "before-stop",
    "before-asking-russ", "after-compaction", "end-of-turn",
    "three-hourly-pass")
AGENT_BRIEF_DIRS = (".claude/agents", ".opencode/agents")
ORCHESTRATOR_NOTES = "docs/plan/orchestrator.md"
QUESTION_RE = re.compile(r"^\d+\.\s")
# The openings that make a question one a yes answers well, so that a no is
# a finding on every question of every checklist.
YES_NO_OPENINGS = ("Is", "Does", "Did", "Do", "Are", "Was", "Were")
YES_NO_RE = re.compile(r"^\d+\.\s+(?:%s)\s" % "|".join(YES_NO_OPENINGS))
# A checklist link, label and target: a follow-up link must name the row it
# points to, so the check needs the label, not only the target.
CHECKLIST_LINK_RE = re.compile(r"\[([^\]]*)\]\(([^)\s]+)\)")


# A fact-checker reports a verdict and changes nothing, as a reviewer does.
REVIEWER_BRIEF_RE = re.compile(r"reviewer|fact-checker")


def checklist_path(role):
    return "%s/checklist-%s.md" % (CHECKLIST_DIR, role)


def checklist_questions(text):
    """[[the lines of a question]] of a checklist: a numbered line and the
    lines that follow it; the text before the first question is none."""
    questions = []
    for line in text.splitlines():
        if QUESTION_RE.match(line):
            questions.append([])
        if questions:
            questions[-1].append(line)
    return questions


def checklist_link_problems(path, number, lines, rules, followup_links=None):
    """The problems of question `number` of the checklist at `path`: it
    links no rule, a link that is not a repo-absolute rule file, or a
    follow-up link whose text does not name the row it points to."""
    if followup_links is None:
        followup_links = {}
    problems = []
    links = CHECKLIST_LINK_RE.findall(" ".join(lines))
    if not links:
        problems.append(problem(
            path, "question %d links to no rule" % number,
            "link the rule file the question checks", CHECKLIST_ANCHOR))
    for label, link in links:
        wanted = followup_links.get(link)
        if wanted is not None:
            if not re.search(r"\b%s\b" % wanted, label):
                problems.append(problem(
                    path, "links to %s, but the text does not name %s" %
                    (link, wanted),
                    "name the follow-up row the link points to",
                    CHECKLIST_ANCHOR))
            continue
        if not link.startswith("/"):
            why = "with a relative path"
        elif "#" in link:
            why = "with an anchor, but a rule is a file"
        elif link.lstrip("/") not in rules:
            why = "which is not a rule file"
        else:
            continue
        problems.append(problem(
            path, "links to %s, %s" % (link, why),
            "use the repo-absolute link of an existing rule file, "
            "/docs/rules/<topic>/NAME.md", CHECKLIST_ANCHOR))
    return problems


def checklists(root):
    """The end-of-work checklists (step 25.99): one file per role under
    docs/rules/, 8 to 13 questions for coder/reviewer/rules-reviewer, 1 to 13
    per orchestrator moment. Each question links a rule file or the pending
    follow-up row its link text names. The orchestrator notes name the
    orchestrator checklist."""
    problems = []
    rules = set(rule_files(root))
    # Each follow-up row's link, its file (one file per row, F853), and the
    # id on the row: a question's link text must name that id, so a label
    # cannot point at the wrong row.
    rows = followups.read_dir(os.path.join(root, FOLLOWUPS_DIR)) or {}
    followup_links = {"/%s/%s" % (FOLLOWUPS_DIR, name): followups.id_of(name)
                      for name in rows if followups.id_of(name)}
    for role in CHECKLIST_ROLES:
        path = checklist_path(role)
        if not os.path.exists(os.path.join(root, path)):
            problems.append(problem(
                path, "does not exist",
                "write the %s checklist: %d to %d questions, each linking to "
                "the rule file it checks" % ((role,) + CHECKLIST_QUESTIONS),
                CHECKLIST_ANCHOR))
            continue
        text = read(root, path)
        if role == "orchestrator":
            sections = re.split(r"(?m)^## ([^\n]+)\n", text)
            if checklist_questions(sections[0]):
                problems.append(problem(
                    path, "has a question before the first moment",
                    "move every question into its moment section",
                    CHECKLIST_ANCHOR))
            names = sections[1::2]
            if sorted(names) != sorted(ORCHESTRATOR_MOMENTS):
                problems.append(problem(
                    path, "does not have exactly the eight moment sections",
                    "use before-dispatch, before-merge, run-ended, "
                    "before-stop, "
                    "before-asking-russ, after-compaction, end-of-turn "
                    "and three-hourly-pass",
                    CHECKLIST_ANCHOR))
            # A moment can be one question; retain the role list's upper bound.
            lists = [(name, checklist_questions(body),
                      (1, CHECKLIST_QUESTIONS[1]))
                     for name, body in zip(names, sections[2::2])]
        else:
            lists = [(role, checklist_questions(text), CHECKLIST_QUESTIONS)]
        for _name, questions, bounds in lists:
            problems += checklist_question_problems(
                path, questions, bounds, rules, followup_links)
    want = checklist_path("orchestrator")
    if want not in read(root, *ORCHESTRATOR_NOTES.split("/")):
        problems.append(problem(
            ORCHESTRATOR_NOTES, "does not name %s" % want,
            "point the orchestrator at its checklist in "
            "docs/rules/orchestrator/_sections.md", CHECKLIST_ANCHOR))
    return problems


def checklist_question_problems(path, questions, bounds, rules, followup_links):
    """Apply the same question checks to a role or a moment section."""
    problems = []
    low, high = bounds
    if not low <= len(questions) <= high:
        problems.append(problem(
            path, "has %d questions, want %d to %d" %
            (len(questions), low, high),
            "keep the list short enough to be read at the end of work",
            CHECKLIST_ANCHOR))
    for number, lines in enumerate(questions, 1):
        if not YES_NO_RE.match(lines[0]):
            problems.append(problem(
                path, "question %d does not start with %s or %s" % (
                    number, ", ".join(YES_NO_OPENINGS[:-1]),
                    YES_NO_OPENINGS[-1]),
                "ask it so that a yes is the good answer: a no is a "
                "finding on every question", CHECKLIST_ANCHOR))
        problems += checklist_link_problems(
            path, number, lines, rules, followup_links)
    return problems


def checklist_briefs(root):
    """Each agent brief (.claude/agents and .opencode/agents) names the
    checklist of its role: a reviewer's the reviewer checklist, any other
    brief the coder checklist (step 25.99)."""
    problems = []
    for directory in AGENT_BRIEF_DIRS:
        folder = os.path.join(root, directory)
        if not os.path.isdir(folder):
            continue
        for name in sorted(os.listdir(folder)):
            if not name.endswith(".md"):
                continue
            path = "%s/%s" % (directory, name)
            want = checklist_path(
                "reviewer" if REVIEWER_BRIEF_RE.search(name) else "coder")
            if want not in read(root, path):
                problems.append(problem(
                    path, "does not name %s" % want,
                    "tell the role when to run its end-of-work checklist",
                    CHECKLIST_ANCHOR))
    return problems


NOTES_DIR = "docs/plan/notes"
# Chosen: the head of a note is a title, a few lines of provenance and the
# two model lines; docs/rules/process/research-notes-fact-checked.md says 20.
NOTE_HEAD_LINES = 20
RESEARCHED_RE = re.compile(r"^Researched by:\s*(.+?)\s*$")
FACT_CHECKED_RE = re.compile(r"^Fact-checked by:\s*(.+?)\s*$")
RESEARCH_RULE = "docs/rules/process/research-notes-fact-checked.md"
# A name's family is the first family below with a key that starts one of the
# name's words (`max/claude-sonnet-5-5#high`, `agy/gemini-3.8-flash-high`,
# `opencode-go/glm-5`): a model checks its own family's claims no better than
# its own.
MODEL_FAMILIES = (
    ("anthropic", ("claude", "anthropic", "opus", "sonnet", "haiku",
                   "fable")),
    ("google", ("gemini", "gemma", "google")),
    ("openai", ("gpt", "openai", "codex")),
    ("zhipu", ("glm", "zhipu")),
    ("moonshot", ("kimi", "moonshot")),
    ("alibaba", ("qwen",)),
    ("deepseek", ("deepseek",)),
    ("minimax", ("minimax",)),
    ("mistral", ("mistral", "codestral", "devstral")),
    ("meta", ("llama",)),
    ("xai", ("grok",)),
)


def model_family(name):
    """The family of a model named as in a chain entry or a note's head, or
    None. The model part (after the last `/`) decides before the provider."""
    for text in (name.rsplit("/", 1)[-1], name):
        words = re.split(r"[^a-z0-9]+", text.lower())
        for family, keys in MODEL_FAMILIES:
            if any(word.startswith(key) for word in words for key in keys):
                return family
    return None


def note_files(root):
    """The paths of the Markdown notes under docs/plan/notes/."""
    found = []
    for directory, _, names in os.walk(os.path.join(root, NOTES_DIR)):
        found += [os.path.relpath(os.path.join(directory, n), root)
                  for n in names if n.endswith(".md")]
    return sorted(found)


def head_value(lines, pattern):
    for line in lines[:NOTE_HEAD_LINES]:
        match = pattern.match(line)
        if match:
            return match.group(1)
    return None


def research_notes_fact_checked(root):
    """A note with a `Researched by:` line in its head has a
    `Fact-checked by:` line there, naming a model of another family. A note
    with no `Researched by:` line, a survey from before the rule, is not
    checked."""
    problems = []
    for path in note_files(root):
        lines = read(root, path).splitlines()
        researcher = head_value(lines, RESEARCHED_RE)
        if researcher is None:
            continue
        checker = head_value(lines, FACT_CHECKED_RE)
        if checker is None:
            problems.append(problem(
                path, "has a `Researched by:` line and no `Fact-checked by:` "
                "line in its first %d lines" % NOTE_HEAD_LINES,
                "run research_check.py, have a fact-checker of another "
                "model family check the note, and name it in a "
                "`Fact-checked by:` line", RESEARCH_RULE))
            continue
        families = [model_family(researcher), model_family(checker)]
        for name, family in zip((researcher, checker), families):
            if family is None:
                problems.append(problem(
                    path, "cannot tell the model family of %r" % name,
                    "name the model as the chain does, or add its family to "
                    "MODEL_FAMILIES in tools/repo_shape.py", RESEARCH_RULE))
        if families[0] is not None and families[0] == families[1]:
            problems.append(problem(
                path, "`Fact-checked by: %s` is the same model family as "
                "`Researched by: %s`" % (checker, researcher),
                "have a model of another family fact-check the note",
                RESEARCH_RULE))
    return problems


FOLLOWUPS_DIR = followups.FOLLOWUPS_DIR_PATH
FOLLOWUPS_RULE = "docs/rules/orchestrator/followups-file.md"


def followup_rows(root):
    """(rows, problems) of docs/plan/followups/, one file per row; none of
    either for a tree without the directory."""
    files = followups.read_dir(os.path.join(root, FOLLOWUPS_DIR))
    return followups.parse_files(files) if files is not None else ([], [])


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


# Bazel's Test Encyclopedia gives each timeout class its seconds
# (https://bazel.build/reference/test-encyclopedia, "Role of the test
# runner"): short 60, moderate 300, long 900, eternal 3600.
TEST_TIMEOUT_SECONDS = {"short": 60, "moderate": 300, "long": 900,
                        "eternal": 3600}
# //formal:trace_gate_test alone, uncached, measured on 2026-11-14: 24 s for
# bazel_gate_test with its trace on, then one TLC per trace, 126 to 138 s in
# all for 49 traces (about 2.1 s a trace); the same target timed out at 300 s
# twice in the full suite (F963). The guard allows the 24 s and five times
# the measured 2.1 s for each trace, so a host about five times slower than
# a quiet one still does not trip it.
GATE_TRACE_BASE_SECONDS = 24
GATE_TRACE_SECONDS_EACH = 10
GATE_TRACE_BUILD = "formal/BUILD.bazel"
GATE_TRACE_UNIT_TEST = "tools/agents/bazel_gate_test.py"
GATE_TRACE_UNIT_LABEL = "//tools/agents:bazel_gate_test"
NOT_A_LITERAL = object()
GATE_TRACE_TARGET = "trace_gate_test"
GATE_TRACE_RECORDED = "gate_recorded_"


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


def gate_trace_timeout(root):
    """//formal:trace_gate_test runs one TLC per trace (the SlotsTest cases
    of bazel_gate_test and the recorded traces, an upper bound: some cases
    write none): its hang guard is sized from that work, never from a load,
    and a tree the check cannot read is a problem, not a pass (F963)."""
    rule = "docs/rules/style/load-agnostic-tests.md"

    def no_answer(path, what):
        return [problem(
            path, "trace_gate_test's guard cannot be sized: " + what,
            "restore it, or change gate_trace_timeout in tools/repo_shape.py "
            "with the new shape", rule)]

    parsed = []
    for path in (GATE_TRACE_BUILD, GATE_TRACE_UNIT_TEST):
        try:
            parsed.append(ast.parse(read(root, path)))
        except (OSError, SyntaxError, ValueError) as error:
            return no_answer(path, "the file is unreadable: %s" % error)
    build, gate_test = parsed
    targets = build_calls(build, "tla_gate_trace_test", GATE_TRACE_TARGET)
    if len(targets) != 1:
        return no_answer(GATE_TRACE_BUILD, "%d tla_gate_trace_test calls "
                         "named %r, want 1" % (len(targets), GATE_TRACE_TARGET))
    declared, label = targets[0].get("timeout"), targets[0].get("test")
    if declared not in TEST_TIMEOUT_SECONDS:
        return no_answer(GATE_TRACE_BUILD, "its timeout is %r, not one of %s" %
                         (declared, ", ".join(TEST_TIMEOUT_SECONDS)))
    if not isinstance(label, str) or not label.startswith(":"):
        return no_answer(GATE_TRACE_BUILD, "its test is %r, not a label of "
                         "this package" % (label,))
    units = build_calls(build, "py_test", label[1:])
    if len(units) != 1:
        return no_answer(GATE_TRACE_BUILD, "%d py_test calls named %r, want 1"
                         % (len(units), label[1:]))
    data = units[0].get("data")
    if not (isinstance(data, (list, tuple)) and
            all(isinstance(item, str) for item in data)):
        return no_answer(GATE_TRACE_BUILD, "the data of %r is %s, not a "
                         "literal list of strings" % (
                             label[1:], "missing" if data is None else
                             "an expression"))
    if GATE_TRACE_UNIT_LABEL not in data:
        return no_answer(GATE_TRACE_BUILD, "the data of %r lacks %s" %
                         (label[1:], GATE_TRACE_UNIT_LABEL))
    recorded = [item for item in data
                if os.path.basename(item).startswith(GATE_TRACE_RECORDED) and
                item.endswith(".jsonl")]
    if not recorded:
        return no_answer(GATE_TRACE_BUILD, "the data of %r holds no %s*.jsonl"
                         % (label[1:], GATE_TRACE_RECORDED))
    slots = [node for node in ast.walk(gate_test)
             if isinstance(node, ast.ClassDef) and node.name == "SlotsTest"]
    if len(slots) != 1:
        return no_answer(GATE_TRACE_UNIT_TEST,
                         "%d classes named SlotsTest, want 1" % len(slots))
    cases = [node for node in slots[0].body
             if isinstance(node, ast.FunctionDef) and
             node.name.startswith("test_")]
    if not cases:
        return no_answer(GATE_TRACE_UNIT_TEST, "SlotsTest has no test_ method")
    traces = len(cases) + len(recorded)
    allowed = TEST_TIMEOUT_SECONDS[declared]
    need = GATE_TRACE_BASE_SECONDS + traces * GATE_TRACE_SECONDS_EACH
    if allowed >= need:
        return []
    fitting = next((name for name, seconds in TEST_TIMEOUT_SECONDS.items()
                    if seconds >= need), None)
    return [problem(
        GATE_TRACE_BUILD, "trace_gate_test: at most %d traces (%d cases and "
        "%d recorded) at %d s each and %d s for the unit tests need %d s, its "
        "timeout %r gives %d s" % (
            traces, len(cases), len(recorded), GATE_TRACE_SECONDS_EACH,
            GATE_TRACE_BASE_SECONDS, need, declared, allowed),
        ("set the target's timeout to %r" % fitting if fitting else
         "split the target: fewer traces per target"), rule)]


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


def followups_shape(root):
    """docs/plan/followups/ is what tools/agents/followups.py can read: one
    file per row, named by its id; a tree without the directory is clean.
    The single docs/plan/followups.tsv of before the split (F853) is gone."""
    _, found = followup_rows(root)
    problems = [
        problem(FOLLOWUPS_DIR + "/" + what.split(": ", 1)[0],
                what.split(": ", 1)[-1],
                "keep one file per row, named by its F-number id, holding the "
                "row's one line of six tab-separated fields and a trigger "
                "that is merged:STEP, closed:ID (a row's id), date:YYYY-MM-DD "
                "or free text",
                FOLLOWUPS_RULE)
        for what in found]
    if os.path.exists(os.path.join(root, "docs/plan/followups.tsv")):
        problems.append(problem(
            "docs/plan/followups.tsv", "is the single file of before F853",
            "move each row to %s/<id>.tsv and delete the file" % FOLLOWUPS_DIR,
            FOLLOWUPS_RULE))
    return problems


SLICE_TABLES_LIST = "tools/repo_shape_slice_tables.txt"
SLICE_TABLES_RULE = "docs/rules/process/slice-table.md"
SLICE_HEADER = re.compile(
    r"^\|\s*Slice\s*\|\s*What it does\s*\|\s*State\s*\|\s*Row\s*\|\s*$")
SLICE_ROW_IDS = re.compile(r"^F\d+(\s*,\s*F\d+)*$")


def slice_table_rows(text):
    """(header_found, [row lines]) of the first slice table of `text`: the
    header, the separator line, then the lines that start with `|`."""
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if SLICE_HEADER.match(line):
            rows = []
            for row in lines[i + 2:]:
                if not row.startswith("|"):
                    break
                rows.append(row)
            return True, rows
    return False, []


def slice_tables(root):
    """Every docs/plan/efforts/NAME/AGENTS.md starts with a slice table (its
    header `| Slice | What it does | State | Row |`), each row with four
    cells and a followups id in the last, unless NAME is listed in
    tools/repo_shape_slice_tables.txt. The list only shrinks: an effort that
    has the table, or no longer exists, must leave it."""
    efforts_dir = os.path.join(root, "docs", "plan", "efforts")
    names = []
    if os.path.isdir(efforts_dir):
        names = sorted(n for n in os.listdir(efforts_dir) if os.path.isfile(
            os.path.join(efforts_dir, n, "AGENTS.md")))
    listed = set()
    list_path = os.path.join(root, SLICE_TABLES_LIST)
    if os.path.exists(list_path):
        listed = {line.split("#", 1)[0].strip()
                  for line in read(root, SLICE_TABLES_LIST).splitlines()}
        listed.discard("")
    problems = []
    for name in sorted(listed - set(names)):
        problems.append(problem(
            SLICE_TABLES_LIST, "lists %s, which is not an effort" % name,
            "remove the line", SLICE_TABLES_RULE))
    for name in names:
        path = "docs/plan/efforts/%s/AGENTS.md" % name
        found, rows = slice_table_rows(read(root, path))
        if name in listed:
            if found:
                problems.append(problem(
                    SLICE_TABLES_LIST, "lists %s, which has its slice table"
                    % name, "remove the line", SLICE_TABLES_RULE))
            continue
        if not found:
            problems.append(problem(
                path, "has no slice table",
                "add one that starts with `| Slice | What it does | State | "
                "Row |`", SLICE_TABLES_RULE))
            continue
        for row in rows:
            cells = [c.strip() for c in row.strip().strip("|").split("|")]
            if len(cells) != 4 or not SLICE_ROW_IDS.match(cells[3]):
                problems.append(problem(
                    path, "has a slice row without four cells and a "
                    "followups id (F123) in the last: %s" % row,
                    "write the slice, one line of what it does, its state "
                    "and its row", SLICE_TABLES_RULE))
    return problems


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
    if not os.path.isfile(os.path.join(root, *MODELS_LIST)):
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
        matches = glob.glob(glob.escape(root) + "/" + source)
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
    if not os.path.isfile(os.path.join(root, path)):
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
    if not os.path.isfile(os.path.join(root, *MODELS_LIST)):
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
    if not os.path.isfile(os.path.join(root, *BAZEL_CLIENTS_LIST)):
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
    if not os.path.isfile(os.path.join(root, *BAZEL_CLIENTS_LIST)):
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
    ONE_COPY_CLOSURE_PATH)
LINKED = "linked"
OUTSIDE = "outside"
UNIVERSES = (LINKED, OUTSIDE)
PROVIDER_KINDS = ("module", "repository", "toolchain", "toolchain-deb",
                  "rootfs-deb", "alpine")
NO_LIBRARY = "-"
# MODULE.bazel calls that make a repository with no sources of its own: a stub
# (new_local_repository, for a dependency that a switched-off overlay still
# names) and an overlay (llvm_configure, which lays BUILD files over another
# pin's source). Each is a provider that needs a row, and none supplies a
# library: the library is the pin whose source it is, or nothing.
SOURCELESS_CALLS = {"new_local_repository": "a stub",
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
    copy), or an alpine_package repository (the packages it asks for float
    with the branch, so no version is known to a tree).
    """
    providers = {}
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
        for _, source, _, source_version, _ in sbom.parse_debs(
                read(root, "third_party/debian/debs.lock"), table):
            providers["rootfs-deb:" + source] = source_version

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
                "pin the entry tools/sbom/sbom_test.py asks for")]
    for name, pin in pins.get("toolchain_runtime", {}).items():
        providers["toolchain:" + name] = pin["version"]
    for name in sbom.parse_alpine_repos(module):
        providers["alpine:" + name] = "branch"
    return providers, []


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
    for path in sorted(glob.glob(os.path.join(root, PLAN_PHASES_GLOB))):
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
    for name in shipped_deps.golden_repos(read(root, *ONE_COPY_CLOSURE)):
        if name.startswith("+http_archive+"):
            provider = "repository:" + name[len("+http_archive+"):]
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
        if not os.path.isfile(os.path.join(root, path)):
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


# A model id literal: a named model a job could run on (a gemini-N, a
# claude-<family>-N, a kimi-k, a qwen, a glm-, a deepseek- or a gpt-N), not a
# family word or a variable.
MODEL_ID_RE = re.compile(
    r"gemini-[0-9]|claude-(?:opus|sonnet|haiku)-[0-9]|kimi-k|qwen|glm-|"
    r"deepseek-|gpt-[0-9]")
MODEL_IDS_LIST = ("tools", "repo_shape_model_ids.txt")
MODEL_IDS_LIST_PATH = "/".join(MODEL_IDS_LIST)
MODEL_IDS_RULE = "docs/rules/process/route-before-dispatch.md"
# The tools/agents files the check does not read, besides the tests: the
# chain's own data, the cost and price tables, and the meters, which name
# the models they chain, price or meter.
MODEL_ID_EXEMPT = frozenset({
    "tools/agents/model_chain.py", "tools/agents/cost_data.py",
    "tools/agents/pool_price.py", "tools/agents/api_prices.py"})


def model_ids(root, tracked=None):
    """A top-level tools/agents source (not a test, not model_chain.py, not
    the cost and price tables or a meter) names no model id: the route a job
    runs on is the one model_chain.py pick names
    (docs/rules/process/route-before-dispatch.md), except the known ones
    counted per file in tools/repo_shape_model_ids.txt, a list that only
    shrinks. `tracked` is git's list (`git ls-files -co
    --exclude-standard`) unless given."""
    if tracked is None:
        tracked = subprocess.run(
            ["git", "ls-files", "-co", "--exclude-standard"], cwd=root,
            capture_output=True, text=True,
            check=True).stdout.splitlines()
    known = {}
    for line in read(root, *MODEL_IDS_LIST).splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        head, _, _ = line.partition("|")
        path, count = head.split()
        known[path] = int(count)
    problems = []
    actual = {}
    for path in sorted(tracked):
        name = os.path.basename(path)
        if (not path.startswith("tools/agents/") or
                path.count("/") != 2 or
                not name.endswith((".py", ".cc", ".h")) or
                "_test." in name or name.endswith("_meter.py") or
                path in MODEL_ID_EXEMPT):
            continue
        count = len(MODEL_ID_RE.findall(read(root, path)))
        if count:
            actual[path] = count
    for path, count in actual.items():
        allowed = known.get(path, 0)
        if count > allowed:
            problems.append(problem(
                path,
                "has %d model id(s), %d known" % (count, allowed),
                "route the job through model_chain.py pick, or list the "
                "names in %s with a reason" % MODEL_IDS_LIST_PATH,
                MODEL_IDS_RULE))
    for path, count in sorted(known.items()):
        if actual.get(path, 0) < count:
            problems.append(problem(
                MODEL_IDS_LIST_PATH,
                "lists %d for %s, which has %d (the list only shrinks)" %
                (count, path, actual.get(path, 0)),
                "set the count for %s to %d, or take the entry off" %
                (path, actual.get(path, 0)),
                MODEL_IDS_RULE))
    return problems


EVIDENCE_CAPTURES_RULE = "docs/rules/process/evidence-from-captures.md"
CAPTURE_HEADER_KEYS = ("command", "cwd", "exit", "date")
CAPTURE_HEADER_FIELD_RE = re.compile(r"^([a-z]+): (.*)$")
CAPTURE_INFO_RE = re.compile(r"^capture=(\S+)$")
# A command that runs Bazel tests (`bazel test`, `bazel coverage`, through the
# gate or by path), whose per-target lines say whether each test ran or was
# cached; a build, a query or a run has none. The verb is the first `test` or
# `coverage` word after `bazel`, so a flag's value (`--output_base /x test`)
# does not hide it, and an argument named `test` would be taken for it.
BAZEL_TEST_COMMAND_RE = re.compile(
    r"(?:^|\s)(?:\S*/)?bazel\b[^|;&]*?\s(?:test|coverage)(?:\s|$)")
BAZEL_TARGET_MARKERS = ("PASSED", "FAILED", "Executed")


def read_raw(root, path):
    """The text of `path` with one character per byte (Latin-1), so that two
    different invalid UTF-8 bytes stay different."""
    with open(os.path.join(root, path), "rb") as f:
        return f.read().decode("latin-1")


def raw_lines(text):
    """Lines of `text` without universal-newline translation, so a CRLF line
    keeps its trailing `\\r` and does not match an LF line."""
    if not text:
        return []
    if text.endswith("\n"):
        text = text[:-1]
    return text.split("\n")


def is_consecutive_run(needle, haystack):
    """Whether `needle` is a block of lines that all sit together in `haystack`.
    An empty needle is False: a block that quotes nothing proves nothing."""
    n = len(needle)
    if n == 0 or n > len(haystack):
        return False
    return any(haystack[i:i + n] == needle
               for i in range(len(haystack) - n + 1))


def capture_blocks(lines):
    """`(open_line, capture_path, block_lines)` for each fenced block in
    `lines` whose opening fence info string is `capture=PATH`."""
    blocks = []
    fence = None
    open_line = 0
    capture = None
    block = []
    for lineno, line in enumerate(lines, 1):
        stripped = line.rstrip("\r")
        if fence is None:
            m = FENCE_OPEN_RE.match(stripped)
            if not m:
                continue
            fence = m.group(1)
            info_m = CAPTURE_INFO_RE.match(m.group(2).strip())
            if info_m:
                open_line = lineno
                capture = info_m.group(1)
                block = []
        elif re.match(r"^[ \t]*%s%s*[ \t]*$" %
                      (re.escape(fence), re.escape(fence[0])), stripped):
            if capture is not None:
                blocks.append((open_line, capture, block))
            fence = None
            capture = None
            block = []
        elif capture is not None:
            block.append(line)
    if capture is not None:
        blocks.append((open_line, capture, block))
    return blocks


def check_capture_file(site, capture, cap_lines):
    """`(problem, body)`: a problem message if `capture`'s header or Bazel
    body is invalid, else None, and the lines after the header's `---`."""
    stripped = [line.rstrip("\r") for line in cap_lines]
    if "---" not in stripped:
        return problem(
            site,
            "quotes capture=%s, whose first lines have no '---' header "
            "terminator" % capture,
            "start %s with command:, cwd:, exit: and date: lines before a "
            "'---' line" % capture,
            EVIDENCE_CAPTURES_RULE), None
    sep = stripped.index("---")
    fields = {}
    for hline in stripped[:sep]:
        m = CAPTURE_HEADER_FIELD_RE.match(hline)
        if not m:
            return problem(
                site,
                "quotes capture=%s, whose header before '---' has a line "
                "not in 'key: value' form (%r)" % (capture, hline),
                "write each header line of %s before '---' as 'key: value'"
                % capture,
                EVIDENCE_CAPTURES_RULE), None
        fields[m.group(1)] = m.group(2)
    missing = [k + ":" for k in CAPTURE_HEADER_KEYS
               if not fields.get(k, "").strip()]
    if missing:
        return problem(
            site,
            "quotes capture=%s, whose header before '---' is missing %s" %
            (capture, ", ".join(missing)),
            "write command:, cwd:, exit: and date: header lines before "
            "'---' in %s" % capture,
            EVIDENCE_CAPTURES_RULE), None
    if BAZEL_TEST_COMMAND_RE.search(fields["command"]):
        if not any(marker in bline for bline in stripped[sep + 1:]
                   for marker in BAZEL_TARGET_MARKERS):
            return problem(
                site,
                "quotes capture=%s, a Bazel test capture whose body has no "
                "line containing PASSED, FAILED or Executed" % capture,
                "keep Bazel's per-target PASSED, FAILED or Executed lines "
                "in %s" % capture,
                EVIDENCE_CAPTURES_RULE), None
    return None, cap_lines[sep + 1:]


def capture_directories(doc):
    """Where the captures of the document `doc` live: `captures/` beside it,
    or for a note `docs/plan/notes/NAME.md`, `docs/plan/notes/NAME/captures/`
    (docs/rules/process/evidence-from-captures.md)."""
    folder, name = os.path.split(doc)
    if folder == "docs/plan/notes":
        return {"%s/%s/captures" % (folder, name[:-len(".md")])}
    return {folder + "/captures"}


def check_capture_block(root, tracked_set, doc, line, capture, block):
    """A problem message for one `capture=PATH` block opened at line `line` of
    the document `doc`, else None."""
    site = "%s:%d" % (doc, line)
    if capture not in tracked_set or not os.path.isfile(
            os.path.join(root, capture)):
        return problem(
            site,
            "quotes capture=%s, which is not a tracked file" % capture,
            "record the output in %s and track it with git add before "
            "quoting it" % capture,
            EVIDENCE_CAPTURES_RULE)
    where = capture_directories(doc)
    if os.path.dirname(capture) not in where:
        return problem(
            site,
            "quotes capture=%s, which is not in a captures/ directory "
            "beside the document" % capture,
            "keep the capture in %s" % " or ".join(sorted(
                d + "/" for d in where)),
            EVIDENCE_CAPTURES_RULE)
    cap_err, body_lines = check_capture_file(
        site, capture, raw_lines(read_raw(root, capture)))
    if cap_err is not None:
        return cap_err
    if not block:
        return problem(
            site,
            "has an empty capture=%s block (zero lines)" % capture,
            "quote one consecutive, byte-identical run of lines from %s" %
            capture,
            EVIDENCE_CAPTURES_RULE)
    if not is_consecutive_run(block, body_lines):
        return problem(
            site,
            "is not one consecutive, byte-identical run of lines from %s" %
            capture,
            "copy one consecutive run of lines verbatim from %s without "
            "editing or reformatting" % capture,
            EVIDENCE_CAPTURES_RULE)
    return None


def evidence_from_captures(root, tracked=None):
    """Every fenced block in a tracked Markdown file under docs/ (not a
    generated page or an unmodified carried copy) whose opening fence info
    string is `capture=PATH` quotes a tracked capture file at PATH
    (docs/rules/process/evidence-from-captures.md).

    A capture file starts with a header of `key: value` lines before a `---`
    line:
        command: <command line>
        cwd: <working directory>
        exit: <exit status>
        date: <ISO-8601 timestamp>
        ---
        <captured output>
    The block's lines must be a non-empty, consecutive, byte-identical run of
    lines from the body of PATH (after its header), the capture sits in
    `captures/` beside the document (`docs/plan/notes/NAME/captures/` for a
    note), and a capture whose `command:` runs `bazel test` or
    `bazel coverage` must have a body line containing `PASSED`, `FAILED` or
    `Executed`."""
    tracked_set = set(tracked_files(root, tracked))
    exempt = unmodified_copies(root)
    problems = []
    for path in sorted(tracked_set):
        if (not path.startswith("docs/") or not path.endswith(".md") or
                path in exempt or
                not os.path.isfile(os.path.join(root, path))):
            continue
        text = read_raw(root, path)
        if text.startswith(GENERATED_MARKER):
            continue
        for open_line, capture, block in capture_blocks(raw_lines(text)):
            err = check_capture_block(
                root, tracked_set, path, open_line, capture, block)
            if err is not None:
                problems.append(err)
    return problems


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
               os.path.isfile(os.path.join(root, path))]
    list_name = "/".join(PYTHON_FILES_LIST)
    if not os.path.isfile(os.path.join(root, *PYTHON_FILES_LIST)):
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


# Every rule, once: `all_problems` runs them, `//tools:repo_shape_test`
# asserts each is clean and the command line (`python3 -I
# tools/repo_shape.py`) prints their problems, so the three cannot differ
# (step 25.51).
CHECKS = (
    third_party_readmes, guest_scripts_used, guest_sleeps,
    no_new_guest_shell, guest_shell_lines, shell_in_the_tree,
    new_guest_script_thin_glue,
    fixed_arrays, absl_prefixed_status_macros,
    nodiscard_on_status, project_prefix, disabled_checks_listed,
    no_test_only_comments, no_testonly_friends, rule_index,
    rule_anchor_links, agent_file_attributions, skill_links,
    agent_rule_indexes, spdx_licenses, long_lines, split_code_spans,
    markdown_form, scan_covers_cxx, approved_binaries, carried_copies,
    step_numbers_in_comments, long_comment_blocks, first_person_in_docs,
    ascii_only, kernel_citation_form, explicit_test_tier, repo_line_citations,
    rule_front_matter, rule_mechanized, rule_in_no_index, rule_indexes_stale,
    rule_slices,
    stub_audience, stub_source_anchor, checklists, checklist_briefs,
    research_notes_fact_checked, followups_shape, xfstests_slow_shards,
    gate_trace_timeout, ltp_overlay,
    formal_model_registry, bazel_through_the_gate, slice_tables,
    one_copy_of_each_library, model_ids, evidence_from_captures,
    python_frozen)

# Written and tested, but not run by `all_problems` while the tree has sites
# the check reports: a gate that is red from the start is ignored. The change
# that clears the last site moves the check into CHECKS; the self-check test
# fails once the real tree is clean, to say so.
# - waiting_loops: the retry loops russ ruled out on 2026-10-10 and the
#   waits no comment excuses yet; the pending-check test reports the sites.
PENDING_CHECKS = (waiting_loops,)


def all_problems(root, pinned=None):
    """Every problem of the tree. `pinned` is the directory of the pinned
    Google guides, which stub_source_anchor alone reads; the loop of
    tools/repo_shape_test.py gives that check the same argument."""
    problems = []
    for check in CHECKS:
        if check is stub_source_anchor:
            problems += check(root, pinned)
        else:
            problems += check(root)
    return problems


def main(argv):
    """Print every problem of the tree at the argument (default: the one
    this file is in); exit status 1 if there are any."""
    parser = argparse.ArgumentParser(prog="repo_shape")
    parser.add_argument("root", nargs="?", default=os.path.dirname(
        os.path.dirname(os.path.realpath(__file__))))
    parser.add_argument("--pinned-guides", metavar="DIR",
                        help="the directory of the pinned Google guides")
    args = parser.parse_args(argv[1:])
    problems = all_problems(args.root, args.pinned_guides)
    for message in problems:
        print(message)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
