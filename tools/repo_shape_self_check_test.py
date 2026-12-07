# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of the repository-shape rules (plan steps 26.1 and 26.13).

Fixture trees with a missing README, an unreferenced script, an unlisted
DISABLED_ check and a bare sleep: each rule must report it; a good tree
reports nothing. ErrorMessageTest checks that every check's messages give a
fix and name a rule anchor that exists in the real docs (step 25.68), and
that the anchors and fixes written in repo_shape.py itself are well formed.
"""

import ast
import contextlib
import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tokenize
import unittest
from unittest import mock

import repo_shape
import rules_gen


def write(root, path, text=""):
    full = os.path.join(root, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8") as f:
        f.write(text)


CHECKLIST_RULE = "/docs/rules/style/no-timers.md"


def checklist(items=8, link=CHECKLIST_RULE):
    """A checklist file: a title and `items` numbered questions, each with a
    link to the rule file it checks."""
    return "# Checklist\n\n" + "".join(
        "%d. Is question %d fine? [rule](%s)\n" % (n, n, link)
        for n in range(1, items + 1))


# What an agent brief says so that checklist_briefs passes.
CODER_CHECKLIST = "Run `docs/rules/checklist-coder.md` before you report.\n"

# The header of a file of ours (docs/licenses.md).
OURS = "PolyForm-Noncommercial-1.0.0"
SPDX = "SPDX-License-Identifier: " + OURS
MODELS_LIST = "tools/repo_shape_models.txt"
MODELS_RULE = "docs/rules/process/formal-model-everything.md"
GOOD_MODEL_ROW = ("widget | widget/main | formal/widget.tla | "
                  "formal/WidgetTrace.tla\n")


def tla(module, extends=None, body=""):
    return ("\\* " + SPDX + "\n---- MODULE %s ----\n%s%s"
            "====\n" % (module, "EXTENDS %s\n" % extends if extends else "",
                        body))


def add_model_registry(root, rows=GOOD_MODEL_ROW):
    """The component `widget` with its model and a trace spec that EXTENDS
    it, and the registry that lists it (plus `rows`)."""
    write(root, "widget/main")
    write(root, "formal/widget.tla", tla("widget", "Naturals"))
    write(root, "formal/WidgetTrace.tla", tla("WidgetTrace", "widget, Json"))
    write(root, MODELS_LIST, "# known\n" + rows)


LIBRARIES_LIST = "tools/repo_shape_libraries.txt"
ONE_COPY_LIST = "tools/repo_shape_one_copy.txt"
ONE_COPY_RULE = "docs/rules/style/one-copy-of-each-library.md"
BCR = "https://bcr.bazel.build/modules/"

ONE_COPY_MODULE = (
    'bazel_dep(name = "zlib", version = "1.3.2")\n'
    'bazel_dep(name = "sqlite3", version = "3.53.4")\n'
    'http_archive(\n    name = "tcl",\n'
    '    strip_prefix = "tcl8.6.18",\n'
    '    url = "https://x/Tcl/8.6.18/tcl8.6.18-src.tar.gz",\n)\n'
    'llvm_distribution(\n    name = "dcfs_llvm",\n'
    '    runtime_debs = {\n'
    '        "https://x/g/libstdc++6_12.2.0-14_amd64.deb": ["00", "lib"],\n'
    '    },\n'
    '    sysroot_debs = {\n'
    '        "https://x/g/libc6_2.41-12_amd64.deb": "00",\n'
    '    },\n)\n')

ONE_COPY_PINS = (
    '{"shipped": {}, "toolchain_runtime": {"llvm-project": {"version": '
    '"22.1.8"}}, "repository": {"tcl": {"purl": "pkg:github/tcltk/tcl", '
    '"kind": "tool", "version": "url:/tcl([0-9.]+)-src\\\\.tar\\\\.gz"}}}\n')


# What the LLVM overlay adds to MODULE.bazel (third_party/llvm/README.md): the
# call that configures it, and a stub for a repository it names.
LLVM_OVERLAY_CALL = 'llvm_configure(name = "llvm-project", targets = ["X86"])\n'
LLVM_STUB_CALL = (
    'new_local_repository(\n    name = "llvm_zlib",\n'
    '    path = "third_party/llvm/stub",\n    build_file_content = "",\n)\n')
LLVM_OVERLAY_ROWS = (
    "repository:llvm-project | - | outside | the overlay of the source\n"
    "repository:llvm_zlib | - | outside | an empty stub\n")


def one_copy_lock(*modules):
    """A MODULE.bazel.lock that selects each (name, version) of `modules`."""
    hashes = ", ".join(
        '"%s%s/%s/source.json": "h"' % (BCR, name, version)
        for name, version in modules)
    return '{"registryFileHashes": {%s}}\n' % hashes


# What the check reads, as the tree the repository has it: modules the lock
# selects, an http_archive, the toolchain's Debian packages, the rootfs's, the
# runtime pin, the dcfs closure, and the two lists. zlib has two linked
# copies (the module and Tcl's own), which the exception list explains.
ONE_COPY_FILES = {
    "MODULE.bazel": ONE_COPY_MODULE,
    "MODULE.bazel.lock": one_copy_lock(("zlib", "1.3.2"),
                                       ("sqlite3", "3.53.4")),
    "tools/sbom/pins.json": ONE_COPY_PINS,
    "tools/sbom/debian_sources.tsv": (
        "libstdc++6\tgcc-12\t12.2.0-14\t12.2.0-14\n"
        "libc6\tglibc\t2.41-12\t2.41-12\ttrixie\n"
        "bash\tbash\t5.2.15-2\t5.2.15-2\n"),
    "third_party/debian/debs.lock": "bash_5.2.15-2_amd64.deb 00\n",
    # third_party_readmes wants one in every third_party/ directory.
    "third_party/debian/README.md": "# Debian\n",
    "dcfs/shipped_deps.txt": "# linked\nsqlite3+\n",
    LIBRARIES_LIST: (
        "# provider | library | universe | why\n"
        "module:zlib | zlib | linked | the fixture's tests link it\n"
        "module:sqlite3 | sqlite | linked | dcfs links it\n"
        "repository:tcl | tcl | linked | the fixture's Tcl\n"
        "repository:tcl | zlib | linked | bundled: Tcl's compat/zlib\n"
        "toolchain:llvm-project | c++-stdlib | linked | libc++ is static\n"
        "toolchain-deb:gcc-12 | c++-stdlib | outside | runs clang\n"
        "toolchain-deb:glibc | glibc | linked | the sysroot's libc.a\n"
        "rootfs-deb:* | - | outside | the NFS rootfs is a guest userland\n"),
    ONE_COPY_LIST: (
        "# library | providers | closes | reason\n"
        "zlib | module:zlib repository:tcl | F1 | Tcl compiles its own\n"),
    "docs/plan/followups/F1.tsv": (
        "F1\t2026-11-01\torchestrator\tfree text\twhat\topen\n"),
    "docs/plan/followups/F2.tsv": (
        "F2\t2026-11-01\torchestrator\tfree text\twhat\tdone: gone\n"),
    "docs/plan/phases/25-x.md": "## 25.160b Pinned source (Q, open)\n",
}


def add_one_copy(root, changed=None):
    """Writes ONE_COPY_FILES, with the text of each path of `changed` (a
    dict) in place of the default."""
    files = dict(ONE_COPY_FILES)
    files.update(changed or {})
    for path, text in files.items():
        write(root, path, text)


def good_tree(root):
    write_gate_trace_tree(root)
    write(root, "third_party/pin/README.md")
    write_ltp_overlay(root, ltp_good_build(), ltp_good_readme())
    write(root, "test/qemu/BUILD.bazel",
          'qemu_test(name = "a_test", guest_script = "guest/a.sh",\n'
          '          size = "small", timeout = "short")\n'
          'qemu_test(name = "s", guest_script = "guest/shard_%s.sh" % x,\n'
          '          size = "small", timeout = "short")\n'
          'qemu_test(name = "l", guest_script = "guest/legacy.sh",\n'
          '          size = "small", timeout = "short")\n'
          'XFSTESTS_SLOW_SHARDS = {"ext4": 1, "xfs": 1, "btrfs": 1}\n')
    write(root, "test/qemu/guest/xfstests.slow", "generic/476 heavy\n")
    for fstype in ("ext4", "xfs", "btrfs"):
        write(root, "test/qemu/guest/xfstests.%s.slow" % fstype, "# empty\n")
    write(root, "test/qemu/guest/lib.sh",
          'disabled() { :; }\n'
          'justified_sleep() {\n\tsleep "$1"\n}\n'
          '# a comment about sleep 5 is not a sleep\n'
          'require_commands sleep sort\n')
    write(root, "tools/repo_shape_sleeps.txt",
          "# known\ntest/qemu/guest/legacy.sh 2 | polls a pid\n")
    write(root, "test/qemu/guest/legacy.sh", "sleep 1\n\tsleep 0.1\n")
    write(root, "tools/repo_shape_fixed_arrays.txt",
          "# known\ndcfs/known.cc 1 | a fixture reason\n")
    write(root, "dcfs/known.cc",
          "void f(int n) {\n  std::vector<int> v(n);\n}\n")
    write(root, "tools/repo_shape_absl_macros.txt", "# known\n")
    write(root, "test/qemu/guest/init")
    write(root, "tools/repo_shape_guest_shell.txt",
          "# known\ntest/qemu/guest/lib.sh\ntest/qemu/guest/legacy.sh\n"
          "test/qemu/guest/a.sh\ntest/qemu/guest/helper.sh\n"
          "test/qemu/guest/shard_one.sh\ntest/qemu/wrapper_test.sh\n")
    write(root, "tools/repo_shape_guest_shell_lines.txt",
          "# known\n"
          "test/qemu/guest/lib.sh 5\n"
          "test/qemu/guest/legacy.sh 2\n"
          "test/qemu/guest/a.sh 2\n"
          "test/qemu/guest/helper.sh 0\n"
          "test/qemu/guest/shard_one.sh 0\n"
          "test/qemu/wrapper_test.sh 1\n"
          "test/qemu/guest/init 0\n")
    write(root, "test/qemu/wrapper_test.sh", "exec true\n")
    write(root, "test/qemu/guest/a.sh",
          '. "$(dirname "$0")/helper.sh"\ndisabled kernel-bug "why" check\n')
    write(root, "test/qemu/guest/helper.sh")
    write(root, "test/qemu/guest/shard_one.sh")
    write(root, "dcfs/a.h",
          "// A cache of names, bounded by max_entries.\n"
          "// Unit tests set it themselves; the suite's own tools too.\n"
          "int a;  // the tests for this are in a_test.cc\n")
    write(root, "dcfs/a_test.cc", "// only in tests, for testing.\n")
    write(root, "dcfs/testonly/b.h", "// test-only helper.\n")
    write(root, "README.md",
          "# x\n\n## Limitations\n\n- the `kernel-bug` check.\n\n## More\n")
    write(root, "docs/style.md", "# Style\n\n### 1.11 No timers\n")
    write(root, "docs/design.md", "# Design\n")
    write(root, "docs/licenses.md", "# Licences\n")
    write(root, "docs/plan/process.md", "# Process\n")
    write(root, "docs/plan/orchestrator.md", "# Orchestrator\n")
    write(root, "CLAUDE.md", "# Claude\n")
    write(root, "OPENCODE.md", "# OpenCode\n")
    # The file the briefs name, so that agent_rule_indexes finds it.
    write(root, "docs/rules/checklist-coder.md")
    write(root, ".claude/agents/dcfs-x.md",
          "---\nname: dcfs-x\n---\nA role.\n" + CODER_CHECKLIST)
    write(root, "tools/repo_shape_attributions.txt",
          "# known\n.claude/agents/dcfs-known.md 1 | role-only: a fixture\n")
    write(root, ".claude/agents/dcfs-known.md",
          "Why this role exists (russ, 2026-10-16: the pre-commit review).\n"
          + CODER_CHECKLIST)
    write(root, "docs/rules/index-style.md", "# Index of style rules\n")
    write(root, "AGENTS.md",
          "# Rules\n\n| Task | Read |\n|---|---|\n"
          "| Style | [style](docs/rules/index-style.md) |\n")
    add_model_registry(root)
    add_one_copy(root)


def rule_file(name, mechanized="none", audience="[author, style-review]",
              body="**A rule.**\n"):
    return ("---\nid: rule-%s\nkind: local\nmechanized: %s\n"
            "audience: %s\nstrength: rule\nsection: 1.1\norder: 10\n"
            "layout: block\ntitle: %s\n---\n\n%s" %
            (name, mechanized, audience, name.replace("-", " ").capitalize(),
             body))


def add_rules(root, **fields):
    """Rule files for docs/style.md, the section template and every file the
    generator writes from them, over a good tree."""
    write(root, "docs/rules/style/_sections.md",
          "# Style\n\n## 1.1 A section\n\n<!-- rules: 1.1 -->\n")
    write(root, "docs/rules/style/no-timers.md",
          rule_file("no-timers", **fields))
    write(root, "docs/rules/index-style.md",
          "- Timers. [style 1.11](/docs/rules/style/no-timers.md)\n")
    write_generated(root)
    generated = sorted(path for path in rules_gen.generate(root)
                       if rules_gen.REVIEWER_RE.search(path) or
                       path == rules_gen.AUTHORS_GUIDE)
    write(root, "AGENTS.md",
          "# Rules\n\n| Task | Read |\n|---|---|\n"
          "| Style | [style](docs/rules/index-style.md) |\n" +
          "".join("| Guide | [guide](%s) |\n" % path for path in generated))


def add_checklists(root):
    """The rule file of add_rules, a checklist per role, each linking
    it, and orchestrator notes that point at the orchestrator's."""
    add_rules(root)
    for role in ("coder", "reviewer", "orchestrator", "rules-reviewer"):
        text = checklist()
        if role == "orchestrator":
            text = "# Checklist\n\n" + "".join(
                "## %s\n\n%s\n" % (moment, checklist(1))
                for moment in repo_shape.ORCHESTRATOR_MOMENTS)
        write(root, "docs/rules/checklist-%s.md" % role, text)
    write(root, "docs/plan/orchestrator.md",
          "# Orchestrator\n\nBefore a dispatch and a merge, run\n"
          "`docs/rules/checklist-orchestrator.md`; the statistics rule is\n"
          "[here](/docs/rules/style/no-statistics-on-the-knowable.md).\n")


def stub_file(name, source, audience="[author, style-review]", order=10):
    return ("---\nid: rule-%s\nkind: law\nsource: %s\nmechanized: none\n"
            "audience: %s\nstrength: rule\nsection: cpp\norder: %d\n"
            "title: %s\n---\n\nA title and a link.\n" %
            (name, source, audience, order, name))


def add_stubs(root, stubs, sections=("Naming",)):
    """Stub rule files {name: (source, audience)}, the pinned archive with
    `sections` as the C++ guide's h2 ids, and the generated files."""
    add_rules(root)
    write(root, "docs/rules/google/_sections.md",
          "# Google\n\n## Google C++ Style Guide\n\n<!-- rules: cpp -->\n")
    for order, (name, (source, audience)) in enumerate(stubs.items()):
        write(root, "docs/rules/google/%s.md" % name,
              stub_file(name, source, audience, order))
    write(root, "outbase/external/+http_archive+google_styleguide/"
          "cppguide.html",
          "".join('<h2 id="%s">%s</h2>' % (s, s) for s in sections))
    # A decoy: the bazel-* symlink of a checkout that has been built into this
    # output base. No check may find the guides through it (the main
    # checkout has none); they are given (--pinned-guides).
    os.makedirs(os.path.join(root, "outbase/execroot/_main"), exist_ok=True)
    if not os.path.islink(os.path.join(root, "bazel-w")):
        os.symlink(os.path.join(root, "outbase/execroot/_main"),
                   os.path.join(root, "bazel-w"))
    write_generated(root)


def write_generated(root):
    for path, text in rules_gen.generate(root).items():
        write(root, path, text)


class SlowShardsTest(unittest.TestCase):

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = directory.name
        write(self.root, "test/qemu/guest/xfstests.slow",
              "# cost order\ngeneric/476 heavy\ngeneric/127 heavy\n"
              "generic/409 light\ngeneric/410 light\n")
        for fstype in ("ext4", "btrfs", "xfs"):
            write(self.root, "test/qemu/guest/xfstests.%s.slow" % fstype,
                  "generic/344 light\ngeneric/761 heavier\n"
                  if fstype == "xfs" else "# empty\n")

    def check_table(self, xfs):
        write(self.root, "test/qemu/BUILD.bazel",
              "XFSTESTS_SLOW_SHARDS = {\n"
              '    "ext4": 2, "btrfs": 2, "xfs": %d,\n}\n' % xfs)
        return repo_shape.xfstests_slow_shards(self.root)

    def test_matching_counts(self):
        self.assertEqual([], self.check_table(3))

    def test_table_one_short(self):
        problems = self.check_table(2)
        self.assertEqual(1, len(problems))
        for field in ("xfs", "2", "3", "fix:"):
            self.assertIn(field, problems[0])

    def test_table_one_over(self):
        problems = self.check_table(4)
        self.assertEqual(1, len(problems))
        for field in ("xfs", "4", "3", "fix:"):
            self.assertIn(field, problems[0])


def write_gate_trace_tree(root, timeout="moderate", cases=20, reals=5,
                          target_name="trace_gate_test",
                          unit_name="gate_unit_and_real_traces",
                          slots="SlotsTest", extra_data=(),
                          test_label=":gate_unit_and_real_traces",
                          unit_label="//tools/agents:bazel_gate_test",
                          data_text=None):
    """The two files gate_trace_timeout reads: formal/BUILD.bazel with the
    target and its unit test, and bazel_gate_test.py with its cases.
    `test_label` None leaves the target's test out; `data_text` is the
    Starlark of the unit test's data (an expression, or "" to leave it
    out)."""
    write(root, "tools/agents/bazel_gate_test.py",
          "class GuardTest:\n    def test_other(self):\n        pass\n"
          "class %s:\n    attribute = 1\n" % slots +
          "".join("    def test_t%d(self):\n        pass\n" % i
                  for i in range(cases)) +
          "class CapsTest:\n    def test_c(self):\n        pass\n")
    data = ([unit_label] if unit_label else []) + [
        "testdata/gate_recorded_real_%d.jsonl" % i
        for i in range(reals)] + list(extra_data)
    if data_text is None:
        data_text = "    data = [\n%s    ],\n" % "".join(
            '        "%s",\n' % item for item in data)
    write(root, "formal/BUILD.bazel",
          "# a comment before the target\n"
          'py_test(\n    name = "%s",\n    size = "small",\n'
          '    timeout = "short",\n%s)\n' % (unit_name, data_text) +
          "tla_gate_trace_test(\n    # a comment before name\n"
          '    size = "medium",\n    name = "%s",\n%s'
          '    timeout = "%s",\n)\n' % (
              target_name,
              '    test = "%s",\n' % test_label if test_label else "",
              timeout))


def ltp_good_build():
    return ("genrule(\n"
            '    name = "configure_run",\n'
            "    testonly = 1,\n"
            "    tools = [\n"
            '        "@dircachefs//third_party/ltp:pkg_config",\n'
            "    ],\n"
            '    cmd = """\n'
            'cp "$(location @dircachefs//third_party/ltp:pkg_config)" \\\n'
            '    "$$T/bin/pkg-config"\n'
            '""",\n'
            ")\n")


def ltp_good_stub_build():
    return ("cc_binary(\n"
            '    name = "pkg_config",\n'
            "    testonly = 1,\n"
            '    srcs = ["pkg_config_stub.cc"],\n'
            "    linkstatic = True,\n"
            ")\n")


def ltp_good_readme():
    return ("# LTP\n"
            "\n"
            "- **(d) Release semantics**: fcntl15 (the parent holds "
            "F_WRLCK on region one via `fd[0]` and on region two via "
            "`fd[1]`; a test child, a fork of the parent, sees both "
            "regions locked; the parent then closes only `fd[0]`, "
            "and in the DUP and OPEN cases both regions are "
            "re-lockable before `fd[1]` closes, the POSIX any-close "
            "rule dropping both locks at the first close, while in "
            "the FORK case region one is re-lockable and region two "
            "stays locked while the locking child lives); flock03 "
            "(a forked child shares the description).\n")


def write_ltp_overlay(root, build_text=None, readme_text=None,
                      stub_text="// SPDX-License-Identifier: MIT\n"):
    """The files ltp_overlay reads: third_party/ltp/BUILD.ltp, its
    README.md and the stub's .cc; a None argument leaves a file out."""
    if build_text is not None:
        write(root, "third_party/ltp/BUILD.ltp", build_text)
        write(root, "third_party/ltp/BUILD.bazel", ltp_good_stub_build())
    if readme_text is not None:
        write(root, "third_party/ltp/README.md", readme_text)
    if stub_text is not None:
        write(root, "third_party/ltp/pkg_config_stub.cc", stub_text)


class GateTraceTimeoutTest(unittest.TestCase):
    """F963: //formal:trace_gate_test runs one TLC per trace, so its hang
    guard grows with the traces, not with the host; what the check cannot
    read it reports and does not pass."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = directory.name

    def check(self, **fixture):
        write_gate_trace_tree(self.root, **fixture)
        return repo_shape.gate_trace_timeout(self.root)

    def no_answer(self, problems, *fields):
        self.assertEqual(1, len(problems), problems)
        for field in ("cannot be sized", "fix:") + fields:
            self.assertIn(field, problems[0])

    def test_a_guard_that_covers_every_trace_is_clean(self):
        self.assertEqual([], self.check())

    def test_a_guard_under_the_traces_is_reported(self):
        problems = self.check(cases=56, reals=5)
        self.assertEqual(1, len(problems))
        for field in ("at most 61", "56 cases", "5 recorded", "24 s",
                      "634", "300", "'long'", "fix:"):
            self.assertIn(field, problems[0])

    def test_a_longer_guard_covers_more_traces(self):
        self.assertEqual([], self.check(timeout="long", cases=56, reals=5))

    def test_traces_beyond_eternal_are_to_be_split_not_given_more_time(self):
        problems = self.check(timeout="eternal", cases=400, reals=5)
        self.assertEqual(1, len(problems))
        self.assertIn("split the target", problems[0])
        self.assertNotIn("set the target's timeout", problems[0])

    def test_the_recorded_traces_of_any_name_count(self):
        problems = self.check(cases=20, reals=0, extra_data=[
            "testdata/gate_recorded_nested_%d.jsonl" % i for i in range(10)])
        self.assertIn("10 recorded", problems[0])

    def test_a_comment_or_attribute_order_does_not_hide_the_timeout(self):
        # write_gate_trace_tree puts a comment and the name after the size.
        (problem,) = self.check(timeout="short")
        self.assertIn("gives 60 s", problem)

    def test_a_tree_without_either_file_has_no_answer(self):
        self.no_answer(repo_shape.gate_trace_timeout(self.root))
        write_gate_trace_tree(self.root)
        os.remove(os.path.join(self.root, "tools/agents/bazel_gate_test.py"))
        self.no_answer(repo_shape.gate_trace_timeout(self.root))
        write_gate_trace_tree(self.root)
        os.remove(os.path.join(self.root, "formal/BUILD.bazel"))
        self.no_answer(repo_shape.gate_trace_timeout(self.root))

    def test_a_renamed_target_has_no_answer(self):
        self.no_answer(self.check(target_name="trace_gate_renamed_test"),
                       "0 tla_gate_trace_test")

    def test_a_missing_or_unknown_timeout_has_no_answer(self):
        write_gate_trace_tree(self.root)
        path = os.path.join(self.root, "formal/BUILD.bazel")
        with open(path, encoding="utf-8") as f:
            text = f.read()
        for what, replaced in (("missing", '    timeout = "moderate",\n'),
                               ("unknown", None)):
            with self.subTest(what):
                new = text.replace(
                    '    timeout = "moderate",\n',
                    "" if replaced else '    timeout = "forever",\n')
                write(self.root, "formal/BUILD.bazel", new)
                self.no_answer(repo_shape.gate_trace_timeout(self.root),
                               "its timeout is")

    def test_a_renamed_unit_target_has_no_answer(self):
        self.no_answer(self.check(unit_name="renamed_unit"), "0 py_test")

    def test_a_renamed_slots_class_has_no_answer(self):
        self.no_answer(self.check(slots="OtherTest"), "SlotsTest")

    def test_the_unit_test_is_the_one_the_target_names(self):
        # Another py_test holds the data a check would pass on; the target
        # names the one with the traces.
        write_gate_trace_tree(self.root, timeout="short", test_label=":other")
        path = os.path.join(self.root, "formal/BUILD.bazel")
        with open(path, encoding="utf-8") as f:
            text = f.read()
        write(self.root, "formal/BUILD.bazel", text.replace(
            'py_test(\n    name = "gate_unit_and_real_traces"',
            'py_test(\n    name = "other", data = ["//x:y"],\n)\n'
            'py_test(\n    name = "gate_unit_and_real_traces"'))
        self.no_answer(repo_shape.gate_trace_timeout(self.root),
                       "lacks //tools/agents:bazel_gate_test")

    def test_a_missing_or_foreign_test_label_has_no_answer(self):
        for label in (None, "//tools/agents:bazel_gate_test"):
            with self.subTest(label=label):
                self.no_answer(self.check(test_label=label), "its test is")

    def test_a_renamed_local_label_has_no_answer(self):
        self.no_answer(self.check(test_label=":renamed_unit"), "0 py_test")

    def test_data_that_is_not_a_literal_list_has_no_answer(self):
        for what, text in (
                ("missing", ""),
                ("glob", '    data = ["a"] + glob(["testdata/*.jsonl"]),\n'),
                ("variable", "    data = DATA,\n"),
                ("kwargs", "    **DATA\n")):
            with self.subTest(what):
                self.no_answer(self.check(data_text=text), "the data of")

    def test_a_dropped_bazel_gate_test_label_has_no_answer(self):
        self.no_answer(self.check(unit_label=None), "lacks //tools/agents")

    def test_no_recorded_traces_has_no_answer(self):
        self.no_answer(self.check(reals=0), "holds no gate_recorded_")

    def test_slots_tests_moved_away_have_no_answer(self):
        self.no_answer(self.check(cases=0), "SlotsTest has no test_")

    def test_an_unreadable_file_names_itself(self):
        write_gate_trace_tree(self.root)
        write(self.root, "tools/agents/bazel_gate_test.py", "def (:\n")
        problems = repo_shape.gate_trace_timeout(self.root)
        self.no_answer(problems, "unreadable")
        self.assertTrue(problems[0].startswith(
            "tools/agents/bazel_gate_test.py:"), problems[0])
        write_gate_trace_tree(self.root)
        write(self.root, "formal/BUILD.bazel", "x = (\n")
        self.assertTrue(repo_shape.gate_trace_timeout(self.root)[0].startswith(
            "formal/BUILD.bazel:"))

    def test_a_class_line_inside_a_string_does_not_cut_the_cases(self):
        write_gate_trace_tree(self.root, cases=40)
        path = os.path.join(self.root, "tools/agents/bazel_gate_test.py")
        with open(path, encoding="utf-8") as f:
            text = f.read()
        write(self.root, "tools/agents/bazel_gate_test.py", text.replace(
            "    def test_t30(self):\n",
            '    def test_t30(self):\n        x = """\nclass Other:\n"""\n'))
        (problem,) = repo_shape.gate_trace_timeout(self.root)
        self.assertIn("40 cases", problem)


class LtpOverlayTest(unittest.TestCase):
    """F1131: the LTP pin's overlay is well formed: the BUILD file wraps
    at 80 columns, the pkg-config stub is an in-tree C++ cc_binary the
    configure genrule copies from its tools, and the README's fcntl15 MAP
    entry says what fcntl15.c asserts; what the check cannot read it
    reports and does not pass."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = directory.name
        write_ltp_overlay(self.root, ltp_good_build(), ltp_good_readme())

    def check(self):
        return repo_shape.ltp_overlay(self.root)

    def test_a_clean_overlay_reports_nothing(self):
        self.assertEqual([], self.check())

    def test_a_long_line_is_reported(self):
        path = os.path.join(self.root, "third_party", "ltp", "BUILD.ltp")
        with open(path, "a", encoding="utf-8") as f:
            f.write("x" * 81 + "\n")
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("line 12", "81 columns", "fix:"):
            self.assertIn(field, problems[0])

    def test_a_stub_out_of_the_tools_is_reported(self):
        write(self.root, "third_party/ltp/BUILD.ltp",
              ltp_good_build().replace(
                  '        "@dircachefs//third_party/ltp:pkg_config",\n', ""))
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("tools", "third_party/ltp:pkg_config", "fix:"):
            self.assertIn(field, problems[0])

    def test_a_stub_not_copied_from_its_tools_is_reported(self):
        write(self.root, "third_party/ltp/BUILD.ltp",
              ltp_good_build().replace(
                  "location @dircachefs//third_party/ltp:pkg_config",
                  "pkg-config.c"))
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("cmd", "location @dircachefs//third_party/ltp:pkg_config",
                      "fix:"):
            self.assertIn(field, problems[0])

    def test_a_stub_without_a_binary_is_reported(self):
        build = ltp_good_stub_build()
        end = build.index(")\n", build.index("cc_binary(")) + 2
        write(self.root, "third_party/ltp/BUILD.bazel", build[end:])
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("cc_binary", "pkg_config", "fix:"):
            self.assertIn(field, problems[0])

    def test_an_overlay_copy_does_not_replace_the_built_stub(self):
        write(self.root, "third_party/ltp/BUILD.ltp",
              ltp_good_stub_build() + ltp_good_build())
        write(self.root, "third_party/ltp/BUILD.bazel", "")
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("cc_binary calls named pkg_config", problems[0])

    def test_a_stub_must_be_testonly(self):
        write(self.root, "third_party/ltp/BUILD.bazel",
              ltp_good_stub_build().replace("    testonly = 1,\n", ""))
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("testonly", problems[0])

    def test_a_wrong_fcntl15_entry_is_reported(self):
        write(self.root, "third_party/ltp/README.md",
              "# LTP\n"
              "\n"
              "- fcntl15 (the parent closes `fd[0]` and region one "
              "becomes re-lockable, then closes `fd[1]` and region two "
              "becomes re-lockable in the DUP and OPEN cases, while in "
              "the FORK case region two stays locked while the locking "
              "child lives); flock03 (a forked child).\n")
        problems = self.check()
        self.assertEqual(2, len(problems), problems)
        joined = "\n".join(problems)
        for field in ("does not say that the parent closes only",
                      "does not say that in the DUP and OPEN cases",
                      "fix:"):
            self.assertIn(field, joined)

    def test_a_missing_file_is_a_problem_not_a_pass(self):
        for path in ("third_party/ltp/BUILD.bazel",
                     "third_party/ltp/BUILD.ltp",
                     "third_party/ltp/README.md"):
            with self.subTest(path=path):
                os.remove(os.path.join(self.root, path))
                problems = self.check()
                self.assertEqual(1, len(problems), problems)
                for field in ("missing or unreadable", "fix:"):
                    self.assertIn(field, problems[0])
                write_ltp_overlay(
                    self.root, ltp_good_build(), ltp_good_readme())

    def test_a_build_that_does_not_parse_is_reported(self):
        write(self.root, "third_party/ltp/BUILD.ltp",
              "cc_binary(\n    name = \"pkg_config\",\n")
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("does not parse", "fix:"):
            self.assertIn(field, problems[0])

    def test_a_stub_build_that_does_not_parse_is_reported(self):
        write(self.root, "third_party/ltp/BUILD.bazel", "cc_binary(\n")
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("does not parse", problems[0])

    def test_a_stub_srcs_that_is_not_a_literal_list_is_reported(self):
        cases = (('    srcs = glob(["*.cc"]),\n', "an expression"),
                 ("", "missing"))
        for srcs_line, word in cases:
            with self.subTest(srcs=srcs_line):
                write(self.root, "third_party/ltp/BUILD.bazel",
                      ltp_good_stub_build().replace(
                          '    srcs = ["pkg_config_stub.cc"],\n',
                          srcs_line))
                problems = self.check()
                self.assertEqual(1, len(problems), problems)
                for field in ("srcs", word, "fix:"):
                    self.assertIn(field, problems[0])

    def test_a_stub_src_named_but_missing_is_reported(self):
        write(self.root, "third_party/ltp/BUILD.bazel",
              ltp_good_stub_build().replace("pkg_config_stub.cc",
                                            "missing.cc"))
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("third_party/ltp/missing.cc",
                      "is named by the pkg_config stub but missing",
                      "fix:"):
            self.assertIn(field, problems[0])

    def test_a_missing_configure_genrule_is_reported(self):
        build = ltp_good_build()
        write(self.root, "third_party/ltp/BUILD.ltp",
              build[:build.index("genrule(")])
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("genrule", "configure_run", "fix:"):
            self.assertIn(field, problems[0])

    def test_a_readme_without_the_fcntl15_entry_is_reported(self):
        write(self.root, "third_party/ltp/README.md",
              "# LTP\n"
              "\n"
              "- flock03 (a forked child shares the description).\n")
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("has no fcntl15 MAP entry", "fix:"):
            self.assertIn(field, problems[0])

    def test_a_fcntl15_entry_that_is_not_closed_is_reported(self):
        write(self.root, "third_party/ltp/README.md",
              "# LTP\n"
              "\n"
              "- fcntl15 (the parent holds F_WRLCK on region one\n")
        problems = self.check()
        self.assertEqual(1, len(problems), problems)
        for field in ("the fcntl15 MAP entry is not closed", "fix:"):
            self.assertIn(field, problems[0])


class RepoShapeSelfCheckTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def test_a_marker_in_a_rule_document_is_reported(self):
        write(self.root, "docs/design.md",
              '# Design\n\n<a id="rule-bounded-memory"></a>\n'
              '### Bounded memory\n')
        problems = repo_shape.rule_index(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/design.md: marks rule bounded-memory (line 3), "
                      "but a rule is a file under docs/rules/", problems[0])
        self.assertIn("fix: move it to docs/rules/<topic>/bounded-memory.md",
                      problems[0])

    def test_a_marker_in_opencode_md_is_reported(self):
        write(self.root, "OPENCODE.md",
              '# OpenCode\n\n- <a id="rule-never-down"></a>Never down.\n')
        problems = repo_shape.rule_index(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("OPENCODE.md: marks rule never-down", problems[0])

    def test_every_marker_is_reported_even_a_repeated_one(self):
        write(self.root, "CLAUDE.md",
              '- <a id="rule-x"></a>One.\n- <a id="rule-x"></a>Two.\n')
        problems = repo_shape.rule_index(self.root)
        self.assertEqual(2, len(problems), problems)
        self.assertIn("CLAUDE.md: marks rule x (line 1)", problems[0])
        self.assertIn("CLAUDE.md: marks rule x (line 2)", problems[1])

    def links(self, texts):
        for path, text in texts.items():
            write(self.root, path, text)
        return repo_shape.rule_anchor_links(
            self.root, tracked=sorted(files(self.root)))

    def test_a_link_to_a_rule_by_anchor_is_reported(self):
        problems = self.links({
            "docs/x.md": "[a](/docs/plan/process.md#rule-gone)\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/x.md: links to /docs/plan/process.md#rule-gone, "
                      "but a rule is a file under docs/rules/", problems[0])
        self.assertIn("fix: link docs/rules/<topic>/gone.md", problems[0])

    def test_a_relative_link_and_a_link_within_the_page_are_reported(self):
        problems = self.links({
            "docs/x.md": "[a](../style.md#rule-no-timers) [b](#rule-here)\n"})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("links to ../style.md#rule-no-timers", problems[0])
        self.assertIn("links to #rule-here", problems[1])

    def test_a_link_to_a_rule_file_or_a_heading_is_not_reported(self):
        self.assertEqual([], self.links({
            "docs/x.md": "[a](/docs/rules/style/no-timers.md) "
            "[b](x.md#some-heading) [c](x.md#rule)\n"}))

    def test_a_link_in_a_recorded_model_output_is_not_reported(self):
        self.assertEqual([], self.links({
            "docs/plan/notes/model-trial-2026-10-21/out.md":
            "[a](/docs/plan/process.md#rule-gone)\n"}))

    def test_an_index_that_agents_md_does_not_link_is_reported(self):
        write(self.root, "docs/rules/index-code.md", "Nothing yet.\n")
        problems = repo_shape.rule_index(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/index-code.md: is not linked from AGENTS.md",
                      problems[0])

    def test_an_index_only_mentioned_in_agents_md_is_reported(self):
        write(self.root, "docs/rules/index-code.md", "Nothing yet.\n")
        write(self.root, "AGENTS.md",
              "[a](docs/rules/index-style.md) docs/rules/index-code.md\n")
        problems = repo_shape.rule_index(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/index-code.md: is not linked from AGENTS.md",
                      problems[0])

    def test_a_restated_attribution_in_an_agent_file_is_reported(self):
        write(self.root, ".claude/agents/dcfs-x.md",
              "No timers (russ,\n2026-10-09: wait on the event).\n")
        problems = repo_shape.agent_file_attributions(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn(".claude/agents/dcfs-x.md: has 1", problems[0])

    def test_a_restated_attribution_in_a_skill_is_reported(self):
        write(self.root, ".claude/skills/x/SKILL.md",
              "A rule (russ, 2026-10-06).\n")
        problems = repo_shape.agent_file_attributions(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn(".claude/skills/x/SKILL.md: has 1", problems[0])

    def test_claude_md_attributions_are_counted_too(self):
        write(self.root, "CLAUDE.md", "A rule (russ, 2026-10-06).\n")
        problems = repo_shape.agent_file_attributions(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("CLAUDE.md: has 1", problems[0])

    def test_a_listed_attribution_count_must_match(self):
        write(self.root, ".claude/agents/dcfs-known.md", "No attribution.\n")
        problems = repo_shape.agent_file_attributions(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists 1 for .claude/agents/dcfs-known.md, which has 0",
                      problems[0])

    def test_the_parenthesised_attribution_form_is_reported(self):
        write(self.root, ".claude/agents/dcfs-x.md",
              "Choose the effort (russ (2026-10-09): leverage levels).\n")
        problems = repo_shape.agent_file_attributions(self.root)
        self.assertEqual(1, len(problems), problems)

    def test_a_listed_file_that_is_gone_is_reported(self):
        os.remove(os.path.join(self.root, ".claude/agents/dcfs-known.md"))
        problems = repo_shape.agent_file_attributions(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn(".claude/agents/dcfs-known.md, which is gone",
                      problems[0])

    def test_a_malformed_attribution_line_is_reported_not_raised(self):
        write(self.root, "tools/repo_shape_attributions.txt",
              "# known\nCLAUDE.md lots | a bad count\njust-a-path | no count\n")
        problems = repo_shape.agent_file_attributions(self.root)
        self.assertEqual(3, len(problems), problems)
        self.assertIn("tools/repo_shape_attributions.txt: cannot read",
                      problems[0])

    def test_an_agent_file_naming_a_missing_index_is_reported(self):
        write(self.root, ".claude/agents/dcfs-x.md",
              "Read `docs/rules/index-gone.md` first.\n")
        problems = repo_shape.agent_rule_indexes(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn(".claude/agents/dcfs-x.md: names "
                      "docs/rules/index-gone.md, which is not a file",
                      problems[0])
        self.assertIn("; fix: ", problems[0])

    def test_an_opencode_agent_a_skill_and_agents_md_are_read_too(self):
        write(self.root, ".opencode/agents/dcfs-x.md",
              "[a](/docs/rules/reviewer-gone.md)\n")
        write(self.root, ".claude/skills/x/SKILL.md",
              "`docs/rules/style/gone.md`\n")
        write(self.root, "AGENTS.md", "[a](docs/rules/authors-gone.md)\n")
        problems = repo_shape.agent_rule_indexes(self.root)
        self.assertEqual(3, len(problems), problems)

    def test_a_placeholder_path_is_not_a_missing_index(self):
        write(self.root, ".claude/agents/dcfs-x.md",
              "`docs/rules/reviewer-<audience>.md` and "
              "`docs/rules/style/NAME.md`.\n")
        self.assertEqual([], repo_shape.agent_rule_indexes(self.root))

    def test_a_reviewer_role_naming_no_reviewer_index_is_reported(self):
        write(self.root, "docs/rules/index-style.md", "")
        write(self.root, ".claude/agents/dcfs-y-reviewer.md",
              "Read `docs/rules/index-style.md`.\n")
        problems = repo_shape.agent_rule_indexes(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn(".claude/agents/dcfs-y-reviewer.md: is a reviewer "
                      "role and names no docs/rules/reviewer-*.md",
                      problems[0])

    def test_a_reviewer_role_naming_its_index_is_not_reported(self):
        write(self.root, "docs/rules/reviewer-style-review.md", "")
        write(self.root, "AGENTS.md",
              "[a](docs/rules/reviewer-style-review.md)\n")
        write(self.root, ".claude/agents/dcfs-y-reviewer.md",
              "Read `docs/rules/reviewer-style-review.md`.\n")
        self.assertEqual([], repo_shape.agent_rule_indexes(self.root))

    def test_a_generated_index_agents_md_does_not_name_is_reported(self):
        write(self.root, "docs/rules/authors-guide.md", "")
        write(self.root, "docs/rules/reviewer-protocol.md", "")
        write(self.root, "AGENTS.md",
              "[a](docs/rules/authors-guide.md)\n")
        problems = repo_shape.agent_rule_indexes(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("AGENTS.md: does not name "
                      "docs/rules/reviewer-protocol.md", problems[0])

    def skill(self, text):
        write(self.root, ".claude/skills/x/SKILL.md", text)
        return repo_shape.skill_links(self.root)

    def test_a_skill_link_to_a_dead_anchor_is_reported(self):
        problems = self.skill("[a](/docs/style.md#rule-gone)\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn(".claude/skills/x/SKILL.md: links to "
                      "/docs/style.md#rule-gone, which has no such anchor",
                      problems[0])

    def test_a_skill_link_to_a_missing_file_is_reported(self):
        problems = self.skill("[a](/docs/gone.md#rule-x) [b](gone.md)\n")
        self.assertEqual(2, len(problems), problems)
        self.assertIn("links to /docs/gone.md#rule-x, which is not a file",
                      problems[0])

    def test_skill_links_that_resolve_are_not_reported(self):
        write(self.root, ".claude/skills/x/other.md",
              '<a id="rule-here"></a>\n')
        write(self.root, "docs/plan/other.md", '<a id="an-anchor"></a>\n')
        self.assertEqual([], self.skill(
            "[a](/docs/plan/other.md#an-anchor) [b](other.md#rule-here) "
            "[c](#top) [d](https://example.com/x#y) [e](/docs/plan/)\n"
            '<a id="top"></a>\n'))

    def test_new_guest_shell_is_reported(self):
        write(self.root, "test/qemu/guest/new.sh", "echo hi\n")
        problems = repo_shape.no_new_guest_shell(self.root)
        self.assertEqual(1, len(problems))
        self.assertIn("test/qemu/guest/new.sh: is new shell", problems[0])

    def test_new_shell_beside_the_guests_is_reported(self):
        write(self.root, "test/qemu/scripts/new.sh", "echo hi\n")
        self.assertEqual(1, len(repo_shape.no_new_guest_shell(self.root)))

    def test_a_listed_script_that_is_gone_is_reported(self):
        os.remove(os.path.join(self.root, "test/qemu/wrapper_test.sh"))
        problems = repo_shape.no_new_guest_shell(self.root)
        self.assertEqual(1, len(problems))
        self.assertIn("wrapper_test.sh, which is gone", problems[0])

    def guest_lines(self, edits):
        for path, text in edits.items():
            write(self.root, path, text)
        return repo_shape.guest_shell_lines(self.root)

    def test_a_grown_guest_script_is_reported(self):
        problems = self.guest_lines({
            "test/qemu/guest/a.sh":
                '. "$(dirname "$0")/helper.sh"\n'
                'disabled kernel-bug "why" check\necho grown\n'})
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "test/qemu/guest/a.sh: has 3 shell code line(s), 2 known (the "
            "list tools/repo_shape_guest_shell_lines.txt does not grow)",
            problems[0])
        self.assertIn("; see docs/rules/style/new-guest-script-thin-glue.md",
                      problems[0])

    def test_a_new_guest_script_has_no_lines_to_grow_into(self):
        problems = self.guest_lines({"test/qemu/guest/new.sh": "echo hi\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "test/qemu/guest/new.sh: has 1 shell code line(s), 0 known",
            problems[0])

    def test_the_guest_init_is_ratcheted_with_the_scripts(self):
        problems = self.guest_lines(
            {"test/qemu/guest/init": "#!/bin/sh\necho hi\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "test/qemu/guest/init: has 1 shell code line(s), 0 known",
            problems[0])

    def test_an_extensionless_shell_file_is_counted(self):
        problems = self.guest_lines(
            {"test/qemu/scripts/newtool": "#!/bin/sh\necho hi\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "test/qemu/scripts/newtool: has 1 shell code line(s), 0 known",
            problems[0])

    def test_a_file_that_is_not_shell_is_not_counted(self):
        self.assertEqual([], self.guest_lines({
            "test/qemu/scripts/tool.py":
                "#!/usr/bin/env python3\nprint('x')\n"}))

    def test_an_interpreter_whose_name_ends_in_sh_is_not_shell(self):
        self.assertEqual([], self.guest_lines({
            "test/qemu/scripts/tool": "#!/usr/bin/tclsh\nputs [hi]\n",
            "test/qemu/scripts/gui": "#!/usr/bin/wish\nbutton .b\n"}))

    def test_a_busybox_sh_shebang_is_counted(self):
        problems = self.guest_lines(
            {"test/qemu/scripts/newtool": "#!/bin/busybox sh\necho hi\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "test/qemu/scripts/newtool: has 1 shell code line(s), 0 known",
            problems[0])

    def test_a_shrunk_guest_script_demands_its_count_update(self):
        problems = self.guest_lines(
            {"test/qemu/guest/a.sh": '. "$(dirname "$0")/helper.sh"\n'})
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "tools/repo_shape_guest_shell_lines.txt: lists 2 for "
            "test/qemu/guest/a.sh, which has 1 (the list only shrinks)",
            problems[0])

    def test_comment_and_blank_lines_are_not_shell_code(self):
        self.assertEqual([], self.guest_lines({
            "test/qemu/guest/a.sh":
                '# ' + SPDX + '\n\n'
                '. "$(dirname "$0")/helper.sh"\n\n'
                '# why: the check is disabled\n'
                'disabled kernel-bug "why" check\n'}))

    def thin_glue(self, text):
        write(self.root, "test/qemu/guest/new.sh", text)
        return repo_shape.new_guest_script_thin_glue(self.root)

    def test_a_new_guest_script_with_a_function_is_reported(self):
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nf() {\n:\n}\nexec /bin/x\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("test/qemu/guest/new.sh: defines a function",
                      problems[0])
        self.assertIn("fix: move the function into lib.sh, or write the "
                      "test in C++", problems[0])

    def test_a_new_guest_script_that_skips_lib_sh_is_reported(self):
        problems = self.thin_glue("exec /bin/x\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("test/qemu/guest/new.sh: does not source lib.sh",
                      problems[0])

    def test_a_new_guest_script_that_ends_in_a_statement_is_reported(self):
        problems = self.thin_glue('. "$(dirname "$0")/lib.sh"\nexit 0\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("does not end by running one binary", problems[0])
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nexec /bin/x; echo done\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("does not end by running one binary", problems[0])

    def test_a_redirection_does_not_hide_a_second_command(self):
        for last in ("exec /bin/x >log;echo done\n", "/bin/x >log&\n"):
            problems = self.thin_glue('. "$(dirname "$0")/lib.sh"\n' + last)
            self.assertEqual(1, len(problems), problems)
            self.assertIn("does not end by running one binary", problems[0])

    def test_a_backslash_continued_last_command_is_one_binary(self):
        for last in ("exec /bin/x \\\n  --flag\n",
                     "exec /bin/x \\\n  --flag \\\n  --other\n"):
            problems = self.thin_glue('. "$(dirname "$0")/lib.sh"\n' + last)
            self.assertEqual([], problems, problems)

    def test_a_literal_trailing_backslash_does_not_continue(self):
        # `\\` is a literal backslash (the last escapes the one before it):
        # the newline still ends the command, and `--flag` would run as a
        # second one.
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nexec /bin/x arg\\\\\n--flag\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("does not end by running one binary", problems[0])

    def test_a_comment_on_a_continued_line_is_not_the_last_command(self):
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nexec /bin/x \\\n# (see the README)\n')
        self.assertEqual([], problems, problems)

    def test_a_bare_continuation_line_adds_no_command(self):
        # `\` alone joins an empty logical line: the comment on it ends it,
        # and the script still ends by running one binary.
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nexec /bin/x\n\\\n# note\n')
        self.assertEqual([], problems, problems)

    def test_a_quoted_separator_is_argument_text(self):
        for last in ('exec /bin/x "a;b"\n', 'exec /bin/x "a|b"\n',
                     'exec /bin/x "a&b"\n', 'exec /bin/x "f(x)"\n',
                     "exec /bin/x 'a;b'\n", "exec /bin/x '$(a b)'\n",
                     'exec "/bin/x" "a|b"\n'):
            problems = self.thin_glue('. "$(dirname "$0")/lib.sh"\n' + last)
            self.assertEqual([], problems, problems)

    def test_an_escaped_separator_is_argument_text(self):
        for last in ('exec /bin/x a\\;b\n', 'exec /bin/x "a\\"b;c"\n'):
            problems = self.thin_glue('. "$(dirname "$0")/lib.sh"\n' + last)
            self.assertEqual([], problems, problems)

    def test_a_quoted_command_substitution_still_runs(self):
        # A command substitution runs even inside double quotes: reporting
        # it is correct, not the quoted-separator defect.
        for last in ('exec /bin/x "$(a b)"\n', 'exec /bin/x "`a b`"\n'):
            problems = self.thin_glue('. "$(dirname "$0")/lib.sh"\n' + last)
            self.assertEqual(1, len(problems), problems)
            self.assertIn("does not end by running one binary", problems[0])

    def test_an_unterminated_quote_is_still_read_verbatim(self):
        # The script does not parse; the check stays conservative and reads
        # the rest of the line as it is.
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nexec /bin/x "abc;rm\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("does not end by running one binary", problems[0])

    def test_a_function_brace_on_the_next_line_is_reported(self):
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nf()\n{\n:\n}\nexec /bin/x\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("test/qemu/guest/new.sh: defines a function",
                      problems[0])

    def test_a_function_defined_with_bashs_function_word_is_reported(self):
        problems = self.thin_glue(
            '. "$(dirname "$0")/lib.sh"\nfunction f {\n:\n}\nexec /bin/x\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("test/qemu/guest/new.sh: defines a function",
                      problems[0])

    def test_an_extensionless_new_guest_script_is_reported(self):
        write(self.root, "test/qemu/guest/newtool",
              "#!/bin/sh\nf() {\n:\n}\n")
        problems = repo_shape.new_guest_script_thin_glue(self.root)
        self.assertEqual(3, len(problems), problems)
        self.assertIn("test/qemu/guest/newtool: defines a function",
                      problems[1])

    def test_the_guest_init_is_not_a_new_guest_script(self):
        write(self.root, "test/qemu/guest/init", "#!/bin/sh\nf() {\n:\n}\n")
        self.assertEqual([], repo_shape.new_guest_script_thin_glue(self.root))

    def test_a_thin_new_guest_script_is_thin_glue(self):
        self.assertEqual([], self.thin_glue(
            '#!/bin/sh\n# ' + SPDX + '\n'
            '. "$(dirname "$0")/lib.sh"\nexec /bin/x "$@" >log 2>&1\n'))

    def test_a_listed_script_is_not_a_new_guest_script(self):
        write(self.root, "test/qemu/guest/a.sh",
              '. "$(dirname "$0")/helper.sh"\n'
              'disabled kernel-bug "why" check\ngrown() {\n:\n}\n')
        self.assertEqual([], repo_shape.new_guest_script_thin_glue(self.root))

    def test_a_new_script_beside_the_guests_is_no_guest_script(self):
        write(self.root, "test/qemu/scripts/new.sh", "f() {\n:\n}\n")
        self.assertEqual([], repo_shape.new_guest_script_thin_glue(self.root))

    def test_missing_readme_is_reported(self):
        os.remove(os.path.join(self.root, "third_party/pin/README.md"))
        problems = repo_shape.third_party_readmes(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("third_party/pin/", problems[0])

    def test_long_status_macro_is_reported_and_comments_are_not(self):
        write(self.root, "bench/new.cc",
              "// ABSL_RETURN_IF_ERROR(x) is named in a comment only.\n"
              "absl::Status f() {\n  ABSL_RETURN_IF_ERROR(g());\n}\n")
        problems = repo_shape.absl_prefixed_status_macros(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("bench/new.cc: has 1", problems[0])

    def test_listed_status_macro_count_must_match(self):
        write(self.root, "tools/repo_shape_absl_macros.txt",
              "dcfs/known.cc 2 | a fixture reason\n")
        write(self.root, "dcfs/known.cc",
              "void f() {\n  ABSL_ASSIGN_OR_RETURN(int x, g());\n}\n")
        problems = repo_shape.absl_prefixed_status_macros(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/known.cc: has 1", problems[0])

    def test_nodiscard_on_a_status_is_reported_and_on_a_descriptor_is_not(self):
        write(self.root, "dcfs/nd.h",
              "[[nodiscard]] absl::Status Close(int fd);\n"
              "[[nodiscard]] absl::StatusOr<int> Open();\n"
              "[[nodiscard]] FileDescriptor Own();\n")
        problems = repo_shape.nodiscard_on_status(self.root)
        self.assertEqual(2, len(problems), problems)
        self.assertIn("dcfs/nd.h:1", problems[0])
        self.assertIn("dcfs/nd.h:2", problems[1])

    def test_unreferenced_script_is_reported(self):
        write(self.root, "test/qemu/guest/orphan.sh")
        problems = repo_shape.guest_scripts_used(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("orphan.sh", problems[0])

    def test_unlisted_disabled_check_is_reported(self):
        write(self.root, "test/qemu/guest/b.sh", "disabled other-bug why c\n")
        write(self.root, "test/qemu/BUILD.bazel",
              'guest_script = "guest/a.sh"\nguest_script = "guest/b.sh"\n')
        problems = repo_shape.disabled_checks_listed(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("DISABLED_other-bug", problems[0])

    def test_a_new_bare_sleep_is_reported(self):
        write(self.root, "test/qemu/guest/a.sh",
              '. "$(dirname "$0")/helper.sh"\ndisabled kernel-bug "why" check\n'
              'sleep 1\n')
        problems = repo_shape.guest_sleeps(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("a.sh: has 1 bare sleep", problems[0])
        self.assertIn("rules/style/no-timers.md", problems[0])

    def test_more_sleeps_than_the_list_knows_are_reported(self):
        write(self.root, "test/qemu/guest/legacy.sh",
              "sleep 1\nsleep 2\nsleep \"$n\"\n")
        problems = repo_shape.guest_sleeps(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("legacy.sh: has 3 bare sleep(s), 2 known", problems[0])

    def test_a_removed_sleep_must_come_off_the_list(self):
        write(self.root, "test/qemu/guest/legacy.sh", "sleep 1\n")
        problems = repo_shape.guest_sleeps(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("set the count for test/qemu/guest/legacy.sh to 1",
                      problems[0])

    def test_sleep_as_a_word_a_comment_or_the_helper_is_not_a_sleep(self):
        # lib.sh of the good tree has all three and reports nothing.
        self.assertEqual([], repo_shape.guest_sleeps(self.root))
        self.assertEqual(
            0, repo_shape.count_sleeps(
                'echo hi # sleep 2\nsleeping 5\n'
                'grep "disk sleep)" f\n'))

    def test_name_outside_the_limitations_section_does_not_count(self):
        write(self.root, "README.md",
              "# x\n\nthe kernel-bug check\n\n## Limitations\n\n- none\n")
        self.assertEqual(1, len(repo_shape.disabled_checks_listed(self.root)))

    def test_test_reasons_in_production_comments_are_reported(self):
        write(self.root, "dcfs/c.h",
              "int a;  // they nest only in tests\n"
              "/* A knob\n * for tests of the command line. */\n"
              "// test-only\n// for testing\n// ForTest\n"
              "// so that a test can reach it\n"
              "// IF NOT EXISTS: a test that makes a v2 database\n"
              "void f_for_test();\n")
        write(self.root, "bench/d.cc", "// only used by tests\n")
        problems = repo_shape.no_test_only_comments(self.root)
        self.assertEqual(9, len(problems), problems)
        self.assertIn("dcfs/c.h:1:", problems[0])
        self.assertIn("dcfs/c.h:3:", problems[1])
        self.assertTrue(any("bench/d.cc:1:" in p for p in problems))

    def test_tests_and_testonly_sources_are_not_scanned(self):
        self.assertEqual([], repo_shape.no_test_only_comments(self.root))

    def test_suite_sentences_are_not_reasons(self):
        write(self.root, "dcfs/e.h",
              "// Run for the test suite by CI.\n"
              "// The testonly builds install the recorder.\n")
        self.assertEqual([], repo_shape.no_test_only_comments(self.root))

    def test_allowlist_entry_silences_one_comment(self):
        write(self.root, "dcfs/f.h", "// only in tests\n// for testing\n")
        allow = {("dcfs/f.h", "only in tests"): "a reason"}
        problems = repo_shape.no_test_only_comments(self.root, allow)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/f.h:2:", problems[0])

    def test_allowlist_entry_needs_a_reason(self):
        with self.assertRaises(ValueError):
            repo_shape.no_test_only_comments(
                self.root, {("dcfs/f.h", "only in tests"): ""})

    def test_friend_of_a_testonly_class_is_reported(self):
        write(self.root, "dcfs/g.h",
              "class G {\n  friend struct testonly::GPeer;\n"
              "  friend class ::dcfs::testonly::Other;\n"
              "  friend class H;\n};\n"
              "// friend testonly::NotCode is only a comment.\n")
        write(self.root, "dcfs/testonly/p.h",
              "struct P { friend struct testonly::Q; };\n")
        write(self.root, "dcfs/g_test.cc",
              "struct T { friend struct testonly::Q; };\n")
        problems = repo_shape.no_testonly_friends(self.root)
        self.assertEqual(2, len(problems), problems)
        self.assertIn("dcfs/g.h:2:", problems[0])
        self.assertIn("dcfs/g.h:3:", problems[1])

    def test_good_tree_has_no_testonly_friends(self):
        self.assertEqual([], repo_shape.no_testonly_friends(self.root))

    def test_an_identifier_with_the_dcfs_prefix_is_reported(self):
        write(self.root, "dcfs/y.h",
              "namespace dcfs {\nint DcfsFoo();\n}  // namespace dcfs\n")
        problems = repo_shape.project_prefix(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/y.h:2:", problems[0])
        self.assertIn("rename it without the Dcfs prefix", problems[0])
        self.assertIn(
            "docs/rules/style/name-never-repeats-namespace.md", problems[0])

    def test_a_dcfs_word_in_a_comment_or_a_string_is_not_reported(self):
        write(self.root, "dcfs/z.cc",
              "// DcfsFoo is named here in a comment\n"
              "/* and DcfsBar\n   in a block comment */\n"
              "const char *kType = \"fuse.dcfs\";\n"
              "const char *kName = \"DcfsFoo\";\n")
        self.assertEqual([], repo_shape.project_prefix(self.root))

    def test_dcfs_inside_a_longer_name_is_not_reported(self):
        write(self.root, "dcfs/aa.h",
              "bool ProducedByDcfs(int);\nint dcfs_helper;\n")
        self.assertEqual([], repo_shape.project_prefix(self.root))

    def test_a_vector_sized_once_is_reported(self):
        write(self.root, "dcfs/m.cc",
              "void f(int n) {\n  std::vector<int> v(n);\n}\n")
        problems = repo_shape.fixed_arrays(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/m.cc: has 1 local buffer", problems[0])
        self.assertIn("absl::FixedArray", problems[0])

    def test_a_string_filled_once_is_reported(self):
        write(self.root, "tools/n.cc",
              "void f(int n) {\n  std::string s(n, '\\0');\n}\n")
        problems = repo_shape.fixed_arrays(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/n.cc: has 1 local buffer", problems[0])

    def test_iterator_pairs_and_brace_inits_are_not_reported(self):
        write(self.root, "dcfs/o.cc",
              "void f(const std::vector<int>& a) {\n"
              "  std::vector<int> v(a.begin(), a.end());\n"
              "  std::vector<int> w{a.size()};\n"
              "  std::vector<int> x = a;\n"
              "  std::string s(3, 'x');\n"
              "}\n")
        self.assertEqual([], repo_shape.fixed_arrays(self.root))

    def test_a_test_or_testonly_file_is_not_scanned(self):
        write(self.root, "dcfs/p_test.cc",
              "void f(int n) {\n  std::vector<int> v(n);\n}\n")
        write(self.root, "dcfs/testonly/q.cc",
              "void f(int n) {\n  std::vector<int> v(n);\n}\n")
        self.assertEqual([], repo_shape.fixed_arrays(self.root))

    def test_an_allowlisted_count_is_accepted(self):
        write(self.root, "dcfs/known.cc",
              "void f(int n) {\n  std::vector<int> v(n);\n}\n"
              "void g(int n) {\n  std::string s(n, '\\0');\n}\n")
        write(self.root, "tools/repo_shape_fixed_arrays.txt",
              "dcfs/known.cc 2 | a fixture reason\n")
        self.assertEqual([], repo_shape.fixed_arrays(self.root))

    def test_an_allowlisted_file_with_a_wrong_count_is_reported(self):
        write(self.root, "tools/repo_shape_fixed_arrays.txt",
              "dcfs/known.cc 2 | a fixture reason\n")
        problems = repo_shape.fixed_arrays(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("the list only shrinks", problems[0])
        write(self.root, "dcfs/known.cc",
              "void f(int n) {\n  std::vector<int> v(n);\n"
              "  std::vector<int> w(n);\n  std::vector<int> x(n);\n}\n")
        write(self.root, "tools/repo_shape_fixed_arrays.txt",
              "dcfs/known.cc 1 | a fixture reason\n")
        problems = repo_shape.fixed_arrays(self.root)
        self.assertEqual(2, len(problems), problems)
        self.assertIn("dcfs/known.cc: has 3 local buffer(s) sized once, "
                      "1 known", problems[0])
        self.assertIn("lists 1 buffer(s) for dcfs/known.cc, which has 3",
                      problems[1])

    def spdx_problems(self, files, third_party=()):
        """Runs spdx_licenses over fixture files (the keys are the tracked
        list) with the fixture licence tables."""
        write(self.root, "tools/licenses_allowed.txt",
              "# id | reason\n"
              "PolyForm-Noncommercial-1.0.0 | ours\n"
              "MIT | copied permissive code, listed in "
              "third_party_files.txt\n"
              "BSD-3-Clause | copied permissive code, listed in "
              "third_party_files.txt\n"
              "GPL-2.0-only | test-only patches to GPL code, listed with role "
              "test-only\n"
              "MIT OR GPL-2.0 | a BPF program of ours that calls GPL-only "
              "helpers\n"
              "(GPL-2.0-only WITH Linux-syscall-note) OR MIT | an "
              "expression with parentheses\n")
        write(self.root, "tools/third_party_files.txt",
              "# path | licence | role | provenance\n" + "".join(third_party))
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.spdx_licenses(self.root, tracked=sorted(files))

    def test_spdx_file_without_a_header_is_reported(self):
        problems = self.spdx_problems({"dcfs/x.cc": "int x;\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/x.cc: has no SPDX-License-Identifier", problems[0])

    def test_spdx_polyform_header_passes_unlisted(self):
        self.assertEqual([], self.spdx_problems(
            {"dcfs/x.cc": "// SPDX-License-Identifier: "
                          "PolyForm-Noncommercial-1.0.0\nint x;\n"}))

    def test_spdx_unlisted_mit_is_reported(self):
        problems = self.spdx_problems(
            {"dcfs/x.cc": "// SPDX-License-Identifier: MIT\nint x;\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/x.cc: is MIT but is not listed", problems[0])

    def test_spdx_listed_mit_passes(self):
        self.assertEqual([], self.spdx_problems(
            {"dcfs/m.cc": "// SPDX-License-Identifier: MIT\n"},
            third_party=["dcfs/m.cc | MIT | shipped | copied from x\n"]))

    def test_spdx_header_is_on_line_two_after_a_shebang(self):
        problems = self.spdx_problems({
            "tools/x.sh": "#!/bin/sh\n# SPDX-License-Identifier: "
                          "PolyForm-Noncommercial-1.0.0\n",
            "tools/z.sh": "#!/bin/sh\n# no licence\n# SPDX-License-Identifier: "
                          "PolyForm-Noncommercial-1.0.0\n",
        })
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/z.sh: has no SPDX-License-Identifier", problems[0])

    def test_spdx_listed_bsd_passes(self):
        self.assertEqual([], self.spdx_problems(
            {"dcfs/b.cc": "// SPDX-License-Identifier: BSD-3-Clause\n"},
            third_party=[
                "dcfs/b.cc | BSD-3-Clause | shipped | copied from x\n"]))

    def test_spdx_unlisted_bsd_is_reported(self):
        problems = self.spdx_problems(
            {"dcfs/b.cc": "// SPDX-License-Identifier: BSD-3-Clause\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/b.cc: is BSD-3-Clause but is not listed",
                      problems[0])

    def test_spdx_listing_must_name_the_header_licence(self):
        problems = self.spdx_problems(
            {"dcfs/b.cc": "// SPDX-License-Identifier: BSD-3-Clause\n"},
            third_party=["dcfs/b.cc | ISC | shipped | copied from x\n"])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/b.cc: is BSD-3-Clause, listed as ISC",
                      problems[0])

    def test_spdx_gpl_listed_test_only_passes(self):
        self.assertEqual([], self.spdx_problems(
            {"tools/g.c": "/* SPDX-License-Identifier: GPL-2.0-only */\n"},
            third_party=["tools/g.c | GPL-2.0-only | test-only | a patch\n"]))

    def test_spdx_gpl_listed_as_shipped_is_reported(self):
        problems = self.spdx_problems(
            {"tools/g.c": "/* SPDX-License-Identifier: GPL-2.0-only */\n"},
            third_party=["tools/g.c | GPL-2.0-only | shipped | a patch\n"])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("GPL-2.0-only and must have role test-only", problems[0])

    def test_spdx_an_expression_with_a_gpl_id_listed_as_build_is_reported(self):
        # Any GPL or LGPL id of the expression needs role test-only, not
        # only its first.
        bpf = "/* SPDX-License-Identifier: MIT OR GPL-2.0 */\n"
        problems = self.spdx_problems(
            {"test/qemu/b.c": bpf},
            third_party=["test/qemu/b.c | MIT OR GPL-2.0 | build | ours\n"])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("MIT OR GPL-2.0 and must have role test-only",
                      problems[0])

    def test_spdx_a_gpl_id_in_parentheses_listed_as_build_is_reported(self):
        # SPDX groups with parentheses; a GPL id inside one still needs
        # role test-only.
        licence = "(GPL-2.0-only WITH Linux-syscall-note) OR MIT"
        problems = self.spdx_problems(
            {"tools/p.c": "/* SPDX-License-Identifier: %s */\n" % licence},
            third_party=["tools/p.c | %s | build | copied\n" % licence])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("%s and must have role test-only" % licence,
                      problems[0])

    def test_spdx_a_listed_dual_licence_expression_passes(self):
        # russ's ruling, 2026-12-04, row F1380: test/qemu/cost_bpf.c is
        # "MIT OR GPL-2.0", the licence it declares to the kernel. The
        # gate reads the whole expression, not its first id, and a stray
        # MIT elsewhere still fails.
        bpf = "/* SPDX-License-Identifier: MIT OR GPL-2.0 */\n"
        row = "test/qemu/b.c | MIT OR GPL-2.0 | test-only | ours\n"
        self.assertEqual([], self.spdx_problems(
            {"test/qemu/b.c": bpf}, third_party=[row]))
        problems = self.spdx_problems(
            {"test/qemu/b.c": bpf,
             "dcfs/x.cc": "// SPDX-License-Identifier: MIT\nint x;\n"},
            third_party=[row])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/x.cc: is MIT but is not listed", problems[0])

    def test_spdx_a_dual_licence_listed_as_its_first_id_is_reported(self):
        problems = self.spdx_problems(
            {"test/qemu/b.c": "// SPDX-License-Identifier: MIT OR GPL-2.0\n"},
            third_party=["test/qemu/b.c | MIT | test-only | ours\n"])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("is MIT OR GPL-2.0, listed as MIT", problems[0])

    def test_spdx_licence_not_in_the_allowed_list_is_reported(self):
        problems = self.spdx_problems(
            {"dcfs/a.cc": "// SPDX-License-Identifier: AGPL-3.0-only\n"},
            third_party=["dcfs/a.cc | AGPL-3.0-only | test-only | x\n"])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("under AGPL-3.0-only, which "
                      "tools/licenses_allowed.txt does not allow", problems[0])

    def test_spdx_checks_only_the_covered_files(self):
        problems = self.spdx_problems({
            "docs/x.md": "no header\n",
            "tools/style_matchers/bad.cc": "no header\n",
            "tools/mutation/fixture.cc": "no header\n",
            "dcfs/testdata/y.cc": "no header\n",
            "BUILD": "no header\n",
            "test/qemu/guest/init": "no header\n",
            "tools/z.py": "no header\n",
        })
        self.assertEqual(3, len(problems), problems)
        self.assertIn("BUILD: has no", problems[0])
        self.assertIn("test/qemu/guest/init: has no", problems[1])
        self.assertIn("tools/z.py: has no", problems[2])


    def long_problems(self, files, allow=""):
        write(self.root, "tools/repo_shape_long_lines.txt", "# known\n" + allow)
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.long_lines(self.root, tracked=sorted(files))

    def test_a_long_markdown_line_is_reported(self):
        problems = self.long_problems({"docs/a.md": "word " * 17 + "\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/a.md: has 1 line(s) over 80 columns, 0 known",
                      problems[0])

    def test_a_long_line_of_a_generated_page_names_the_rule_file_to_edit(self):
        problems = self.long_problems({
            "docs/style.md": "<!-- Generated by //tools:rules_gen from "
            "docs/rules/; do not edit. -->\n\n" + "word " * 17 + "\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("fix: edit the rule file under docs/rules/style/ that "
                      "holds the line (docs/style.md is generated), then "
                      "run bazel run //tools:rules_gen -- --write",
                      problems[0])

    def test_a_long_line_of_another_topics_page_names_its_directory(self):
        problems = self.long_problems({
            "AGENTS.md": "<!-- Generated by //tools:rules_gen from "
            "docs/rules/; do not edit. -->\n\n" + "word " * 17 + "\n"})
        self.assertIn("fix: edit the rule file under docs/rules/agents/ that "
                      "holds the line (AGENTS.md is generated), then run",
                      problems[0])

    def test_a_long_line_of_a_generated_index_names_the_rule_files(self):
        problems = self.long_problems({
            "docs/rules/index-code.md": "<!-- Generated by //tools:rules_gen "
            "from docs/rules/; do not edit. -->\n\n" + "word " * 17 + "\n"})
        self.assertIn("fix: edit the rule files or the template "
                      "docs/rules/_index-code.md that hold the line "
                      "(docs/rules/index-code.md is generated), then run",
                      problems[0])

    def test_long_lines_in_a_fence_a_table_or_a_link_definition_pass(self):
        long = "word " * 17
        text = ("```\n" + long + "\n```\n| " + long + "|\n"
                "[ref]: https://example.com/" + "a" * 90 + "\n"
                "See https://example.com/" + "a" * 90 + "\n"
                "Read `" + "a/" * 45 + "x.cc` now.\n")
        self.assertEqual([], self.long_problems({"docs/a.md": text}))

    def test_other_extensions_and_third_party_are_scanned_or_skipped(self):
        long = "x = 1  # " + "word " * 17 + "\n"
        problems = self.long_problems({
            "tools/a.py": long, "tools/b.sh": long, "BUILD.bazel": long,
            "tools/c.bzl": long, ".bazelrc": long, "dcfs/a.cc": long,
            "third_party/p/README.md": long, "MODULE.bazel.lock": long})
        self.assertEqual(5, len(problems), problems)

    def test_a_count_above_the_long_lines_list_is_reported(self):
        files = {"docs/a.md": ("word " * 17 + "\n") * 3}
        self.assertEqual([], self.long_problems(files, "docs/a.md 3\n"))
        problems = self.long_problems(files, "docs/a.md 2\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("3 line(s) over 80 columns, 2 known", problems[0])

    def test_a_stale_long_lines_entry_is_reported(self):
        files = {"docs/a.md": "short\n" * 2 + "word " * 17 + "\n"}
        problems = self.long_problems(files, "docs/a.md 2\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists 2 for docs/a.md, which has 1", problems[0])
        problems = self.long_problems({"docs/a.md": "short\n"},
                                      "docs/a.md 1\n")
        self.assertIn("lists 1 for docs/a.md, which has 0", problems[0])

    def test_a_rule_file_is_read_through_the_guide_page_built_from_it(self):
        long = "word " * 17 + "\n"
        files = {"docs/rules/style/a.md": long, "docs/style.md": long,
                 "docs/rules/authors-guide.md": long}
        problems = self.long_problems(files)
        self.assertEqual(2, len(problems), problems)
        self.assertIn("docs/rules/authors-guide.md: has 1", problems[0])
        self.assertIn("docs/style.md: has 1", problems[1])

    def split_problems(self, files, allow=""):
        write(self.root, "tools/repo_shape_split_spans.txt", "# known\n" + allow)
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.split_code_spans(self.root, tracked=sorted(files))

    def test_a_code_span_split_across_a_line_is_reported(self):
        problems = self.split_problems({"docs/a.md": "Use `foo\nbar` here.\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/a.md: has 1 split code span(s), 0 known",
                      problems[0])

    def test_whole_spans_and_fences_are_not_split_spans(self):
        text = ("Use `foo` and `bar`.\n\n```\nx `y\n```\nOk `a`\n\n"
                "``` \nz\n```\n")
        self.assertEqual([], self.split_problems({"docs/a.md": text}))

    def test_a_listed_split_span_is_accepted_and_a_stale_one_is_not(self):
        files = {"docs/a.md": "Use `foo\nbar` here.\n"}
        self.assertEqual([], self.split_problems(files, "docs/a.md 1\n"))
        problems = self.split_problems({"docs/a.md": "ok\n"}, "docs/a.md 1\n")
        self.assertEqual(1, len(problems), problems)

    def test_a_split_span_in_a_rule_file_is_read_in_the_guide_page(self):
        text = "Use `foo\nbar` here.\n"
        files = {"docs/rules/style/a.md": text, "docs/style.md": text}
        problems = self.split_problems(files)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/style.md: has 1 split code span(s)", problems[0])


class ParsedOncePerFileTest(unittest.TestCase):
    """The checks that read comments and docstrings share one read of a file.

    repo_shape_test timed out under load (F996) because four checks
    tokenized every file again, and two of them parsed it too.
    """

    def text(self):
        """Returns a text no other test reads, so its first ask misses."""
        return '"""%s."""\n# a comment\nx = 1\n' % self.id()

    def test_a_file_is_parsed_once_however_many_checks_ask(self):
        text = self.text()
        with mock.patch.object(repo_shape.ast, "parse",
                               wraps=ast.parse) as parse:
            for _ in range(3):
                repo_shape.prose_lines("a.py", text)
        self.assertEqual(parse.call_count, 1)

    def test_a_file_is_tokenized_once_however_many_checks_ask(self):
        text = self.text()
        with mock.patch.object(repo_shape.tokenize, "generate_tokens",
                               wraps=tokenize.generate_tokens) as tokens:
            for _ in range(3):
                repo_shape.prose_lines("a.py", text)
                repo_shape.comment_lines("a.py", text)
        self.assertEqual(tokens.call_count, 1)

    def test_a_caller_that_changes_a_result_does_not_change_the_next(self):
        text = '"""Kept."""\n# kept\n'
        comments = repo_shape.comment_lines("b.py", text)
        docstrings = repo_shape.python_docstring_lines(text)
        prose = repo_shape.prose_lines("b.py", text)
        for result in (comments, docstrings, prose):
            result.append((99, "junk", False))
        self.assertEqual(repo_shape.comment_lines("b.py", text), comments[:-1])
        self.assertEqual(repo_shape.python_docstring_lines(text),
                         docstrings[:-1])
        self.assertEqual(repo_shape.prose_lines("b.py", text), prose[:-1])


class MarkdownFormTest(unittest.TestCase):
    """The Markdown form of docs/rules/style/markdown-style.md: `-` for
    every bullet and a language on every opening code fence."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def form_problems(self, files, allow=""):
        write(self.root, "tools/repo_shape_markdown_form.txt",
              "# known\n" + allow)
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.markdown_form(self.root, tracked=sorted(files))

    def test_one_star_bullet_in_a_dash_list_document_is_reported(self):
        items = "".join("- item %d\n" % n for n in range(6))
        problems = self.form_problems(
            {"docs/a.md": "# T\n\n" + items + "* seventh\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/a.md: has 1 Markdown form problem(s), 0 known",
                      problems[0])

    def test_a_plus_bullet_beside_dash_bullets_is_reported(self):
        problems = self.form_problems({"docs/a.md": "- a\n\n+ b\n"})
        self.assertEqual(1, len(problems), problems)

    def test_a_lone_marker_with_no_text_is_reported(self):
        # A bullet with no text yet is still a bullet; a rule line is not.
        problems = self.form_problems(
            {"docs/a.md": "- a\n*\n", "docs/b.md": "- a\n\n* * *\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/a.md: has 1 Markdown form problem(s)",
                      problems[0])

    def test_an_indented_nested_marker_counts(self):
        problems = self.form_problems({"docs/a.md": "- a\n  * b\n"})
        self.assertEqual(1, len(problems), problems)

    def test_every_bullet_that_is_not_a_dash_is_reported(self):
        # The rule says "-" bullets: a document of one other marker fails,
        # whatever its majority is.
        problems = self.form_problems({"docs/a.md": "* a\n* b\n",
                                       "docs/b.md": "- a\n- b\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/a.md: has 2 Markdown form problem(s), 0 known",
                      problems[0])

    def test_a_star_bullet_in_a_quote_is_reported(self):
        problems = self.form_problems({"docs/a.md": "> * x\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 1 Markdown form problem(s)", problems[0])

    def test_a_star_bullet_after_a_tab_is_reported(self):
        problems = self.form_problems({"docs/a.md": "*\tx\n"})
        self.assertEqual(1, len(problems), problems)

    def test_a_plus_run_is_no_horizontal_rule(self):
        # CommonMark's rule characters are - * _, so "+ + +" is a nested
        # "+" bullet list.
        problems = self.form_problems({"docs/a.md": "- a\n\n+ + +\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 1 Markdown form problem(s)", problems[0])

    def test_a_dash_bullet_in_a_quote_and_a_quoted_rule_are_clean(self):
        self.assertEqual([], self.form_problems(
            {"docs/a.md": "> - x\n>\n> * * *\n\n-\tx\n"}))

    def test_a_star_majority_does_not_flip_the_count(self):
        problems = self.form_problems(
            {"docs/a.md": "- a\n- b\n* c\n* d\n* e\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 3 Markdown form problem(s)", problems[0])
        problems = self.form_problems(
            {"docs/a.md": "- a\n- b\n- c\n* d\n* e\n* f\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 3 Markdown form problem(s)", problems[0])

    def test_an_unmodified_carried_copy_is_exempt(self):
        write(self.root, "tools/carried_copies.txt",
              "third_party/p/up.md | unmodified | x | y | " + "0" * 64 + "\n")
        self.assertEqual([], self.form_problems(
            {"third_party/p/up.md": "* a\n\n```\nx\n```\n"}))

    def test_ordered_lists_are_no_bullet_marker(self):
        self.assertEqual([], self.form_problems(
            {"docs/a.md": "- a\n\n1. one\n2. two\n"}))

    def test_a_star_inside_a_fenced_block_is_ignored(self):
        text = "- a\n\n```text\n* not a bullet\n+ nor this\n```\n"
        self.assertEqual([], self.form_problems({"docs/a.md": text}))

    def test_emphasis_and_rules_are_no_bullets(self):
        text = ("- a\n\n*emphasis* opens a line\n\n**bold** too\n\n"
                "* * *\n\n***\n\n- b\n")
        self.assertEqual([], self.form_problems({"docs/a.md": text}))

    def test_a_bare_fence_is_reported(self):
        problems = self.form_problems(
            {"docs/a.md": "# T\n\n```\ncode\n```\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 1 Markdown form problem(s)", problems[0])

    def test_a_bare_tilde_fence_is_reported(self):
        problems = self.form_problems({"docs/a.md": "~~~\ncode\n~~~\n"})
        self.assertEqual(1, len(problems), problems)

    def test_a_closing_fence_is_not_an_opening_one(self):
        text = "```bash\nx\n```\n\n```text\ny\n```\n"
        self.assertEqual([], self.form_problems({"docs/a.md": text}))

    def test_an_info_string_names_the_language(self):
        text = "```capture=docs/x.txt\nx\n```\n\n  ```c++\ny\n  ```\n"
        self.assertEqual([], self.form_problems({"docs/a.md": text}))

    def test_a_long_fence_holds_a_shorter_one(self):
        text = "````text\n```\ninside\n```\n````\n"
        self.assertEqual([], self.form_problems({"docs/a.md": text}))

    def test_a_bare_fence_inside_a_long_fence_is_not_an_opening_one(self):
        text = "````text\n```\n* x\n```\n````\n- a\n"
        self.assertEqual([], self.form_problems({"docs/a.md": text}))

    def test_a_generated_page_and_other_files_are_skipped(self):
        files = {"docs/a.md": repo_shape.GENERATED_MARKER + " -->\n- a\n"
                 "* b\n```\nx\n```\n",
                 "tools/a.py": "# * x\n```\n"}
        self.assertEqual([], self.form_problems(files))

    def test_both_problems_in_one_file_are_counted(self):
        problems = self.form_problems(
            {"docs/a.md": "- a\n* b\n```\nx\n```\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 2 Markdown form problem(s)", problems[0])

    def test_a_listed_problem_is_accepted_and_a_stale_one_is_not(self):
        files = {"docs/a.md": "- a\n* b\n"}
        self.assertEqual([], self.form_problems(files, "docs/a.md 1\n"))
        problems = self.form_problems({"docs/a.md": "- a\n"},
                                      "docs/a.md 1\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists 1 for docs/a.md, which has 0", problems[0])

    def test_the_message_names_the_rule_file(self):
        problems = self.form_problems({"docs/a.md": "```\nx\n```\n"})
        self.assertIn("docs/rules/style/markdown-style.md", problems[0])


class CommentRulesTest(unittest.TestCase):
    """The comment rules of docs/style.md 1.9 and the first-person rule for
    the reference docs (plan step 25.45, item 4)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def problems(self, check, list_name, files, allow=""):
        write(self.root, "tools/" + list_name, "# known\n" + allow)
        for path, text in files.items():
            write(self.root, path, text)
        return check(self.root, tracked=sorted(files))

    def step_problems(self, files, allow=""):
        return self.problems(repo_shape.step_numbers_in_comments,
                             "repo_shape_step_numbers.txt", files, allow)

    def test_a_step_number_in_a_comment_is_reported_in_every_language(self):
        comments = {
            "dcfs/a.cc": "// Added for step 23.2.\n",
            "dcfs/a.h": "/* Step 12.24b: why. */\n",
            "tools/a.c": "/* step 3.1 */\n",
            "third_party/p/BUILD.bazel": "# step 3.1\n",
            "tools/a.py": "x = 1  # steps 7.8 and 7.9\n",
            "tools/a.sh": "echo hi  # plan step 25.45\n",
            "tools/a.bzl": "# step 3.1\n",
            "tools/BUILD.bazel": "# step 3.1\n",
            "formal/BUILD": "# step 3.1\n",
        }
        for path, text in comments.items():
            with self.subTest(path=path):
                problems = self.step_problems({path: text})
                self.assertEqual(1, len(problems), problems)
                self.assertIn(
                    "%s: has 1 comment line(s) naming a plan step, 0 known"
                    % path, problems[0])

    def test_each_comment_line_of_a_block_comment_counts(self):
        problems = self.step_problems({
            "dcfs/a.cc": "/* One\n * step 1.2\n * and step 3.4 */\n"})
        self.assertIn("has 2 comment line(s) naming a plan step, 0 known",
                      problems[0])

    def test_a_step_number_outside_a_comment_is_not_reported(self):
        self.assertEqual([], self.step_problems({
            "dcfs/a.cc": 'const char *k = "step 23.2 // not a comment";\n'
                         "int step = 1.2;\n",
            "tools/a.py": '"""Module docstring, step 25.45."""\n'
                          'X = "# step 1.2"\n',
            "tools/a.sh": 'echo "# step 1.2" $# \n',
            "docs/a.md": "Step 4.5 is a prose reference.\n",
        }))

    def test_other_numbers_in_comments_are_not_plan_steps(self):
        self.assertEqual([], self.step_problems({
            "dcfs/a.cc": "// Linux 6.12 step 3 of the protocol, at 1.5x.\n"
                         "// Phase 9 and the 3.2 release.\n"}))

    def test_an_unmodified_carried_copy_is_exempt_from_step_numbers(self):
        write(self.root, "tools/carried_copies.txt",
              "tools/up.c | unmodified | x | y | " + "0" * 64 + "\n")
        self.assertEqual([], self.step_problems({
            "tools/up.c": "/* step 1.2 */\n"}))

    def test_a_listed_step_number_is_accepted_and_a_stale_one_is_not(self):
        files = {"dcfs/a.cc": "// step 1.2\n// step 1.3\n"}
        self.assertEqual([], self.step_problems(files, "dcfs/a.cc 2\n"))
        problems = self.step_problems(files, "dcfs/a.cc 1\n")
        self.assertIn("has 2 comment line(s) naming a plan step, 1 known",
                      problems[0])
        problems = self.step_problems({"dcfs/a.cc": "// step 1.2\n"},
                                      "dcfs/a.cc 2\n")
        self.assertIn("lists 2 for dcfs/a.cc, which has 1", problems[0])

    def ascii_problems(self, files, allow="", approved=""):
        write(self.root, "tools/approved_binaries.txt", "# none\n" + approved)
        return self.problems(repo_shape.ascii_only,
                             "repo_shape_non_ascii.txt", files, allow)

    def assert_one_non_ascii_line(self, problems, path):
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "%s: has 1 line(s) with a non-ASCII character, 0 known" % path,
            problems[0])

    def test_a_non_ascii_character_is_reported_in_every_text_file(self):
        # Every tracked text file is read: the code files without a suffix
        # list (MODULE.bazel, .tpl, .gitignore) as much as the prose.
        paths = (
            "docs/a.md", "tools/a.py", "dcfs/a.cc", "dcfs/a.h", "tools/a.sh",
            "tools/a.bzl", "tools/BUILD.bazel", "formal/BUILD",
            "formal/a.tla", "formal/a.cfg", "tools/a.txt", "tools/a.tsv",
            "tools/a.toml", ".github/a.yml", "tools/a.yaml", "tools/a.json",
            "tools/a.jsonc", "MODULE.bazel", "tools/a.sh.tpl",
            "tools/a.service", "tools/requirements.in", ".bazelrc",
            ".clang-tidy", ".clang-format", ".bazelversion", ".gitignore",
            ".gitattributes", ".bazelignore", ".git-blame-ignore-revs",
        )
        for path in paths:
            with self.subTest(path=path):
                self.assert_one_non_ascii_line(
                    self.ascii_problems({path: "An em\u2014dash.\n"}), path)

    def test_pure_ascii_is_clean(self):
        self.assertEqual([], self.ascii_problems({
            "docs/a.md": "All ASCII prose.\n",
            "dcfs/a.cc": "int x = 42;\n",
            "MODULE.bazel": "module(name = 'a')\n",
        }))

    def test_our_own_file_under_third_party_is_checked(self):
        self.assert_one_non_ascii_line(
            self.ascii_problems({"third_party/p/BUILD.bazel": "# \u2014\n"}),
            "third_party/p/BUILD.bazel")

    def test_an_unmodified_carried_copy_is_exempt(self):
        write(self.root, "tools/carried_copies.txt",
              "third_party/p/up.c | unmodified | x | y | " + "0" * 64 + "\n")
        self.assertEqual([], self.ascii_problems({
            "third_party/p/up.c": "/* \u2014 */\n"}))

    def test_a_generated_page_is_not_read_its_rule_files_are(self):
        generated = ("<!-- Generated by //tools:rules_gen from docs/rules/ "
                     "-->\n\u2014\n")
        self.assertEqual([], self.ascii_problems({
            "docs/design.md": generated}))

    def test_an_approved_binary_is_not_read(self):
        self.assertEqual([], self.ascii_problems(
            {"tools/blob.dat": "\0\u2014\n"},
            approved="tools/blob.dat | russ, 2026-11-06 | a test blob\n"))

    def test_a_file_with_a_nul_that_is_not_approved_is_read(self):
        self.assert_one_non_ascii_line(
            self.ascii_problems({"tools/blob.dat": "\0\u2014\n"}),
            "tools/blob.dat")

    def test_captured_output_is_data_and_is_not_read(self):
        self.assertEqual([], self.ascii_problems({
            "tools/agents/testdata/foreman_usage_after.txt": "\u2014\n",
            "tools/agents/testdata/guard_probe_agy_hook_badjson.jsonl":
                "\u2014\n",
            "docs/plan/notes/osv-scan-2026-10-07.txt": "\u2014\n",
            "docs/plan/notes/model-trial-2026-10-21/runs/T1a-x.txt":
                "\u2014\n",
        }))

    def test_our_own_testdata_fixture_is_read(self):
        # Only the captured files are data; fixtures in testdata/ are ours.
        for path in ("tools/agents/testdata/fixture.py",
                     "tools/agents/testdata/fixture.md",
                     "tools/agents/testdata/other.txt"):
            with self.subTest(path=path):
                self.assert_one_non_ascii_line(
                    self.ascii_problems({path: "\u2014\n"}), path)

    def test_a_scan_note_that_is_not_the_capture_is_read(self):
        self.assert_one_non_ascii_line(
            self.ascii_problems({
                "docs/plan/notes/osv-scan-analysis.md": "\u2014\n"}),
            "docs/plan/notes/osv-scan-analysis.md")

    def test_an_undecodable_byte_counts_as_non_ASCII(self):
        write(self.root, "tools/repo_shape_non_ascii.txt", "# known\n")
        write(self.root, "tools/approved_binaries.txt", "# none\n")
        os.makedirs(os.path.join(self.root, "dcfs"))
        with open(os.path.join(self.root, "dcfs/a.cc"), "wb") as f:
            f.write(b"// \xff\n")
        problems = repo_shape.ascii_only(self.root, tracked=["dcfs/a.cc"])
        self.assert_one_non_ascii_line(problems, "dcfs/a.cc")

    def test_a_micro_sign_in_a_design_source_is_reported(self):
        # docs/rules/style/ascii-only.md has no exception: not one micro
        # sign.
        for path in ("docs/rules/design/power-loss-recovery.md",
                     "docs/rules/design/_sections.md"):
            with self.subTest(path=path):
                self.assert_one_non_ascii_line(
                    self.ascii_problems({path: "Latency is 10 \u00b5s.\n"}),
                    path)

    def test_two_micro_signs_on_one_line_are_one_line(self):
        self.assert_one_non_ascii_line(
            self.ascii_problems({
                "docs/rules/design/power-loss-recovery.md":
                    "10 \u00b5s to 20 \u00b5s each.\n"}),
            "docs/rules/design/power-loss-recovery.md")

    def test_a_micro_sign_with_another_character_is_reported(self):
        self.assert_one_non_ascii_line(
            self.ascii_problems({"docs/rules/design/power-loss-recovery.md":
                                 "10 \u00b5s \u2014 each.\n"}),
            "docs/rules/design/power-loss-recovery.md")

    def test_a_micro_sign_elsewhere_is_reported(self):
        self.assert_one_non_ascii_line(
            self.ascii_problems({"docs/a.md": "10 \u00b5s.\n"}),
            "docs/a.md")

    def test_a_listed_line_is_accepted(self):
        files = {"dcfs/a.cc": "// \u2014\n// \u2014\n"}
        self.assertEqual([], self.ascii_problems(files, "dcfs/a.cc 2\n"))

    def test_a_count_above_the_list_is_reported(self):
        problems = self.ascii_problems(
            {"dcfs/a.cc": "// \u2014\n// \u2014\n"}, "dcfs/a.cc 1\n")
        self.assertIn("has 2 line(s) with a non-ASCII character, 1 known",
                      problems[0])

    def test_a_stale_listed_count_is_reported(self):
        problems = self.ascii_problems({"dcfs/a.cc": "// \u2014\n"},
                                       "dcfs/a.cc 2\n")
        self.assertIn("lists 2 for dcfs/a.cc, which has 1", problems[0])

    def citation_problems(self, files, allow=""):
        return self.problems(repo_shape.kernel_citation_form,
                             "repo_shape_kernel_citations.txt", files, allow)

    def assert_one_citation_problem(self, problems, path):
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "%s: has 1 line(s) with a kernel citation by line or a path on "
            "a developer's machine, 0 known" % path,
            problems[0])

    def test_a_kernel_citation_by_line_is_reported_in_every_file_type(self):
        files = {
            "docs/a.md": "See fs/ext4/namei.c:1768 for details.\n",
            "dcfs/a.c": "/* fs/ext4/namei.c:1768 */\n",
            "dcfs/a.cc": "// fs/ext4/namei.c:1768\n",
            "dcfs/a.h": "// fs/ext4/namei.c:1768\n",
            "tools/a.py": "# fs/ext4/namei.c:1768\n",
            "tools/a.sh": "# fs/ext4/namei.c:1768\n",
            "tools/a.bzl": "# fs/ext4/namei.c:1768\n",
            "tools/BUILD.bazel": "# fs/ext4/namei.c:1768\n",
            "formal/BUILD": "# fs/ext4/namei.c:1768\n",
        }
        for path, text in files.items():
            with self.subTest(path=path):
                self.assert_one_citation_problem(
                    self.citation_problems({path: text}), path)

    def test_a_kernel_line_or_range_is_reported(self):
        for text in ("See fs/ext4/namei.c:1768-1790.\n",
                     "fs/ext4/namei.c:1768 (Linux v6.18.59, `ext4_rename`)\n"):
            with self.subTest(text=text):
                self.assert_one_citation_problem(
                    self.citation_problems({"docs/a.md": text}), "docs/a.md")

    def test_a_kernel_citation_by_symbol_or_a_bare_path_is_clean(self):
        # A bare path is allowed; see
        # docs/rules/style/kernel-citation-form.md.
        self.assertEqual([], self.citation_problems({
            "docs/a.md": (
                "fs/ext4/super.c:ext4_sync_fs (Linux v6.18), and the rest of\n"
                "fs/ext4/namei.c.\n"),
            "dcfs/a.cc": (
                "// fs/ext4/namei.c:ext4_rename (Linux v6.18.59)\n"
                "// fs/ext4/namei.c\n"),
        }))

    def test_a_qemu_line_citation_is_not_a_kernel_one(self):
        # QEMU has block/ and net/ too, and is cited at its tag with a line.
        self.assertEqual([], self.citation_problems({
            "docs/a.md": (
                "See block/blkreplay.c:54 (QEMU v11.0.3) and\n"
                "`replay_block_event` (`block/blkreplay.c:62-72`,\n"
                "QEMU `v11.0.3`).\n"),
        }))
        self.assert_one_citation_problem(
            self.citation_problems({"docs/a.md": (
                "QEMU v11.0.3 is pinned.\n\nblock/blk-core.c:12 is not.\n")}),
            "docs/a.md")

    def test_a_kernel_line_citation_before_a_qemu_one_is_reported(self):
        # The QEMU version names the citation it follows, not a kernel one
        # before that; it stands on the citation's line or the next line.
        for text in ("fs/ext4/namei.c:12 and block/blkreplay.c:54 "
                     "(QEMU v11.0.3).\n",
                     "fs/ext4/namei.c:12, then\n"
                     "block/blkreplay.c:54 (QEMU v11.0.3).\n",
                     # A QEMU path no kernel has ends the reach as well.
                     "fs/fuse/virtio_fs.c:120 and "
                     "hw/virtio/vhost-user-fs.c:50 (QEMU v11.0.3).\n",
                     "fs/fuse/virtio_fs.c:120 and\n"
                     "hw/virtio/vhost-user-fs.c:50 (QEMU v11.0.3).\n"):
            with self.subTest(text=text):
                self.assert_one_citation_problem(
                    self.citation_problems({"docs/a.md": text}), "docs/a.md")

    def test_a_qemu_version_excuses_only_a_path_qemu_also_has(self):
        # QEMU's tree has block/, net/, crypto/ and include/net/; a kernel
        # path it does not have is the kernel's, whatever version follows.
        for text in ("fs/fuse/virtio_fs.c:120 (QEMU v11.0.3).\n",
                     "mm/filemap.c:12 (QEMU v11.0.3).\n"):
            with self.subTest(text=text):
                self.assert_one_citation_problem(
                    self.citation_problems({"docs/a.md": text}), "docs/a.md")
        self.assertEqual([], self.citation_problems({"docs/a.md": (
            "crypto/aes.c:10 (QEMU v11.0.3), net/net.c:20 (QEMU v11.0.3)\n"
            "and include/net/net.h:30 (QEMU v11.0.3).\n")}))

    def test_a_qemu_version_without_its_patch_number_excuses_nothing(self):
        # The exact tag is QEMU vX.Y.Z; vX.Y names a series.
        for text in ("block/blkreplay.c:62 (QEMU v11.0).\n",
                     "net/net.c:20 (QEMU `v11.0`).\n"):
            with self.subTest(text=text):
                self.assert_one_citation_problem(
                    self.citation_problems({"docs/a.md": text}), "docs/a.md")

    def test_kernel_path_in_a_string_is_clean(self):
        self.assertEqual([], self.citation_problems({
            "tools/a.py": 'path = "fs/ext4/namei.c:12"\n',
            "dcfs/a.cc": 'const char* path = "fs/ext4/namei.c:12";\n',
        }))

    def test_kernel_path_inside_fenced_block_in_markdown_is_clean(self):
        self.assertEqual([], self.citation_problems({
            "docs/a.md": "```\nfs/ext4/namei.c:12\n```\n",
        }))

    def test_host_paths_cited_into_the_kernel_tree_are_reported(self):
        for path_text in ("~/Sources/linux/fs/ext4/namei.c",
                          "/home/developer/Sources/linux/mm/filemap.c",
                          "/usr/src/linux/include/linux/fs.h"):
            with self.subTest(path_text=path_text):
                self.assert_one_citation_problem(
                    self.citation_problems({"docs/a.md": path_text + "\n"}),
                    "docs/a.md")
                self.assert_one_citation_problem(
                    self.citation_problems(
                        {"dcfs/a.cc": "// " + path_text + "\n"}),
                    "dcfs/a.cc")

    def test_other_spellings_of_the_host_tree_are_reported(self):
        for path_text in ("/usr/src/linux-6.12/fs/ext4/namei.c:12",
                          "$HOME/Sources/linux/fs/ext4/namei.c:12",
                          "~/src/linux/mm/filemap.c"):
            with self.subTest(path_text=path_text):
                self.assert_one_citation_problem(
                    self.citation_problems({"docs/a.md": path_text + "\n"}),
                    "docs/a.md")

    def test_libfuse_lib_and_our_tools_paths_are_not_kernel_paths(self):
        self.assertEqual([], self.citation_problems({
            "docs/a.md":
                "lib/fuse_lowlevel.c:12 tools/lib/bpf/libbpf.c:12\n"}))

    def test_a_host_path_on_the_line_of_a_kernel_path_is_reported(self):
        self.assert_one_citation_problem(
            self.citation_problems(
                {"docs/a.md": "In ~/Sources/linux, fs/ext4/namei.c:12.\n"}),
            "docs/a.md")

    def test_naming_the_host_tree_is_not_a_citation(self):
        # A rule that says where the tree is, or not to modify it, cites
        # nothing; neither does a home path with `linux` inside a name.
        self.assertEqual([], self.citation_problems({
            "docs/a.md": ("Do not modify `~/Sources/linux`.\n"
                          "Read /usr/src/linux or /home/me/Sources/linux.\n"
                          "/home/me/.cache/x86_64-linux-gnu/lib.so\n"),
            "dcfs/a.cc": "// Never edit ~/Sources/linux.\n",
        }))

    def test_kernel_citation_reads_modified_and_ours_carried_copies(self):
        write(self.root, "tools/carried_copies.txt",
              "dcfs/mod.c | modified | x | y | " + "0" * 64 + "\n"
              "dcfs/our.c | ours | x | y | " + "0" * 64 + "\n")
        for path in ("dcfs/mod.c", "dcfs/our.c"):
            with self.subTest(path=path):
                self.assert_one_citation_problem(
                    self.citation_problems(
                        {path: "/* fs/ext4/namei.c:12 */\n"}),
                    path)

    def test_python_docstrings_are_read(self):
        text = ('"""Module for fs/ext4/namei.c:3."""\n\n\n'
                'def f():\n    """Calls\n    fs/ext4/namei.c and\n'
                '    mm/filemap.c:9."""\n')
        # Line 1 and line 7 cite a line; line 6 does not.
        problems = self.citation_problems({"tools/a.py": text})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 2 line(s)", problems[0])

    def test_tla_comments_are_read(self):
        text = ("---- MODULE m ----\n"
                "\\* see kernel/pid_namespace.c:3 here\n"
                "(* and fs/fuse/dev.c:9\n   in a block *)\n"
                "x == \"fs/ext4/namei.c:1\"\n")
        problems = self.citation_problems({"formal/m.tla": text})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 2 line(s)", problems[0])

    def test_kernel_citation_skips_generated_pages_and_carried_copies(self):
        write(self.root, "tools/carried_copies.txt",
              "dcfs/up.c | unmodified | x | y | " + "0" * 64 + "\n")
        self.assertEqual([], self.citation_problems({
            "docs/design.md": (
                "<!-- Generated by //tools:rules_gen from docs/rules/ -->\n"
                "fs/ext4/namei.c:12\n"),
            "dcfs/up.c": "/* fs/ext4/namei.c:12 */\n",
        }))

    def test_kernel_citation_reads_our_own_files_under_third_party(self):
        # Only an unmodified copy is exempt; our BUILD files and scripts in
        # third_party/ are read like any other.
        for path in ("third_party/p/BUILD.bazel", "third_party/p/run.sh",
                     "third_party/p/README.md"):
            with self.subTest(path=path):
                self.assert_one_citation_problem(
                    self.citation_problems({path: (
                        "fs/ext4/namei.c:12\n" if path.endswith(".md")
                        else "# fs/ext4/namei.c:12\n")}), path)

    def test_kernel_citation_reads_plan_notes_and_audits(self):
        for path in ("docs/plan/notes/n.md", "docs/plan/audits/a.md"):
            with self.subTest(path=path):
                self.assert_one_citation_problem(
                    self.citation_problems(
                        {path: "~/Sources/linux/fs/ext4/namei.c\n"}),
                    path)
        self.assert_one_citation_problem(
            self.citation_problems(
                {"docs/plan/notes/n.md": "fs/ext4/namei.c:12\n"}),
            "docs/plan/notes/n.md")

    def test_a_report_keeps_its_kernel_line_citations(self):
        # A review or a report describes one commit and keeps file:line
        # (docs/rules/style/cite-by-symbol.md item 3).
        self.assertEqual([], self.citation_problems({
            "docs/plan/audits/a.md": "fs/ext4/namei.c:12\n",
            "docs/plan/review-fixes.md": "fs/ext4/namei.c:12\n",
            "docs/plan/notes/x-report.md": "fs/ext4/namei.c:12\n",
            "docs/plan/notes/x-audit.md": "fs/ext4/namei.c:12\n",
            "docs/plan/notes/p/runs/r1.md": "fs/ext4/namei.c:12\n",
            "docs/plan/notes/p/26.46-review-opus.md": "fs/ext4/namei.c:12\n",
        }))

    def test_a_design_note_about_reviews_is_no_review(self):
        # A note at the top of docs/plan/notes/ named review-* is a design
        # note about reviews, read like any other note.
        path = "docs/plan/notes/review-x-2026-11-05.md"
        self.assert_one_citation_problem(
            self.citation_problems({path: "fs/ext4/namei.c:12\n"}), path)

    def test_a_kernel_citation_in_a_file_that_is_not_utf8_is_reported(self):
        write(self.root, "tools/repo_shape_kernel_citations.txt", "# known\n")
        os.makedirs(os.path.join(self.root, "docs"))
        with open(os.path.join(self.root, "docs/a.md"), "wb") as f:
            f.write(b"fs/ext4/namei.c:12 \xff\n")
        self.assert_one_citation_problem(
            repo_shape.kernel_citation_form(self.root, tracked=["docs/a.md"]),
            "docs/a.md")

    def test_paths_in_other_kernel_subtrees_are_reported(self):
        for path_text in ("mm/filemap.c", "include/linux/fs.h",
                          "net/socket.c", "drivers/md/dm-log-writes.c",
                          "io_uring/io_uring.c", "init/main.c",
                          "crypto/api.c", "virt/kvm/kvm_main.c",
                          "Documentation/filesystems/vfs.rst",
                          "include/trace/events/sched.h",
                          "include/net/sock.h",
                          "include/asm-generic/io.h"):
            with self.subTest(path_text=path_text):
                self.assert_one_citation_problem(
                    self.citation_problems(
                        {"docs/a.md": path_text + ":12\n"}),
                    "docs/a.md")

    def test_non_kernel_paths_are_clean(self):
        self.assertEqual([], self.citation_problems({
            "docs/a.md": "dcfs/fs/x.h:12 tools/lib/x.h:12\n",
            "dcfs/a.cc": "// dcfs/fs/x.h:12 tools/lib/x.h:12\n",
        }))

    def test_a_listed_kernel_citation_is_accepted_stale_and_above_reported(
            self):
        files = {"dcfs/a.cc": "// fs/ext4/namei.c:1\n// mm/filemap.c:2\n"}
        self.assertEqual([], self.citation_problems(files, "dcfs/a.cc 2\n"))
        problems = self.citation_problems(files, "dcfs/a.cc 1\n")
        self.assertIn(
            "has 2 line(s) with a kernel citation by line or a path on a "
            "developer's machine, 1 known",
            problems[0])
        problems = self.citation_problems(
            {"dcfs/a.cc": "// fs/ext4/namei.c:1\n"}, "dcfs/a.cc 2\n")
        self.assertIn("lists 2 for dcfs/a.cc, which has 1", problems[0])

    def block_problems(self, files, allow=""):
        return self.problems(repo_shape.long_comment_blocks,
                             "repo_shape_comment_blocks.txt", files, allow)

    def test_a_comment_over_ten_lines_above_code_is_reported(self):
        files = {
            "dcfs/a.cc": "// c\n" * 11 + "int x;\n",
            "dcfs/a.h": "/*\n" + " * c\n" * 10 + " */\nint x;\n",
            "tools/a.py": "# c\n" * 11 + "def f():\n    pass\n",
            "tools/a.sh": "# c\n" * 11 + "set -eu\n",
            "tools/BUILD.bazel": "# c\n" * 11 + "py_test(name = 'a')\n",
            "tools/a.c": "/*\n" + " * c\n" * 10 + " */\nint x;\n",
        }
        for path, text in files.items():
            with self.subTest(path=path):
                problems = self.block_problems({path: text})
                self.assertEqual(1, len(problems), problems)
                self.assertIn(
                    "%s: has 1 comment block(s) over 10 lines above code, "
                    "0 known" % path, problems[0])

    def test_ten_lines_a_detached_block_and_split_blocks_pass(self):
        self.assertEqual([], self.block_problems({
            "dcfs/ten.cc": "// c\n" * 10 + "int x;\n",
            "dcfs/detached.cc": "// c\n" * 25 + "\nint x;\n",
            "dcfs/eof.cc": "int x;\n" + "// c\n" * 25,
            "dcfs/split.cc": "// c\n" * 6 + "int x;\n" + "// c\n" * 6 +
                             "int y;\n",
            "dcfs/trailing.cc": "int a;  // c\n" * 12 + "int x;\n",
            "docs/a.md": "<!-- c -->\n" * 12,
        }))

    def test_a_shebang_and_an_spdx_line_do_not_count_toward_the_ten(self):
        self.assertEqual([], self.block_problems({
            "tools/a.sh": "#!/bin/sh\n# " + SPDX + "\n" +
                          "# c\n" * 9 + "set -eu\n",
            "tools/a.py": "# " + SPDX + "\n" + "# c\n" * 10 +
                          "X = 1\n",
        }))
        problems = self.block_problems({
            "tools/b.sh": "#!/bin/sh\n# " + SPDX + "\n" +
                          "# c\n" * 11 + "set -eu\n"})
        self.assertEqual(1, len(problems), problems)

    def test_a_list_of_kernel_citations_may_run_to_twenty_lines(self):
        cited = "// fs/ext4/namei.c:%d\n"
        twenty = "".join(cited % n for n in range(20))
        self.assertEqual([], self.block_problems({
            "dcfs/a.cc": twenty + "int x;\n",
            "dcfs/mixed.cc": "// Linux v7.3-rc4\n" +
                             "".join(cited % n for n in range(12)) +
                             "// why\n" * 4 + "int x;\n",
        }))
        problems = self.block_problems({
            "dcfs/a.cc": twenty + "// fs/ext4/namei.c:99\nint x;\n"})
        self.assertEqual(1, len(problems), problems)
        problems = self.block_problems({
            "dcfs/b.cc": "// c\n" * 20 + "int x;\n"})
        self.assertEqual(1, len(problems), problems)

    def test_a_list_of_kernel_citations_by_symbol_may_run_to_twenty(self):
        cited = "// fs/ext4/namei.c:ext4_rename_%d\n"
        self.assertEqual([], self.block_problems({
            "dcfs/a.cc": "".join(cited % n for n in range(20)) + "int x;\n"}))
        problems = self.block_problems({
            "dcfs/a.cc": "".join(cited % n for n in range(21)) + "int x;\n"})
        self.assertEqual(1, len(problems), problems)

    def test_a_longer_block_counts_once_and_two_blocks_count_twice(self):
        problems = self.block_problems({
            "dcfs/a.cc": "// c\n" * 30 + "int x;\n"})
        self.assertIn("has 1 comment block(s)", problems[0])
        problems = self.block_problems({
            "dcfs/a.cc": ("// c\n" * 11 + "int x;\n") * 2})
        self.assertIn("has 2 comment block(s)", problems[0])

    def test_a_listed_block_is_accepted_and_a_stale_one_is_not(self):
        files = {"dcfs/a.cc": "// c\n" * 11 + "int x;\n"}
        self.assertEqual([], self.block_problems(files, "dcfs/a.cc 1\n"))
        problems = self.block_problems({"dcfs/a.cc": "int x;\n"},
                                       "dcfs/a.cc 1\n")
        self.assertIn("lists 1 for dcfs/a.cc, which has 0", problems[0])

    def person_problems(self, files, allow=""):
        return self.problems(repo_shape.first_person_in_docs,
                             "repo_shape_first_person.txt", files, allow)

    def test_first_person_in_the_style_guide_and_reference_docs_is_reported(
            self):
        for word in ("I", "we", "We", "our", "Our", "us", "we'll", "I've"):
            with self.subTest(word=word):
                problems = self.person_problems({
                    "docs/style.md": "Then %s add the flag.\n" % word})
                self.assertEqual(1, len(problems), problems)
                self.assertIn(
                    "docs/style.md: has 1 line(s) in the first person, 0 "
                    "known", problems[0])
        problems = self.person_problems({
            "docs/design.md": "A.\n\nWe do.\nOur way.\n"})
        self.assertIn("docs/design.md: has 2 line(s)", problems[0])

    def test_first_person_in_a_generated_page_names_the_rule_file_to_edit(
            self):
        problems = self.person_problems({
            "docs/style.md": "<!-- Generated by //tools:rules_gen from "
            "docs/rules/; do not edit. -->\n\nThen we add it.\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("fix: edit the rule file under docs/rules/style/ that "
                      "holds the line (docs/style.md is generated), then "
                      "run bazel run //tools:rules_gen -- --write",
                      problems[0])

    def test_only_the_reference_docs_are_held_to_the_first_person_rule(self):
        self.assertEqual([], self.person_problems({
            "README.md": "We built it.\n",
            "docs/plan/phases/a.md": "We built it.\n",
            "docs/rules/index-code.md": "We built it.\n",
            "docs/notes/a.md": "We built it.\n",
            "test/qemu/README.md": "We built it.\n",
            "dcfs/a.cc": "// We built it.\n",
        }))

    def test_quotes_code_fences_and_other_words_are_not_first_person(self):
        text = ("russ, 2026-10-18: \"we adopt it, and I like it\".\n"
                "russ: \"a quote that runs\nover two lines, as we said\" ok.\n"
                "Use `we` and `our` here.\n\n"
                "```\nwe our us I\n```\n\n"
                "I/O, the US, a bus, focus, trust, versus, Houston.\n"
                "The pronoun-free sentence stands.\n")
        self.assertEqual([], self.person_problems({"docs/style.md": text}))

    def test_an_odd_quote_does_not_hide_the_next_paragraph(self):
        problems = self.person_problems({
            "docs/style.md": "A 5\" screw.\n\nWe fix it.\n"})
        self.assertEqual(1, len(problems), problems)

    def test_a_listed_first_person_line_is_accepted_and_a_stale_one_is_not(
            self):
        files = {"docs/style.md": "We do.\n"}
        self.assertEqual([], self.person_problems(files, "docs/style.md 1\n"))
        problems = self.person_problems({"docs/style.md": "They do.\n"},
                                        "docs/style.md 1\n")
        self.assertIn("lists 1 for docs/style.md, which has 0", problems[0])


class WaitingLoopsTest(unittest.TestCase):
    """A loop that sleeps or counts attempts is a timer or a retry budget
    (docs/style.md 1.11 and 1.12): reported unless it carries the approval
    comment or an `unknowable:` comment (plan step 25.99)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        write(self.root, "tools/repo_shape_sleeps.txt", "# known\n")

    def tearDown(self):
        self.dir.cleanup()

    def loops(self, files, sleeps=""):
        write(self.root, "tools/repo_shape_sleeps.txt", "# known\n" + sleeps)
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.waiting_loops(self.root, tracked=sorted(files))

    def one(self, path, text):
        problems = self.loops({path: text})
        self.assertEqual(1, len(problems), problems)
        return problems[0]

    def test_a_python_loop_that_sleeps_is_reported_with_its_line(self):
        problem = self.one(
            "tools/a.py", "import time\n\nwhile True:\n    time.sleep(1)\n")
        self.assertTrue(problem.startswith(
            "tools/a.py:3: loop sleeps (a timer); fix: "), problem)
        self.assertTrue(problem.endswith(
            "; see docs/rules/style/no-retry-loops.md"), problem)

    def test_every_way_to_sleep_in_a_python_loop_is_reported(self):
        for call in ("time.sleep(1)", "sleep(1)", "asyncio.sleep(1)",
                     "self.clock.sleep(0.1)"):
            with self.subTest(call=call):
                self.one("tools/a.py", "for x in xs:\n    %s\n" % call)

    def test_a_python_loop_that_counts_attempts_is_reported(self):
        cases = (
            "while attempts < 3:\n    pass\n",
            "while self.retries <= MAX:\n    pass\n",
            "while tries != 0:\n    pass\n",
            "for attempt in range(3):\n    pass\n",
            "for _ in range(max_retries):\n    pass\n",
            "for number in range(kMaxAttempts):\n    pass\n",
            "for attempt in itertools.count():\n    pass\n",
        )
        for text in cases:
            with self.subTest(text=text):
                self.assertIn("loop counts attempts (a retry budget); fix: ",
                              self.one("tools/a.py", text))

    def test_a_loop_that_sleeps_and_counts_says_both(self):
        problem = self.one(
            "tools/a.py",
            "while attempts < 3:\n    attempts += 1\n    time.sleep(1)\n")
        self.assertIn("loop sleeps (a timer) and counts attempts (a retry "
                      "budget); fix: ", problem)

    def test_a_python_loop_counting_a_camel_case_try_name_is_reported(self):
        problem = self.one(
            "tools/a.py", "while maxTries > 0:\n    maxTries -= 1\n")
        self.assertIn("loop counts attempts (a retry budget)", problem)

    def test_the_fast_skip_finds_every_name_attempt_name_accepts(self):
        names = ("attempt", "attempts", "retry", "retries", "tries",
                 "max_retries", "kMaxAttempts", "maxTries", "kMaxTries",
                 "kTries", "MAX_TRIES", "numTries", "Retry", "tries_left")
        for name in names:
            with self.subTest(name=name):
                self.assertTrue(repo_shape.attempt_name(name))
                self.assertTrue(repo_shape.WAITING_WORDS_RE.search(name))
        for name in ("entries", "countries", "ENTRIES"):
            with self.subTest(name=name):
                self.assertFalse(repo_shape.attempt_name(name))

    def test_a_for_over_an_imported_count_with_an_attempt_is_reported(self):
        problem = self.one(
            "tools/a.py",
            "from itertools import count\n"
            "for attempt in count():\n    work()\n")
        self.assertIn("loop counts attempts (a retry budget)", problem)

    def test_other_python_loops_are_not_reported(self):
        self.assertEqual([], self.loops({"tools/a.py": (
            "import time\n"
            "for entry in entries:\n    print(entry)\n"
            "for n, row in enumerate(rows):\n    print(n, row)\n"
            "while len(out) % 4:\n    out.append(0)\n"
            "for battery in batteries:\n    print(battery)\n"
            "time.sleep(1)\n"
            "for x in xs:\n"
            "    def later():\n        time.sleep(1)\n"
            "    print('sleep(1)')  # sleep(2)\n"
            "while attempts_left():\n    pass\n"
            "for retry_policy in policies:\n    print(retry_policy)\n"
        )}))

    def test_a_python_loop_is_reported_once_at_the_innermost_loop(self):
        problem = self.one(
            "tools/a.py",
            "for x in xs:\n    while ready():\n        time.sleep(1)\n")
        self.assertTrue(problem.startswith("tools/a.py:2: "), problem)

    def test_the_comment_forms_excuse_a_python_loop(self):
        loop = "while True:\n    time.sleep(1)\n"
        excused = {
            "above": "# unknowable: the API documents no limit\n" + loop,
            "above, several lines": (
                "# Poll the quota page.\n"
                "# unknowable: Go documents no caps (no source either).\n"
                "# The interval only bounds how stale the reading is.\n" +
                loop),
            "approved above": (
                "# retry loop approved, russ, 2026-10-23: the kernel asks\n" +
                loop),
            "on the header": (
                "while True:  # unknowable: no event reports a stall\n"
                "    time.sleep(1)\n"),
            "top of the body": (
                "while True:\n"
                "    # retry loop approved, russ, 2026-10-23: why\n"
                "    time.sleep(1)\n"),
            "inside the body, above the sleep": (
                "while True:\n    poll()\n"
                "    # unknowable: a stall is no event\n"
                "    # (a second line)\n"
                "    time.sleep(1)\n    poll()\n"),
        }
        for name, text in excused.items():
            with self.subTest(name=name):
                self.assertEqual([], self.loops({"tools/a.py": text}))

    def test_a_cannot_signal_comment_excuses_a_loop_that_sleeps(self):
        loop = "while True:\n    time.sleep(1)\n"
        why = "a stall is no event; the interval bounds how stale it is"
        excused = {
            "above": "# cannot signal: %s\n" % why + loop,
            "on the header": (
                "while True:  # cannot signal: %s\n    time.sleep(1)\n" %
                why),
            "inside, above the sleep": (
                "while True:\n    # cannot signal: %s\n"
                "    time.sleep(1)\n" % why),
        }
        for name, text in excused.items():
            with self.subTest(name=name):
                self.assertEqual([], self.loops({"tools/a.py": text}))
        self.assertEqual([], self.loops({
            "tools/a.sh": "# cannot signal: %s\nwhile :; do sleep 1; done\n"
            % why}))
        self.assertEqual([], self.loops({
            "dcfs/a.cc": "// cannot signal: %s\n"
            "while (true) { sleep(1); }\n" % why}))

    def test_a_cannot_signal_comment_never_excuses_counting_attempts(self):
        why = "# cannot signal: the server has no event\n"
        for path, text in {
            "tools/a.py": why + "while attempts < 3:\n    work()\n",
            "tools/b.py": why + (
                "while attempts < 3:\n    time.sleep(1)\n"),
            "tools/a.sh": why +
            'while [ "$tries" -lt 3 ]; do sleep 1; done\n',
            "dcfs/a.cc": why.replace("#", "//") +
            "for (int attempt = 0; attempt < 3; ++attempt) { f(); }\n",
        }.items():
            with self.subTest(path=path):
                self.assertEqual(1, len(self.loops({path: text})))

    def test_a_cannot_signal_comment_needs_a_reason(self):
        loop = "while True:\n    time.sleep(1)\n"
        self.assertEqual(1, len(self.loops({
            "tools/a.py": "# cannot signal:\n" + loop})))

    def test_a_comment_that_is_not_the_form_does_not_excuse_a_loop(self):
        loop = "while True:\n    time.sleep(1)\n"
        for name, text in {
            "no date": "# retry loop approved, russ\n" + loop,
            "no reason": "# unknowable:\n" + loop,
            "a blank line between": "# unknowable: x\n\n" + loop,
            "another statement between": (
                "# unknowable: x\nx = 1\n" + loop),
            "after the loop": loop + "# unknowable: x\n",
            "a string, not a comment": '"unknowable: x"\n' + loop,
            "an ordinary comment": "# polls every second\n" + loop,
        }.items():
            with self.subTest(name=name):
                self.assertEqual(1, len(self.loops({"tools/a.py": text})))

    def test_a_comment_excuses_only_the_loop_it_belongs_to(self):
        text = ("# unknowable: x\nwhile True:\n    time.sleep(1)\n"
                "while True:\n    time.sleep(1)\n")
        problem = self.one("tools/a.py", text)
        self.assertTrue(problem.startswith("tools/a.py:4: "), problem)

    def test_a_shell_loop_that_sleeps_is_reported(self):
        cases = (
            "while :; do\n  sleep 1\ndone\n",
            "until [ -e /x ]; do sleep 0.1; done\n",
            'for f in a b; do\n  sleep "$d"\ndone\n',
            "while true\ndo\n  echo hi && sleep 1\ndone\n",
            "if x; then\n  while y; do\n    sleep 1\n  done\nfi\n",
        )
        for text in cases:
            with self.subTest(text=text):
                self.assertIn("loop sleeps (a timer); fix: ",
                              self.one("tools/a.sh", text))

    def test_a_shell_loop_that_counts_attempts_is_reported(self):
        cases = (
            'while [ "$attempts" -lt 3 ]; do\n  :\ndone\n',
            "until (( retries >= 5 )); do\n  :\ndone\n",
            "for attempt in 1 2 3; do\n  :\ndone\n",
            'while [ "$tries" != 0 ]; do\n  :\ndone\n',
        )
        for text in cases:
            with self.subTest(text=text):
                self.assertIn("loop counts attempts (a retry budget); fix: ",
                              self.one("tools/a.sh", text))

    def test_other_shell_loops_are_not_reported(self):
        self.assertEqual([], self.loops({"tools/a.sh": (
            "sleep 1\n"
            "for f in a b; do\n  echo $f\ndone\n"
            "while read -r line; do\n  echo \"$line\"\ndone < /etc/passwd\n"
            'echo "sleep 5"\n'
            "# while true; do sleep 1; done\n"
            "while [ -n \"$entries\" ]; do\n  shift\ndone\n"
            "for f in a b; do\n  echo wait for it\ndone\n"
            "run() {\n  sleep 1\n}\n"
        )}))

    def test_a_shell_loop_is_reported_at_its_own_line_and_once(self):
        problem = self.one(
            "tools/a.sh",
            "echo start\nfor f in a; do\n  while :; do\n    sleep 1\n"
            "  done\ndone\n")
        self.assertTrue(problem.startswith("tools/a.sh:3: "), problem)

    def test_the_comment_forms_excuse_a_shell_loop(self):
        for text in (
            "# unknowable: no event\nwhile :; do sleep 1; done\n",
            "while :; do  # retry loop approved, russ, 2026-10-23: why\n"
            "  sleep 1\ndone\n",
            "while :; do\n  # unknowable: no event\n  sleep 1\ndone\n",
            "while :; do\n  poll\n  # unknowable: no event\n  sleep 1\n"
            "  poll\ndone\n",
        ):
            with self.subTest(text=text):
                self.assertEqual([], self.loops({"tools/a.sh": text}))
        self.assertEqual(1, len(self.loops({
            "tools/a.sh": "# polls\nwhile :; do sleep 1; done\n"})))

    def test_the_guest_init_script_and_templates_are_shell(self):
        loop = "while :; do\n  sleep 1\ndone\n"
        for path in ("test/qemu/guest/init", "third_party/act/act.sh.tpl"):
            with self.subTest(path=path):
                self.one(path, loop)

    def test_a_loop_of_a_guest_script_the_sleeps_list_counts_is_not_reported(
            self):
        loop = "while :; do\n  sleep 1\ndone\n"
        path = "test/qemu/guest/poll.sh"
        self.assertEqual([], self.loops(
            {path: loop}, "%s 1 | polls a pid (no event)\n" % path))
        # The list does not excuse a loop of a file it does not name, nor a
        # retry budget in the file it names.
        self.assertEqual(1, len(self.loops(
            {"test/qemu/guest/other.sh": loop},
            "%s 1 | polls a pid\n" % path)))
        problems = self.loops(
            {path: loop + "while [ $attempts -lt 3 ]; do :; done\n"},
            "%s 1 | polls a pid (no event)\n" % path)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("counts attempts", problems[0])

    def test_a_cxx_loop_that_sleeps_is_reported(self):
        cases = (
            "void f() {\n  while (true) {\n    usleep(10);\n  }\n}\n",
            "void f() {\n  for (;;) { nanosleep(&t, nullptr); }\n}\n",
            "void f() {\n  do {\n    absl::SleepFor(d);\n"
            "  } while (!done);\n}\n",
            "void f() {\n  for (auto& e : es) sleep(1);\n}\n",
            "void f() {\n  while (!ok()) std::this_thread::sleep_for(d);\n}\n",
            "void f() {\n  while (!ok())\n    if (x) {\n      sleep(1);\n"
            "    }\n}\n",
        )
        for text in cases:
            for path in ("dcfs/a.cc", "tools/a.h", "tools/a.c"):
                with self.subTest(text=text, path=path):
                    self.assertIn("loop sleeps (a timer); fix: ",
                                  self.one(path, text))

    def test_a_cxx_loop_that_counts_attempts_is_reported(self):
        cases = (
            "void f() {\n  for (int attempt = 0; attempt < 4; ++attempt) {\n"
            "  }\n}\n",
            "void f() {\n  while (retries-- > 0) {\n  }\n}\n",
            "void f() {\n  int tries = 0;\n  do {\n  } while (++tries < kMax);"
            "\n}\n",
            "void f() {\n  for (int a = 0; a != kMaxAttempts; ++a) {\n  }\n}\n",
            "void f() {\n  for (int i = 0; i < kAttempts; ++i) Use(i);\n}\n",
            "void f() {\n  for (int kTries = 0; kTries < 3; ++kTries) {\n"
            "  }\n}\n",
            "void f() {\n  while (maxTries-- > 0) {\n  }\n}\n",
        )
        for text in cases:
            with self.subTest(text=text):
                self.assertIn("loop counts attempts (a retry budget); fix: ",
                              self.one("dcfs/a.cc", text))

    def test_other_cxx_loops_are_not_reported(self):
        self.assertEqual([], self.loops({"dcfs/a.cc": (
            "void f() {\n"
            "  for (const auto& e : entries) Use(e);\n"
            "  for (int i = 0; i < n; ++i) {\n    Use(i);\n  }\n"
            "  while (more()) Next();\n"
            "  do {\n    Next();\n  } while (more());\n"
            "  usleep(10);\n"
            '  Log("sleep(1) in a while loop");\n'
            "  // while (true) { sleep(1); }\n"
            "  /* for (int attempt = 0; attempt < 3; ++attempt) {} */\n"
            "  const int kAttempts = 3;\n"
            "  for (auto& retry : retries) Use(retry);\n"
            "  auto g = [&] { sleep(1); };\n"
            "}\n"
        )}))

    def test_a_cxx_loop_is_reported_once_at_the_innermost_loop(self):
        problem = self.one(
            "dcfs/a.cc",
            "void f() {\n  for (int i : is) {\n    while (!ok()) {\n"
            "      usleep(1);\n    }\n  }\n}\n")
        self.assertTrue(problem.startswith("dcfs/a.cc:3: "), problem)

    def test_the_comment_forms_excuse_a_cxx_loop(self):
        body = "  while (!ok()) {\n    usleep(1);\n  }\n}\n"
        for name, text in {
            "above": "void f() {\n  // unknowable: no event\n" + body,
            "above, a block comment": (
                "void f() {\n  /* retry loop approved, russ, 2026-10-23: "
                "why */\n" + body),
            "on the header": (
                "void f() {\n  while (!ok()) {  // unknowable: no event\n"
                "    usleep(1);\n  }\n}\n"),
            "top of the body": (
                "void f() {\n  while (!ok()) {\n    // unknowable: x\n"
                "    usleep(1);\n  }\n}\n"),
            "inside the body, above the sleep": (
                "void f() {\n  while (!ok()) {\n    Poll();\n"
                "    // unknowable: x\n    usleep(1);\n    Poll();\n"
                "  }\n}\n"),
        }.items():
            with self.subTest(name=name):
                self.assertEqual([], self.loops({"dcfs/a.cc": text}))
        self.assertEqual(1, len(self.loops({
            "dcfs/a.cc": "void f() {\n  // polls\n" + body})))

    def test_only_python_shell_and_cxx_files_are_read(self):
        self.assertEqual([], self.loops({
            "docs/a.md": "while True:\n    time.sleep(1)\n",
            "tools/a.bzl": "def f():\n    for x in y:\n        sleep(1)\n",
            "tools/a.txt": "while :; do sleep 1; done\n"}))

    def test_an_unmodified_carried_copy_is_exempt(self):
        write(self.root, "tools/carried_copies.txt",
              "third_party/p/up.c | unmodified | x | y | " + "0" * 64 + "\n")
        self.assertEqual([], self.loops({
            "third_party/p/up.c":
                "void f() {\n  while (1) {\n    sleep(1);\n  }\n}\n"}))

    def test_a_file_that_does_not_parse_is_reported_not_skipped(self):
        problems = self.loops({"tools/a.py": "while True\n    pass\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/a.py: cannot be parsed", problems[0])


class ChecklistsTest(unittest.TestCase):
    """The end-of-work checklists of docs/rules/ (plan step 25.99): each
    question links to a rule file that exists, and the orchestrator notes
    point at the orchestrator's."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)
        add_checklists(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def coder(self, text):
        write(self.root, "docs/rules/checklist-coder.md", text)
        return repo_shape.checklists(self.root)

    def test_a_good_tree_is_clean(self):
        self.assertEqual([], repo_shape.checklists(self.root))

    def test_the_rules_reviewer_checklist_is_required(self):
        os.remove(os.path.join(self.root,
                               "docs/rules/checklist-rules-reviewer.md"))
        problems = repo_shape.checklists(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/checklist-rules-reviewer.md: does not exist",
                      problems[0])

    def moments(self):
        text = "# Checklist\n\n"
        for moment in ("before-dispatch", "before-merge", "run-ended",
                       "before-stop", "before-asking-russ", "after-compaction",
                       "end-of-turn", "three-hourly-pass"):
            text += "## %s\n\n" % moment
            text += "1. Is it fine? [rule](%s)\n\n" % CHECKLIST_RULE
        write(self.root, "docs/rules/checklist-orchestrator.md", text)
        return text

    def test_the_three_hourly_pass_is_a_moment(self):
        self.moments()
        self.assertEqual([], repo_shape.checklists(self.root))

    def test_short_moment_sections_are_checked(self):
        text = self.moments()
        self.assertEqual([], repo_shape.checklists(self.root))
        write(self.root, "docs/rules/checklist-orchestrator.md",
              text.replace("1. Is it fine?", "1. What is it?", 1))
        self.assertTrue(repo_shape.checklists(self.root))

    def test_questions_before_the_first_moment_are_rejected(self):
        text = self.moments()
        for question in ("1. Is this unchecked?\n",
                         "1. What is unchecked? [bad](/docs/gone.md)\n",
                         "1. Is this linked? [rule](%s)\n" % CHECKLIST_RULE):
            with self.subTest(question=question):
                write(self.root, "docs/rules/checklist-orchestrator.md",
                      text.replace("## before-dispatch", question +
                                   "\n## before-dispatch", 1))
                problems = repo_shape.checklists(self.root)
                self.assertTrue(problems)
                self.assertIn("question before the first moment", problems[0])

    def test_each_moment_is_required_and_nonempty(self):
        text = self.moments()
        for broken in (text.replace("## before-stop", "## unknown"),
                       text + "## before-stop\n" + checklist(1),
                       text.replace("1. Is it fine? [rule](%s)" %
                                    CHECKLIST_RULE, "", 1)):
            write(self.root, "docs/rules/checklist-orchestrator.md", broken)
            self.assertTrue(repo_shape.checklists(self.root))

    def test_each_moment_retains_the_short_list_upper_bound(self):
        text = self.moments()
        write(self.root, "docs/rules/checklist-orchestrator.md",
              text.replace("## before-stop\n", "## before-stop\n" +
                           checklist(13), 1))
        self.assertTrue(repo_shape.checklists(self.root))

    def test_a_flat_orchestrator_list_misses_the_required_moments(self):
        write(self.root, "docs/rules/checklist-orchestrator.md", checklist())
        self.assertTrue(repo_shape.checklists(self.root))

    def test_moment_question_links_are_checked(self):
        text = self.moments()
        write(self.root, "docs/rules/checklist-orchestrator.md",
              text.replace(CHECKLIST_RULE, "/docs/gone.md", 1))
        self.assertTrue(repo_shape.checklists(self.root))

    def test_followup_row_links_must_name_an_existing_row(self):
        write(self.root, "docs/plan/followups/F153.tsv",
              "F153\t2026-10-24\to\tt\tw\topen\n")
        text = self.moments()
        for link, good in (("/docs/plan/followups/F153.tsv", True),
                           ("/docs/plan/followups/F154.tsv", False),
                           ("/docs/plan/followups.tsv#L2", False)):
            write(self.root, "docs/rules/checklist-orchestrator.md",
                  text.replace("[rule](%s)" % CHECKLIST_RULE,
                               "[F153](%s)" % link, 1))
            self.assertEqual(not repo_shape.checklists(self.root), good)

    def test_a_followup_link_must_name_the_row_it_points_to(self):
        write(self.root, "docs/plan/followups/F153.tsv",
              "F153\t2026-10-24\to\tt\tw\topen\n")
        write(self.root, "docs/plan/followups/F111.tsv",
              "F111\t2026-10-24\to\tt\tw\topen\n")
        text = self.moments()
        for label, good in (("F153", True), ("F111", False)):
            with self.subTest(label=label):
                write(self.root, "docs/rules/checklist-orchestrator.md",
                      text.replace("[rule](%s)" % CHECKLIST_RULE,
                                   "[%s](/docs/plan/followups/F153.tsv)" %
                                   label, 1))
                self.assertEqual(not repo_shape.checklists(self.root),
                                 good)

    def test_a_missing_checklist_is_reported(self):
        os.remove(os.path.join(self.root, "docs/rules/checklist-reviewer.md"))
        problems = repo_shape.checklists(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/checklist-reviewer.md: does not exist",
                      problems[0])
        self.assertTrue(problems[0].endswith(
            "; see docs/rules/agents/end-of-work-checklists.md"), problems[0])

    def test_a_question_without_a_rule_link_is_reported(self):
        problems = self.coder(
            checklist() + "9. Is nothing checked?\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/checklist-coder.md: question 9 links to "
                      "no rule", problems[0])

    def test_the_number_of_questions_is_bounded(self):
        for items in (7, 14):
            with self.subTest(items=items):
                problems = self.coder(checklist(items))
                self.assertEqual(1, len(problems), problems)
                self.assertIn("has %d questions, want 8 to 13" % items,
                              problems[0])
        for items in (8, 13):
            with self.subTest(items=items):
                self.assertEqual([], self.coder(checklist(items)))

    def test_a_link_that_is_not_a_rule_file_is_reported(self):
        for link, why in (
            ("/docs/rules/style/gone.md", "which is not a rule file"),
            ("/docs/style.md", "which is not a rule file"),
            ("/docs/rules/style/no-timers.md#rule-no-timers",
             "with an anchor, but a rule is a file"),
            ("docs/rules/style/no-timers.md", "with a relative path"),
        ):
            with self.subTest(link=link):
                problems = self.coder(
                    checklist(7) + "8. Is it? [r](%s)\n" % link)
                self.assertEqual(1, len(problems), problems)
                self.assertIn("links to %s, %s" % (link, why), problems[0])

    def test_a_link_on_a_later_line_of_a_question_counts(self):
        self.assertEqual([], self.coder(
            checklist(7) + "8. Is a long question\n"
            "   going on?\n   [rule](%s)\n" % CHECKLIST_RULE))

    def test_a_question_must_be_answerable_by_yes_or_no(self):
        for opening in ("Is", "Does", "Did", "Do", "Are", "Was", "Were"):
            with self.subTest(opening=opening):
                self.assertEqual([], self.coder(
                    checklist(7) + "8. %s it so? [r](%s)\n" %
                    (opening, CHECKLIST_RULE)))
        for text in ("What does it do?", "For each file, is it so?",
                     "Isolate the file.", "Done it?"):
            with self.subTest(text=text):
                problems = self.coder(
                    checklist(7) + "8. %s [r](%s)\n" % (text, CHECKLIST_RULE))
                self.assertEqual(1, len(problems), problems)
                self.assertIn("question 8 does not start with Is, Does, Did,"
                              " Do, Are, Was or Were", problems[0])

    def test_a_text_before_the_first_question_is_not_a_question(self):
        self.assertEqual([], self.coder(
            "# Title\n\nSee [the rule](/docs/gone.md).\n\n" + checklist()))

    def test_the_orchestrator_notes_must_name_the_checklist(self):
        write(self.root, "docs/plan/orchestrator.md", "# Orchestrator\n")
        problems = repo_shape.checklists(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/plan/orchestrator.md: does not name "
                      "docs/rules/checklist-orchestrator.md", problems[0])

    def test_the_orchestrator_notes_need_not_name_the_statistics_rule(self):
        # Orchestrator question 3 asks it; the notes do not restate a rule.
        write(self.root, "docs/plan/orchestrator.md",
              "# Orchestrator\ndocs/rules/checklist-orchestrator.md\n")
        self.assertEqual([], repo_shape.checklists(self.root))


class ChecklistBriefsTest(unittest.TestCase):
    """Each agent brief names the checklist of its role (plan step 25.99;
    pending, because the .claude/agents files are protected: see
    PENDING_CHECKS)."""

    BRIEFS = (
        (".claude/agents/dcfs-x.md", "coder"),
        (".opencode/agents/dcfs-x.md", "coder"),
        (".claude/agents/dcfs-judge-reviewer.md", "reviewer"),
        (".opencode/agents/dcfs-judge-reviewer.md", "reviewer"),
        # A fact-checker reports a verdict and changes nothing, as a
        # reviewer does.
        (".claude/agents/dcfs-fact-checker.md", "reviewer"),
        (".opencode/agents/dcfs-fact-checker.md", "reviewer"),
    )

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)
        add_checklists(self.root)
        for brief, role in self.BRIEFS:
            write(self.root, brief, "A brief. Run docs/rules/checklist-%s.md "
                  "at the end of work.\n" % role)
        write(self.root, ".claude/agents/dcfs-known.md",
              "Run docs/rules/checklist-coder.md before you report.\n")

    def tearDown(self):
        self.dir.cleanup()

    def test_a_good_tree_is_clean(self):
        self.assertEqual([], repo_shape.checklist_briefs(self.root))

    def test_a_brief_must_name_the_checklist_of_its_role(self):
        for brief, role in self.BRIEFS:
            with self.subTest(brief=brief):
                text = repo_shape.read(self.root, brief)
                write(self.root, brief, "A role that names no checklist.\n")
                problems = repo_shape.checklist_briefs(self.root)
                self.assertEqual(1, len(problems), problems)
                self.assertIn(
                    "%s: does not name docs/rules/checklist-%s.md" %
                    (brief, role), problems[0])
                self.assertTrue(problems[0].endswith(
                    "; see docs/rules/agents/end-of-work-checklists.md"),
                    problems[0])
                write(self.root, brief, text)

    def test_a_reviewer_brief_naming_the_coder_checklist_is_reported(self):
        write(self.root, ".claude/agents/dcfs-judge-reviewer.md",
              "docs/rules/checklist-coder.md\n")
        problems = repo_shape.checklist_briefs(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("does not name docs/rules/checklist-reviewer.md",
                      problems[0])

    def test_a_tree_with_no_brief_directory_is_clean(self):
        shutil.rmtree(os.path.join(self.root, ".opencode"))
        shutil.rmtree(os.path.join(self.root, ".claude"))
        self.assertEqual([], repo_shape.checklist_briefs(self.root))


class ResearchNotesTest(unittest.TestCase):
    """A note with a `Researched by:` line has a `Fact-checked by:` line
    naming a model of another family."""


class FollowupsShapeTest(unittest.TestCase):
    """docs/plan/followups/ holds one file per row, named by its id (F853),
    each with six fields and a trigger that is one of the forms
    tools/agents/followups.py reads, or free text."""

    HEADER = "id\tdate\towner\ttrigger\twhat\tstatus\n"
    PATH = "docs/plan/followups"
    RULE = "docs/rules/orchestrator/followups-file.md"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name
        good_tree(self.root)

    def note(self, text, name="docs/plan/notes/q.md"):
        write(self.root, name, text)

    def test_a_note_checked_by_another_family_is_clean(self):
        self.note("# Q\n\nResearched by: max/claude-sonnet-5-5#high\n"
                  "Fact-checked by: agy/gemini-3.8-flash-high\n\nBody.\n")
        self.assertEqual([], repo_shape.research_notes_fact_checked(self.root))

    def test_a_note_with_no_researcher_line_is_not_checked(self):
        self.note("# Q\n\nA survey from before the rule.\n")
        self.assertEqual([], repo_shape.research_notes_fact_checked(self.root))

    def test_a_note_with_no_fact_check_line_fails(self):
        self.note("# Q\n\nResearched by: claude-opus-5-5\n")
        problems = repo_shape.research_notes_fact_checked(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/plan/notes/q.md: has a `Researched by:` line "
                      "and no `Fact-checked by:` line", problems[0])
        self.assertIn("; see docs/rules/process/"
                      "research-notes-fact-checked.md", problems[0])

    def test_a_fact_check_by_the_same_family_fails(self):
        self.note("# Q\n\nResearched by: claude-opus-5-5\n"
                  "Fact-checked by: anthropic/claude-haiku-5-5#low\n")
        problems = repo_shape.research_notes_fact_checked(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("same model family", problems[0])

    def test_a_model_of_no_known_family_fails(self):
        self.note("# Q\n\nResearched by: claude-opus-5-5\n"
                  "Fact-checked by: mystery-9\n")
        problems = repo_shape.research_notes_fact_checked(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("mystery-9", problems[0])
        self.assertIn("family", problems[0])

    def test_the_lines_must_be_in_the_head_of_the_note(self):
        self.note("# Q\n\nResearched by: claude-opus-5-5\n" + "text\n" * 30 +
                  "Fact-checked by: gemini-3.8-flash\n")
        problems = repo_shape.research_notes_fact_checked(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("`Fact-checked by:` line", problems[0])

    def test_a_note_in_a_subdirectory_is_checked(self):
        self.note("Researched by: claude-opus-5-5\n",
                  "docs/plan/notes/set/q.md")
        problems = repo_shape.research_notes_fact_checked(self.root)
        self.assertEqual(1, len(problems), problems)

    def test_the_family_of_a_model_name(self):
        family = repo_shape.model_family
        self.assertEqual(family("claude-opus-5-5"), family("Sonnet 5.5"))
        self.assertEqual(family("max/claude-haiku-5-5#low"),
                         family("anthropic/claude-opus-5-5"))
        self.assertEqual(family("gemini-3.8-flash"),
                         family("agy/gemini-3.8-flash-high"))
        self.assertEqual(family("openai/gpt-5-codex"), family("gpt-5"))
        names = ["claude-opus-5-5", "gemini-3.8-flash", "gpt-5",
                 "opencode-go/glm-5", "opencode-go/kimi-k3", "qwen3.5-9b",
                 "deepseek-v4", "minimax-m3"]
        self.assertEqual(len(names), len({family(n) for n in names}))
        self.assertIsNone(family("mystery-9"))



    def check(self, *rows, names=None):
        """Writes each row to its file under PATH, named by its id unless
        `names` gives the names, and returns followups_shape's problems."""
        for i, row in enumerate(rows):
            name = names[i] if names else row.split("\t", 1)[0] + ".tsv"
            write(self.root, "%s/%s" % (self.PATH, name), row)
        return repo_shape.followups_shape(self.root)

    @staticmethod
    def row(id_, trigger="next foreman brief", status="open"):
        return "\t".join([id_, "2026-10-24", "orchestrator", trigger, "do it",
                          status]) + "\n"

    def test_a_tree_with_no_directory_is_clean(self):
        self.assertEqual([], repo_shape.followups_shape(self.root))

    def test_a_good_file_is_clean(self):
        self.assertEqual([], self.check(
            self.row("F1", "merged:25.71"), self.row("F2", "closed:F1"),
            self.row("F3", "date:2026-11-07"), self.row("F4"),
            self.row("F5", "merged:25.27 (the note lands)", status="")))

    def test_each_defect_is_one_problem_with_a_fix_and_the_rule(self):
        cases = {
            "seven fields": (
                [self.row("F1").replace("\topen", "\t\topen")],
                "7 fields, want 6"),

            "a malformed merged": ([self.row("F1", "merged:")], "merged:"),
            "a malformed date": (
                [self.row("F1", "date:tomorrow")], "date:"),
            "a closed naming no row": (
                [self.row("F1", "closed:F9")], "F9"),
        }
        for name, (rows, want) in cases.items():
            with self.subTest(name):
                shutil.rmtree(os.path.join(self.root, self.PATH),
                              ignore_errors=True)
                problems = self.check(*rows)
                self.assertEqual(1, len(problems), problems)
                self.assertTrue(
                    problems[0].startswith(self.PATH + "/F1.tsv: "),
                    problems[0])
                self.assertIn(want, problems[0])
                self.assertIn("; fix: ", problems[0])
                self.assertTrue(
                    problems[0].endswith("; see " + self.RULE), problems[0])

    def test_a_file_named_for_another_row_is_reported(self):
        problems = self.check(self.row("F1"), names=["F2.tsv"])
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith(self.PATH + "/F2.tsv: "),
                        problems[0])
        self.assertIn("F1", problems[0])

    def test_the_single_file_of_before_the_split_is_reported(self):
        write(self.root, "docs/plan/followups.tsv", self.HEADER)
        problems = repo_shape.followups_shape(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("F853", problems[0])


class SliceTablesTest(unittest.TestCase):
    """Every docs/plan/efforts/NAME/AGENTS.md has the slice table, unless the
    effort is in tools/repo_shape_slice_tables.txt, a list that only shrinks
    (russ asked what "Slice 4 for Dijkstra" means and nothing answered)."""

    HEADER = "| Slice | What it does | State | Row |\n|---|---|---|---|\n"
    LIST = "tools/repo_shape_slice_tables.txt"
    RULE = "docs/rules/process/slice-table.md"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name
        good_tree(self.root)

    def effort(self, name, text, listed=False):
        write(self.root, "docs/plan/efforts/%s/AGENTS.md" % name, text)
        if listed:
            with open(os.path.join(self.root, self.LIST), "a",
                      encoding="utf-8") as f:
                f.write(name + "\n")

    def test_a_tree_with_no_efforts_is_clean(self):
        self.assertEqual([], repo_shape.slice_tables(self.root))

    def test_an_effort_with_the_table_is_clean(self):
        self.effort("a", "# Effort a\n\n" + self.HEADER +
                    "| 1 | builds the thing | merged | F1 |\n")
        self.assertEqual([], repo_shape.slice_tables(self.root))

    def test_an_effort_without_the_table_is_one_problem(self):
        self.effort("a", "# Effort a\n\nno table\n")
        problems = repo_shape.slice_tables(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith(
            "docs/plan/efforts/a/AGENTS.md: "), problems[0])
        self.assertIn("slice table", problems[0])
        self.assertIn("; fix: ", problems[0])
        self.assertTrue(problems[0].endswith("; see " + self.RULE),
                        problems[0])

    def test_a_listed_effort_without_the_table_is_clean(self):
        self.effort("a", "# Effort a\n", listed=True)
        self.assertEqual([], repo_shape.slice_tables(self.root))

    def test_a_listed_effort_that_has_the_table_must_leave_the_list(self):
        self.effort("a", "# Effort a\n\n" + self.HEADER, listed=True)
        problems = repo_shape.slice_tables(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("remove", problems[0])

    def test_a_listed_effort_that_does_not_exist_is_a_problem(self):
        write(self.root, self.LIST, "gone\n")
        problems = repo_shape.slice_tables(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("gone", problems[0])

    def test_a_row_without_a_followups_id_is_a_problem(self):
        self.effort("a", "# Effort a\n\n" + self.HEADER +
                    "| 1 | builds the thing | merged | none |\n")
        problems = repo_shape.slice_tables(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("row", problems[0])

    def test_a_row_with_the_wrong_number_of_cells_is_a_problem(self):
        self.effort("a", "# Effort a\n\n" + self.HEADER +
                    "| 1 | builds the thing | F1 |\n")
        self.assertEqual(1, len(repo_shape.slice_tables(self.root)))


def row(name, sources, model, trace):
    return " | ".join((name, sources, model, trace))


class FormalModelRegistryTest(unittest.TestCase):
    """formal_model_registry: every stateful or concurrent
    component lists the model and the trace spec that cover it, or a gap with
    its reason (docs/rules/process/formal-model-everything.md)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name
        add_model_registry(self.root)

    def registry(self, *lines):
        write(self.root, MODELS_LIST,
              "# known\n" + "".join(line + "\n" for line in lines))

    def one_problem(self, *fields):
        problems = repo_shape.formal_model_registry(self.root)
        self.assertEqual(1, len(problems), problems)
        for field in (MODELS_RULE, "; fix: ") + fields:
            self.assertIn(field, problems[0])
        return problems[0]

    def test_a_listed_component_with_model_and_trace_is_clean(self):
        self.assertEqual([], repo_shape.formal_model_registry(self.root))

    def test_a_component_with_no_model_and_no_gap_is_reported(self):
        self.registry(row("gadget", "widget/main", "-", "-"))
        self.one_problem("gadget", "no model")

    def test_a_component_with_no_trace_spec_and_no_gap_is_reported(self):
        self.registry(row("gadget", "widget/main", "formal/widget.tla", "-"))
        self.one_problem("gadget", "no trace spec")

    def test_a_trace_spec_with_no_model_is_reported(self):
        self.registry(row("gadget", "widget/main", "-",
                          "formal/WidgetTrace.tla"))
        self.one_problem("gadget", "no model")

    def test_a_gap_with_a_reason_excuses_a_missing_model(self):
        self.registry(row("gadget", "widget/main", "-", "-"),
                      "gap: gadget | model in progress on another branch")
        self.assertEqual([], repo_shape.formal_model_registry(self.root))

    def test_a_gap_with_a_reason_excuses_a_missing_trace_spec(self):
        self.registry(row("gadget", "widget/main", "formal/widget.tla", "-"),
                      "gap: gadget | no recorder emits its events")
        self.assertEqual([], repo_shape.formal_model_registry(self.root))

    def test_a_gap_with_no_reason_is_reported(self):
        for gap in ("gap: gadget", "gap: gadget |", "gap: gadget |   "):
            with self.subTest(gap=gap):
                self.registry(row("gadget", "widget/main", "-", "-"), gap)
                problems = repo_shape.formal_model_registry(self.root)
                self.assertTrue(problems)
                for problem in problems:
                    self.assertIn(MODELS_RULE, problem)
                    self.assertIn("gadget", problem)
                self.assertTrue(any("reason" in p for p in problems),
                                problems)

    def test_a_gap_for_a_component_with_model_and_trace_is_stale(self):
        self.registry(GOOD_MODEL_ROW.strip(),
                      "gap: widget | model not written yet")
        self.one_problem("widget", "shrinks")

    def test_a_gap_for_an_unlisted_component_is_reported(self):
        self.registry(GOOD_MODEL_ROW.strip(), "gap: ghost | no such thing")
        self.one_problem("ghost")

    def test_a_missing_model_file_is_reported_even_with_a_gap(self):
        self.registry(row("gadget", "widget/main", "formal/gone.tla", "-"),
                      "gap: gadget | in progress")
        self.one_problem("gadget", "formal/gone.tla")

    def test_a_missing_trace_file_is_reported_even_with_a_gap(self):
        self.registry(row("gadget", "widget/main", "formal/widget.tla",
                          "formal/GoneTrace.tla"),
                      "gap: gadget | in progress")
        self.one_problem("gadget", "formal/GoneTrace.tla")

    def test_a_model_outside_formal_is_reported(self):
        write(self.root, "tools/widget.tla", tla("widget"))
        self.registry(row("gadget", "widget/main", "tools/widget.tla",
                          "formal/WidgetTrace.tla"))
        self.one_problem("gadget", "tools/widget.tla")

    def test_a_trace_spec_that_does_not_extend_the_model_is_reported(self):
        write(self.root, "formal/WidgetTrace.tla",
              tla("WidgetTrace", "other, Json"))
        self.one_problem("widget", "formal/WidgetTrace.tla", "EXTENDS")

    def test_a_comment_naming_the_model_is_not_an_extends(self):
        write(self.root, "formal/WidgetTrace.tla",
              tla("WidgetTrace", "other",
                  "(* EXTENDS widget *)\n\\* EXTENDS widget\n"))
        self.one_problem("widget", "EXTENDS")

    def test_a_trace_spec_that_extends_a_longer_name_is_reported(self):
        write(self.root, "formal/WidgetTrace.tla",
              tla("WidgetTrace", "widget_more, Json"))
        self.one_problem("widget", "EXTENDS")

    def test_a_missing_source_path_is_reported(self):
        self.registry(row("widget", "widget/main, widget/gone",
                          "formal/widget.tla", "formal/WidgetTrace.tla"))
        self.one_problem("widget", "widget/gone")

    def test_a_source_glob_that_matches_nothing_is_reported(self):
        self.registry(row("widget", "widget/none_*", "formal/widget.tla",
                          "formal/WidgetTrace.tla"))
        self.one_problem("widget", "widget/none_*")

    def test_a_source_glob_or_directory_that_matches_is_clean(self):
        write(self.root, "widget/more.cc")
        self.registry(row("widget", "widget/m*.cc, widget",
                          "formal/widget.tla", "formal/WidgetTrace.tla"))
        self.assertEqual([], repo_shape.formal_model_registry(self.root))

    def test_a_source_path_of_a_gap_is_checked_too(self):
        self.registry(row("gadget", "widget/gone", "-", "-"),
                      "gap: gadget | in progress")
        self.one_problem("gadget", "widget/gone")

    def test_a_registry_that_lists_no_component_is_no_answer(self):
        for lines in ((), ("# only a comment",), ("",)):
            with self.subTest(lines=lines):
                self.registry(*lines)
                self.one_problem("no component")

    def test_a_missing_registry_is_no_answer(self):
        os.remove(os.path.join(self.root, MODELS_LIST))
        self.one_problem(repo_shape.MODELS_LIST_PATH, "no answer")

    def test_a_component_listed_twice_is_reported(self):
        self.registry(GOOD_MODEL_ROW.strip(), GOOD_MODEL_ROW.strip())
        self.one_problem("widget", "twice")

    def test_a_malformed_row_is_reported_not_raised(self):
        self.registry(GOOD_MODEL_ROW.strip(), "gadget | widget/main",
                      "gadget | | | ")
        problems = repo_shape.formal_model_registry(self.root)
        self.assertEqual(2, len(problems), problems)
        for problem in problems:
            self.assertIn(MODELS_RULE, problem)
            self.assertIn("gadget", problem)

    def test_every_problem_names_the_rule_and_the_component(self):
        self.registry(
            row("gadget", "widget/main", "-", "-"),
            row("gizmo", "widget/gone", "formal/gone.tla", "-"),
            row("sprocket", "widget/main", "formal/widget.tla",
                "formal/GoneTrace.tla"),
            "gap: ghost | no such thing", "gap: gizmo")
        problems = repo_shape.formal_model_registry(self.root)
        self.assertGreaterEqual(len(problems), 5)
        for problem in problems:
            self.assertIn(MODELS_RULE, problem)
            self.assertTrue(any(name in problem for name in
                                ("gadget", "gizmo", "sprocket", "ghost")),
                            problem)

    def test_tla_extends_reads_only_code(self):
        self.assertEqual(
            "gate, Json", repo_shape.tla_extends(
                "(* EXTENDS no *)\n\\* EXTENDS no\nEXTENDS gate, Json\n"))
        self.assertEqual("", repo_shape.tla_extends("(* EXTENDS gate *)\n"))


class RealModelRegistryTest(unittest.TestCase):
    """The real registry lists the components the intent names."""

    REQUIRED = ("lane_sandbox", "merge_gate", "foreman", "foreman_session",
                "bazel_gate", "dcfs_protocol", "test_first")

    def test_the_required_components_are_listed(self):
        text = repo_shape.read(REAL["root"], MODELS_LIST)
        for name in self.REQUIRED:
            with self.subTest(component=name):
                self.assertRegex(text, r"(?m)^%s \|" % name)

    def test_the_gaps_have_reasons_and_name_their_evidence(self):
        text = repo_shape.read(REAL["root"], MODELS_LIST)
        gaps = re.findall(r"(?m)^gap: (\S+) \| (.+)$", text)
        self.assertTrue(gaps)
        for name, reason in gaps:
            with self.subTest(gap=name):
                self.assertGreaterEqual(len(reason.split()), 4, reason)

    def test_the_foreman_session_message_path_is_a_gap(self):
        text = repo_shape.read(REAL["root"], MODELS_LIST)
        self.assertRegex(text, r"(?m)^gap: foreman_session \|")

    def test_the_rootfs_extractor_is_not_a_component(self):
        # The lane image and its extractor are gone: the lane runs on the
        # host's root (S3), so no row or gap names them.
        text = repo_shape.read(REAL["root"], MODELS_LIST)
        self.assertNotIn("lane_rootfs", text)


class TestTierTest(unittest.TestCase):
    """explicit_test_tier: every test target declares a size and a timeout
    (docs/rules/style/test-tiers.md)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def problems(self, check, list_name, files, allow=""):
        write(self.root, "tools/" + list_name, "# known\n" + allow)
        for path, text in files.items():
            write(self.root, path, text)
        return check(self.root, tracked=sorted(files))

    def tier_problems(self, files, allow=""):
        return self.problems(repo_shape.explicit_test_tier,
                             "repo_shape_test_tiers.txt", files, allow)

    def assert_one_tier_problem(self, problems, path):
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "%s: has 1 test target(s) with no explicit size and timeout, "
            "0 known" % path, problems[0])

    def test_a_test_without_an_explicit_timeout_is_reported(self):
        # Bazel fills the timeout from the size, so only the BUILD text
        # tells whether it was set (the refusals_test_suite case).
        for call in ('sh_test(name = "a", size = "small")',
                     'py_test(name = "a", srcs = ["a.py"], size = "small")',
                     'cc_test(name = "a", timeout = "short")',
                     'tlc_test(name = "a")'):
            with self.subTest(call=call):
                self.assert_one_tier_problem(
                    self.tier_problems({"tools/BUILD.bazel": call + "\n"}),
                    "tools/BUILD.bazel")

    def test_a_test_with_a_size_and_a_timeout_is_clean(self):
        self.assertEqual([], self.tier_problems({
            "tools/BUILD.bazel": (
                'sh_test(name = "a", size = "small", timeout = "short")\n'
                'cc_library(name = "b")\n'),
            "test/BUILD": 'py_test(name = "c", size = "large", '
                          'timeout = "long")\n',
        }))

    def test_a_call_that_forwards_keywords_is_not_read(self):
        self.assertEqual([], self.tier_problems({
            "tools/BUILD.bazel": 'sh_test(name = "a", **kwargs)\n'}))

    def test_a_macro_that_sets_a_size_and_no_timeout_is_reported(self):
        self.assert_one_tier_problem(
            self.tier_problems({"test/qemu/m.bzl": (
                "def suite(name):\n"
                "    test_rule(name = name, size = \"small\")\n")}),
            "test/qemu/m.bzl")

    def test_a_bzl_call_without_a_name_declares_no_target(self):
        # A helper that builds the arguments of a test (refusals_test.bzl
        # _qemu_test(size = None)) names no target.
        self.assertEqual([], self.tier_problems({"test/qemu/m.bzl": (
            "def suite(name):\n"
            "    helper_test(size = None)\n"
            "    native.sh_test(name = name, size = \"small\","
            " timeout = \"short\")\n")}))

    def test_every_named_bzl_test_call_needs_both(self):
        for call in ("native.sh_test(name = name)",
                     "native.sh_test(name = name, timeout = \"short\")",
                     "helper_test(name = name, size = \"small\")"):
            with self.subTest(call=call):
                self.assert_one_tier_problem(
                    self.tier_problems({"test/qemu/m.bzl": (
                        "def suite(name):\n    " + call + "\n")}),
                    "test/qemu/m.bzl")

    def test_a_loop_variable_that_holds_a_test_rule_is_read_by_its_size(self):
        self.assert_one_tier_problem(
            self.tier_problems({"test/qemu/m.bzl": (
                "def suite(names):\n"
                "    for test_rule in rules:\n"
                "        test_rule(name = \"a\", size = \"small\")\n")}),
            "test/qemu/m.bzl")

    MACRO = ("def memory_test(name, target):\n"
             "    _memory_test(name = name, size = \"small\", "
             "timeout = \"short\")\n")

    def test_a_macro_that_takes_no_size_is_judged_by_its_own_test(self):
        # Passing a size to it would be an unexpected keyword, so its BUILD
        # calls are clean; the test inside it sets both.
        self.assertEqual([], self.tier_problems({
            "test/qemu/memory_test.bzl": self.MACRO,
            "test/qemu/BUILD.bazel": 'memory_test(name = "a", target = "t")\n',
        }))

    def test_the_test_inside_a_macro_that_takes_no_size_is_still_read(self):
        self.assert_one_tier_problem(
            self.tier_problems({
                "test/qemu/memory_test.bzl": (
                    "def memory_test(name, target):\n"
                    "    _memory_test(name = name, size = \"small\")\n"),
                "test/qemu/BUILD.bazel":
                    'memory_test(name = "a", target = "t")\n',
            }), "test/qemu/memory_test.bzl")

    def test_a_macro_that_takes_a_size_or_kwargs_is_read_at_the_call(self):
        for header in ("def memory_test(name, size = None):",
                       "def memory_test(name, **kwargs):"):
            with self.subTest(header=header):
                self.assert_one_tier_problem(
                    self.tier_problems({
                        "test/qemu/memory_test.bzl": (
                            header + "\n    _memory_test(name = name, "
                            "size = size, timeout = \"short\")\n"),
                        "test/qemu/BUILD.bazel": 'memory_test(name = "a")\n',
                    }), "test/qemu/BUILD.bazel")

    def test_each_call_counts_once_per_file(self):
        problems = self.tier_problems({"tools/BUILD.bazel": (
            'sh_test(name = "a", size = "small")\n'
            'sh_test(name = "b", size = "small")\n')})
        self.assertIn("has 2 test target(s)", problems[0])

    def test_a_listed_test_tier_is_accepted_stale_and_above_reported(self):
        files = {"tools/BUILD.bazel": (
            'sh_test(name = "a", size = "small")\n'
            'sh_test(name = "b", size = "small")\n')}
        self.assertEqual([], self.tier_problems(files, "tools/BUILD.bazel 2\n"))
        self.assertIn(
            "has 2 test target(s) with no explicit size and timeout, 1 known",
            self.tier_problems(files, "tools/BUILD.bazel 1\n")[0])
        problems = self.tier_problems(
            {"tools/BUILD.bazel": 'sh_test(name = "a", size = "small")\n'},
            "tools/BUILD.bazel 2\n")
        self.assertIn("lists 2 for tools/BUILD.bazel, which has 1",
                      problems[0])

    def test_a_carried_unmodified_copy_and_other_files_are_not_read(self):
        write(self.root, "tools/carried_copies.txt",
              "third_party/p/BUILD.bazel | unmodified | x | y | " +
              "0" * 64 + "\n")
        self.assertEqual([], self.tier_problems({
            "third_party/p/BUILD.bazel": 'sh_test(name = "a")\n',
            "docs/a.md": 'sh_test(name = "a")\n',
            "tools/a.py": 'sh_test(name = "a")\n',
        }))

    def test_a_build_file_that_does_not_parse_is_reported(self):
        problems = self.tier_problems({
            "tools/BUILD.bazel": "sh_test(name = \n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/BUILD.bazel: does not parse", problems[0])
        self.assertIn("see docs/rules/style/test-tiers.md", problems[0])


class EvidenceFromCapturesTest(unittest.TestCase):
    """evidence_from_captures: every `capture=PATH` fenced block in a tracked
    Markdown file under docs/ is a consecutive, byte-identical excerpt of the
    tracked capture file `PATH`
    (docs/rules/process/evidence-from-captures.md)."""

    RULE = "docs/rules/process/evidence-from-captures.md"
    CAPTURE = "docs/plan/notes/n/captures/run.txt"
    DOC = "docs/plan/notes/n.md"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name

    @staticmethod
    def capture_text(body="line one\nline two\nline three\n",
                     command="echo ok", cwd="/tmp/lane", exit_code="0",
                     date="2026-11-06T00:00:00Z", keys=None):
        fields = [("command", command), ("cwd", cwd), ("exit", exit_code),
                  ("date", date)]
        if keys is not None:
            fields = [(k, v) for k, v in fields if k in keys]
        header = "".join("%s: %s\n" % kv for kv in fields)
        return header + "---\n" + body

    @classmethod
    def fence(cls, block, info=None):
        if info is None:
            info = "capture=" + cls.CAPTURE
        return "# Note\n\n```%s\n%s```\n" % (info, block)

    def problems(self, files, tracked=None):
        for path, text in files.items():
            write(self.root, path, text)
        if tracked is None:
            tracked = sorted(files)
        return repo_shape.evidence_from_captures(self.root, tracked=tracked)

    def one_problem(self, files, *needles, tracked=None, line=3):
        problems = self.problems(files, tracked=tracked)
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(
            problems[0].startswith("%s:%d: " % (self.DOC, line)),
            problems[0])
        for needle in needles + ("; fix: ", "; see " + self.RULE):
            self.assertIn(needle, problems[0])
        return problems[0]

    def test_a_clean_quoted_block_passes(self):
        doc = (self.fence("line one\nline two\n") +
               "\n```capture=%s\nline three\n```\n" % self.CAPTURE)
        self.assertEqual([], self.problems({
            self.DOC: doc,
            self.CAPTURE: self.capture_text(),
        }))

    def test_a_bazel_build_or_query_needs_no_per_target_lines(self):
        for command in ("bazel build //tools:x", "bazel query //...",
                        "bazel info output_base",
                        "python3 -I tools/agents/bazel_gate.py bazel run //x"):
            with self.subTest(command=command):
                self.assertEqual([], self.problems({
                    self.DOC: self.fence("line one\n"),
                    self.CAPTURE: self.capture_text(command=command),
                }))

    def test_every_spelling_of_a_bazel_test_needs_per_target_lines(self):
        for command in (
                "bazel test //tools:x",
                "bazel --config=fast test //tools:x",
                "bazel --output_base /x test //tools:x",
                "bazel coverage //tools:x",
                "/usr/bin/bazel test //tools:x",
                "python3 tools/agents/bazel_gate.py bazel test //tools:x",
                "python3 -I ./tools/agents/bazel_gate.py bazel test //x"):
            with self.subTest(command=command):
                self.one_problem({
                    self.DOC: self.fence("line one\n"),
                    self.CAPTURE: self.capture_text(command=command),
                }, "PASSED, FAILED or Executed")

    def test_a_capture_must_sit_in_a_captures_directory_beside_the_doc(self):
        for doc, capture, clean in (
                ("docs/plan/notes/n.md", "docs/plan/notes/n/captures/r.txt",
                 True),
                ("docs/a/b.md", "docs/a/captures/r.txt", True),
                ("docs/plan/notes/n.md", "docs/plan/notes/captures/r.txt",
                 False),
                ("docs/plan/notes/n.md", "docs/plan/notes/n/r.txt", False),
                ("docs/plan/notes/n.md", "docs/plan/notes/m/captures/r.txt",
                 False),
                ("docs/a/b.md", "tools/captures/r.txt", False),
                ("docs/a/b.md", "docs/a/c/captures/r.txt", False)):
            with self.subTest(doc=doc, capture=capture):
                files = {doc: self.fence("line one\n",
                                         "capture=" + capture),
                         capture: self.capture_text()}
                problems = self.problems(files)
                if clean:
                    self.assertEqual([], problems)
                else:
                    self.assertEqual(1, len(problems), problems)
                    self.assertIn("captures/ directory", problems[0])

    def test_a_block_quoting_the_header_is_reported(self):
        # The header says how the capture was made; it is not output.
        for quoted in ("exit: 0\n", "command: echo ok\n---\nline one\n",
                       "---\n"):
            with self.subTest(quoted=quoted):
                self.one_problem({
                    self.DOC: self.fence(quoted),
                    self.CAPTURE: self.capture_text(),
                }, self.CAPTURE, "byte-identical")

    def test_a_header_line_that_is_not_key_value_is_reported(self):
        capture = ("command: echo ok\ncwd: /tmp/lane\nexit: 0\n"
                   "date: 2026-11-06\nnot a field\n---\nline one\n")
        self.one_problem({
            self.DOC: self.fence("line one\n"),
            self.CAPTURE: capture,
        }, self.CAPTURE, "key: value")

    def test_an_extra_header_key_is_accepted(self):
        capture = ("command: echo ok\ncwd: /tmp/lane\nexit: 0\n"
                   "date: 2026-11-06\nhost: x\n---\nline one\n")
        self.assertEqual([], self.problems({
            self.DOC: self.fence("line one\n"),
            self.CAPTURE: capture,
        }))

    def test_a_block_open_at_the_end_of_the_file_is_still_checked(self):
        capture = self.capture_text()
        self.assertEqual([], self.problems({
            self.DOC: "# Note\n\n```capture=%s\nline one\n" % self.CAPTURE,
            self.CAPTURE: capture}))
        self.one_problem({
            self.DOC: "# Note\n\n```capture=%s\nline ONE\n" % self.CAPTURE,
            self.CAPTURE: capture}, self.CAPTURE, "byte-identical")

    def test_a_tilde_fence_is_a_fence(self):
        doc = "# Note\n\n~~~capture=%s\nline one\n~~~\n" % self.CAPTURE
        self.assertEqual([], self.problems({
            self.DOC: doc, self.CAPTURE: self.capture_text()}))
        self.one_problem({
            self.DOC: doc.replace("line one", "line ONE"),
            self.CAPTURE: self.capture_text()}, self.CAPTURE, "byte-identical")

    def test_a_marker_inside_an_outer_fence_is_an_example(self):
        doc = ("# Note\n\n````markdown\n```capture=%s\nnot output\n```\n"
               "````\n" % self.CAPTURE)
        self.assertEqual([], self.problems({
            self.DOC: doc, self.CAPTURE: self.capture_text()}))

    def test_different_invalid_bytes_are_different(self):
        write(self.root, self.DOC, "")
        os.makedirs(os.path.dirname(os.path.join(self.root, self.CAPTURE)))
        head = self.capture_text(body="").encode()
        with open(os.path.join(self.root, self.CAPTURE), "wb") as f:
            f.write(head + b"bad \xff byte\n")
        with open(os.path.join(self.root, self.DOC), "wb") as f:
            f.write(("# Note\n\n```capture=%s\n" % self.CAPTURE).encode() +
                    b"bad \xfe byte\n```\n")
        problems = repo_shape.evidence_from_captures(
            self.root, tracked=[self.DOC, self.CAPTURE])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("byte-identical", problems[0])

    def test_a_retyped_line_is_reported(self):
        self.one_problem({
            self.DOC: self.fence("line one\nline TWO\n"),
            self.CAPTURE: self.capture_text(),
        }, self.CAPTURE, "byte-identical")

    def test_a_crlf_difference_is_reported(self):
        self.one_problem({
            self.DOC: self.fence("line one\nline two\n"),
            self.CAPTURE: self.capture_text(
                body="line one\r\nline two\r\nline three\r\n"),
        }, self.CAPTURE, "byte-identical")

    def test_a_block_spanning_two_non_adjacent_runs_is_reported(self):
        self.one_problem({
            self.DOC: self.fence("line one\nline three\n"),
            self.CAPTURE: self.capture_text(),
        }, self.CAPTURE, "consecutive")

    def test_a_missing_capture_is_reported(self):
        gone = "docs/plan/notes/n/captures/gone.txt"
        self.one_problem({
            self.DOC: self.fence("line one\n", "capture=" + gone),
        }, gone, "not a tracked file")

    def test_an_untracked_capture_is_reported(self):
        self.one_problem({
            self.DOC: self.fence("line one\n"),
            self.CAPTURE: self.capture_text(),
        }, self.CAPTURE, "not a tracked file", tracked=[self.DOC])

    def test_an_empty_block_is_reported(self):
        self.one_problem({
            self.DOC: self.fence(""),
            self.CAPTURE: self.capture_text(),
        }, self.CAPTURE, "empty")

    def test_a_header_missing_each_of_the_four_keys_is_reported(self):
        all_keys = ("command", "cwd", "exit", "date")
        for missing in all_keys:
            with self.subTest(missing=missing):
                kept = [k for k in all_keys if k != missing]
                self.one_problem({
                    self.DOC: self.fence("line one\n"),
                    self.CAPTURE: self.capture_text(keys=kept),
                }, self.CAPTURE, missing + ":")
        self.one_problem({
            self.DOC: self.fence("line one\n"),
            self.CAPTURE: "line one\n",
        }, self.CAPTURE, "---")

    def test_a_bazel_capture_requires_per_target_lines(self):
        commands = (
            "bazel test //tools:repo_shape_self_check_test",
            "python3 -I tools/agents/bazel_gate.py bazel test //tools:x_test",
        )
        for command in commands:
            with self.subTest(command=command):
                self.one_problem({
                    self.DOC: self.fence("INFO: Build completed\n"),
                    self.CAPTURE: self.capture_text(
                        body="INFO: Build completed\n", command=command),
                }, self.CAPTURE, "PASSED")
                self.assertEqual([], self.problems({
                    self.DOC: self.fence(
                        "//tools:x_test (cached) PASSED in 0.1s\n"),
                    self.CAPTURE: self.capture_text(
                        body="//tools:x_test (cached) PASSED in 0.1s\n",
                        command=command),
                }))

    def test_a_non_bazel_capture_needs_no_bazel_status_line(self):
        self.assertEqual([], self.problems({
            self.DOC: self.fence("M tools/repo_shape.py\n"),
            self.CAPTURE: self.capture_text(
                body="M tools/repo_shape.py\n", command="git status -s"),
        }))

    def test_an_unmarked_fence_and_an_unrelated_info_string_are_clean(self):
        doc = ("# Note\n\n```\nretyped output\n```\n\n"
               "```python\nprint('ok')\n```\n")
        self.assertEqual([], self.problems({self.DOC: doc}))

    def test_a_block_in_a_generated_page_or_carried_copy_is_skipped(self):
        write(self.root, "tools/carried_copies.txt",
              "docs/up.md | unmodified | x | y | " + "0" * 64 + "\n")
        bad = self.fence("retyped\n", "capture=docs/gone.txt")
        self.assertEqual([], self.problems({
            "docs/style.md": repo_shape.GENERATED_MARKER + " -->\n" + bad,
            "docs/up.md": bad,
            "README.md": bad,
        }))


class PythonFrozenTest(unittest.TestCase):
    """python_frozen: the Python in the repository is frozen (russ,
    2026-10-25, F187): a new .py file is a test of, or a module imported by,
    a listed one, and a new py_binary or py_library fails."""

    LIST = "tools/repo_shape_python_files.txt"
    RULE = "docs/rules/style/freeze-python.md"
    BUILD = ('py_binary(name = "a", srcs = ["a.py"])\n'
             'py_library(name = "lib", srcs = ["lib.py"])\n')

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name

    def problems(self, files, listed=("tools/a.py", "//tools:a",
                                      "//tools:lib", "tools/lib.py")):
        files = dict(files)
        files.setdefault("tools/a.py", "import lib\n")
        files.setdefault("tools/lib.py", "X = 1\n")
        files.setdefault("tools/BUILD.bazel", self.BUILD)
        write(self.root, self.LIST, "# known\n" + "".join(
            line + "\n" for line in listed))
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.python_frozen(self.root, tracked=sorted(files))

    def one(self, problems, *words):
        self.assertEqual(1, len(problems), problems)
        for word in words:
            self.assertIn(word, problems[0])
        self.assertIn("; fix: ", problems[0])
        self.assertTrue(problems[0].endswith("; see " + self.RULE),
                        problems[0])

    def test_the_listed_python_is_clean(self):
        self.assertEqual([], self.problems({}))

    def test_a_new_python_file_nothing_imports_fails(self):
        self.one(self.problems({"tools/new_tool.py": "print(1)\n"}),
                 "tools/new_tool.py", "new Python")

    def test_a_new_module_a_listed_file_imports_is_clean(self):
        self.assertEqual([], self.problems({
            "tools/a.py": "import lib\nimport helper\n",
            "tools/helper.py": "Y = 2\n"}))

    def test_a_module_imported_through_a_new_module_is_clean(self):
        self.assertEqual([], self.problems({
            "tools/a.py": "import helper\n",
            "tools/helper.py": "import deeper\n",
            "tools/deeper.py": "Z = 3\n"}))

    def test_a_new_test_of_a_listed_module_is_clean(self):
        self.assertEqual([], self.problems({
            "tools/a_test.py": "import unittest\nimport a\n"}))

    def test_a_new_test_of_nothing_listed_fails(self):
        self.one(self.problems({
            "tools/x_test.py": "import unittest\nimport x\n"}),
            "tools/x_test.py")

    def test_a_project_owned_third_party_python_file_is_counted(self):
        self.one(self.problems({
            "third_party/pin/gen.py": "x = 1\n"}), "third_party/pin/gen.py")

    def test_an_unmodified_carried_copy_is_not_counted(self):
        write(self.root, "tools/carried_copies.txt",
              "third_party/pin/setup.py | unmodified | up | v1 | 00\n")
        self.assertEqual([], self.problems({
            "third_party/pin/setup.py": "x = 1\n"}))

    def test_a_listed_tool_may_grow(self):
        self.assertEqual([], self.problems({
            "tools/a.py": "import lib\n" + "x = 1\n" * 500}))

    def test_a_new_test_helper_under_testonly_is_clean(self):
        self.assertEqual([], self.problems({
            "tools/testonly/fake_a.py": "import a\n"}))

    def test_a_new_py_binary_target_fails(self):
        self.one(self.problems({
            "tools/BUILD.bazel": self.BUILD + 'py_binary(name = "b")\n'}),
            "//tools:b", "py_binary")

    def test_a_new_py_library_target_fails(self):
        self.one(self.problems({
            "tools/BUILD.bazel": self.BUILD + 'py_library(name = "c")\n'}),
            "//tools:c", "py_library")

    def test_a_new_py_test_target_is_not_a_tool(self):
        self.assertEqual([], self.problems({
            "tools/BUILD.bazel": self.BUILD + 'py_test(name = "a_test")\n'}))

    def test_a_listed_file_that_is_gone_must_leave_the_list(self):
        self.one(self.problems({}, listed=(
            "tools/a.py", "//tools:a", "//tools:lib", "tools/lib.py",
            "tools/gone.py")), "tools/gone.py", "remove the line")

    def test_a_listed_target_that_is_gone_must_leave_the_list(self):
        self.one(self.problems({}, listed=(
            "tools/a.py", "//tools:a", "//tools:lib", "tools/lib.py",
            "//tools:gone")), "//tools:gone", "remove the line")

    def test_a_tree_with_no_list_is_reported_not_passed(self):
        write(self.root, "tools/a.py", "x = 1\n")
        problems = repo_shape.python_frozen(
            self.root, tracked=["tools/a.py"])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/repo_shape_python_files.txt: is missing",
                      problems[0])
        self.assertTrue(problems[0].endswith("; see " + self.RULE),
                        problems[0])

    def test_a_listed_line_twice_is_reported(self):
        self.one(self.problems({}, listed=(
            "tools/a.py", "//tools:a", "//tools:lib", "tools/lib.py",
            "tools/lib.py")), "tools/lib.py", "twice")

    def test_a_python_file_that_does_not_parse_is_reported(self):
        # Its imports cannot be read, so its helpers would read as new.
        self.one(self.problems({"tools/a.py": "import lib\ndef (:\n"}),
                 "tools/a.py", "does not parse")

    def test_a_build_file_that_does_not_parse_is_reported(self):
        self.one(self.problems({"tools/BUILD.bazel": "py_binary(name =\n"}),
                 "tools/BUILD.bazel", "does not parse")

    def test_a_new_file_named_like_a_stdlib_module_is_not_imported(self):
        # Matching by file stem let `docs/notes/json.py` through because a
        # listed tool imports json.
        files = {"tools/a.py": "import lib\nimport json\n"
                               "from unittest import mock\n"
                               "from typing import Any\n"}
        for path in ("docs/notes/json.py", "tools/mock.py", "tools/Any.py"):
            with self.subTest(path=path):
                self.one(self.problems({**files, path: "x = 1\n"}), path)

    def test_a_module_in_a_package_a_listed_file_imports_is_clean(self):
        for text in ("from pkg import mod\n", "import pkg.mod\n",
                     "from pkg.mod import thing\n"):
            with self.subTest(text=text):
                self.assertEqual([], self.problems({
                    "tools/a.py": "import lib\n" + text,
                    "tools/pkg/mod.py": "thing = 1\n"}))

    def test_a_relative_import_resolves_next_to_the_importer(self):
        self.assertEqual([], self.problems({
            "tools/pkg/__init__.py": "from . import mod\n",
            "tools/a.py": "import lib\nimport pkg\n",
            "tools/pkg/mod.py": "thing = 1\n"}))

    def test_a_from_import_of_a_dotted_module_allows_its_packages(self):
        # Python runs pkg/__init__.py when it imports pkg.mod, so it is
        # imported too.
        self.assertEqual([], self.problems({
            "tools/a.py": "import lib\nfrom pkg.mod import thing\n",
            "tools/pkg/__init__.py": "X = 1\n",
            "tools/pkg/mod.py": "thing = 1\n"}))

    def test_a_relative_import_looks_only_in_its_own_directory(self):
        # `from . import helper` is pkg/helper.py, not an unrelated
        # tools/helper.py above it.
        self.one(self.problems({
            "tools/a.py": "import lib\nimport pkg\n",
            "tools/pkg/__init__.py": "from . import helper\n",
            "tools/helper.py": "x = 1\n"}), "tools/helper.py")

    def test_a_relative_import_does_not_look_in_a_testonly_directory(self):
        self.one(self.problems({
            "tools/a.py": "import lib\nimport pkg\n",
            "tools/pkg/__init__.py": "from . import helper\n",
            "tools/pkg/testonly/helper.py": "x = 1\n"}),
            "tools/pkg/testonly/helper.py")

    def test_a_tool_does_not_import_from_a_testonly_directory(self):
        # Only a test has testonly/ on its path: `import json` in a tool is
        # the standard library's, not a new tools/testonly/json.py.
        self.one(self.problems({
            "tools/a.py": "import lib\nimport json\n",
            "tools/testonly/json.py": "x = 1\n"}),
            "tools/testonly/json.py")

    def test_a_new_fixture_of_a_listed_test_lets_in_only_tests(self):
        # The fixture is let in by a listed test, but it is new: what it
        # imports besides tests could be a tool.
        listed = ("tools/a.py", "//tools:a", "//tools:lib", "tools/lib.py",
                  "tools/a_test.py")
        self.one(self.problems({
            "tools/a_test.py": "import a\nimport a_fixture\n",
            "tools/testonly/a_fixture.py": "import newtool\n",
            "tools/newtool.py": "x = 1\n"}, listed=listed),
            "tools/newtool.py")

    def test_a_testonly_fixture_a_new_test_imports_is_clean(self):
        self.assertEqual([], self.problems({
            "tools/a_test.py": "import a\nimport a_fixture\n",
            "tools/testonly/a_fixture.py": "import tempfile\n"}))

    def test_a_new_test_lets_in_only_further_tests(self):
        # A new test that imports a listed file is allowed, but the
        # non-test module it also imports could be a new tool.
        self.one(self.problems({
            "tools/x_test.py": "import a\nimport newtool\n",
            "tools/newtool.py": "x = 1\n"}), "tools/newtool.py")

    def test_a_testonly_fixture_nothing_imports_fails(self):
        self.one(self.problems({
            "tools/testonly/a_fixture.py": "import tempfile\n"}),
            "tools/testonly/a_fixture.py")

    def test_a_target_whose_name_is_not_first_fails(self):
        self.one(self.problems({"tools/BUILD.bazel": self.BUILD +
            'py_library(testonly = True, name = "d", srcs = ["d.py"])\n'}),
            "//tools:d")

    def test_a_single_quoted_target_name_fails(self):
        self.one(self.problems({"tools/BUILD.bazel": self.BUILD +
                                "py_binary(name = 'e')\n"}), "//tools:e")

    def test_a_target_in_a_comment_is_not_a_target(self):
        self.assertEqual([], self.problems({"tools/BUILD.bazel": self.BUILD +
                                            '# py_binary(name = "old")\n'}))

    def test_a_native_target_in_a_bzl_macro_fails(self):
        self.one(self.problems({
            "tools/defs.bzl": 'def tool():\n'
                              '    native.py_binary(name = "f")\n'}),
            "//tools:f")

    def test_a_macro_with_no_literal_name_fails(self):
        self.one(self.problems({
            "tools/defs.bzl": "def tool(name):\n"
                              "    native.py_library(name = name)\n"}),
            "tools/defs.bzl", "py_library")


class CiteBySymbolTest(unittest.TestCase):
    """repo_line_citations: durable text cites this repository by path and
    symbol, never by line (docs/rules/style/cite-by-symbol.md)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name

    def problems(self, files, allow=""):
        write(self.root, "tools/repo_shape_line_citations.txt",
              "# known\n" + allow)
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.repo_line_citations(
            self.root, tracked=sorted(files))

    def assert_one_problem(self, problems, path):
        self.assertEqual(1, len(problems), problems)
        self.assertIn(
            "%s: has 1 line(s) citing a line of a file of this repository, "
            "0 known" % path, problems[0])
        self.assertIn("see docs/rules/style/cite-by-symbol.md", problems[0])

    TARGET = {"dcfs/backing.cc": "int x;\n", "dcfs/syscalls.h": "int y;\n"}

    def with_target(self, files):
        return {**self.TARGET, **files}

    def test_a_line_citation_is_reported_in_every_file_type(self):
        files = {
            "docs/a.md": "See `dcfs/backing.cc:123` for it.\n",
            "dcfs/a.cc": "// dcfs/backing.cc:123\n",
            "dcfs/a.h": "/* dcfs/backing.cc:123 */\n",
            "tools/a.py": "# dcfs/backing.cc:123\n",
            "tools/a.sh": "# dcfs/backing.cc:123\n",
            "tools/a.bzl": "# dcfs/backing.cc:123\n",
            "tools/BUILD.bazel": "# dcfs/backing.cc:123\n",
            "formal/a.tla": "\\* dcfs/backing.cc:123\n",
        }
        for path, text in files.items():
            with self.subTest(path=path):
                self.assert_one_problem(
                    self.problems(self.with_target({path: text})), path)

    def test_a_docstring_is_read(self):
        self.assert_one_problem(self.problems(self.with_target({
            "tools/a.py": '"""See dcfs/backing.cc:12."""\n'})), "tools/a.py")

    def test_a_dotfile_an_extensionless_file_and_a_hyphen_name_are_reported(
            self):
        # Carbon, cite2: a dotfile and a hyphenated name have no extension
        # the pattern knew, and a name with no dot has none at all.
        target = {".sample-rc": "x\n", ".sample-lint": "x\n",
                  "SAMPLE": "x\n", "test/guest/sample": "x\n"}
        for text in (".sample-rc:35", ".sample-lint:12", "SAMPLE:10",
                     "test/guest/sample:42"):
            with self.subTest(text=text):
                self.assert_one_problem(
                    self.problems({**target, "docs/a.md":
                                   "It is at " + text + ".\n"}),
                    "docs/a.md")

    def test_a_home_relative_checkout_path_is_reported(self):
        for text in ("~/Sources/dircachefs/dcfs/backing.cc:12",
                     "$HOME/Sources/dircachefs/dcfs/backing.cc:12",
                     "/home/u/Sources/dircachefs/dcfs/backing.cc:12"):
            with self.subTest(text=text):
                self.assert_one_problem(
                    self.problems(self.with_target(
                        {"docs/a.md": "See " + text + ".\n"})),
                    "docs/a.md")

    def test_a_word_and_a_time_are_not_reported(self):
        # The name must be a tracked file: `init: 42` and `12:30` are not.
        self.assertEqual([], self.problems(self.with_target({
            "docs/a.md": "At 12:30 the case:42, https://x.org/y/a.cc:3.\n"
        })))

    def test_a_range_and_a_bare_file_name_are_reported(self):
        # Knuth's c22: a rule cited a function by a bare file and a line.
        for text in ("dcfs/backing.cc:12-20", "syscalls.h:34",
                     "backing.cc:7"):
            with self.subTest(text=text):
                self.assert_one_problem(
                    self.problems(self.with_target(
                        {"docs/a.md": "It is at " + text + ".\n"})),
                    "docs/a.md")

    def test_a_hyphenated_word_after_a_number_is_not_a_range(self):
        self.assertEqual([], self.problems(self.with_target({
            "docs/a.md": "See dcfs/backing.cc:19-comments and "
                         "dcfs/backing.cc:19x.\n"})))

    def test_anchors_and_path_prefixes_are_reported(self):
        for text in ("dcfs/backing.cc#L12", "dcfs/backing.cc#L12-L20",
                     "/dcfs/backing.cc:12", "./dcfs/backing.cc:12",
                     "../dcfs/backing.cc:12", "../../dcfs/backing.cc:12",
                     "file:///home/u/Sources/dircachefs/dcfs/backing.cc#L12",
                     "file:///home/u/Sources/dircachefs/lanes/lane-3/"
                     "dcfs/backing.cc#L12",
                     "/home/u/Sources/dircachefs/dcfs/backing.cc:12"):
            with self.subTest(text=text):
                self.assert_one_problem(
                    self.problems(self.with_target(
                        {"docs/a.md": "It is at " + text + ".\n"})),
                    "docs/a.md")

    def test_text_that_only_looks_like_a_citation_is_clean(self):
        for text in ("http://localhost:8080/dcfs/backing.cc", "at 10:30",
                     "a::b", "dcfs/backing.cc#section-2", "dcfs/backing.cc:",
                     "https://example.com/x/backing.cc:12",
                     "fs/ext4/backing.cc:12"):
            with self.subTest(text=text):
                self.assertEqual([], self.problems(self.with_target(
                    {"docs/a.md": "See " + text + ".\n"})))

    def test_a_symbol_citation_is_clean(self):
        self.assertEqual([], self.problems(self.with_target({
            "docs/a.md": ("See `dcfs/backing.cc:RecordNewChild` and "
                          "dcfs/syscalls.h:setfsuid.\n")})))

    def test_files_that_are_not_ours_keep_their_lines(self):
        # An external pin (libfuse, QEMU, the kernel) is not a tracked file.
        self.assertEqual([], self.problems(self.with_target({
            "docs/a.md": ("libfuse lib/fuse_lowlevel.c:100, "
                          "fs/ext4/namei.c:1768, namei.c:5.\n")})))

    def test_a_fenced_block_and_a_string_are_clean(self):
        self.assertEqual([], self.problems(self.with_target({
            "docs/a.md": "```\ndcfs/backing.cc:123\n```\n",
            "dcfs/a.cc": 'const char* where = "dcfs/backing.cc:123";\n',
        })))

    def test_review_and_report_paths_keep_their_lines(self):
        # Church, 2026-11-06: item 3 of the rule, a review or report of one
        # commit, keeps file:line.
        exempt = ("docs/plan/review-fixes.md",
                  "docs/plan/audits/a.md",
                  "docs/plan/notes/x-2026/runs/r.md",
                  "docs/plan/notes/f1-report-2026.md",
                  "docs/plan/notes/f1-audit-2026.md",
                  "docs/plan/notes/review-f1.md")
        self.assertEqual([], self.problems(self.with_target(
            {path: "dcfs/backing.cc:123\n" for path in exempt})))

    def test_a_design_or_research_note_is_durable(self):
        for path in ("docs/plan/notes/design-2026.md", "docs/design.md",
                     "README.md"):
            with self.subTest(path=path):
                self.assert_one_problem(self.problems(self.with_target(
                    {path: "dcfs/backing.cc:123\n"})), path)

    def test_generated_pages_and_carried_copies_are_skipped(self):
        # The copy is outside third_party/, so only carried_copies.txt skips
        # it (third_party/ is skipped by its path, tested below).
        files = self.with_target({
            "docs/design.md": (
                "<!-- Generated by //tools:rules_gen from docs/rules/ -->\n"
                "dcfs/backing.cc:123\n"),
            "vendor/p/x.c": "/* dcfs/backing.cc:123 */\n",
        })
        self.assert_one_problem(self.problems(files), "vendor/p/x.c")
        write(self.root, "tools/carried_copies.txt",
              "vendor/p/x.c | unmodified | x | y | " + "0" * 64 + "\n")
        self.assertEqual([], self.problems(files))

    def test_a_capture_and_a_third_party_file_are_not_read(self):
        # Main, 2026-11-14: a capture is recorded output kept byte-exact and
        # third_party/ holds upstream's text; a stale line in them is history.
        self.assertEqual([], self.problems(self.with_target({
            "docs/plan/notes/x/captures/out.md": "dcfs/backing.cc:123\n",
            "captures/out.py": "# dcfs/backing.cc:123\n",
            "third_party/p/own.py": "# dcfs/backing.cc:123\n",
            "third_party/p/own.md": "dcfs/backing.cc:123\n",
        })))

    def test_a_citation_into_captures_and_third_party_is_read(self):
        # Our own prose that points into them is ours and is checked.
        target = {"docs/plan/notes/x/captures/out.txt": "x\n",
                  "third_party/p/up.c": "int z;\n"}
        for text in ("docs/plan/notes/x/captures/out.txt:3",
                     "third_party/p/up.c:12"):
            with self.subTest(text=text):
                self.assert_one_problem(
                    self.problems({**target, "docs/a.md": text + "\n"}),
                    "docs/a.md")

    def test_a_file_that_is_not_utf8_is_read(self):
        write(self.root, "tools/repo_shape_line_citations.txt", "# known\n")
        write(self.root, "dcfs/backing.cc", "int x;\n")
        os.makedirs(os.path.join(self.root, "docs"))
        with open(os.path.join(self.root, "docs/a.md"), "wb") as f:
            f.write(b"dcfs/backing.cc:12 \xff\n")
        self.assert_one_problem(repo_shape.repo_line_citations(
            self.root, tracked=["dcfs/backing.cc", "docs/a.md"]),
            "docs/a.md")

    def test_a_listed_count_is_accepted_stale_and_above_reported(self):
        files = self.with_target({
            "docs/a.md": "dcfs/backing.cc:1\ndcfs/backing.cc:2\n"})
        self.assertEqual([], self.problems(files, "docs/a.md 2\n"))
        self.assertIn(
            "has 2 line(s) citing a line of a file of this repository, "
            "1 known", self.problems(files, "docs/a.md 1\n")[0])
        problems = self.problems(self.with_target(
            {"docs/a.md": "dcfs/backing.cc:1\n"}), "docs/a.md 2\n")
        self.assertIn("lists 2 for docs/a.md, which has 1", problems[0])


# The shrink-only lists of the comment rules.
NEW_LISTS = ("repo_shape_step_numbers.txt", "repo_shape_comment_blocks.txt",
             "repo_shape_first_person.txt", "repo_shape_shell_files.txt",
             "repo_shape_shell_shebangs.txt", "repo_shape_model_ids.txt",
             "repo_shape_non_ascii.txt", "repo_shape_kernel_citations.txt",
             "repo_shape_test_tiers.txt", "repo_shape_line_citations.txt",
             "repo_shape_python_files.txt",
             "repo_shape_markdown_form.txt")


class CliFixture:
    """A tree every check passes, and `python3 -I tools/repo_shape.py` run
    over it (step 25.51): the setUp of the tests of the command line."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)
        add_checklists(self.root)
        write(self.root, "tools/repo_shape_bazel_clients.txt", "# none\n")
        write(self.root, "tools/repo_shape_long_lines.txt", "# known\n")
        write(self.root, "tools/repo_shape_split_spans.txt", "# known\n")
        for name in NEW_LISTS:
            write(self.root, "tools/" + name, "# known\n")
        write(self.root, "tools/licenses_allowed.txt", OURS + "\n")
        write(self.root, "tools/third_party_files.txt", "# none\n")
        write(self.root, "tools/approved_binaries.txt", "# none\n")
        write(self.root, "tools/carried_copies.txt",
              "# known\n"
              "third_party/ltp/pkg_config_stub.cc | ours | - | - | -\n")
        for path in sorted(self.files()):
            if repo_shape.spdx_wanted(path):
                with open(os.path.join(self.root, path), "r+") as f:
                    text = f.read()
                    f.seek(0)
                    f.write("# " + SPDX + "\n" + text)

    def files(self):
        for base, _, names in os.walk(self.root):
            for name in names:
                yield os.path.relpath(os.path.join(base, name), self.root)

    def tearDown(self):
        self.dir.cleanup()

    def init_git(self):
        # The fixture tree's Python tools are its own list: python_frozen is
        # tested by PythonFrozenTest, not by the trees of the other checks.
        write(self.root, "tools/repo_shape_python_files.txt", "".join(
            path + "\n" for path in sorted(self.files())
            if path.endswith(".py")))
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        subprocess.run(["git", "add", "-A"], cwd=self.root, check=True)

    def run_shape(self):
        done = subprocess.run(
            [sys.executable, "-I", repo_shape.__file__, self.root],
            capture_output=True, text=True, check=False)
        return done.returncode, done.stdout

    def run_cli(self):
        self.init_git()
        return self.run_shape()


class RepoShapeCliTest(CliFixture, unittest.TestCase):
    """`python3 -I tools/repo_shape.py` runs every check the test does,
    including the ones that read git's tracked files (step 25.51)."""

    def test_a_good_tree_exits_zero(self):
        code, out = self.run_cli()
        self.assertEqual((0, ""), (code, out))

    def test_a_stale_generated_index_fails(self):
        add_rules(self.root)
        write(self.root, "docs/rules/mechanized.md", "edited by hand\n")
        code, out = self.run_cli()
        self.assertEqual(1, code)
        self.assertIn("docs/rules/mechanized.md: is stale", out)

    def test_a_good_tree_with_rule_files_exits_zero(self):
        add_rules(self.root)
        self.assertEqual((0, ""), self.run_cli())

    def test_a_pending_check_is_not_run_by_the_cli(self):
        # waiting_loops is pending while the tree has sites it reports; when
        # it is registered this becomes "a new loop that sleeps fails".
        write(self.root, "tools/w.py",
              "# " + SPDX + "\nimport time\n\n"
              "while True:\n    time.sleep(1)\n")
        self.assertEqual((0, ""), self.run_cli())

    def test_a_brief_without_its_checklist_fails(self):
        write(self.root, ".opencode/agents/dcfs-x.md", "A role.\n")
        code, out = self.run_cli()
        self.assertEqual(1, code)
        self.assertEqual(1, len(out.splitlines()), out)
        self.assertIn(".opencode/agents/dcfs-x.md: does not name "
                      "docs/rules/checklist-coder.md", out)

    def test_a_missing_checklist_fails(self):
        # The fixture briefs name the coder checklist only, so removing the
        # reviewer's leaves the one problem line of `checklists`.
        os.remove(os.path.join(self.root, "docs/rules/checklist-reviewer.md"))
        code, out = self.run_cli()
        self.assertEqual(1, code)
        self.assertEqual(1, len(out.splitlines()), out)
        self.assertIn("docs/rules/checklist-reviewer.md: does not exist; fix: ",
                      out)
        self.assertIn("; see docs/rules/agents/end-of-work-checklists.md",
                      out)

    def test_a_new_long_line_in_a_tracked_md_file_fails(self):
        write(self.root, "docs/a.md", "word " * 17 + "\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "docs/a.md: has 1 line(s) over 80 columns, 0 known (the list "
            "tools/repo_shape_long_lines.txt does not grow); fix: wrap the "
            "long lines to 80 columns; see "
            "docs/rules/style/markdown-style.md"]),
                         (code, out.splitlines()))

    def test_an_allowlist_count_above_the_actual_fails(self):
        write(self.root, "docs/a.md", "short\n")
        write(self.root, "tools/repo_shape_long_lines.txt",
              "# known\ndocs/a.md 2\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "tools/repo_shape_long_lines.txt: lists 2 for docs/a.md, which "
            "has 0 (the list only shrinks); fix: set the count for docs/a.md "
            "to 0, or take the entry off; "
            "see docs/rules/style/markdown-style.md"]),
                         (code, out.splitlines()))

    def test_a_split_backtick_span_fails(self):
        write(self.root, "docs/a.md", "Use `foo\nbar` here.\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "docs/a.md: has 1 split code span(s), 0 known (the list "
            "tools/repo_shape_split_spans.txt does not grow); fix: join each "
            "code span onto one line; see docs/rules/style/markdown-style.md"]),
                         (code, out.splitlines()))

    def test_a_new_step_number_in_a_comment_fails(self):
        write(self.root, "dcfs/a.cc",
              "// " + SPDX + "\n// Added for step 23.2.\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "dcfs/a.cc: has 1 comment line(s) naming a plan step, 0 known "
            "(the list tools/repo_shape_step_numbers.txt does not grow); fix: "
            "delete the step number from the comment; the commit names the "
            "step; see docs/rules/style/no-step-numbers-in-comments.md"]),
                         (code, out.splitlines()))

    def test_a_new_non_ascii_character_fails(self):
        write(self.root, "dcfs/a.cc",
              "// " + SPDX + "\n// An em\u2014dash.\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "dcfs/a.cc: has 1 line(s) with a non-ASCII character, 0 known "
            "(the list tools/repo_shape_non_ascii.txt does not grow); fix: "
            "replace each with ASCII (a comment's dash is ` -- `); "
            "see docs/rules/style/ascii-only.md"]),
                         (code, out.splitlines()))

    def test_a_new_kernel_citation_by_line_fails(self):
        write(self.root, "dcfs/a.cc",
              "// " + SPDX + "\n// fs/ext4/namei.c:1768\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "dcfs/a.cc: has 1 line(s) with a kernel citation by line or a "
            "path on a developer's machine, 0 known "
            "(the list tools/repo_shape_kernel_citations.txt does not grow); "
            "fix: cite path:symbol and the kernel version (Linux vX.Y.Z), "
            "no line; never a host path; a QEMU line citation is followed "
            "by its version, written QEMU vX.Y.Z; "
            "see docs/rules/style/kernel-citation-form.md"]),
                         (code, out.splitlines()))

    def test_a_new_test_without_a_timeout_fails(self):
        write(self.root, "tools/BUILD.bazel",
              "# " + SPDX + "\n"
              'sh_test(name = "a", size = "small")\n')
        code, out = self.run_cli()
        self.assertEqual((1, [
            "tools/BUILD.bazel: has 1 test target(s) with no explicit size "
            "and timeout, 0 known (the list tools/repo_shape_test_tiers.txt "
            "does not grow); fix: set size and timeout on the test, the "
            "tier picked from its measured duration; "
            "see docs/rules/style/test-tiers.md"]),
                         (code, out.splitlines()))

    def test_a_marked_capture_block_with_a_missing_capture_fails(self):
        write(self.root, "docs/a.md",
              "# Note\n\n```capture=docs/captures/gone.txt\nout\n```\n")
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertEqual(1, len(out.splitlines()), out)
        self.assertTrue(out.startswith("docs/a.md:3: "), out)
        self.assertIn("docs/captures/gone.txt", out)
        self.assertIn("see docs/rules/process/evidence-from-captures.md", out)

    def test_a_new_line_citation_fails(self):
        write(self.root, "dcfs/a.cc",
              "// " + SPDX + "\n// See dcfs/a.cc:2\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "dcfs/a.cc: has 1 line(s) citing a line of a file of this "
            "repository, 0 known (the list "
            "tools/repo_shape_line_citations.txt does not grow); fix: cite "
            "the file and a symbol (path:Symbol, or path:heading-anchor for "
            "Markdown), not a line; see docs/rules/style/cite-by-symbol.md"]),
                         (code, out.splitlines()))

    def test_a_new_long_comment_block_fails(self):
        write(self.root, "dcfs/a.cc", "// " + SPDX + "\n\n" +
              "// c\n" * 11 + "int x;\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "dcfs/a.cc: has 1 comment block(s) over 10 lines above code, 0 "
            "known (the list tools/repo_shape_comment_blocks.txt does not "
            "grow); fix: cut the comment to the non-obvious why and move the "
            "longer reasoning to docs/design.md; "
            "see docs/rules/style/comments-length.md"]),
                         (code, out.splitlines()))

    def test_a_new_first_person_line_in_a_reference_doc_fails(self):
        write(self.root, "docs/design.md", "We do it.\n")
        code, out = self.run_cli()
        self.assertEqual((1, [
            "docs/design.md: has 1 line(s) in the first person, 0 known (the "
            "list tools/repo_shape_first_person.txt does not grow); fix: "
            "rewrite the sentence without I, we, our or us; "
            "see docs/rules/style/no-first-person-in-reference-docs.md"]),
                         (code, out.splitlines()))

    def test_an_untracked_file_that_breaks_a_rule_fails(self):
        self.init_git()
        write(self.root, "docs/untracked.md", "word " * 17 + "\n")
        code, out = self.run_shape()
        self.assertEqual((1, [
            "docs/untracked.md: has 1 line(s) over 80 columns, 0 known (the "
            "list tools/repo_shape_long_lines.txt does not grow); fix: "
            "wrap the long lines to 80 columns; see "
            "docs/rules/style/markdown-style.md"]),
                         (code, out.splitlines()))

    def test_an_ignored_file_is_skipped(self):
        write(self.root, ".gitignore", "ignored.md\n*.ignored\n")
        self.init_git()
        write(self.root, "docs/ignored.md", "word " * 17 + "\n")
        write(self.root, "docs/other.ignored", "word " * 17 + "\n")
        self.assertEqual((0, ""), self.run_shape())

    def test_an_untracked_file_without_spdx_fails(self):
        self.init_git()
        write(self.root, "dcfs/untracked.cc", "void f() {}\n")
        code, out = self.run_shape()
        self.assertEqual((1, [
            "dcfs/untracked.cc: has no SPDX-License-Identifier on line 1 "
            "(line 2 after a shebang); fix: add the header, as "
            "docs/licenses.md (step 7.8) says; see "
            "docs/rules/licenses/spdx-licenses.md"]),
                         (code, out.splitlines()))

    def test_an_untracked_binary_file_fails(self):
        self.init_git()
        with open(os.path.join(self.root, "untracked.bin"), "wb") as f:
            f.write(b"\x00\x01\x02")
        code, out = self.run_shape()
        self.assertEqual((1, [
            "untracked.bin: is a binary file (git: i/-text) and is not "
            "listed in tools/approved_binaries.txt; fix: remove it and add "
            "the artifact as a pinned Bazel external (sha256-checked, or "
            "signature-checked for an Alpine package), or ask russ to approve "
            "it and list it in tools/approved_binaries.txt; see "
            "docs/rules/style/no-binary-blobs.md"]),
                         (code, out.splitlines()))

    def test_an_ignored_binary_file_is_skipped(self):
        write(self.root, ".gitignore", "*.bin\n")
        self.init_git()
        with open(os.path.join(self.root, "untracked.bin"), "wb") as f:
            f.write(b"\x00\x01\x02")
        self.assertEqual((0, ""), self.run_shape())


GROUP = ('filegroup(name = "all_cxx_sources", srcs = glob(%s))\n')
TOOLS_BUILD = ('py_test(\n    name = "approved_macros_test",\n    data = [\n'
               '%s    ],\n)\n')


GATE_RULE = "docs/rules/process/parallelism-and-budget.md"
CLIENTS_LIST = "tools/repo_shape_bazel_clients.txt"
GATED = "python3 -I tools/agents/bazel_gate.py bazel"


def with_header(path, text):
    """`text` with the SPDX line a file of this type needs (after a shebang)."""
    comment = "//" if path.endswith((".cc", ".h")) else "#"
    lines = text.splitlines(keepends=True)
    at = 1 if lines and lines[0].startswith("#!") else 0
    return "".join(lines[:at] + [comment + " " + SPDX + "\n"] +
                   lines[at:])


class BazelThroughTheGateTest(CliFixture, unittest.TestCase):
    """bazel_through_the_gate: a script or tool of tools/, .github/, test/ or
    bench/ that runs `bazel` otherwise than through
    tools/agents/bazel_gate.py is refused, with its file and line, unless
    tools/repo_shape_bazel_clients.txt lists the file with a reason
    (docs/rules/process/parallelism-and-budget.md)."""

    def put(self, path, text):
        write(self.root, path, with_header(path, text))
        if path.endswith(".sh") and not path.startswith("test/qemu/"):
            # A fixture script outside test/qemu/ is existing shell, as far
            # as shell_in_the_tree is concerned; this class tests another rule.
            with open(os.path.join(self.root, repo_shape.SHELL_FILES_LIST_PATH),
                      "a", encoding="utf-8") as f:
                f.write(path + "\n")

    def refused(self, path, text, command, needle):
        """Writes `text` as `path` and expects the one problem, about the
        first line that holds `needle`, a call of `bazel COMMAND`."""
        self.put(path, text)
        number = 1 + next(
            i for i, line in enumerate(
                repo_shape.read(self.root, path).splitlines())
            if needle in line)
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertEqual(1, len(out.splitlines()), out)
        self.assertTrue(
            out.startswith("%s:%d: runs `bazel %s` outside the gate" %
                           (path, number, command)), out)
        for field in (GATE_RULE, "; fix: ",
                      "python3 -I tools/agents/bazel_gate.py"):
            self.assertIn(field, out)

    def clean(self, path, text):
        self.put(path, text)
        self.assertEqual((0, ""), self.run_cli())

    def test_a_plain_bazel_test_in_a_script_is_refused_with_its_line(self):
        self.refused("tools/x.sh", "#!/bin/bash\nset -e\nbazel test //x:y\n",
                     "test", "bazel test")

    def test_a_call_through_the_gate_is_clean(self):
        self.clean("tools/x.sh", "#!/bin/bash\n%s test //x:y_test\n" % GATED)

    def test_a_call_through_a_variable_that_holds_the_gate_is_clean(self):
        self.clean("tools/x.sh",
                   '#!/bin/bash\nBAZEL=(%s)\n"${BAZEL[@]}" query //x\n' %
                   GATED)

    def test_every_command_position_of_a_shell_line_is_seen(self):
        for line, command in (
                ("labels=$(bazel query //x)", "query"),
                ("cd d && bazel build //x", "build"),
                ("make || bazel info output_base", "info"),
                ("x | bazel run //x", "run"),
                ("if bazel test //x; then :; fi", "test"),
                ("exec bazel shutdown", "shutdown"),
                ("bazel --output_base=/o build //x", "build"),
                # The value of a startup option is the next word, not the
                # command (`bazel help startup_options`).
                ("bazel --output_base /o build //x", "build"),
                ("bazel --bazelrc /rc --max_idle_secs 5 test //x", "test"),
                ("bazel --batch --output_user_root /u shutdown", "shutdown"),
                ("bazelisk run //x", "run"),
                ("bazel test //x # and then", "test"),
                ('echo "$(bazel info)"', "info")):
            with self.subTest(line=line):
                self.refused("tools/x.sh", "#!/bin/bash\n%s\n" % line,
                             command, "bazel")
                os.remove(os.path.join(self.root, "tools/x.sh"))

    def test_prose_about_bazel_is_not_a_call(self):
        self.clean(
            "tools/x.sh",
            "#!/bin/bash\n# bazel test //x is what CI runs\n"
            'echo "run bazel test //x"\n'
            "echo 'bazel build //x failed'\n"
            "command -v bazel\nbazel_args=(a)\nBAZEL_TEST=1\n")

    def test_a_workflow_step_that_runs_bazel_is_refused(self):
        self.refused(".github/workflows/x.yml",
                     "jobs:\n  a:\n    steps:\n      - run: bazel run //x\n",
                     "run", "bazel")

    def test_a_line_of_a_workflow_script_block_that_runs_bazel_is_refused(self):
        self.refused(".github/workflows/x.yml",
                     "jobs:\n  a:\n    steps:\n      - run: |\n"
                     "          ls\n          bazel shutdown\n",
                     "shutdown", "bazel")

    def test_a_workflow_step_through_the_gate_is_clean(self):
        self.clean(".github/workflows/x.yml",
                   "jobs:\n  a:\n    steps:\n      - run: %s run //x\n" %
                   GATED)

    def test_a_python_argv_that_starts_with_bazel_is_refused(self):
        for text, command in (
                ('subprocess.run(["bazel", "build", "//x"])\n', "build"),
                ('subprocess.run(["bazel", *args])\n', "..."),
                ("run(['bazelisk', 'test'])\n", "test"),
                ('run(["bazel"] + rest)\n', "..."),
                ('run([bazel_bin, "shutdown"])\n', "shutdown")):
            with self.subTest(text=text):
                self.refused("tools/x.py", "import subprocess\n" + text,
                             command, "run(")
                os.remove(os.path.join(self.root, "tools/x.py"))

    def test_a_python_argv_through_the_gate_is_clean(self):
        self.clean("tools/x.py",
                   'import sys\nGATE = ["python3", "-I", "g.py", "bazel"]\n'
                   'run(GATE + ["build", "//x"])\n'
                   'run([sys.executable, "-I", "g.py", "bazel", "test"])\n'
                   '# subprocess.run(["bazel", "build"])\n')

    def test_a_cxx_argv_that_starts_with_bazel_is_refused(self):
        self.refused("tools/x.cc", 'auto argv = {"bazel", "test", "//x"};\n',
                     "test", "argv")

    def test_a_test_file_is_not_scanned(self):
        self.clean("tools/x_test.py",
                   '# a stand-in for bazel\nrun(["bazel", "test"])\n')

    def test_other_directories_are_not_scanned(self):
        self.clean("docs/x.sh", "#!/bin/bash\nbazel test //x\n")

    def test_a_listed_file_with_a_reason_is_clean(self):
        write(self.root, CLIENTS_LIST,
              "# known\ntools/x.sh | stops the idle servers of other "
              "workspaces\n")
        self.clean("tools/x.sh", "#!/bin/bash\nbazel shutdown\n")

    def test_a_listed_file_that_runs_no_bazel_is_stale(self):
        write(self.root, CLIENTS_LIST,
              "# known\ntools/x.sh | stops the idle servers\n")
        self.put("tools/x.sh", "#!/bin/bash\n%s info\n" % GATED)
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertEqual(1, len(out.splitlines()), out)
        self.assertTrue(out.startswith(CLIENTS_LIST + ": "), out)
        for field in ("tools/x.sh", "the list only shrinks", GATE_RULE):
            self.assertIn(field, out)

    def test_a_listed_file_with_no_reason_is_refused(self):
        write(self.root, CLIENTS_LIST, "# known\ntools/x.sh |\n")
        self.put("tools/x.sh", "#!/bin/bash\nbazel shutdown\n")
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertIn("tools/x.sh with no reason", out)
        self.assertIn(GATE_RULE, out)

    def test_a_file_listed_twice_is_refused(self):
        write(self.root, CLIENTS_LIST,
              "# known\ntools/x.sh | one reason here\n"
              "tools/x.sh | another reason here\n")
        self.put("tools/x.sh", "#!/bin/bash\nbazel shutdown\n")
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertIn("tools/x.sh twice", out)

    def test_a_listed_file_that_does_not_exist_is_refused(self):
        write(self.root, CLIENTS_LIST,
              "# known\ntools/gone.sh | it was deleted long ago\n")
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertIn("tools/gone.sh, which does not exist", out)

    def test_a_missing_list_is_no_answer(self):
        os.remove(os.path.join(self.root, CLIENTS_LIST))
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertIn(CLIENTS_LIST + ": is missing", out)
        self.assertIn("no answer", out)


class RealBazelClientsTest(unittest.TestCase):
    """The real list names the gate and gives every file a reason."""

    def rows(self):
        path = os.path.join(REAL["root"], CLIENTS_LIST)
        self.assertTrue(os.path.isfile(path), CLIENTS_LIST)
        text = repo_shape.read(REAL["root"], CLIENTS_LIST)
        return [tuple(part.strip() for part in line.split("|", 1))
                for line in text.splitlines()
                if line.strip() and not line.startswith("#")]

    def test_the_gate_itself_is_listed(self):
        self.assertIn("tools/agents/bazel_gate.py",
                      [path for path, _ in self.rows()])

    def test_the_list_names_nothing_but_the_gate_and_the_hook(self):
        # The clients that were on it are routed (the list only shrinks): a
        # file that runs Bazel plain again is reported by the check, not
        # added here.
        self.assertEqual(
            {"tools/agents/bazel_gate.py", "tools/agents/bash_guard.py"},
            {path for path, _ in self.rows()})

    def test_every_row_has_a_reason_of_several_words(self):
        rows = self.rows()
        self.assertTrue(rows)
        for path, reason in rows:
            with self.subTest(path=path):
                self.assertGreaterEqual(len(reason.split()), 4, reason)


class ModelIdsTest(unittest.TestCase):
    """repo_shape.model_ids: a top-level tools/agents source (not a test,
    not the chain data or the meters) names no model id: the route a job
    runs on is the one model_chain.py pick names
    (docs/rules/process/route-before-dispatch.md), except the known ones
    counted per file in tools/repo_shape_model_ids.txt, a list that only
    shrinks."""

    LIST = "tools/repo_shape_model_ids.txt"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def problems(self, files, allow=""):
        write(self.root, self.LIST, "# known\n" + allow)
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.model_ids(self.root, tracked=sorted(files))

    def test_a_clean_file_passes(self):
        self.assertEqual(
            [], self.problems({"tools/agents/x.py": "import model_chain\n"}))

    def test_a_named_model_id_fails(self):
        problems = self.problems(
            {"tools/agents/x.py": 'MODEL = "gemini-3.8-flash-medium"\n'})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/agents/x.py: has 1 model id(s), 0 known",
                      problems[0])
        self.assertIn(self.LIST, problems[0])
        self.assertIn("; fix: ", problems[0])
        self.assertIn("docs/rules/process/route-before-dispatch.md",
                      problems[0])

    def test_the_api_price_table_names_its_models(self):
        self.assertEqual(
            [], self.problems(
                {"tools/agents/api_prices.py": '"claude-opus-5-5": {}\n'}))

    def test_only_the_exact_price_table_path_is_exempt(self):
        problems = self.problems(
            {"tools/agents/api_prices_extra.py": '"claude-opus-5-5": {}\n'})
        self.assertEqual(1, len(problems), problems)

    def test_an_allowlisted_file_passes(self):
        self.assertEqual(
            [], self.problems(
                {"tools/agents/x.py": 'MODEL = "gemini-3.8-flash-medium"\n'},
                allow="tools/agents/x.py 1 | the name is the test's subject\n"
            ))

    def test_an_allowlist_count_above_the_actual_fails(self):
        problems = self.problems(
            {"tools/agents/x.py": "import model_chain\n"},
            allow="tools/agents/x.py 1 | it named one once\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/repo_shape_model_ids.txt: lists 1 for "
                      "tools/agents/x.py, which has 0 (the list only "
                      "shrinks)", problems[0])


class OneCopyOfEachLibraryTest(unittest.TestCase):
    """one_copy_of_each_library: a library linked into or loaded by what we
    build has one provider (docs/rules/style/one-copy-of-each-library.md,
    russ, 2026-10-24: "at most one copy of any library"); the pins are
    classified; the exceptions list only shrinks."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        add_one_copy(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def change(self, **paths):
        """Rewrites files: keyword `libraries`, `exceptions`, `lock`,
        `module`, `closure`, `debs`, `phases`."""
        names = {"libraries": LIBRARIES_LIST, "exceptions": ONE_COPY_LIST,
                 "lock": "MODULE.bazel.lock", "module": "MODULE.bazel",
                 "closure": "dcfs/shipped_deps.txt",
                 "debs": "third_party/debian/debs.lock",
                 "phases": "docs/plan/phases/25-x.md"}
        for key, text in paths.items():
            write(self.root, names[key], text)

    def append(self, key, text):
        path = {"libraries": LIBRARIES_LIST, "exceptions": ONE_COPY_LIST,
                "module": "MODULE.bazel"}[key]
        write(self.root, path, repo_shape.read(self.root, path) + text)

    def only(self, path, *needles):
        """The one problem, about `path`, with every needle in it and the
        rule it enforces."""
        problems = repo_shape.one_copy_of_each_library(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith(path + ": "), problems[0])
        for needle in needles + ("; fix: ", "; see " + ONE_COPY_RULE):
            self.assertIn(needle, problems[0])

    def test_a_classified_graph_with_one_copy_of_each_is_clean(self):
        self.change(libraries=ONE_COPY_FILES[LIBRARIES_LIST].replace(
            "repository:tcl | zlib | linked | bundled: Tcl's compat/zlib\n",
            ""), exceptions="# none\n")
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))

    def test_a_listed_exception_with_its_copies_is_clean(self):
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))

    def test_a_library_with_two_linked_providers_is_refused(self):
        self.change(exceptions="# none\n")
        self.only(LIBRARIES_LIST,
                  "zlib has 2 linked copies "
                  "(module:zlib@1.3.2, repository:tcl@8.6.18)")

    def test_a_second_version_is_a_second_provider(self):
        # A module the lock selects twice (multiple_version_override) is two
        # copies of one library, whatever the classification says.
        self.change(lock=one_copy_lock(
            ("zlib", "1.3.2"), ("zlib", "1.3.1"), ("sqlite3", "3.53.4")))
        self.only("MODULE.bazel.lock", "zlib", "two selected versions")

    def test_an_exception_does_not_cover_a_third_copy(self):
        self.change(lock=one_copy_lock(
            ("zlib", "1.3.2"), ("sqlite3", "3.53.4"), ("zlib-ng", "2.0.7")))
        self.append("libraries",
                    "module:zlib-ng | zlib | linked | the LLVM overlay's\n")
        self.only(ONE_COPY_LIST,
                  "zlib", "module:zlib repository:tcl",
                  "module:zlib, module:zlib-ng, repository:tcl")

    def test_a_copy_outside_the_linked_set_is_not_a_second_copy(self):
        # libstdc++ runs the prebuilt clang and libc++ is linked: one linked
        # copy of the C++ library (russ, 2026-10-24: "Linked/loaded only").
        copies = repo_shape.library_copies(self.root)
        self.assertEqual(
            {"toolchain:llvm-project": "linked",
             "toolchain-deb:gcc-12": "outside"},
            {p: universe for p, _, universe in copies["c++-stdlib"]})
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))

    def test_a_pin_with_no_row_is_refused(self):
        for key, text, pin in (
                ("lock", one_copy_lock(("zlib", "1.3.2"),
                                       ("sqlite3", "3.53.4"),
                                       ("newlib", "1.0")), "module:newlib"),
                ("module", ONE_COPY_MODULE.replace(
                    "llvm_distribution(", 'http_archive(name = "tcl2", '
                    'strip_prefix = "tcl2-1.0", url = "https://x/tcl2-1.0'
                    '.tar.gz")\nllvm_distribution('), "repository:tcl2"),
                ("module", ONE_COPY_MODULE.replace(
                    '"https://x/g/libc6_2.41-12_amd64.deb": "00",',
                    '"https://x/g/libc6_2.41-12_amd64.deb": "00",\n'
                    '"https://x/z/zlib1g_1.2.13_amd64.deb": "00",'),
                 "toolchain-deb:zlib")):
            with self.subTest(pin=pin):
                add_one_copy(self.root)
                self.change(**{key: text})
                write(self.root, "tools/sbom/debian_sources.tsv",
                      ONE_COPY_FILES["tools/sbom/debian_sources.tsv"] +
                      "zlib1g\tzlib\t1.2.13\t1.2.13\n")
                write(self.root, "tools/sbom/pins.json", ONE_COPY_PINS.replace(
                    '"repository": {', '"repository": {"tcl2": {"purl": '
                    '"pkg:generic/tcl2", "kind": "tool", "version": '
                    '"strip_prefix"}, '))
                self.only(LIBRARIES_LIST, pin + " has no row")

    def test_binary_packages_of_one_source_are_one_copy(self):
        # libc6 and libc6-dev are both glibc: one provider, one copy.
        self.change(module=ONE_COPY_MODULE.replace(
            '"https://x/g/libc6_2.41-12_amd64.deb": "00",',
            '"https://x/g/libc6_2.41-12_amd64.deb": "00",\n'
            '"https://x/g/libc6-dev_2.41-12_amd64.deb": "00",'))
        write(self.root, "tools/sbom/debian_sources.tsv",
              ONE_COPY_FILES["tools/sbom/debian_sources.tsv"] +
              "libc6-dev\tglibc\t2.41-12\t2.41-12\ttrixie\n")
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))

    def test_an_overlay_and_a_stub_are_pins_that_need_a_row(self):
        # llvm_configure lays the overlay over the llvm-raw source, and
        # new_local_repository makes a stub of a repository the overlay names:
        # neither is an http_archive, but each is a repository that could
        # carry a library.
        for call, pin in (
                (LLVM_OVERLAY_CALL, "repository:llvm-project"),
                (LLVM_STUB_CALL, "repository:llvm_zlib")):
            with self.subTest(pin=pin):
                add_one_copy(self.root)
                self.append("module", call)
                self.only(LIBRARIES_LIST, pin + " has no row")

    def test_an_overlay_and_a_stub_with_rows_are_clean(self):
        self.append("module", LLVM_OVERLAY_CALL + LLVM_STUB_CALL)
        self.append("libraries", LLVM_OVERLAY_ROWS)
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))

    def test_an_overlay_or_a_stub_that_supplies_a_library_is_refused(self):
        # Its sources are another pin's (the overlay) or nothing (a stub): a
        # library it names would be a copy no pin of MODULE.bazel accounts for.
        for call, pin, why in (
                (LLVM_OVERLAY_CALL, "repository:llvm-project", "overlay"),
                (LLVM_STUB_CALL, "repository:llvm_zlib", "stub")):
            with self.subTest(pin=pin):
                add_one_copy(self.root)
                self.append("module", call)
                self.append("libraries",
                            "%s | zlib | outside | claims a library\n" % pin)
                self.only(LIBRARIES_LIST, pin, "supplies no library", why)

    def test_a_pin_the_wildcard_covers_needs_no_row(self):
        self.change(debs="bash_5.2.15-2_amd64.deb 00\n"
                    "libc6_2.41-12_amd64.deb 00\n")
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))

    def test_an_unclassified_toolchain_runtime_pin_is_refused(self):
        write(self.root, "tools/sbom/pins.json", ONE_COPY_PINS.replace(
            '"llvm-project": {"version": "22.1.8"}',
            '"llvm-project": {"version": "22.1.8"}, '
            '"extra": {"version": "1"}'))
        self.only(LIBRARIES_LIST, "toolchain:extra has no row")

    def test_an_exception_for_a_library_with_one_copy_is_stale(self):
        self.change(libraries=ONE_COPY_FILES[LIBRARIES_LIST].replace(
            "repository:tcl | zlib | linked | bundled: Tcl's compat/zlib\n",
            ""))
        self.only(ONE_COPY_LIST, "an exception for zlib",
                  "1 linked copy", "the list only shrinks")

    def test_an_exception_for_a_library_nothing_provides_is_stale(self):
        self.append("exceptions",
                    "gone | module:gone module:other | F1 | it was removed\n")
        self.only(ONE_COPY_LIST, "an exception for gone",
                  "0 linked copies")

    def test_a_row_for_a_pin_that_is_gone_is_stale(self):
        self.append("libraries", "module:gone | gone | linked | removed\n")
        self.only(LIBRARIES_LIST, "module:gone", "no pin",
                  "the list only shrinks")

    def test_an_exception_closes_by_an_open_row_or_a_plan_step(self):
        for closes in ("F1", "25.160b"):
            with self.subTest(closes=closes):
                self.change(exceptions=ONE_COPY_FILES[ONE_COPY_LIST].replace(
                    "F1", closes))
                self.assertEqual(
                    [], repo_shape.one_copy_of_each_library(self.root))

    def test_an_exception_that_closes_by_nothing_real_is_refused(self):
        for closes, why in (("F99", "no row"), ("F2", "not open"),
                            ("25.9z", "no plan step"), ("-", "no row"),
                            ("soon", "no row")):
            with self.subTest(closes=closes):
                self.change(exceptions=ONE_COPY_FILES[ONE_COPY_LIST].replace(
                    "F1", closes))
                self.only(ONE_COPY_LIST, "zlib", closes, why)

    def test_an_exception_without_a_reason_is_refused(self):
        self.change(exceptions="# known\nzlib | module:zlib repository:tcl "
                    "| F1 |\n")
        self.only(ONE_COPY_LIST, "zlib", "no reason")

    def test_a_library_listed_twice_is_refused(self):
        self.append("exceptions",
                    "zlib | module:zlib repository:tcl | F1 | again\n")
        self.only(ONE_COPY_LIST, "zlib twice")

    def test_a_malformed_row_is_refused(self):
        for key, row, needle in (
                ("exceptions", "zlib | module:zlib | F1\n", "want 4"),
                ("libraries", "module:x | x | linked\n", "want 4"),
                ("libraries", "module:x | x | nearby | why\n", "universe"),
                ("libraries", "module:x | - | linked | why\n",
                 "a linked provider names its library"),
                ("libraries", "module:zlib | zlib | linked | twice\n",
                 "twice"),
                ("libraries", "frob:x | x | linked | why\n", "kind")):
            with self.subTest(row=row):
                add_one_copy(self.root)
                self.append(key, row)
                problems = repo_shape.one_copy_of_each_library(self.root)
                self.assertTrue(any(needle in p for p in problems), problems)

    def test_a_missing_list_is_no_answer(self):
        for path in (LIBRARIES_LIST, ONE_COPY_LIST):
            with self.subTest(path=path):
                add_one_copy(self.root)
                os.remove(os.path.join(self.root, path))
                self.only(path, "is missing", "no answer")

    def test_a_linked_dcfs_dependency_classified_outside_is_refused(self):
        self.change(libraries=ONE_COPY_FILES[LIBRARIES_LIST].replace(
            "module:sqlite3 | sqlite | linked",
            "module:sqlite3 | sqlite | outside"))
        self.only(LIBRARIES_LIST, "module:sqlite3",
                  "linked into the dcfs binaries", "dcfs/shipped_deps.txt",
                  "outside")

    def test_a_linked_dcfs_dependency_that_is_no_pin_is_refused(self):
        self.change(closure="sqlite3+\nmystery+\n")
        self.only("dcfs/shipped_deps.txt", "mystery+", "no pin")

    def test_an_http_archive_in_the_dcfs_closure_is_its_repository(self):
        self.change(closure="sqlite3+\n+http_archive+tcl\n")
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))


class OneCopyCliTest(CliFixture, unittest.TestCase):
    """`python3 -I tools/repo_shape.py` runs the check."""

    def test_a_second_copy_fails_the_command_line(self):
        write(self.root, ONE_COPY_LIST, "# none\n")
        code, out = self.run_cli()
        self.assertEqual(1, code, out)
        self.assertEqual(1, len(out.splitlines()), out)
        self.assertIn("zlib has 2 linked copies", out)
        self.assertIn("; see " + ONE_COPY_RULE, out)


class RealOneCopyTest(unittest.TestCase):
    """The real lists: every row has its reasons, and the inventory holds
    the pairs the llvm-from-source survey found (docs/plan/notes/
    llvm-from-source-2026-10-24.md, section 4)."""

    def rows(self, path):
        text = repo_shape.read(REAL["root"], path)
        return [[part.strip() for part in line.split("|")]
                for line in text.splitlines()
                if line.strip() and not line.startswith("#")]

    def test_every_exception_has_a_reason_of_several_words(self):
        rows = self.rows(ONE_COPY_LIST)
        self.assertTrue(rows)
        for library, _, _, reason in rows:
            with self.subTest(library=library):
                self.assertGreaterEqual(len(reason.split()), 4, reason)

    def test_every_classification_has_a_reason_of_several_words(self):
        rows = self.rows(LIBRARIES_LIST)
        self.assertGreater(len(rows), 50)
        for provider, _, _, why in rows:
            with self.subTest(provider=provider):
                self.assertGreaterEqual(len(why.split()), 3, why)

    def test_the_inventory_holds_the_survey_pairs_in_the_tree(self):
        copies = repo_shape.library_copies(REAL["root"])
        for library, providers in (
                ("c++-stdlib", {"toolchain:llvm-project",
                                "toolchain-deb:gcc-12"}),
                ("unwinder", {"toolchain:llvm-project",
                              "toolchain-deb:gcc-12"}),
                ("zlib", {"module:zlib", "repository:tcl",
                          "toolchain-deb:zlib"}),
                ("sqlite", {"module:sqlite3", "repository:sqlite_src"})):
            with self.subTest(library=library):
                self.assertEqual(
                    providers, {p for p, _, _ in copies[library]})

    def test_the_source_built_llvm_is_linked_beside_the_prebuilt_tools(self):
        # Support is linked into a guest test (third_party/llvm/
        # support_test.cc), so the rule applies to LLVM now (russ, 2026-10-24:
        # "if we start linking against something that we already use without
        # linking (LLVM is today's example), then the rule starts applying to
        # the dependency"); the tarball's tools stay outside.
        copies = repo_shape.library_copies(REAL["root"])
        self.assertEqual(
            {"repository:llvm-raw": "linked",
             "toolchain:llvm-project": "outside"},
            {p: u for p, _, u in copies["llvm-clang"]})

    def test_the_overlay_and_its_stubs_supply_no_library(self):
        rows = {provider: (library, universe)
                for provider, library, universe, _ in self.rows(LIBRARIES_LIST)}
        for provider in ("repository:llvm-project", "repository:llvm_zlib",
                         "repository:llvm_zstd", "repository:pfm"):
            with self.subTest(provider=provider):
                self.assertEqual(("-", "outside"), rows.get(provider))

    def test_the_prebuilt_clang_tools_are_outside_until_linked(self):
        # russ, 2026-10-24: "Linked/loaded only" (F115's scope): the
        # libraries of the prebuilt tools are outside, libc++ is linked.
        copies = repo_shape.library_copies(REAL["root"])
        universe = {p: u for p, _, u in copies["c++-stdlib"]}
        self.assertEqual("linked", universe["toolchain:llvm-project"])
        self.assertEqual("outside", universe["toolchain-deb:gcc-12"])


class ScanSourcesTest(unittest.TestCase):
    """The scan of macro definitions (//tools:approved_macros_test) reads the
    C++ of every package through its all_cxx_sources group."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)
        write(self.root, "dcfs/BUILD.bazel", GROUP % '["**/*.cc", "**/*.h"]')
        write(self.root, "tools/BUILD.bazel",
              TOOLS_BUILD % '        "//dcfs:all_cxx_sources",\n'
              '        "//bench:all_cxx_sources",\n')

    def tearDown(self):
        self.dir.cleanup()

    def test_a_covered_tree_is_good(self):
        self.assertEqual([], repo_shape.scan_covers_cxx(self.root))

    def test_a_package_without_the_group_is_reported(self):
        write(self.root, "bench/BUILD.bazel", "")
        write(self.root, "bench/b.cc")
        problems = repo_shape.scan_covers_cxx(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("bench/b.cc", problems[0])
        self.assertIn("all_cxx_sources", problems[0])

    def test_a_new_subpackage_is_reported(self):
        write(self.root, "dcfs/sub/BUILD.bazel", "")
        write(self.root, "dcfs/sub/c.h")
        problems = repo_shape.scan_covers_cxx(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/sub/c.h", problems[0])

    def test_a_subdirectory_the_glob_does_not_reach_is_reported(self):
        write(self.root, "bench/BUILD.bazel", GROUP % '["*.cc"]')
        write(self.root, "bench/inner/d.cc")
        problems = repo_shape.scan_covers_cxx(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("bench/inner/d.cc", problems[0])
        self.assertIn("**", problems[0])

    def test_a_group_the_test_does_not_read_is_reported(self):
        write(self.root, "test/qemu/BUILD.bazel", GROUP % '["*.cc"]')
        write(self.root, "test/qemu/t.cc")
        problems = repo_shape.scan_covers_cxx(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("//test/qemu:all_cxx_sources", problems[0])

    def test_a_glob_that_misses_the_extension_is_reported(self):
        write(self.root, "bench/BUILD.bazel", GROUP % '["*.cc"]')
        write(self.root, "bench/only.h")
        problems = repo_shape.scan_covers_cxx(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("bench/only.h", problems[0])
        self.assertIn("*.h", problems[0])

    def test_the_matchers_fixtures_are_not_scanned(self):
        write(self.root, "tools/style_matchers/BUILD.bazel", "")
        write(self.root, "tools/style_matchers/x_bad.cc")
        self.assertEqual([], repo_shape.scan_covers_cxx(self.root))


def eol_entry(path, binary):
    """One entry of `git ls-files -z --eol`: the index side reads `i/-text`
    for a file git treats as binary."""
    kind = "-text" if binary else "lf"
    return "i/%s w/%s attr/\t%s" % (kind, kind, path)


class ApprovedBinariesTest(unittest.TestCase):

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name

    def problems(self, entries, listed=""):
        write(self.root, "tools/approved_binaries.txt",
              "# path | approver and date | reason\n" + listed)
        return repo_shape.approved_binaries(self.root, tracked=entries)

    def test_an_unlisted_binary_is_reported(self):
        problems = self.problems([eol_entry("blob/x.bin", True)])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("blob/x.bin: is a binary file", problems[0])
        self.assertIn("docs/rules/style/no-binary-blobs.md", problems[0])

    def test_a_row_without_approver_or_reason_is_reported(self):
        for row in ("blob/x.bin\n", "blob/x.bin | |  reason\n",
                    "blob/x.bin | russ, 2026-10-21\n",
                    "blob/x.bin | russ, 2026-10-21 | \n"):
            with self.subTest(row=row):
                problems = self.problems([eol_entry("blob/x.bin", True)], row)
                self.assertEqual(1, len(problems), problems)
                self.assertIn("blob/x.bin: ", problems[0])
                self.assertIn("three non-empty fields", problems[0])
                self.assertIn("docs/rules/style/no-binary-blobs.md",
                              problems[0])

    def test_an_empty_file_and_a_symlink_do_not_count(self):
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        write(self.root, "empty", "")
        os.symlink("empty", os.path.join(self.root, "link"))
        subprocess.run(["git", "add", "empty", "link"], cwd=self.root,
                       check=True)
        write(self.root, "tools/approved_binaries.txt", "# none\n")
        self.assertEqual([], repo_shape.approved_binaries(self.root))

    def test_a_binary_is_refused_when_the_list_is_empty(self):
        problems = self.problems([eol_entry("blob/x.bin", True)], "")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("blob/x.bin: is a binary file", problems[0])

    def test_an_empty_list_and_no_binaries_pass(self):
        self.assertEqual([], self.problems([eol_entry("a.txt", False), ""]))

    def test_a_listed_binary_passes(self):
        self.assertEqual([], self.problems(
            [eol_entry("blob/x.bin", True)],
            "blob/x.bin | russ, 2026-10-21 | a fixture\n"))

    def test_a_text_file_is_not_a_binary(self):
        self.assertEqual([], self.problems([eol_entry("a.txt", False)]))

    def test_a_stale_entry_for_a_missing_file_is_reported(self):
        problems = self.problems(
            [], "gone.bin | russ, 2026-10-21 | a fixture\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("gone.bin: is listed in tools/approved_binaries.txt",
                      problems[0])

    def test_a_stale_entry_for_a_text_file_is_reported(self):
        problems = self.problems(
            [eol_entry("now.txt", False)],
            "now.txt | russ, 2026-10-21 | was a blob\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("now.txt: is listed", problems[0])

    def test_git_itself_classifies_a_real_repository(self):
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        write(self.root, "t.txt", "text\n")
        with open(os.path.join(self.root, "b.bin"), "wb") as f:
            f.write(b"\x00\x01\x02")
        subprocess.run(["git", "add", "t.txt", "b.bin"], cwd=self.root,
                       check=True)
        write(self.root, "tools/approved_binaries.txt", "# none\n")
        problems = repo_shape.approved_binaries(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("b.bin: is a binary file", problems[0])


class RuleFilesTest(unittest.TestCase):
    """The rule files under docs/rules/<topic>/ and the indexes generated
    from their front matter (plan step 25.61)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)
        add_rules(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def only(self, problems, *texts):
        self.assertEqual(1, len(problems), problems)
        for text in texts:
            self.assertIn(text, problems[0])
        self.assertIn("; fix: ", problems[0])
        self.assertTrue(problems[0].endswith(
            "; see " + repo_shape.RULE_INDEX_FILE), problems[0])

    def test_a_good_tree_has_no_rule_file_problems(self):
        for check in (repo_shape.rule_front_matter,
                      repo_shape.rule_mechanized,
                      repo_shape.rule_in_no_index,
                      repo_shape.rule_indexes_stale, repo_shape.rule_index):
            with self.subTest(check=check.__name__):
                self.assertEqual([], check(self.root))

    def test_a_tree_without_rule_files_has_no_rule_file_problems(self):
        with tempfile.TemporaryDirectory() as root:
            good_tree(root)
            for check in (repo_shape.rule_front_matter,
                          repo_shape.rule_mechanized,
                          repo_shape.rule_in_no_index,
                          repo_shape.rule_indexes_stale):
                self.assertEqual([], check(root), check.__name__)

    def test_a_rule_file_without_front_matter_is_reported(self):
        write(self.root, "docs/rules/style/bare.md", "A rule, bare.\n")
        self.only(repo_shape.rule_front_matter(self.root),
                  "docs/rules/style/bare.md: has no front matter")

    def test_a_rule_file_with_a_bad_value_is_reported(self):
        write(self.root, "docs/rules/style/no-timers.md",
              rule_file("no-timers").replace("kind: local", "kind: maybe"))
        self.only(repo_shape.rule_front_matter(self.root),
                  "docs/rules/style/no-timers.md", "kind maybe")

    def test_the_section_template_is_not_a_rule_file(self):
        self.assertEqual([], repo_shape.rule_front_matter(self.root))

    def test_a_mechanized_target_in_no_build_file_is_reported(self):
        add_rules(self.root, mechanized="//tools:no_such_test")
        self.only(repo_shape.rule_mechanized(self.root),
                  "docs/rules/style/no-timers.md: mechanized names "
                  "//tools:no_such_test, which is not a check")

    def test_a_target_name_only_in_a_comment_is_reported(self):
        write(self.root, "tools/BUILD.bazel",
              '# name = "timers_test" was removed\n'
              'py_test(\n    name = "other_test",\n)\n')
        add_rules(self.root, mechanized="//tools:timers_test")
        self.only(repo_shape.rule_mechanized(self.root),
                  "//tools:timers_test, which is not a check")

    def test_a_mechanized_target_in_a_build_file_is_accepted(self):
        write(self.root, "tools/BUILD.bazel",
              'py_test(\n    name = "timers_test",\n)\n')
        add_rules(self.root, mechanized="[//tools:timers_test]")
        self.assertEqual([], repo_shape.rule_mechanized(self.root))

    def test_a_repo_shape_check_name_is_accepted_or_reported(self):
        add_rules(self.root, mechanized="repo_shape:guest_sleeps")
        self.assertEqual([], repo_shape.rule_mechanized(self.root))
        add_rules(self.root, mechanized="repo_shape:no_such_check")
        self.only(repo_shape.rule_mechanized(self.root),
                  "repo_shape:no_such_check, which is not a check")

    def test_a_style_matcher_name_is_accepted_or_reported(self):
        write(self.root, "tools/style_matchers/banned_std.query", "match x\n")
        add_rules(self.root, mechanized="style_matcher:banned_std")
        self.assertEqual([], repo_shape.rule_mechanized(self.root))
        add_rules(self.root, mechanized="style_matcher:no_such_matcher")
        self.only(repo_shape.rule_mechanized(self.root),
                  "style_matcher:no_such_matcher, which is not a check")

    def test_a_mechanized_value_of_another_form_is_reported(self):
        add_rules(self.root, mechanized="a prose sentence")
        self.only(repo_shape.rule_mechanized(self.root),
                  "a prose sentence, which is not a check")

    def test_a_rule_that_no_topic_index_links_is_reported(self):
        write(self.root, "docs/rules/index-style.md", "- A line, no link.\n")
        self.only(repo_shape.rule_in_no_index(self.root),
                  "docs/rules/style/no-timers.md: is in no index")

    def test_the_generated_guides_do_not_count_as_an_index(self):
        write(self.root, "docs/rules/index-style.md", "- A line, no link.\n")
        text = repo_shape.read(self.root, "docs/rules/authors-guide.md")
        self.assertIn("/docs/rules/style/no-timers.md", text)
        self.assertEqual(1, len(repo_shape.rule_in_no_index(self.root)))

    def test_a_rule_a_topic_index_links_is_in_an_index(self):
        self.assertEqual([], repo_shape.rule_in_no_index(self.root))

    def test_a_generated_file_that_differs_is_reported(self):
        write(self.root, "docs/rules/mechanized.md", "edited by hand\n")
        self.only(repo_shape.rule_indexes_stale(self.root),
                  "docs/rules/mechanized.md: is stale",
                  "bazel run //tools:rules_gen -- --write")

    def test_a_generated_file_that_is_missing_is_reported(self):
        os.remove(os.path.join(self.root, "docs/rules/authors-guide.md"))
        self.only(repo_shape.rule_indexes_stale(self.root),
                  "docs/rules/authors-guide.md: is missing")

    def test_a_rule_edited_without_regenerating_is_reported(self):
        write(self.root, "docs/rules/style/no-timers.md",
              rule_file("no-timers", body="**A new rule text.**\n"))
        self.only(repo_shape.rule_indexes_stale(self.root),
                  "docs/style.md: is stale")

    def test_a_topic_index_link_to_a_rule_file_that_is_gone_is_reported(self):
        write(self.root, "docs/rules/index-style.md",
              "- Gone. [style](/docs/rules/style/gone.md)\n")
        self.only(repo_shape.rule_index(self.root),
                  "docs/rules/index-style.md: links to "
                  "docs/rules/style/gone.md, which no rule file marks")

    def test_a_rule_file_in_two_topic_indexes_is_reported(self):
        write(self.root, "docs/rules/index-style.md",
              "- Timers. [style](/docs/rules/style/no-timers.md)\n")
        write(self.root, "docs/rules/index-code.md",
              "- Timers. [style](/docs/rules/style/no-timers.md)\n")
        write(self.root, "AGENTS.md",
              "[a](docs/rules/index-style.md) [b](docs/rules/index-code.md)\n")
        self.only(repo_shape.rule_index(self.root),
                  "docs/rules/style/no-timers.md: rule no-timers is in 2 "
                  "indexes")



# Every check's messages state the problem, give one fix line and name the
# anchor of the rule they enforce (steps 25.68 and 25.68b).
# Checks that take git's list of tracked files as a keyword.
TRACKED = frozenset({"spdx_licenses", "long_lines", "split_code_spans",
                     "carried_copies", "step_numbers_in_comments",
                     "long_comment_blocks", "first_person_in_docs",
                     "rule_anchor_links", "waiting_loops",
                     "bazel_through_the_gate", "shell_in_the_tree",
                     "model_ids", "ascii_only", "kernel_citation_form",
                     "explicit_test_tier", "evidence_from_captures",
                     "repo_line_citations", "python_frozen",
                     "markdown_form"})
EOL_TRACKED = frozenset({"approved_binaries"})

# One tree change per check that makes it report at least one problem.
MUTATIONS = {
    "one_copy_of_each_library": lambda root: write(
        root, ONE_COPY_LIST, "# known\n"),
    "bazel_through_the_gate": lambda root: write(
        root, "tools/x.sh", "#!/bin/bash\nbazel test //x\n"),
    "model_ids": lambda root: write(
        root, "tools/agents/new_tool.py", 'MODEL = "gemini-3.8-flash"\n'),
    "formal_model_registry": lambda root: write(
        root, MODELS_LIST, "# known\ngadget | widget/main | - | -\n"),
    "gate_trace_timeout": lambda root: write_gate_trace_tree(
        root, timeout="short", cases=40),
    "xfstests_slow_shards": lambda root: write(
        root, "test/qemu/guest/xfstests.xfs.slow",
        "generic/344 light\ngeneric/761 heavier\n"),
    "ltp_overlay": lambda root: write_ltp_overlay(
        root,
        build_text=("cc_binary(\n"
                    '    name = "pkg_config",\n'
                    '    srcs = ["pkg_config_stub.cc"],\n'
                    ")\n"
                    "genrule(\n"
                    '    name = "configure_run",\n'
                    "    tools = [],\n"
                    '    cmd = "printf x > $$T/stub.c && '
                    '$$CC -o bin/pkg-config $$T/stub.c && '
                    './configure --host=amd64-pc-linux-gnu",\n'
                    ")\n"),
        readme_text=("# LTP\n"
                     "\n"
                     "- fcntl15 (the parent closes `fd[0]` and region "
                     "one becomes re-lockable, then closes `fd[1]` and "
                     "region two becomes re-lockable in the DUP and OPEN "
                     "cases); flock03 (a forked child).\n"),
    ),
    "third_party_readmes": lambda root: os.makedirs(
        os.path.join(root, "third_party", "bare")),
    "guest_scripts_used": lambda root: write(
        root, "test/qemu/guest/orphan.sh"),
    "guest_sleeps": lambda root: write(
        root, "test/qemu/guest/new.sh", "sleep 1\n"),
    "no_new_guest_shell": lambda root: write(root, "test/qemu/new.sh"),
    "shell_in_the_tree": lambda root: write(root, "tools/new_tool.sh"),
    "guest_shell_lines": lambda root: write(
        root, "test/qemu/guest/a.sh",
        '. "$(dirname "$0")/helper.sh"\ndisabled kernel-bug "why" check\n'
        "echo grown\n"),
    "new_guest_script_thin_glue": lambda root: write(
        root, "test/qemu/guest/new.sh", "f() {\n:\n}\n"),
    "fixed_arrays": lambda root: write(
        root, "dcfs/new.cc", "void f(int n) {\n  std::vector<int> v(n);\n}\n"),
    "absl_prefixed_status_macros": lambda root: write(
        root, "bench/new.cc", "void f() {\n  ABSL_RETURN_IF_ERROR(g());\n}\n"),
    "nodiscard_on_status": lambda root: write(
        root, "dcfs/nd.h", "[[nodiscard]] absl::Status f();\n"),
    "project_prefix": lambda root: write(
        root, "dcfs/y.h", "DcfsThing f();\n"),
    "disabled_checks_listed": lambda root: write(
        root, "test/qemu/guest/c.sh", "disabled other-bug why\n"),
    "no_test_only_comments": lambda root: write(
        root, "dcfs/t.h", "// only in tests\n"),
    "no_testonly_friends": lambda root: write(
        root, "dcfs/g.h", "friend class testonly::X;\n"),
    "rule_index": lambda root: write(
        root, "docs/design.md", '<a id="rule-orphan"></a>\n'),
    "rule_anchor_links": lambda root: write(
        root, "docs/x.md", "[a](/docs/design.md#rule-gone)\n"),
    "agent_file_attributions": lambda root: write(
        root, ".claude/agents/dcfs-x.md", "(russ, 2026-10-16: x)\n"),
    "skill_links": lambda root: write(
        root, ".claude/skills/x/SKILL.md", "[a](/docs/style.md#rule-gone)\n"),
    "agent_rule_indexes": lambda root: write(
        root, ".claude/agents/dcfs-x.md", "`docs/rules/index-gone.md`\n"),
    "spdx_licenses": lambda root: write(root, "dcfs/nospdx.cc"),
    "long_lines": lambda root: write(root, "docs/long.md", "word " * 17 + "\n"),
    "split_code_spans": lambda root: write(
        root, "docs/split.md", "a `b\nc` d\n"),
    "markdown_form": lambda root: write(
        root, "docs/form.md", "```\nx\n```\n"),
    "step_numbers_in_comments": lambda root: write(
        root, "dcfs/step.cc", "// Added for step 23.2.\n"),
    "ascii_only": lambda root: write(
        root, "dcfs/ascii.cc", "// \u2014\n"),
    "kernel_citation_form": lambda root: write(
        root, "dcfs/cite.cc", "// fs/ext4/namei.c:1768\n"),
    "explicit_test_tier": lambda root: write(
        root, "tools/BUILD.bazel", 'sh_test(name = "a", size = "small")\n'),
    "python_frozen": lambda root: write(
        root, "tools/agents/new_tool.py", "print(1)\n"),
    "evidence_from_captures": lambda root: write(
        root, "docs/x.md", "```capture=docs/gone.txt\nx\n```\n"),
    "repo_line_citations": lambda root: write(
        root, "dcfs/cite_line.cc", "// dcfs/cite_line.cc:1\n"),
    "long_comment_blocks": lambda root: write(
        root, "dcfs/block.cc", "// c\n" * 11 + "int x;\n"),
    "first_person_in_docs": lambda root: write(
        root, "docs/style.md", "We do it.\n"),
    "approved_binaries": lambda root: write(root, "blob/x.bin"),
    "carried_copies": lambda root: write(root, "tools/unlisted.c"),
    "waiting_loops": lambda root: write(
        root, "tools/loop.py", "while True:\n    time.sleep(1)\n"),
    "checklists": lambda root: (
        add_checklists(root),
        os.remove(os.path.join(root, "docs/rules/checklist-coder.md"))),
    "checklist_briefs": lambda root: write(
        root, ".claude/agents/dcfs-x.md", "A role that names no checklist.\n"),
    "research_notes_fact_checked": lambda root: write(
        root, "docs/plan/notes/q.md", "Researched by: claude-opus-5-5\n"),


    "slice_tables": lambda root: write(
        root, "docs/plan/efforts/x/AGENTS.md", "# Effort x\n"),
    "followups_shape": lambda root: write(
        root, "docs/plan/followups/F1.tsv", "F1\tonly two\n"),
    "scan_covers_cxx": lambda root: (
        write(root, "dcfs/BUILD.bazel", "cc_library(name = 'x')\n"),
        write(root, "dcfs/q.cc")),
    "rule_front_matter": lambda root: write(
        root, "docs/rules/style/bare.md", "A rule, bare.\n"),
    "rule_mechanized": lambda root: (
        add_rules(root, mechanized="//tools:no_such_test")),
    "rule_in_no_index": lambda root: (
        add_rules(root),
        write(root, "docs/rules/index-style.md", "- A line, no link.\n")),
    "rule_indexes_stale": lambda root: (
        add_rules(root),
        write(root, "docs/rules/mechanized.md", "edited by hand\n")),
    "rule_slices": lambda root: add_slices(root, 14),
    "stub_audience": lambda root: add_stubs(
        root, {"cpp-naming": ("cpp#Naming", "[]")}),
    "stub_source_anchor": lambda root: add_stubs(
        root, {"cpp-gone": ("cpp#Gone", "[author]")}),
}

HASH = hashlib.sha256(b"int main(void) { return 0; }\n").hexdigest()


def add_slices(root, rules_per_slice=1, **template):
    """A slice `tests` (template and `rules_per_slice` rule files in it) over
    the tree of add_rules, and the generated files."""
    add_rules(root)
    keys = {"applies_to": "[dcfs/**/*.cc]", "screen": "unscreened"}
    keys.update(template)
    write(root, "docs/rules/slices/_tests.md",
          "---\n" + "".join("%s: %s\n" % kv for kv in keys.items() if kv[1])
          + "---\n\nThe tests slice.\n")
    index = ["- Timers. [style 1.11](/docs/rules/style/no-timers.md)\n"]
    for number in range(rules_per_slice):
        name = "in-slice-%d" % number
        write(root, "docs/rules/style/%s.md" % name,
              rule_file(name).replace("order: 10", "order: %d" % (20 + number))
              .replace("layout: block", "layout: block\nslice: [tests]"))
        index.append("- S. [style](/docs/rules/style/%s.md)\n" % name)
    write(root, "docs/rules/index-style.md", "".join(index))
    write_generated(root)


class RuleSlicesTest(unittest.TestCase):
    """repo_shape.rule_slices (F577): every slice has a valid template and
    SLICE_RULES (1 to 13) rules; a rule's slice name with no template is
    reported by rule_front_matter."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def only(self, problems, *texts):
        self.assertEqual(1, len(problems), problems)
        for text in texts:
            self.assertIn(text, problems[0])
        self.assertIn("; fix: ", problems[0])

    def test_a_good_slice_has_no_problems(self):
        add_slices(self.root)
        self.assertEqual([], repo_shape.rule_slices(self.root))
        self.assertEqual([], repo_shape.rule_front_matter(self.root))
        self.assertEqual([], repo_shape.rule_indexes_stale(self.root))

    def test_a_tree_without_slices_has_no_problems(self):
        add_rules(self.root)
        self.assertEqual([], repo_shape.rule_slices(self.root))

    def test_the_largest_slice_is_thirteen_rules(self):
        self.assertEqual((1, 13), repo_shape.SLICE_RULES)
        add_slices(self.root, 13)
        self.assertEqual([], repo_shape.rule_slices(self.root))

    def test_a_slice_of_fourteen_rules_is_reported(self):
        add_slices(self.root, 14)
        self.only(repo_shape.rule_slices(self.root),
                  "docs/rules/slices/_tests.md: slice tests has 14 rules, "
                  "more than 13")

    def test_a_slice_of_no_rules_is_reported(self):
        add_slices(self.root, 0)
        self.only(repo_shape.rule_slices(self.root),
                  "slice tests has 0 rules, fewer than 1")

    def test_a_slice_name_with_no_template_is_reported(self):
        add_slices(self.root)
        os.remove(os.path.join(self.root, "docs/rules/slices/_tests.md"))
        self.only(repo_shape.rule_front_matter(self.root),
                  "docs/rules/style/in-slice-0.md: slice tests has no "
                  "docs/rules/slices/_tests.md")

    def test_a_template_without_applies_to_is_reported(self):
        add_slices(self.root, applies_to="")
        self.only(repo_shape.rule_slices(self.root),
                  "docs/rules/slices/_tests.md: front matter lacks "
                  "applies_to")

    def test_a_template_with_an_unknown_screen_is_reported(self):
        add_slices(self.root, screen="sampled")
        self.only(repo_shape.rule_slices(self.root),
                  "docs/rules/slices/_tests.md: screen sampled is not one "
                  "of unscreened")

    def test_a_stale_slice_file_is_reported(self):
        add_slices(self.root)
        write(self.root, "docs/rules/slices/tests.md", "by hand\n")
        self.only(repo_shape.rule_indexes_stale(self.root),
                  "docs/rules/slices/tests.md: is stale")


class ShellInTheTreeTest(unittest.TestCase):
    """repo_shape.shell_in_the_tree: docs/rules/style/cpp-over-shell.md over
    the whole tree, not only test/qemu/: a new `.sh` file, or a shell shebang
    written into any other source file (a script generated as a string in a
    Python or C++ test), is refused unless the lists name it; the lists only
    shrink."""

    RULE = "docs/rules/style/cpp-over-shell.md"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        self.put("tools/repo_shape_shell_files.txt",
                 "# known\ntools/old.sh\n")
        self.put("tools/repo_shape_shell_shebangs.txt",
                 "# known\ntools/old_test.py 2\n")
        self.put("tools/old.sh", "@!/bin/bash\necho hi\n")
        self.put("tools/old_test.py",
                 'A = "@!/bin/sh\\necho a"\nB = "@!/usr/bin/env bash\\n"\n')

    def tearDown(self):
        self.dir.cleanup()

    def put(self, path, text=""):
        """Writes a fixture file; "@!" in the text stands for a hash and a
        bang, so this test file holds no shebang literal of its own (the
        list of repo_shape_shell_shebangs.txt only shrinks)."""
        write(self.root, path, text.replace("@!", "#" + "!"))

    def check(self):
        return repo_shape.shell_in_the_tree(
            self.root, tracked=sorted(files(self.root)))

    def test_the_listed_shell_and_literals_pass(self):
        self.assertEqual([], self.check())

    def test_a_new_sh_file_is_refused_and_the_message_says_write_c_plus_plus(
            self):
        self.put("tools/new_tool.sh", "echo hi\n")
        problems = self.check()
        self.assertEqual(1, len(problems))
        self.assertIn("tools/new_tool.sh: is a new shell file", problems[0])
        self.assertIn("write it in C++", problems[0])
        self.assertTrue(problems[0].endswith("see " + self.RULE), problems[0])

    def test_a_new_sh_file_anywhere_is_refused(self):
        for path in ("a.sh", "docs/x.sh", "third_party/y/z.sh",
                     "dcfs/testonly/q.sh", ".github/ci/w.sh"):
            with self.subTest(path=path):
                self.put(path, "echo hi\n")
                self.assertEqual(1, len(self.check()), path)
                os.remove(os.path.join(self.root, path))

    def test_a_file_with_a_shell_shebang_and_no_extension_is_a_new_shell_file(
            self):
        self.put("tools/runme", "@!/usr/bin/env bash\necho hi\n")
        problems = self.check()
        self.assertEqual(1, len(problems))
        self.assertIn("tools/runme: is a new shell file", problems[0])

    def test_a_python_or_tcl_shebang_is_not_shell(self):
        self.put("tools/p", "@!/usr/bin/env python3\nprint(1)\n")
        self.put("tools/t", "@!/usr/bin/tclsh\nputs hi\n")
        self.put("tools/w", "@!/usr/bin/wish\n")
        self.assertEqual([], self.check())

    def test_the_guest_scripts_stay_with_their_own_checks(self):
        # test/qemu/ shell is counted by no_new_guest_shell and
        # guest_shell_lines; this check does not report it twice.
        self.put("test/qemu/guest/new.sh", "echo hi\n")
        self.assertEqual([], self.check())

    def test_a_shebang_written_into_a_python_string_is_refused(self):
        self.put("tools/gen_test.py",
                 'SCRIPT = "@!/bin/sh\\necho hi\\n"\n')
        problems = self.check()
        self.assertEqual(1, len(problems))
        self.assertIn("tools/gen_test.py: has 1 shell shebang literal(s), 0 "
                      "known", problems[0])
        self.assertIn("write it in C++", problems[0])
        self.assertTrue(problems[0].endswith("see " + self.RULE), problems[0])

    def test_a_shebang_written_into_cc_h_bzl_and_build_files_is_refused(self):
        texts = {
            "dcfs/x_test.cc": 'const char* k = "@!/bin/bash\\nexit 0\\n";\n',
            "dcfs/x.h": '#define S "@!/usr/bin/env sh\\n"\n',
            "tools/x.bzl": 'S = "@!/bin/dash\\n"\n',
            "tools/BUILD.bazel": 'genrule(cmd = "echo \'@!/bin/ash\' > $@")\n',
        }
        for path, text in texts.items():
            with self.subTest(path=path):
                self.put(path, text)
                problems = self.check()
                self.assertEqual(1, len(problems), (path, problems))
                self.assertIn(path, problems[0])
                os.remove(os.path.join(self.root, path))

    def test_every_shell_interpreter_spelling_is_a_literal(self):
        for literal in ("@!/bin/sh", "@!/bin/bash", "@!/usr/bin/env sh",
                        "@!/usr/bin/env bash", "@! /bin/sh", "@!/bin/dash",
                        "@!/usr/bin/env -S bash -e", "@!/bin/busybox sh",
                        "@!/bin/env bash",
                        "@!/usr/bin/env --split-string=S bash",
                        "@!/usr/bin/env /bin/bash", "@!/usr/bin/env -i sh",
                        "@!/usr/bin/env -u NAME bash",
                        "@!/usr/bin/env FOO=1 sh",
                        "@!/usr/bin/env -C dir sh", "@!/bin/busybox ash",
                        "@!/bin//sh", "@!/usr/local/c++/bin/bash",
                        "@!/usr/local/bin/bash", "@!/bin/zsh"):
            with self.subTest(literal=literal):
                self.put("tools/g_test.py", 'X = "%s\\n"\n' % literal)
                self.assertEqual(1, len(self.check()), literal)
                os.remove(os.path.join(self.root, "tools/g_test.py"))

    def test_other_interpreters_and_words_are_not_literals(self):
        self.put("tools/g_test.py",
                 'X = "@!/usr/bin/env python3"\nY = "@!/usr/bin/tclsh"\n'
                 'Z = "@!/bin/shellcheck"\nW = "@!/bin/bashful"\n')
        self.assertEqual([], self.check())

    def test_a_literal_beyond_the_listed_count_is_refused(self):
        self.put("tools/old_test.py",
                 'A = "@!/bin/sh\\n"\nB = "@!/bin/bash\\n"\n'
                 'C = "@!/bin/sh\\n"\n')
        problems = self.check()
        self.assertEqual(1, len(problems))
        self.assertIn("has 3 shell shebang literal(s), 2 known", problems[0])

    def test_the_lists_only_shrink(self):
        self.put("tools/old_test.py", 'A = "@!/bin/sh\\n"\n')
        problems = self.check()
        self.assertEqual(1, len(problems))
        self.assertIn("lists 2 for tools/old_test.py, which has 1",
                      problems[0])
        os.remove(os.path.join(self.root, "tools/old.sh"))
        problems = self.check()
        self.assertEqual(2, len(problems))
        self.assertTrue(any("lists tools/old.sh, which is gone" in p
                            for p in problems), problems)

    def test_a_shell_files_own_first_line_is_not_a_literal(self):
        # old.sh starts with a shebang and is listed; its first line is the
        # file's shebang, not a literal written into a source file. A second
        # shebang in the same file (a heredoc that writes a script) is one.
        self.assertEqual([], self.check())
        self.put("tools/old.sh",
                 "@!/bin/bash\ncat > x <<'E'\n@!/bin/sh\necho\nE\n")
        problems = self.check()
        self.assertEqual(1, len(problems))
        self.assertIn("tools/old.sh: has 1 shell shebang literal(s)",
                      problems[0])

    def test_markdown_may_show_a_shebang(self):
        self.put("docs/x.md", "```\n@!/bin/sh\n```\n")
        self.assertEqual([], self.check())

    def test_a_missing_list_gives_no_answer_not_a_pass(self):
        os.remove(os.path.join(self.root, "tools/repo_shape_shell_files.txt"))
        problems = self.check()
        self.assertTrue(problems)
        self.assertIn("repo_shape_shell_files.txt", problems[0])

    def test_shell_by_name_without_a_shebang_is_a_new_shell_file(self):
        for path in ("tools/t.sh.tpl", "tools/u.bash", "docs/v.sh"):
            with self.subTest(path=path):
                self.put(path, "echo hi\n")
                problems = self.check()
                self.assertEqual(1, len(problems), (path, problems))
                self.assertIn(path + ": is a new shell file", problems[0])
                os.remove(os.path.join(self.root, path))

    def test_a_data_file_may_quote_a_shebang(self):
        for path in ("docs/plan/notes/q.jsonl", "docs/plan/notes/q.tsv"):
            self.put(path, 'x\t"@!/bin/sh"\n')
        self.assertEqual([], self.check())

    def test_a_markdown_file_is_never_shell_even_with_a_shebang_first_line(
            self):
        self.put("docs/x.md", "@!/bin/sh\ntext\n")
        self.assertEqual([], self.check())

    def test_a_missing_shebangs_list_gives_no_answer_not_a_pass(self):
        os.remove(os.path.join(
            self.root, "tools/repo_shape_shell_shebangs.txt"))
        problems = self.check()
        self.assertTrue(problems)
        self.assertIn("repo_shape_shell_shebangs.txt", problems[0])

    def test_a_binary_file_is_skipped_not_a_crash(self):
        full = os.path.join(self.root, "tools/blob.bin")
        with open(full, "wb") as f:
            f.write(b"\xff\xfe@!/bin/sh\n\x00")
        self.assertEqual([], self.check())


class CarriedCopiesTest(unittest.TestCase):
    """Step 25.63: tools/carried_copies.txt, docs/style.md
    rule-carried-third-party."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def inventory(self, rows, files, tracked=None):
        """repo_shape.carried_copies over a fixture tree: `rows` are the
        manifest's data rows, `files` the tracked files and their text."""
        write(self.root, "tools/carried_copies.txt",
              "# path | status | upstream | pin | sha256\n" +
              "".join(row + "\n" for row in rows))
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.carried_copies(
            self.root, tracked=sorted(files) if tracked is None else tracked)

    def unmodified_row(self, path="tools/up.c", sha256=HASH):
        return ("%s | unmodified | example/up.c of github.com/x/y | "
                "commit 0123abc | %s" % (path, sha256))

    def test_a_listed_unmodified_copy_with_its_hash_passes(self):
        self.assertEqual([], self.inventory(
            [self.unmodified_row()],
            {"tools/up.c": "int main(void) { return 0; }\n"}))

    def test_an_unmodified_copy_with_one_changed_byte_fails_the_hash_check(
            self):
        problems = self.inventory(
            [self.unmodified_row()],
            {"tools/up.c": "int main(void) { return 1; }\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/up.c: is listed unmodified but its sha256 is ",
                      problems[0])
        self.assertIn("rules/style/carried-third-party.md", problems[0])

    def test_a_modified_copy_is_not_held_to_a_hash(self):
        self.assertEqual([], self.inventory(
            ["tools/up.c | modified | example/up.c of github.com/x/y | "
             "commit 0123abc | " + HASH],
            {"tools/up.c": "int main(void) { return 1; }\n"}))

    def test_a_c_file_without_a_row_is_reported(self):
        problems = self.inventory([], {"tools/new.c": "int x;\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/new.c: is a C or C++ source file with no "
                      "row in tools/carried_copies.txt", problems[0])

    def test_cxx_and_headers_under_tools_and_test_qemu_need_no_row(self):
        self.assertEqual([], self.inventory([], {
            "tools/new.cc": "int x;\n", "tools/new.h": "int x;\n",
            "test/qemu/guest/new.cc": "int x;\n",
            "test/qemu/guest/new.h": "int x;\n"}))

    def test_a_cxx_source_or_header_under_third_party_needs_a_row(self):
        problems = self.inventory(
            [], {"third_party/x/new.cc": "int x;\n",
                 "third_party/x/new.h": "int x;\n"})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("third_party/x/new.cc: is a C or C++ source file",
                      problems[0])
        self.assertIn("third_party/x/new.h: is a C or C++ source file",
                      problems[1])

    def test_a_c_file_under_test_qemu_without_a_row_is_reported(self):
        problems = self.inventory([], {"test/qemu/new.c": "int x;\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("test/qemu/new.c: is a C or C++ source file",
                      problems[0])

    def test_a_c_file_of_ours_is_listed_as_ours(self):
        self.assertEqual([], self.inventory(
            ["tools/ours.c | ours | - | - | -"], {"tools/ours.c": "int x;\n"}))

    def test_c_files_outside_the_inventoried_trees_are_not_asked_for(self):
        self.assertEqual([], self.inventory(
            [], {"dcfs/x.c": "int x;\n", "docs/x.c": "int x;\n"}))

    def test_a_row_for_a_file_that_is_gone_is_reported(self):
        problems = self.inventory([self.unmodified_row()], {})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/up.c: is listed in tools/carried_copies.txt but "
                      "is not a tracked file", problems[0])

    def test_a_row_with_an_unknown_status_is_reported(self):
        problems = self.inventory(
            ["tools/up.c | vendored | x | y | " + HASH],
            {"tools/up.c": "int x;\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("status 'vendored'", problems[0])

    def test_a_carried_row_without_its_upstream_fields_is_reported(self):
        for row in ("tools/up.c | unmodified | - | commit 0123abc | " + HASH,
                    "tools/up.c | unmodified | x | - | " + HASH,
                    "tools/up.c | modified | x | y | not-a-hash"):
            with self.subTest(row=row):
                problems = self.inventory(
                    [row], {"tools/up.c": "int main(void) { return 0; }\n"})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("tools/up.c: ", problems[0])

    def test_a_missing_manifest_is_reported(self):
        problems = repo_shape.carried_copies(self.root, tracked=[])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/carried_copies.txt: is missing", problems[0])

    def spdx_problems(self, rows, files):
        write(self.root, "tools/licenses_allowed.txt",
              "PolyForm-Noncommercial-1.0.0 | ours\n")
        write(self.root, "tools/third_party_files.txt", "# none\n")
        write(self.root, "tools/carried_copies.txt",
              "".join(row + "\n" for row in rows))
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.spdx_licenses(self.root, tracked=sorted(files))

    def test_an_unmodified_copy_is_exempt_from_the_spdx_check(self):
        self.assertEqual([], self.spdx_problems(
            [self.unmodified_row()],
            {"tools/up.c": "int main(void) { return 0; }\n"}))

    def test_a_modified_copy_gets_the_spdx_check(self):
        problems = self.spdx_problems(
            ["tools/up.c | modified | x | y | " + HASH],
            {"tools/up.c": "int main(void) { return 1; }\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/up.c: has no SPDX-License-Identifier",
                      problems[0])


class GoogleStubsTest(unittest.TestCase):
    """The stub rule files of docs/rules/google/ and the pinned Google
    guides they point into."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        good_tree(self.root)
        add_stubs(self.root, {"cpp-naming": ("cpp#Naming",
                                             "[author, style-review]")})

    def tearDown(self):
        self.dir.cleanup()

    def only(self, problems, *texts):
        self.assertEqual(1, len(problems), problems)
        for text in texts:
            self.assertIn(text, problems[0])
        self.assertIn("; fix: ", problems[0])
        self.assertTrue(problems[0].endswith(
            "; see " + repo_shape.GOOGLE_LAW_ANCHOR), problems[0])

    def test_a_good_tree_with_stubs_has_no_rule_file_problems(self):
        for check in (repo_shape.rule_front_matter,
                      repo_shape.rule_mechanized,
                      repo_shape.rule_in_no_index,
                      repo_shape.rule_indexes_stale,
                      repo_shape.stub_audience, repo_shape.rule_index):
            with self.subTest(check=check.__name__):
                self.assertEqual([], check(self.root))
        self.assertEqual([], repo_shape.stub_source_anchor(
            self.root, self.given_pinned()))

    def test_a_stub_needs_no_line_in_a_topic_index(self):
        index = repo_shape.read(self.root, "docs/rules/index-style.md")
        self.assertNotIn("cpp-naming", index)
        self.assertEqual([], repo_shape.rule_in_no_index(self.root))

    def test_a_stub_without_an_audience_is_reported(self):
        add_stubs(self.root, {"cpp-naming": ("cpp#Naming", "[]")})
        self.only(repo_shape.stub_audience(self.root),
                  "docs/rules/google/cpp-naming.md: is a stub with no "
                  "audience", "docs/rules/google/audience.tsv")

    def test_a_source_missing_from_the_pinned_copy_is_reported(self):
        add_stubs(self.root, {"cpp-gone": ("cpp#Gone", "[author]")})
        self.only(repo_shape.stub_source_anchor(self.root,
                                                self.given_pinned()),
                  "docs/rules/google/cpp-gone.md: source cpp#Gone is not a "
                  "section of the pinned copy",
                  "bazel run //tools:google_stubs -- --write")

    def test_a_source_in_a_guide_that_is_not_pinned_is_reported(self):
        add_stubs(self.root, {"cpp-naming": ("go#Naming", "[author]")})
        self.only(repo_shape.stub_source_anchor(self.root,
                                                self.given_pinned()),
                  "source go#Naming is not a section of the pinned copy")

    def test_no_pinned_copy_given_is_reported_once(self):
        add_stubs(self.root, {"cpp-naming": ("cpp#Naming", "[author]"),
                              "cpp-other": ("cpp#Other", "[author]")})
        self.only(repo_shape.stub_source_anchor(self.root),
                  "no pinned Google guides were given",
                  "--pinned-guides=DIR")

    def test_a_pinned_path_that_is_no_directory_is_reported_once(self):
        add_stubs(self.root, {"cpp-naming": ("cpp#Naming", "[author]"),
                              "cpp-other": ("cpp#Other", "[author]")})
        shutil.rmtree(os.path.join(self.root, "outbase/external"))
        self.only(repo_shape.stub_source_anchor(self.root,
                                                self.given_pinned()),
                  "the pinned Google guides path %s is not a directory" %
                  self.given_pinned(), "--pinned-guides=DIR")

    def test_an_unreadable_guide_is_reported_once_with_its_path(self):
        add_stubs(self.root, {"cpp-naming": ("cpp#Naming", "[author]"),
                              "cpp-other": ("cpp#Other", "[author]")})
        os.remove(os.path.join(self.given_pinned(), "cppguide.html"))
        self.only(repo_shape.stub_source_anchor(self.root,
                                                self.given_pinned()),
                  "the pinned guide %s cannot be read" % os.path.join(
                      self.given_pinned(), "cppguide.html"))

    def given_pinned(self):
        return os.path.join(self.root,
                            "outbase/external/+http_archive+google_styleguide")

    def test_a_given_pinned_copy_is_read_without_a_bazel_symlink(self):
        # CI run 40250280805 (job 121340451234) found no pinned guides
        # through the bazel-* symlinks: //tools:repo_shape_test failed at
        # 00:43:53, and the build completed at 00:56:45; the main checkout
        # has none either. The archive the caller has as data is handed in.
        os.remove(os.path.join(self.root, "bazel-w"))
        self.assertEqual([], repo_shape.stub_source_anchor(
            self.root, self.given_pinned()))

    def test_a_given_pinned_copy_still_verifies_every_source(self):
        add_stubs(self.root, {"cpp-gone": ("cpp#Gone", "[author]")})
        os.remove(os.path.join(self.root, "bazel-w"))
        self.only(repo_shape.stub_source_anchor(self.root,
                                                self.given_pinned()),
                  "docs/rules/google/cpp-gone.md: source cpp#Gone is not a "
                  "section of the pinned copy")

    def test_a_tree_without_stubs_needs_no_pinned_copy(self):
        with tempfile.TemporaryDirectory() as root:
            good_tree(root)
            add_rules(root)
            self.assertEqual([], repo_shape.stub_source_anchor(root))
            self.assertEqual([], repo_shape.stub_audience(root))

    def run_main(self, *args):
        """(status, output) of the command line over the stub check alone."""
        out = io.StringIO()
        with mock.patch.object(repo_shape, "CHECKS",
                               (repo_shape.stub_source_anchor,)), \
                contextlib.redirect_stdout(out):
            status = repo_shape.main(["repo_shape.py", self.root, *args])
        return status, out.getvalue()

    def test_the_command_line_reads_the_given_pinned_guides(self):
        os.remove(os.path.join(self.root, "bazel-w"))
        self.assertEqual((0, ""), self.run_main(
            "--pinned-guides=" + self.given_pinned()))

    def test_the_command_line_refuses_a_bad_anchor_in_the_given_guides(self):
        add_stubs(self.root, {"cpp-gone": ("cpp#Gone", "[author]")})
        os.remove(os.path.join(self.root, "bazel-w"))
        status, out = self.run_main("--pinned-guides=" + self.given_pinned())
        self.assertEqual(1, status)
        self.assertIn("source cpp#Gone is not a section of the pinned copy",
                      out)

    def test_the_command_line_refuses_a_missing_path_and_names_it(self):
        status, out = self.run_main("--pinned-guides=/no/such/guides")
        self.assertEqual(1, status)
        self.assertIn("/no/such/guides", out)
        self.assertIn("; fix: ", out)

    def test_the_command_line_without_the_option_is_no_answer(self):
        # add_stubs leaves a bazel-* symlink into an output base that holds
        # the guides; no walk may find them (the main checkout has none).
        status, out = self.run_main()
        self.assertEqual(1, status)
        self.assertIn("--pinned-guides", out)
        self.assertNotIn("not a section", out)

    def test_a_given_directory_without_the_guide_is_no_answer_for_it(self):
        os.remove(os.path.join(self.given_pinned(), "cppguide.html"))
        status, out = self.run_main("--pinned-guides=" + self.given_pinned())
        self.assertEqual(1, status)
        self.assertIn(os.path.join(self.given_pinned(), "cppguide.html"), out)
        self.assertNotIn("not a section", out)


REAL = {}  # the workspace, from the anchor= argument (as repo_shape_test)


def files(root):
    return [os.path.relpath(os.path.join(d, n), root)
            for d, _, names in os.walk(root) for n in names]


def names_a_rule(path, rule, message):
    """A rule anchor is a rule file, or a marker in a file."""
    text = repo_shape.read(REAL["root"], path)
    if rule:
        assert '<a id="%s"></a>' % rule in text, message
    else:
        assert text.startswith("---\n"), message
        assert re.match(r"docs/rules/[a-z]+/[a-z0-9-]+\.md$", path), message


class ErrorMessageTest(unittest.TestCase):

    def test_every_check_has_a_mutation(self):
        self.assertEqual(
            sorted(c.__name__ for c in
                   repo_shape.CHECKS + repo_shape.PENDING_CHECKS),
            sorted(MUTATIONS))

    def test_a_pending_check_is_red_on_the_real_tree_until_it_is_registered(
            self):
        # A pending check reports sites still to be resolved. The change that
        # clears the last one moves the check into CHECKS, and this test says
        # so by failing.
        self.assertTrue(repo_shape.PENDING_CHECKS)
        for check in repo_shape.PENDING_CHECKS:
            with self.subTest(check=check.__name__):
                self.assertNotEqual(
                    [], check(REAL["root"]),
                    "%s is clean: move it from PENDING_CHECKS to CHECKS" %
                    check.__name__)

    def test_a_pending_check_is_not_in_checks(self):
        self.assertEqual(
            set(), set(repo_shape.CHECKS) & set(repo_shape.PENDING_CHECKS))

    def test_every_message_gives_a_fix_and_names_a_rule_anchor(self):
        for check in repo_shape.CHECKS + repo_shape.PENDING_CHECKS:
            name = check.__name__
            with self.subTest(check=name), \
                    tempfile.TemporaryDirectory() as root:
                good_tree(root)
                write(root, "tools/licenses_allowed.txt", OURS + "\n")
                write(root, "tools/third_party_files.txt", "# known\n")
                write(root, "tools/repo_shape_long_lines.txt", "# known\n")
                write(root, "tools/repo_shape_split_spans.txt", "# known\n")
                for list_name in NEW_LISTS:
                    write(root, "tools/" + list_name, "# known\n")
                write(root, "tools/approved_binaries.txt", "# known\n")
                write(root, "tools/carried_copies.txt", "# known\n")
                write(root, CLIENTS_LIST, "# known\n")
                MUTATIONS[name](root)
                if name == "stub_source_anchor":
                    problems = check(root, os.path.join(
                        root, "outbase", "external",
                        "+http_archive+google_styleguide"))
                elif name in TRACKED:
                    problems = check(root, tracked=sorted(files(root)))
                elif name in EOL_TRACKED:
                    problems = check(root, tracked=[
                        eol_entry(p, True) for p in sorted(files(root))])
                else:
                    problems = check(root)
                self.assertTrue(problems, name)
                for problem in problems:
                    self.assertIn("; fix: ", problem)
                    match = re.search(
                        r"; see ([\w./-]+\.md)(?:#(rule-[a-z0-9-]+))?$",
                        problem)
                    self.assertIsNotNone(match, problem)
                    names_a_rule(match.group(1), match.group(2), problem)

    def test_long_line_rule_names_the_rule_of_each_file_type(self):
        cases = {
            "a.md": "docs/rules/style/markdown-style.md",
            "a.py": "docs/rules/style/python-style.md",
            "test/qemu/guest/x.sh":
                "docs/rules/style/guest-scripts-busybox-sh.md",
            "tools/x.sh": "docs/rules/style/host-scripts-bash.md",
            "BUILD.bazel": "docs/rules/style/bazel-style.md",
            "x.bzl": "docs/rules/style/bazel-style.md",
        }
        for path, anchor in cases.items():
            with self.subTest(path=path):
                self.assertEqual(anchor, repo_shape.long_line_rule(path))

    def test_every_anchor_literal_in_repo_shape_names_a_rule(self):
        with open(repo_shape.__file__, encoding="utf-8") as f:
            source = f.read()
        anchors = set(re.findall(r"[\w./-]+\.md#rule-[a-z0-9-]+", source))
        anchors |= set(re.findall(r"docs/rules/[a-z]+/[a-z0-9-]+\.md", source))
        self.assertTrue(anchors)
        for anchor in sorted(anchors):
            path, _, rule = anchor.partition("#")
            with self.subTest(anchor=anchor):
                names_a_rule(path, rule, anchor)

    def test_every_problem_call_passes_a_rule_anchor(self):
        with open(repo_shape.__file__, encoding="utf-8") as f:
            tree = ast.parse(f.read())
        calls = [node for node in ast.walk(tree)
                 if isinstance(node, ast.Call) and
                 isinstance(node.func, ast.Name) and
                 node.func.id == "problem"]
        self.assertTrue(calls)
        for call in calls:
            with self.subTest(line=call.lineno):
                self.assertEqual([], call.keywords)
                self.assertEqual(4, len(call.args))

    def test_every_problem_call_passes_a_non_empty_fix(self):
        with open(repo_shape.__file__, encoding="utf-8") as f:
            tree = ast.parse(f.read())
        calls = [node for node in ast.walk(tree)
                 if isinstance(node, ast.Call) and
                 isinstance(node.func, ast.Name) and
                 node.func.id == "problem"]
        self.assertTrue(calls)
        for call in calls:
            with self.subTest(line=call.lineno):
                self.assertGreaterEqual(len(call.args), 3)
                fix = call.args[2]
                if isinstance(fix, ast.Constant):
                    self.assertTrue(fix.value.strip())


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            REAL["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
