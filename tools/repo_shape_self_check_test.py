# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of the repository-shape rules (plan steps 26.1 and 26.13).

Fixture trees with a missing README, an unreferenced script, an unlisted
DISABLED_ check and a bare sleep: each rule must report it; a good tree
reports nothing. ErrorMessageTest checks that every check's messages give a
fix and name a rule anchor that exists in the real docs (step 25.68), and
that the anchors and fixes written in repo_shape.py itself are well formed.
"""

import ast
import hashlib
import inspect
import os
import re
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


# What an agent brief says so that checklist_briefs passes.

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
    'empty_libraries(\n    name = "llvm_zlib",\n'
    '    libraries = ["zlib-ng"],\n)\n')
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
    "third_party/debian/trixie_host.lock": "bash_5.2.15-2_amd64.deb 00\n",
    "third_party/debian/trixie_guest.lock": "bash_5.2.15-2_amd64.deb 00\n",
    "third_party/debian/trixie_python.lock": "bash_5.2.15-2_amd64.deb 00\n",
    "third_party/debian/trixie_xfstests.lock": "bash_5.2.15-2_amd64.deb 00\n",
    "third_party/debian/trixie_xfstests_build.lock": "bash_5.2.15-2_amd64.deb 00\n",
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
        "F1\t2026-11-01\tProduct\tfree text\twhat\topen\n"),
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


def limits_row(label, name, longest, build="plain"):
    """A row of GUEST_LIMITS: nine runs, a median of 4 s."""
    return '    "%s": ("%s", 9, 4.0, %s, "2026-12-19", "%s"),' % (
        label, name, longest, build)


def write_guest_limits(root, limits=None, unmeasured=None, listed=None):
    """test/qemu/guest_limits.bzl and its list, a clean pair by default:
    `limits` the rows of GUEST_LIMITS, `unmeasured` those of UNMEASURED,
    `listed` the rows of the text list."""
    limits = [limits_row("//a:fast_test", "short", 10.0)] \
        if limits is None else limits
    unmeasured = ['    "//a:new_test",'] if unmeasured is None else unmeasured
    listed = ["//a:new_test"] if listed is None else listed
    write(root, "test/qemu/guest_limits.bzl",
          "GUEST_LIMITS = {\n" + "".join(r + "\n" for r in limits) + "}\n"
          "UNMEASURED = [\n" + "".join(r + "\n" for r in unmeasured) + "]\n")
    write(root, "test/qemu/guest_limits_unmeasured.txt",
          "# known\n# shrink-only: lines\n" + "".join(r + "\n" for r in listed))


def good_tree(root):
    write(root, "third_party/pin/README.md")
    write_ltp_overlay(root, ltp_good_build(), ltp_good_readme())
    write(root, "test/qemu/BUILD.bazel",
          'qemu_test(name = "a_test", guest_script = "guest/a.sh",\n'
          '          size = "small")\n'
          'qemu_test(name = "s", guest_script = "guest/shard_%s.sh" % x,\n'
          '          size = "small")\n'
          'qemu_test(name = "l", guest_script = "guest/legacy.sh",\n'
          '          size = "small")\n'
          'XFSTESTS_SLOW_SHARDS = {"ext4": 1, "xfs": 1, "btrfs": 1}\n'
          'style_findings_here()\n')
    write(root, ".clang-tidy", "HeaderFilterRegex: '^test/qemu/'\n")
    write(root, "tools/BUILD.bazel",
          'genquery(name = "tree_check_candidates",\n'
          '         expression = "%s")\n' % repo_shape.TREE_INPUT_NAMES +
          'py_test(\n    name = "style_checks_test",\n'
          '    size = "small",\n    timeout = "short",\n'
          '    args = ["$(rootpaths //test/qemu:style_findings)"],\n'
          '    data = ["//test/qemu:style_findings"],\n)\n'
          'py_test(\n    name = "approved_macros_test",\n'
          '    size = "small",\n    timeout = "short",\n'
          '    data = [":all_cxx_sources"],\n)\n'
          'filegroup(name = "all_cxx_sources", srcs = glob(["**/*.cc", '
          '"**/*.h"]))\n')
    write(root, "test/qemu/guest/xfstests.slow", "generic/476 heavy\n")
    for fstype in ("ext4", "xfs", "btrfs"):
        write(root, "test/qemu/guest/xfstests.%s.slow" % fstype, "# empty\n")
    write_guest_limits(root)
    write(root, "test/qemu/guest/lib.sh",
          'disabled() { :; }\n'
          '# a comment about sleep 5 is not a sleep\n'
          'require_commands sleep sort\n')
    write(root, "tools/repo_shape_sleeps.txt",
          "# known\ntest/qemu/guest/legacy.sh 2 | polls a pid\n")
    write(root, "test/qemu/guest/legacy.sh", "sleep 1\n\tsleep 0.1\n")
    write(root, "tools/repo_shape_waiting_loops.txt", "# known\n")
    write(root, "tools/repo_shape_shell_absent_defaults.txt", "# known\n")
    write(root, "tools/repo_shape_fixed_arrays.txt",
          "# known\ndcfs/known.cc 1 | a fixture reason\n")
    write(root, "dcfs/known.cc",
          "void f(int n) {\n  std::vector<int> v(n);\n}\n")
    write(root, "tools/repo_shape_absl_macros.txt", "# known\n")
    write(root, "tools/repo_shape_filesystem_choices.txt", "# known\n")
    write(root, "tools/repo_shape_errno.txt", "# known\n")
    write(root, "tools/repo_shape_unseeded.txt", "# known\n")
    write(root, "test/qemu/guest/init")
    write(root, "tools/repo_shape_guest_shell.txt",
          "# known\ntest/qemu/guest/lib.sh\ntest/qemu/guest/legacy.sh\n"
          "test/qemu/guest/a.sh\ntest/qemu/guest/helper.sh\n"
          "test/qemu/guest/shard_one.sh\ntest/qemu/wrapper_test.sh\n")
    write(root, "tools/repo_shape_guest_shell_lines.txt",
          "# known\n"
          "test/qemu/guest/lib.sh 2\n"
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
    write(root, "docs/limitations.md",
          "# Limitations\n\n- the `kernel-bug` check.\n")
    write(root, "docs/style.md", "# Style\n\n### 1.11 No timers\n")
    write(root, "docs/design.md", "# Design\n")
    write(root, "docs/licenses.md", "# Licences\n")
    write(root, "docs/plan/process.md", "# Process\n")
    write(root, "docs/plan/orchestrator.md", "# Orchestrator\n")
    write(root, "CLAUDE.md", "# Claude\n")
    write(root, "OPENCODE.md", "# OpenCode\n")
    add_model_registry(root)
    add_one_copy(root)
    mark_fixture_lists(root)


def mark_fixture_lists(root):
    """Say of each list the fixture tree holds, as the real tree's lists do,
    that it is no ratchet (shrink_only_markers). At the end of the file, so
    that no row or line number moves."""
    for directory, _, names in os.walk(root):
        for name in names:
            path = os.path.join(directory, name)
            if not name.endswith(".txt") or (
                    os.path.relpath(path, root).startswith("docs")):
                continue
            with open(path, encoding="utf-8") as f:
                text = f.read()
            if text.startswith("#") and "# shrink-only:" not in text:
                with open(path, "a", encoding="utf-8") as f:
                    f.write("# A fixture list, no ratchet.\n"
                            "# shrink-only: no\n")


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


class GuestLimitsTest(unittest.TestCase):
    """guest_limit_table: GUEST_LIMITS, UNMEASURED and the text list that
    only shrinks agree, and a class is at least twice the longest run."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = directory.name

    def problems(self, **kwargs):
        write_guest_limits(self.root, **kwargs)
        return repo_shape.guest_limit_table(self.root)

    def test_a_consistent_table_is_clean(self):
        self.assertEqual([], self.problems())

    def test_a_label_in_unmeasured_and_not_in_the_list_is_reported(self):
        found = self.problems(listed=[])
        self.assertEqual(1, len(found), found)
        self.assertIn("//a:new_test", found[0])
        self.assertIn("fix:", found[0])

    def test_a_listed_label_that_unmeasured_lacks_is_reported(self):
        found = self.problems(listed=["//a:new_test", "//a:gone_test"])
        self.assertEqual(1, len(found), found)
        self.assertIn("//a:gone_test", found[0])

    def test_a_label_in_both_tables_is_reported(self):
        found = self.problems(
            unmeasured=['    "//a:new_test",', '    "//a:fast_test",'],
            listed=["//a:new_test", "//a:fast_test"])
        self.assertEqual(1, len(found), found)
        self.assertIn("//a:fast_test", found[0])

    def test_a_class_under_twice_the_longest_run_is_reported(self):
        # short: the guest has 45 s, and 2 x 30 s is 60 s.
        found = self.problems(
            limits=[limits_row("//a:slow_test", "short", 30.0)])
        self.assertEqual(1, len(found), found)
        self.assertIn("//a:slow_test", found[0])
        self.assertIn("30", found[0])

    def test_a_uml_test_has_the_guests_share_as_any_test(self):
        # uml_runner takes its limit from sysrq_dump.h (GuestLimitSeconds):
        # moderate's 240 s, not Bazel's 300 s. 2 x 50 s is 100 s: moderate
        # has it, short's 45 s not; 2 x 130 s is 260 s: under Bazel's 300 s
        # and over the share.
        row = limits_row("//a:t_uml", "moderate", 50.0, "asan")
        self.assertEqual([], self.problems(limits=[row]))
        found = self.problems(limits=[row.replace("moderate", "short")])
        self.assertEqual(1, len(found), found)
        found = self.problems(
            limits=[limits_row("//a:t_uml", "moderate", 130.0, "asan")])
        self.assertEqual(1, len(found), found)
        self.assertIn("240", found[0])

    def test_a_build_that_is_none_of_the_four_is_reported(self):
        found = self.problems(
            limits=[limits_row("//a:x_test", "short", 3.0, "tsan")])
        self.assertEqual(1, len(found), found)
        self.assertIn("tsan", found[0])

    def test_a_row_the_form_does_not_match_is_a_finding(self):
        good = limits_row("//a:x_test", "short", 3.0)
        five = ('    "//a:x_test": ("short", 5, 3.0, 40.0, "2026-12-20"),')
        for what, row in (
                ("a five-field row", five),
                ("a trailing comment", good + "  # slower on Monday"),
                ("a reformatted row", good.replace('": (', '":(')),
                ("a row on two lines", good.replace(", 9,", ",\n        9,"))):
            with self.subTest(what=what):
                found = self.problems(limits=[row])
                self.assertTrue(found, what)
                self.assertIn("//a:x_test", found[0])
                self.assertIn("not of the form", found[0])
                self.assertIn("fix:", found[0])

    def test_an_unknown_class_is_reported(self):
        found = self.problems(
            limits=[limits_row("//a:x_test", "forever", 3.0)])
        self.assertEqual(1, len(found), found)
        self.assertIn("forever", found[0])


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
        problems = repo_shape.third_party_readmes(
            self.root, tracked=["third_party/pin/BUILD.bazel"])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("third_party/pin/", problems[0])

    def test_a_directory_git_does_not_track_needs_no_readme(self):
        # What a deleted package leaves in an old checkout: an ignored cache.
        write(self.root, "third_party/gone/__pycache__/x.pyc", "")
        self.assertEqual([], repo_shape.third_party_readmes(
            self.root, tracked=["third_party/pin/README.md"]))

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

    def test_a_sleep_inside_a_function_named_justified_sleep_is_counted(self):
        write(self.root, "test/qemu/guest/a.sh",
              '. "$(dirname "$0")/helper.sh"\ndisabled kernel-bug "why" check\n'
              'justified_sleep() {\n\tsleep "$1"\n}\n')
        problems = repo_shape.guest_sleeps(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("a.sh: has 1 bare sleep", problems[0])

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
        # lib.sh of the good tree has a word and a comment and reports nothing.
        self.assertEqual([], repo_shape.guest_sleeps(self.root))
        self.assertEqual(
            0, repo_shape.count_sleeps(
                'echo hi # sleep 2\nsleeping 5\n'
                'grep "disk sleep)" f\n'))

    def test_a_shell_default_for_an_absent_value_is_reported(self):
        for line in (
                "n=$(cat f || echo 0)",
                "n=$(cat f) || echo '0'",
                'text=$(cat f || echo "")',
                '[ "${n:-0}" -gt 0 ]',
                ': "${n:=0}"',
                'BASE=$(testutil reclaim-counters) || BASE="0 0"',
                '\tHANDLE=$(handle "$F") || HANDLE=""',
                "awk '{ n = $2 } END { print n + 0 }' f",
                "\tEND { print a + 0, b+0 }' f",
                "\tprintf \"%d\", v + 0 }' f"):
            with self.subTest(line):
                self.assertEqual(
                    1, repo_shape.count_shell_absent_defaults(line + "\n"))

    def test_a_shell_line_that_invents_no_value_is_not_reported(self):
        for line in (
                "# n=$(cat f || echo 0)",
                "echo 0 >/proc/sys/vm/swappiness",
                "cat f || fail read 'no f'",
                '[ "$a" = b ] || ok=0',
                "n=$(count) || failed=1",
                '[ -n "${n:-}" ]',
                "size=${SIZE:-64}",
                "awk '{ print n + 1 }' f",
                "end=$((start + 01))",
                "mode=${mode:-0755}"):
            with self.subTest(line):
                self.assertEqual(
                    0, repo_shape.count_shell_absent_defaults(line + "\n"))

    def test_the_known_shell_defaults_only_shrink(self):
        write(self.root, "tools/repo_shape_shell_absent_defaults.txt",
              "# known\ntest/qemu/guest/legacy.sh 1\n")
        problems = repo_shape.shell_absent_defaults(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists 1 for test/qemu/guest/legacy.sh, which has 0",
                      problems[0])
        write(self.root, "test/qemu/guest/legacy.sh",
              "a=${a:-0}\nb=${b:-0}\n")
        problems = repo_shape.shell_absent_defaults(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has 2 default(s) for an absent value, 1 known",
                      problems[0])

    def test_name_outside_the_limitations_page_does_not_count(self):
        write(self.root, "README.md", "# x\n\nthe kernel-bug check\n")
        write(self.root, "docs/limitations.md", "# Limitations\n\n- none\n")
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

    def test_friend_template_or_function_of_a_test_file_is_reported(self):
        write(self.root, "dcfs/testonly/p.h",
              "namespace dcfs {\ntemplate <typename T>\nclass Rec {};\n"
              "int Peek(int value);\nabsl::Status Poke(int value) {\n"
              "  return {};\n}\nclass Plain;\n}  // namespace dcfs\n")
        write(self.root, "test/qemu/s.h",
              "namespace dcfs {\ntemplate <class T, class U>\n"
              "struct Spawner {};\nvoid Launch();\n}\n")
        write(self.root, "dcfs/g.h",
              "class G {\n"
              "  template <typename T>\n  friend class Rec;\n"
              "  friend int Peek(int value);\n"
              "  friend absl::Status ::dcfs::Poke(int value);\n"
              "  template <class T, class U> friend struct testing::Spawner;\n"
              "  friend void Launch();\n"
              "  friend class Plain;\n"
              "  // template <class T> friend class Rec;\n"
              "};\n")
        write(self.root, "dcfs/g_test.cc",
              "class H { friend int Peek(int value); };\n")
        problems = repo_shape.no_testonly_friends(self.root)
        self.assertEqual([2, 4, 5, 6, 7], sorted(
            int(p.split(":")[1]) for p in problems), problems)
        self.assertTrue(all(p.startswith("dcfs/g.h:") for p in problems))

    def test_a_forward_declaration_does_not_exempt_a_friend(self):
        write(self.root, "dcfs/testonly/p.h",
              "namespace dcfs {\ntemplate <class T>\nclass Rec {};\n"
              "int Poke(int value) { return value; }\n"
              "template <class T> void Peek(T value) {}\n}\n")
        write(self.root, "third_party/x/y.h",
              "namespace dcfs {\nint Poke(int value) { return value; }\n"
              "template <class T> class Rec {};\n}\n")
        write(self.root, "dcfs/g.h",
              "namespace dcfs {\n"
              "template <class T> class Rec;\n"
              "int Poke(int value);\n"
              "template <class T> void Peek(T value);\n"
              "class G {\n"
              "  template <class T> friend class ::dcfs::Rec;\n"
              "  friend int ::dcfs::Poke(int value);\n"
              "  friend void Peek<>(int);\n"
              "  friend void Peek<int>(int);\n"
              "  template <class T> class Inner;\n"
              "};\n}\n")
        problems = repo_shape.no_testonly_friends(self.root)
        self.assertEqual([6, 7, 8, 9], sorted(
            int(p.split(":")[1]) for p in problems), problems)

    def test_a_name_that_production_declares_too_is_not_refused(self):
        write(self.root, "dcfs/testonly/p.h",
              "namespace dcfs {\ntemplate <class T>\nclass Box {};\n"
              "int Probe(int);\ntemplate <class T> class Rec {};\n}\n")
        write(self.root, "dcfs/box.h",
              "namespace dcfs {\ntemplate <class T>\nclass Box {};\n"
              "int Probe(int value) { return value; }\n}\n")
        write(self.root, "dcfs/g.h",
              "class G {\n  template <class T>\n  friend class Box;\n"
              "  friend int Probe(int value);\n"
              "  friend bool operator==(const G &, const G &) = default;\n"
              "  template <class T> friend class Own;\n"
              "  friend void Other(int);\n};\n")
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

    def test_a_buffer_in_a_directory_below_is_reported(self):
        # The four files that went to tools/base were judged no more: the scan
        # read one level (2026-12-24).
        for path in ("dcfs/base/m.cc", "dcfs/base/m.h", "tools/base/n.cc",
                     "tools/a/b/n.cc"):
            with self.subTest(path=path):
                write(self.root, path,
                      "void f(int n) {\n  std::vector<int> v(n);\n}\n")
                problems = repo_shape.fixed_arrays(self.root)
                self.assertEqual(1, len(problems), problems)
                self.assertIn(path + ": has 1 local buffer", problems[0])
                os.unlink(os.path.join(self.root, path))

    def test_iterator_pairs_and_brace_inits_are_not_reported(self):
        write(self.root, "dcfs/o.cc",
              "void f(const std::vector<int>& a) {\n"
              "  std::vector<int> v(a.begin(), a.end());\n"
              "  std::vector<int> w{a.size()};\n"
              "  std::vector<int> x = a;\n"
              "  std::string s(3, 'x');\n"
              "}\n"
              "class Rows {\n"
              "  std::vector<int> Of(const int& root);\n"
              "};\n")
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
            "docs/design.md": "<!-- Generated by //tools:rules_gen from "
            "docs/rules/; do not edit. -->\n\n" + "word " * 17 + "\n"})
        self.assertIn("fix: edit the rule file under docs/rules/design/ that "
                      "holds the line (docs/design.md is generated), then run",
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
            "docs/plan/notes/f983-release-completed-charges/captures/"
            "f1103-usage-panel.txt": "\u2014\n",
            "docs/plan/notes/f983-release-completed-charges/captures/"
            "f1103-burst-probe.tsv": "\u2014\n",
            "docs/plan/notes/osv-scan-2026-10-07.txt": "\u2014\n",
            "docs/plan/notes/model-trial-2026-10-21/runs/T1a-x.txt":
                "\u2014\n",
        }))

    def test_our_own_testdata_fixture_is_read(self):
        # Only the captured files are data; fixtures in testdata/ are ours.
        for path in ("tools/testdata/fixture.py",
                     "tools/testdata/fixture.md",
                     "tools/testdata/other.txt"):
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

    # The kernel facts a comment block rests on (kernel_fact_pins).
    FACT = "// The kernel keeps it (fs/fuse/dir.c: fuse_do_setattr).\n"
    FACT_KEY = "fs/fuse/dir.c:fuse_do_setattr"

    def pin_problems(self, files, allow=""):
        return self.problems(repo_shape.kernel_fact_pins,
                             "repo_shape_kernel_pins.txt", files, allow)

    def test_a_block_with_neither_form_is_new_and_the_fix_keeps_it(self):
        problems = self.pin_problems({"dcfs/a.cc": self.FACT})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:1: cites " + self.FACT_KEY +
                      " and has neither `Pinned: Suite.Case` nor `Read, not "
                      "pinned: WHAT`; fix: keep the reference, and add",
                      problems[0])

    def test_a_pinned_block_and_a_read_block_are_clean(self):
        files = {
            "dcfs/a.cc": self.FACT + "// Pinned: FuseKernelFactsTest.Setattr\n"
                         "\nint x;\n"
                         "// A kernel fact (fs/stat.c: generic_fillattr).\n"
                         "// Read, not pinned: nothing rests on it\n",
            "dcfs/b.sql": "-- A kernel fact (fs/stat.c: generic_fillattr).\n"
                          "-- Read, not pinned: a rename that is not atomic\n",
        }
        self.assertEqual([], self.pin_problems(files))

    def test_an_empty_read_not_pinned_is_refused_whatever_the_list_says(self):
        files = {"dcfs/a.cc": self.FACT + "// Read, not pinned:\n"}
        problems = self.pin_problems(
            files, "dcfs/a.cc|%s|other|1\n" % self.FACT_KEY)
        self.assertEqual(2, len(problems), problems)
        self.assertIn("has `Read, not pinned:` with nothing after it; fix: "
                      "say what goes wrong if the kernel changes, or `nothing "
                      "rests on it`; keep the reference", problems[0])
        self.assertIn("lists 1 more for dcfs/a.cc", problems[1])

    def test_a_listed_block_is_allowed_and_the_row_only_shrinks(self):
        row = "dcfs/a.cc|%s|other|1\n" % self.FACT_KEY
        self.assertEqual([], self.pin_problems({"dcfs/a.cc": self.FACT}, row))
        problems = self.pin_problems({"dcfs/a.cc": "int x;\n"}, row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists 1 more for dcfs/a.cc than it has blocks without "
                      "a form of " + self.FACT_KEY, problems[0])
        self.assertIn("keep the reference where it helps a reader",
                      problems[0])

    def test_a_moved_block_is_no_new_block(self):
        row = "dcfs/a.cc|%s|other|1\n" % self.FACT_KEY
        within = {"dcfs/a.cc": "int x;\n\n\n" + self.FACT}
        across = {"dcfs/b.cc": self.FACT}
        self.assertEqual([], self.pin_problems(within, row))
        # Another file takes the block: b.cc has the key of the row of a.cc
        # and is no new block, and the row is spent.
        self.assertEqual([], self.pin_problems(across, row))
        # The block is gone with its citation: the row is stale.
        problems = self.pin_problems({"dcfs/a.cc": "int x;\n"}, row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists 1 more for dcfs/a.cc", problems[0])

    def test_a_block_with_fewer_citations_leaves_the_row_of_the_fuller(self):
        rows = ("dcfs/a.cc|fs/namei.c|other|1\n"
                "dcfs/a.cc|fs/fuse/dir.c fs/namei.c|other|1\n")
        files = {"dcfs/a.cc": "// A fact (fs/namei.c).\nint x;\n"
                              "// A fact (fs/fuse/dir.c and fs/namei.c).\n"}
        self.assertEqual([], self.pin_problems(files, rows))

    def test_a_pinned_with_its_names_off_the_line_is_refused(self):
        # The graph half reads the names of the one line, so a name on the
        # next line, or after a trailing comma, would be pinned here and
        # checked nowhere.
        for pin in ("// Pinned:\n// FuseKernelFactsTest.A\n",
                    "// Pinned: FuseKernelFactsTest.A,\n"
                    "// FuseKernelFactsTest.B\n",
                    "/* Pinned: FuseKernelFactsTest.A\n"
                    "   FuseKernelFactsTest.B */\n"):
            problems = self.pin_problems({"dcfs/a.cc": self.FACT + pin})
            self.assertEqual(1, len(problems), (pin, problems))
            self.assertIn("names of `Pinned:` go on its one line",
                          problems[0])

    def test_pinned_names_on_one_line_are_clean(self):
        files = {"dcfs/a.cc": self.FACT +
                 "// Pinned: FuseKernelFactsTest.A, FuseKernelFactsTest.B\n"}
        self.assertEqual([], self.pin_problems(files))

    def test_a_block_that_trims_a_citation_is_no_new_block(self):
        row = ("dcfs/a.cc|fs/fuse/dir.c:fuse_do_setattr "
               "fs/fuse/dir.c:create_new_link|other|1\n")
        self.assertEqual([], self.pin_problems({"dcfs/a.cc": self.FACT}, row))

    def test_a_new_block_beside_a_removed_one_is_refused(self):
        row = "dcfs/a.cc|%s|other|1\n" % self.FACT_KEY
        files = {"dcfs/a.cc":
                 "// Another fact (mm/filemap.c: filemap_fault).\n"}
        problems = self.pin_problems(files, row)
        self.assertEqual(2, len(problems), problems)
        self.assertIn("cites mm/filemap.c:filemap_fault", problems[0])
        self.assertIn("lists 1 more for dcfs/a.cc", problems[1])

    def test_blocks_of_one_fact_with_the_bare_pin_are_clean(self):
        files = {"dcfs/a.cc": self.FACT + "// Pinned: FuseKernelFactsTest.A\n"
                              "int x;\n" + self.FACT +
                              "// Pinned: FuseKernelFactsTest.A\n"}
        self.assertEqual([], self.pin_problems(files))

    def test_tests_and_testonly_are_out_of_scope(self):
        files = {"dcfs/a_test.cc": self.FACT,
                 "dcfs/testonly/b.cc": self.FACT, "tools/c.cc": self.FACT}
        self.assertEqual([], self.pin_problems(files))

    def test_a_released_schema_is_out_of_scope_and_schema_sql_is_not(self):
        # A released schema is a frozen copy of schema.sql, which may not be
        # edited, so a form could never be added to it.
        sql = "-- The kernel keeps it (fs/fuse/dir.c: fuse_do_setattr).\n"
        files = {"dcfs/released_schemas/schema_v22.sql": sql}
        self.assertEqual([], self.pin_problems(files))
        self.assertEqual(1, len(self.pin_problems({"dcfs/schema.sql": sql})))

    def test_a_pinned_on_a_later_line_of_a_block_comment_is_read(self):
        files = {"dcfs/a.cc": "/* The kernel keeps it (fs/fuse/dir.c).\n"
                              "   Pinned: FuseKernelFactsTest.A */\n"}
        self.assertEqual([], self.pin_problems(files))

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


class CommentNamesTest(unittest.TestCase):
    """comment_names: a CamelCase name in a C or C++ comment names code
    that exists (docs/rules/style/no-step-numbers-in-comments.md)."""

    OUTSIDE = "tools/comment_names_outside.txt"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def names(self, files, outside=""):
        write(self.root, self.OUTSIDE, "# known\n" + outside)
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.comment_names(self.root, tracked=sorted(files))

    def test_a_name_no_code_has_is_reported_with_its_line(self):
        problems = self.names({
            "dcfs/a.cc": "int x;\n// Asks the GoneThing.\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:2: names GoneThing", problems[0])
        self.assertIn("exists nowhere", problems[0])
        self.assertIn("name what does this now, or drop the name",
                      problems[0])
        self.assertIn("a name from another project goes in "
                      "tools/comment_names_outside.txt with its source",
                      problems[0])

    def test_a_block_comment_line_is_read_too(self):
        problems = self.names({
            "dcfs/a.h": "/* One\n * calls GoneHelper. */\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.h:2: names GoneHelper", problems[0])

    def test_each_place_and_each_name_is_reported(self):
        problems = self.names({
            "dcfs/a.cc": "// FooBar and BazQux, then FooBar.\n"})
        self.assertEqual(3, len(problems), problems)

    def test_both_sides_of_a_scope_are_names(self):
        problems = self.names({
            "dcfs/a.cc": "struct Alpha {};\n// AlphaBeta::GammaDelta().\n"})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("AlphaBeta", problems[0])
        self.assertIn("GammaDelta", problems[1])

    def test_a_name_in_code_exists_whatever_the_file(self):
        self.assertEqual([], self.names({
            "dcfs/a.cc": "// Calls GoneHelper.\n",
            "dcfs/b.h": "void GoneHelper();\n"}))

    def test_a_name_in_a_string_of_code_exists(self):
        self.assertEqual([], self.names({
            "dcfs/a.cc": "// Calls GoneHelper.\n"
                         'const char* k = "GoneHelper";\n'}))

    def test_a_name_only_in_comments_does_not_exist(self):
        problems = self.names({
            "dcfs/a.cc": "// Calls GoneHelper.\n",
            "dcfs/b.h": "// GoneHelper is documented here.\n",
            "docs/notes.md": "GoneHelper\n",
            "tools/data.tsv": "GoneHelper\n"})
        self.assertEqual(2, len(problems), problems)

    def test_a_block_comment_does_not_hide_the_code_after_it(self):
        self.assertEqual([], self.names({
            "dcfs/a.cc": "// Calls GoneHelper.\n"
                         "/* c */ void GoneHelper();\n"}))

    def test_code_in_every_language_gives_a_name_existence(self):
        for path, text in {
                "tools/x.py": "def GoneHelper(): pass\n",
                "tools/x.sh": "GoneHelper=1\n",
                "tools/x.bzl": "GoneHelper = 1\n",
                "tools/BUILD.bazel": 'cc_library(name = "GoneHelper")\n',
                "tools/x.proto": "message GoneHelper {}\n",
                "formal/x.tla": "GoneHelper == TRUE\n",
                "dcfs/GoneHelper.md": "x\n",
                "dcfs/GoneHelper": "x\n"}.items():
            with self.subTest(path=path):
                self.assertEqual([], self.names({
                    "dcfs/a.cc": "// Calls GoneHelper.\n",
                    path: text}))

    def test_a_comment_of_python_or_tla_does_not_give_existence(self):
        problems = self.names({
            "dcfs/a.cc": "// Calls GoneHelper.\n",
            "tools/x.py": "# GoneHelper\n",
            "tools/x.sh": "# GoneHelper\n",
            "formal/x.tla": "\\* GoneHelper\n(* GoneHelper *)\n"})
        self.assertEqual(1, len(problems), problems)

    def test_the_absl_status_codes_are_known(self):
        codes = ("InvalidArgument NotFound AlreadyExists PermissionDenied "
                 "ResourceExhausted FailedPrecondition OutOfRange DataLoss "
                 "DeadlineExceeded")
        self.assertEqual([], self.names({"dcfs/a.cc": "// " + codes + "\n"}))

    def test_a_word_of_one_capital_part_or_lowercase_is_no_name(self):
        self.assertEqual([], self.names({
            "dcfs/a.cc": "// Foo, bar, FOO, FOOBar, foo_bar(), fooBar, "
                         "Read(), x86Foo and Foo2.\n"}))

    def test_a_digit_belongs_to_the_part_of_a_name(self):
        problems = self.names({"dcfs/a.cc": "// Ext4Fs and V2Name.\n"})
        self.assertEqual(2, len(problems), problems)

    def test_a_name_inside_a_longer_word_is_not_read(self):
        self.assertEqual([], self.names({
            "dcfs/a.cc": "// my_FooBar x_FooBar FooBar_x\n"}))

    def test_a_python_comment_is_not_read(self):
        self.assertEqual([], self.names({"tools/a.py": "# GoneThing\n"}))

    def test_third_party_and_unmodified_copies_are_not_read(self):
        write(self.root, "tools/carried_copies.txt",
              "# known\ntools/c.c | unmodified | u | p | s\n")
        self.assertEqual([], self.names({
            "third_party/p/a.cc": "// GoneThing\n",
            "tools/c.c": "// GoneThing\n"}))

    def test_a_listed_outside_name_is_known(self):
        self.assertEqual([], self.names(
            {"dcfs/a.cc": "// Clang's SemaInit.\n"},
            "SemaInit\tclang, lib/Sema/SemaInit.cpp\n"))

    def test_a_listed_name_no_comment_uses_is_refused(self):
        problems = self.names(
            {"dcfs/a.cc": "// Nothing.\n"},
            "SemaInit\tclang, lib/Sema/SemaInit.cpp\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/comment_names_outside.txt:2: lists SemaInit, "
                      "which no comment names", problems[0])
        self.assertIn("delete the row", problems[0])

    def test_a_row_without_its_source_is_refused(self):
        problems = self.names(
            {"dcfs/a.cc": "// SemaInit.\n"}, "SemaInit\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("comment_names_outside.txt:2: row has no source",
                      problems[0])

    def test_a_missing_list_is_an_empty_one(self):
        write(self.root, "dcfs/a.cc", "// SemaInit.\n")
        problems = repo_shape.comment_names(self.root,
                                            tracked=["dcfs/a.cc"])
        self.assertEqual(1, len(problems), problems)


class WaitingLoopsTest(unittest.TestCase):
    """A loop that sleeps or counts attempts is a timer or a retry budget
    (docs/style.md 1.11 and 1.12): reported unless it carries the approval
    comment or an `unknowable:` comment (plan step 25.99)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        write(self.root, "tools/repo_shape_sleeps.txt", "# known\n")
        write(self.root, "tools/repo_shape_waiting_loops.txt", "# known\n")

    def tearDown(self):
        self.dir.cleanup()

    def loops(self, files, sleeps="", known=""):
        write(self.root, "tools/repo_shape_sleeps.txt", "# known\n" + sleeps)
        write(self.root, "tools/repo_shape_waiting_loops.txt",
              "# known\n" + known)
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

    def test_a_file_s_known_loops_are_not_reported(self):
        self.assertEqual([], self.loops(
            {"tools/a.py": "while True:\n    time.sleep(1)\n"
                           "for attempt in range(3):\n    pass\n"},
            known="tools/a.py 2\n"))

    def test_a_loop_past_a_file_s_known_count_reports_every_loop(self):
        problems = self.loops(
            {"tools/a.py": "while True:\n    time.sleep(1)\n"
                           "for attempt in range(3):\n    pass\n"},
            known="tools/a.py 1\n")
        self.assertEqual(2, len(problems), problems)
        self.assertTrue(problems[0].startswith(
            "tools/a.py:1: loop sleeps (a timer), one of 2 in the file, 1 "
            "known (the list tools/repo_shape_waiting_loops.txt does not "
            "grow); fix: "), problems[0])
        self.assertTrue(problems[1].startswith("tools/a.py:3: "), problems[1])

    def test_a_known_count_above_the_file_s_loops_is_reported(self):
        problems = self.loops(
            {"tools/a.py": "while True:\n    time.sleep(1)\n"},
            known="tools/a.py 2\ntools/gone.py 1\n")
        self.assertEqual([
            "tools/repo_shape_waiting_loops.txt: lists 2 for tools/a.py, "
            "which has 1 (the list only shrinks); fix: set the count for "
            "tools/a.py to 1, or take the entry off; see "
            "docs/rules/style/no-retry-loops.md",
            "tools/repo_shape_waiting_loops.txt: lists 1 for tools/gone.py, "
            "which has 0 (the list only shrinks); fix: set the count for "
            "tools/gone.py to 0, or take the entry off; see "
            "docs/rules/style/no-retry-loops.md"], problems)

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
                self.assertTrue(repo_shape.has_waiting_words(name))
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
        for path in ("test/qemu/guest/init", "tools/a.sh.tpl"):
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
            # A helper that sleeps, by its name (F82).
            "void f() {\n  while (!ok()) BenchSleepMicros(kPoll);\n}\n",
            "void f() {\n  while (!ok()) sleep_micros(kPoll);\n}\n",
            "void f() {\n  while (!ok()) short_sleep(kPoll);\n}\n",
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

    def test_a_cxx_name_that_only_holds_the_letters_is_not_a_sleep(self):
        for call in ("AllAsleep(tasks)", "Sleeper()", "asleep(task)"):
            with self.subTest(call=call):
                self.assertEqual([], self.loops({
                    "dcfs/a.cc": "void f() {\n  while (%s) Use();\n}\n" % call
                }))
                self.assertEqual([], self.loops({
                    "dcfs/a.cc": "void f() {\n  while (x) %s;\n}\n" % call}))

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

    REQUIRED = ("dcfs_protocol",)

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

    def test_the_rootfs_extractor_is_not_a_component(self):
        # The lane image and its extractor are gone: the lane runs on the
        # host's root (S3), so no row or gap names them.
        text = repo_shape.read(REAL["root"], MODELS_LIST)
        self.assertNotIn("lane_rootfs", text)


class ShrinkOnlyMarkersTest(unittest.TestCase):
    """shrink_only_markers: every list file says whether it is a ratchet, by
    a `# shrink-only:` line the grows check reads (F1559)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def problems(self, files):
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.shrink_only_markers(self.root,
                                              tracked=sorted(files))

    def test_a_list_with_no_marker_is_reported(self):
        problems = self.problems({"tools/a.txt": "# a list\nrow\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/a.txt", problems[0])
        self.assertIn("# shrink-only:", problems[0])

    def test_a_marked_list_is_clean(self):
        for marker in ("lines", "word", "count", "bar-count", "bars:2",
                       "lines prefix=x approval=russ"):
            with self.subTest(marker=marker):
                self.assertEqual([], self.problems({"tools/a.txt": (
                    "# a list\n# shrink-only: %s\nrow\n" % marker)}))

    def test_no_with_a_reason_above_it_is_clean(self):
        self.assertEqual([], self.problems({"tools/a.txt": (
            "# a list\n# Not a ratchet: the rows are compared for equality.\n"
            "# shrink-only: no\nrow\n")}))

    def test_no_without_a_reason_comment_is_reported(self):
        problems = self.problems({"tools/a.txt": (
            "# a list\n\n# shrink-only: no\nrow\n")})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reason", problems[0])

    def test_an_unreadable_marker_is_reported(self):
        for marker in ("# shrink-only: sometimes", "# shrink-only:",
                       "# shrink-only: lines bogus=1", "#shrink-only: lines",
                       "#  shrink-only: lines"):
            with self.subTest(marker=marker):
                problems = self.problems({"tools/a.txt": (
                    "# a list\n%s\nrow\n" % marker)})
                self.assertEqual(1, len(problems), problems)

    def test_a_new_list_with_no_leading_comment_is_reported(self):
        # Its first line is a row, so grows' header heuristic and the marker
        # check would both pass it over.
        problems = self.problems({"tools/new.txt": "row 1\nrow 2\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/new.txt", problems[0])
        self.assertIn("leading comment", problems[0])

    def test_the_word_autogenerated_in_a_row_does_not_excuse_a_list(self):
        for text in ("tools/autogenerated_x.cc\nrow\n",
                     "# a list\nautogenerated row\n"):
            with self.subTest(text=text):
                self.assertEqual(1, len(self.problems(
                    {"tools/new.txt": text})))

    def test_every_named_headerless_list_is_a_file_of_the_tree(self):
        # A name whose file is gone excludes nothing and hides a list that
        # reappears under it.
        for path in repo_shape.HEADERLESS_LISTS:
            with self.subTest(path=path):
                self.assertTrue(os.path.isfile(
                    os.path.join(REAL["root"], path)))

    def test_the_named_lists_without_a_comment_are_not_read(self):
        for path in repo_shape.HEADERLESS_LISTS:
            with self.subTest(path=path):
                self.assertEqual([], self.problems({path: "row 1\n"}))

    def test_a_named_list_that_has_a_comment_is_stale(self):
        for path in repo_shape.HEADERLESS_LISTS:
            with self.subTest(path=path):
                problems = [p for p in self.problems(
                    {path: "# a list\n# shrink-only: lines\nrow\n"})
                            if p.startswith(path)]
                self.assertEqual(1, len(problems), problems)
                self.assertIn("HEADERLESS_LISTS", problems[0])

    def test_bars_beyond_what_grows_reads_are_reported(self):
        # tools/grows.cc reads bars:1 to bars:kMostKeyFields only.
        for marker, count in (("bars:1", 0), ("bars:9", 0), ("bars:10", 1),
                              ("bars:99", 1), ("bars:0", 1),
                              ("bars:01", 1)):
            with self.subTest(marker=marker):
                self.assertEqual(count, len(self.problems({
                    "tools/a.txt": "# a list\n# shrink-only: %s\nrow\n" %
                    marker})))

    def test_the_most_bars_is_the_one_grows_reads(self):
        grows = repo_shape.read(REAL["root"], "tools", "grows.cc")
        most = int(re.search(r"kMostKeyFields = (\d+);", grows).group(1))
        for count, clean in ((most, True), (most + 1, False)):
            with self.subTest(count=count):
                self.assertEqual(clean, not self.problems({
                    "tools/a.txt": "# a list\n# shrink-only: bars:%d\n"
                    "row\n" % count}))

    def test_two_markers_are_reported(self):
        problems = self.problems({"tools/a.txt": (
            "# a list\n# shrink-only: lines\n# shrink-only: word\n")})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("two", problems[0])

    def test_only_the_named_directories_hold_unread_test_input(self):
        for directory in repo_shape.UNLISTED_DIRECTORIES:
            with self.subTest(directory=directory):
                self.assertEqual([], self.problems({
                    directory + "/a.txt": "# c\nrow\n"}))
        # A name that only looks like one is a list the tree is held to.
        for path in ("tools/ratchet_fixtures/new.txt", "tools/testdata/a.txt",
                     "dcfs/captures/a.txt", "tools/badges/testdata2/a.txt"):
            with self.subTest(path=path):
                self.assertEqual(1, len(self.problems(
                    {path: "# c\nrow\n"})))

    def test_what_cannot_carry_a_header_or_is_not_ours_is_not_read(self):
        # The stated classes: other than under docs/, a fixture, test data
        # or captured output; a file with no leading comment; a generated one.
        for path, text in {
                "docs/plan/notes/x/captures/a.txt": "# c\nrow\n",
                "tools/testdata/clang_tidy_inventory/a.txt": "# c\nrow\n",
                "tools/toolchain_fixtures/a.txt": "# c\nrow\n",
                "dcfs/coverage_baseline.txt": "lines 97.69\n",
                "tools/lock.txt": "#\n# This file is autogenerated by x\n",
                "tools/a.md": "# c\n"}.items():
            with self.subTest(path=path):
                self.assertEqual([], self.problems({path: text}))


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

    def test_a_guest_test_declares_a_size_and_no_timeout(self):
        # Every guest test has the class its macro takes from guest_limits.bzl.
        for macro in sorted(repo_shape.GUEST_TEST_MACROS):
            with self.subTest(macro=macro):
                self.assertEqual([], self.tier_problems({
                    "dcfs/BUILD.bazel":
                        '%s(name = "a", size = "small")\n' % macro}))
                for call in ('%s(name = "a")',
                             '%s(name = "a", size = "small", '
                             'timeout = "eternal")'):
                    self.assert_one_tier_problem(
                        self.tier_problems(
                            {"dcfs/BUILD.bazel": call % macro + "\n"}),
                        "dcfs/BUILD.bazel")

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

    def test_a_macro_around_a_guest_test_is_judged_by_its_size(self):
        # xfstests_test: it forwards keywords to qemu_test with a literal
        # size, and the class is qemu_test's.
        self.assertEqual([], self.tier_problems({
            "test/qemu/x.bzl": (
                "def x_test(name, **kwargs):\n"
                "    qemu_test(name = name, size = \"enormous\", **kwargs)\n"),
            "test/qemu/BUILD.bazel": 'x_test(name = "a")\n',
        }))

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


class LibraryDefinesMainTest(unittest.TestCase):
    """library_defines_main: a .cc source of a cc_library of the graph that
    defines main and names a flag is refused; a library with a main and no
    flag (the gtest_main pattern), and a cc_binary or cc_test with both, are
    clean."""

    MAIN = "int main(int argc, char **argv) { return argc; }\n"
    FLAG = 'ABSL_FLAG(int, x, 0, "x");\n'

    def problems(self, rule_class, files, srcs=None):
        with tempfile.TemporaryDirectory() as root:
            for path, text in files.items():
                write(root, path, text)
            write(root, "graph.xml", '<?xml version="1.1"?><query>%s'
                  "</query>\n" % graph_rule(
                      "//dcfs:a", rule_class,
                      srcs=srcs or ["//dcfs:" + os.path.basename(path)
                                    for path in sorted(files)]))
            graph = repo_shape.query_graph(os.path.join(root, "graph.xml"))
            return repo_shape.library_defines_main(root, graph)

    def test_a_library_source_with_a_main_and_a_flag_is_refused(self):
        self.assertEqual(
            ["dcfs/a.cc: defines main and names a flag, and is a source of "
             "the cc_library //dcfs:a; fix: make that target a cc_binary or "
             "a cc_test, or take the flag or main out of the file; see "
             "docs/rules/style/flags-in-main-only.md"],
            self.problems("cc_library", {"dcfs/a.cc": self.MAIN + self.FLAG}))

    def test_each_way_to_name_a_flag_counts(self):
        for name in ('ABSL_FLAG(int, x, 0, "x");',
                     'ABSL_RETIRED_FLAG(bool, x, false, "x");',
                     "ABSL_DECLARE_FLAG(int, x);",
                     "int v = absl::GetFlag(FLAGS_x);",
                     "void f() { absl::SetFlag(&FLAGS_x, 1); }"):
            with self.subTest(flag=name):
                problems = self.problems(
                    "cc_library", {"dcfs/a.cc": self.MAIN + name + "\n"})
                self.assertEqual(1, len(problems), problems)

    def test_a_cpp_source_and_a_source_of_the_root_package_count(self):
        problems = self.problems(
            "cc_library", {"dcfs/a.cpp": self.MAIN + self.FLAG})
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith("dcfs/a.cpp: "), problems)
        problems = self.problems(
            "cc_library", {"r.cc": self.MAIN + self.FLAG}, srcs=["//:r.cc"])
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith("r.cc: "), problems)

    def test_a_source_of_another_extension_is_not_read(self):
        self.assertEqual([], self.problems(
            "cc_library", {"dcfs/a.h": self.MAIN + self.FLAG}))

    def test_a_declaration_of_main_is_not_a_definition(self):
        self.assertEqual([], self.problems(
            "cc_library",
            {"dcfs/a.cc": "int main(int argc, char **argv);\n" + self.FLAG}))

    def test_a_flag_and_a_main_in_two_files_are_not_this_checks(self):
        # The matcher refuses the flag: its translation unit has no main.
        self.assertEqual([], self.problems(
            "cc_library",
            {"dcfs/a.cc": self.MAIN, "dcfs/b.cc": self.FLAG}))

    def test_a_library_with_a_main_and_no_flag_is_clean(self):
        self.assertEqual([], self.problems(
            "cc_library", {"dcfs/a.cc": self.MAIN}))

    def test_a_binary_or_test_with_a_main_and_a_flag_is_clean(self):
        for rule_class in ("cc_binary", "cc_test"):
            with self.subTest(rule_class=rule_class):
                self.assertEqual([], self.problems(
                    rule_class, {"dcfs/a.cc": self.MAIN + self.FLAG}))

    def test_a_source_that_is_no_file_of_the_tree_is_skipped(self):
        # A generated source, or one of another repository.
        self.assertEqual([], self.problems(
            "cc_library", {}, srcs=["//dcfs:generated.cc", "@x//:y.cc"]))


class StyleFindingsLastTest(unittest.TestCase):
    """style_findings_last: style_findings_here() reads only the targets
    above it, so it is the last statement of a BUILD file that declares C++
    targets, or the package is listed."""

    CC = 'cc_test(name = "a", srcs = ["a.cc"])\n'
    CALL = "style_findings_here()\n"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name

    def problems(self, files, listed="", ours=None):
        write(self.root, "tools/repo_shape_style_uncovered.txt",
              "# known\n" + listed)
        write(self.root, "docs/plan/followups/F1.tsv", "F1\tx\n")
        files = dict(files)
        if "tools/BUILD.bazel" not in files:
            # The test reads every package that calls the macro.
            called = ["//" + path[:-len("/BUILD.bazel")]
                      for path, text in sorted(files.items())
                      if path.endswith("/BUILD.bazel") and
                      "style_findings_here()" in text]
            files["tools/BUILD.bazel"] = self.style_test_build(
                called + [""])
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.style_findings_last(
            self.root, tracked=sorted(files),
            ours=ours or self.OURS)

    def test_the_call_after_the_targets_is_accepted(self):
        self.assertEqual([], self.problems({
            "dcfs/BUILD.bazel": self.CC + self.CALL}))

    def test_a_target_after_the_call_is_reported(self):
        problems = self.problems({
            "dcfs/BUILD.bazel": self.CC + self.CALL + self.CC})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/BUILD.bazel: style_findings_here() is not the "
                      "last statement", problems[0])

    def test_a_macro_named_like_a_cc_rule_counts_as_a_target(self):
        problems = self.problems({
            "t/BUILD.bazel": 'qemu_cc_test(name = "a")\n' + self.CALL +
            'filegroup(name = "f")\n'})
        self.assertIn("is not the last statement", problems[0])

    def test_cc_targets_and_no_call_are_reported_unless_listed(self):
        files = {"tools/w/BUILD.bazel": self.CC}
        problems = self.problems(files)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("calls no style_findings_here()", problems[0])
        self.assertEqual([], self.problems(
            files, "tools/w/BUILD.bazel carried third-party code\n"))

    def test_a_package_without_targets_needs_no_call(self):
        self.assertEqual([], self.problems({
            "m/BUILD.bazel": 'filegroup(name = "f")\n'}))

    def test_a_stale_listed_package_is_reported(self):
        for text, why in ((self.CC + self.CALL, "has the call"),
                          ('filegroup(name = "f")\n',
                           "declares no C++ target")):
            problems = self.problems({"w/BUILD.bazel": text},
                                     "w/BUILD.bazel carried third-party code\n")
            self.assertEqual(1, len(problems), problems)
            self.assertIn("lists w/BUILD.bazel, which " + why, problems[0])
        problems = self.problems({}, "w/BUILD.bazel carried third-party code\n")
        self.assertIn("not a tracked BUILD file", problems[0])

    BZL = ('load("@rules_cc//cc:defs.bzl", "cc_test")\n'
           'def my_test(name):\n    cc_test(name = name)\n')

    def test_a_macro_of_a_bzl_that_declares_a_cc_test_counts(self):
        problems = self.problems({
            "t/my.bzl": self.BZL,
            "t/BUILD.bazel": 'load(":my.bzl", "my_test")\nmy_test(name = "a")\n'})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("t/BUILD.bazel: declares C++ targets and calls no "
                      "style_findings_here()", problems[0])

    def test_a_macro_reaching_a_cc_rule_through_other_defs_counts(self):
        problems = self.problems({
            "t/my.bzl": self.BZL + 'def outer(name):\n    my_test(name)\n',
            "t/BUILD.bazel": 'load(":my.bzl", "outer")\nouter(name = "a")\n'})
        self.assertIn("declares C++ targets", problems[0])

    def test_a_cc_rule_in_a_def_through_native_counts(self):
        problems = self.problems({
            "t/my.bzl": 'def my_test(name):\n    native.cc_test(name = name)\n',
            "t/BUILD.bazel": 'load(":my.bzl", "my_test")\nmy_test(name = "a")\n'})
        self.assertIn("declares C++ targets", problems[0])

    def test_a_load_alias_of_a_cc_rule_or_such_a_macro_counts(self):
        for text in ('load("@rules_cc//cc:defs.bzl", mine = "cc_test")\n'
                     'mine(name = "a")\n',
                     'load(":my.bzl", mine = "my_test")\nmine(name = "a")\n'):
            with self.subTest(text=text):
                problems = self.problems({
                    "t/my.bzl": self.BZL, "t/BUILD.bazel": text})
                self.assertIn("declares C++ targets", problems[0])

    def test_native_cc_test_in_a_build_file_counts(self):
        problems = self.problems({
            "t/BUILD.bazel": 'native.cc_test(name = "a")\n'})
        self.assertIn("declares C++ targets", problems[0])

    def test_a_macro_with_no_cc_rule_does_not_count(self):
        self.assertEqual([], self.problems({
            "t/my.bzl": 'def my_rule(name):\n    native.filegroup(name = name)\n',
            "t/BUILD.bazel": 'load(":my.bzl", "my_rule")\nmy_rule(name = "a")\n'}))

    def test_a_file_that_does_not_parse_is_reported(self):
        problems = self.problems({"dcfs/BUILD.bazel": "cc_test(name = \n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/BUILD.bazel: does not parse", problems[0])

    C_ONLY = "w/BUILD.bazel C sources only; the style aspect reads C++\n"

    def test_a_c_only_package_with_c_plus_plus_of_ours_is_reported(self):
        problems = self.problems({
            "w/BUILD.bazel": self.CC, "w/a.cc": "int a;\n"}, self.C_ONLY)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("w/a.cc is C++ of ours", problems[0])
        self.assertEqual([], self.problems({
            "w/BUILD.bazel": self.CC, "w/a.c": "int a;\n"}, self.C_ONLY))

    def test_c_only_ignores_carried_copies_and_packages_below(self):
        write(self.root, "tools/third_party_files.txt",
              "# rows\nw/b.h | MIT | build | upstream\n")
        write(self.root, "tools/carried_copies.txt",
              "w/c.h | unmodified | x | y | " + "0" * 64 + "\n")
        self.assertEqual([], self.problems({
            "w/BUILD.bazel": self.CC, "w/b.h": "", "w/c.h": "",
            "w/sub/BUILD.bazel": 'filegroup(name = "f")\n',
            "w/sub/d.cc": "int d;\n"}, self.C_ONLY))

    @staticmethod
    def style_test_build(data, args=None):
        """tools/BUILD.bazel with //tools:style_checks_test over the
        packages `data` lists in its data and `args` (default: the same) in
        its args, and the call itself."""
        args = data if args is None else args
        return (
            'py_test(\n    name = "style_checks_test",\n    args = [\n' +
            "".join('        "$(rootpaths %s:style_findings)",\n' % p
                    for p in args) + '    ],\n    data = [\n' +
            "".join('        "%s:style_findings",\n' % p for p in data) +
            '    ],\n)\nstyle_findings_here()\n')

    def test_a_package_with_the_call_must_be_in_the_test_data_and_args(self):
        files = {"tools/BUILD.bazel": self.style_test_build(["//dcfs", ""]),
                 "dcfs/BUILD.bazel": self.CC + self.CALL}
        self.assertEqual([], self.problems(files))
        files["bench/BUILD.bazel"] = self.CC + self.CALL
        problems = self.problems(files)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("bench/BUILD.bazel: calls style_findings_here(), but "
                      "//tools:style_checks_test does not read", problems[0])
        del files["bench/BUILD.bazel"]
        del files["dcfs/BUILD.bazel"]
        problems = self.problems(files)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads //dcfs:style_findings, which has no call",
                      problems[0])

    def test_the_test_reads_args_so_data_alone_does_not_count(self):
        files = {"tools/BUILD.bazel": self.style_test_build(["//dcfs", ""], [""]),
                 "dcfs/BUILD.bazel": self.CC + self.CALL}
        problems = self.problems(files)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/BUILD.bazel: calls style_findings_here(), but",
                      problems[0])
        files["tools/BUILD.bazel"] = self.style_test_build([""], ["//dcfs", ""])
        problems = self.problems(files)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads //dcfs:style_findings in its args but not in "
                      "its data", problems[0])

    def test_a_missing_unparsable_or_testless_tools_build_is_a_problem(self):
        for tools_build in (None, "py_test(name = \n",
                            'py_test(name = "other_test")\n'):
            with self.subTest(tools_build=tools_build):
                files = {"dcfs/BUILD.bazel": self.CC + self.CALL}
                if tools_build is not None:
                    files["tools/BUILD.bazel"] = tools_build
                else:
                    # No file to write: the check is told it is not tracked.
                    write(self.root, "tools/repo_shape_style_uncovered.txt",
                          "# known\n")
                    write(self.root, "dcfs/BUILD.bazel", files[
                        "dcfs/BUILD.bazel"])
                    problems = repo_shape.style_findings_last(
                        self.root, tracked=["dcfs/BUILD.bazel"])
                    self.assertEqual(1, len(problems), problems)
                    self.assertIn("cannot read //tools:style_checks_test",
                                  problems[0])
                    continue
                problems = self.problems(files)
                self.assertIn("cannot read //tools:style_checks_test",
                              problems[-1])

    def test_known_bad_fixtures_are_accepted_for_two_packages_only(self):
        for path, ok in (("tools/style_matchers/BUILD.bazel", True),
                         ("tools/warnings/BUILD.bazel", True),
                         ("w/BUILD.bazel", False)):
            with self.subTest(path=path):
                problems = self.problems({path: self.CC},
                                         path + " known-bad fixtures\n")
                self.assertEqual([] if ok else 1,
                                 problems if ok else len(problems), problems)

    def test_a_row_of_ours_in_third_party_files_is_our_cpp(self):
        write(self.root, "tools/third_party_files.txt",
              "# rows\nw/b.h | MIT | build | upstream\n"
              "w/c.h | MIT | test-only | ours, kept under MIT\n")
        problems = self.problems({
            "w/BUILD.bazel": self.CC, "w/b.h": "", "w/c.h": ""},
            "w/BUILD.bazel carried third-party code\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("w/c.h is C++ of ours", problems[0])

    def test_a_reason_must_be_a_known_form_or_name_an_existing_row(self):
        files = {"w/BUILD.bazel": self.CC}
        problems = self.problems(files, "w/BUILD.bazel because\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("with a reason that is none of", problems[0])
        problems = self.problems(files, "w/BUILD.bazel gap (row F7)\n")
        self.assertIn("names F7, which is no file of", problems[0])
        self.assertEqual([], self.problems(files, "w/BUILD.bazel gap (F1)\n"))
        self.assertEqual([], self.problems(
            files, "w/BUILD.bazel carried third-party code\n"))

    def test_a_carried_package_with_c_plus_plus_of_ours_is_reported(self):
        problems = self.problems({
            "w/BUILD.bazel": self.CC, "w/a.cc": "int a;\n"},
            "w/BUILD.bazel carried third-party code\n")
        self.assertIn("w/a.cc is C++ of ours", problems[0])

    def unjudged(self, files, listed=""):
        files = dict(files)
        files["tools/BUILD.bazel"] = self.style_test_build(["//test/qemu", ""])
        files.setdefault("test/qemu/BUILD.bazel", self.CC + self.CALL)
        write(self.root, "tools/repo_shape_style_unjudged.txt",
              "# known\n" + listed)
        return self.problems(files)

    # The scope these fixtures judge by, not the live kOurPaths, so
    # that widening the live one changes no fixture.
    OURS = re.compile(r"^(dcfs|tools|bench|test/qemu/guest)/")

    def test_a_covered_package_with_files_outside_ours_is_reported(self):
        problems = self.unjudged({"test/qemu/x.cc": "int x;\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("test/qemu/BUILD.bazel: calls style_findings_here() "
                      "and is read by //tools:style_checks_test, but "
                      "kOurPaths drops the findings of 1 file(s), "
                      "test/qemu/x.cc", problems[0])
        self.assertEqual([], self.unjudged(
            {"test/qemu/guest/x.cc": "int x;\n"}))

    def test_a_stale_unjudged_line_is_reported_when_no_package_has_a_call(self):
        write(self.root, "tools/repo_shape_style_unjudged.txt",
              "# known\ntest/qemu gap (F1)\n")
        write(self.root, "tools/repo_shape_style_uncovered.txt", "# known\n")
        write(self.root, "docs/plan/followups/F1.tsv", "F1\tx\n")
        write(self.root, "test/qemu/BUILD.bazel", 'filegroup(name = "f")\n')
        problems = repo_shape.style_findings_last(
            self.root, tracked=["test/qemu/BUILD.bazel"], ours=self.OURS)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists test/qemu, which has no C++ file outside "
                      "kOurPaths", problems[0])

    def test_a_comment_after_the_call_is_still_the_last_statement(self):
        self.assertEqual([], self.problems({
            "dcfs/BUILD.bazel": self.CC + self.CALL + "# the end\n\n"
                                "# of the file\n"}))

    def test_an_unjudged_package_needs_a_row_and_must_not_be_stale(self):
        files = {"test/qemu/x.cc": "int x;\n"}
        self.assertEqual([], self.unjudged(files, "test/qemu gap (F1)\n"))
        for reason in ("carried third-party code (F1)",
                       "C sources only (F1)", "known-bad fixtures (F1)"):
            problems = self.unjudged(files, "test/qemu %s\n" % reason)
            self.assertIn("is a form of the uncovered list", problems[0])
        problems = self.unjudged(files, "test/qemu carried third-party "
                                        "code (F9999)\n")
        self.assertIn("is a form of the uncovered list", problems[0])
        problems = self.unjudged(files, "test/qemu a gap\n")
        self.assertIn("names no followup row", problems[0])
        problems = self.unjudged(files, "test/qemu gap (F9)\n")
        self.assertIn("names F9, which is no file of", problems[0])
        problems = self.unjudged({"test/qemu/guest/x.cc": ""},
                                 "test/qemu gap (F1)\n")
        self.assertIn("has no C++ file outside kOurPaths",
                      problems[0])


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

    TARGET = {"dcfs/backing.cc": "int x;\n", "bedrock/syscalls.h": "int y;\n"}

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
                          "bedrock/syscalls.h:setfsuid.\n")})))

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
             "repo_shape_shell_shebangs.txt",
             "repo_shape_non_ascii.txt", "repo_shape_kernel_citations.txt",
             "repo_shape_test_tiers.txt", "repo_shape_line_citations.txt",
             "repo_shape_python_files.txt",
             "repo_shape_markdown_form.txt", "repo_shape_kernel_pins.txt")


class CliFixture:
    """A tree every check passes, and `python3 -I tools/repo_shape.py` run
    over it (step 25.51): the setUp of the tests of the command line."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        # No background maintenance or gc in the repo: it could outlive the
        # test and race its cleanup.
        patcher = mock.patch.dict(os.environ, {
            "GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "maintenance.auto",
            "GIT_CONFIG_VALUE_0": "false", "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0"})
        patcher.start()
        self.addCleanup(patcher.stop)
        good_tree(self.root)
        write(self.root, "tools/repo_shape_bazel_clients.txt", "# none\n")
        write(self.root, "tools/repo_shape_long_lines.txt", "# known\n")
        write(self.root, "tools/repo_shape_split_spans.txt", "# known\n")
        for name in NEW_LISTS:
            write(self.root, "tools/" + name, "# known\n")
        write(self.root, "tools/repo_shape_style_uncovered.txt",
              "# known\nthird_party/ltp/BUILD.bazel gap owned by row F1\n")
        write(self.root, "tools/licenses_allowed.txt",
              "# fixture list\n# shrink-only: lines\n" + OURS + "\n")
        write(self.root, "tools/third_party_files.txt", "# none\n")
        write(self.root, "tools/approved_binaries.txt", "# none\n")
        write(self.root, "tools/carried_copies.txt",
              "# known\n"
              "third_party/ltp/pkg_config_stub.cc | ours | - | - | -\n")
        mark_fixture_lists(self.root)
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
        write(self.root, "tools/repo_shape_python_files.txt",
              "# fixture list\n# shrink-only: lines\n" + "".join(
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
        mark_fixture_lists(self.root)  # the test may have rewritten a list
        self.init_git()
        return self.run_shape()


class RepoShapeCliTest(CliFixture, unittest.TestCase):
    """`python3 -I tools/repo_shape.py` runs every check the test does,
    including the ones that read git's tracked files (step 25.51)."""

    def test_the_fixture_repo_runs_no_background_git_work(self):
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        for key, value in (("maintenance.auto", "false"), ("gc.auto", "0")):
            done = subprocess.run(["git", "config", "--get", key],
                                  cwd=self.root, capture_output=True,
                                  text=True, check=True)
            self.assertEqual(value, done.stdout.strip())

    def test_a_good_tree_exits_zero(self):
        code, out = self.run_cli()
        self.assertEqual((0, ""), (code, out))


    def run_with_graph(self, rules):
        """The command line over this tree with `--test-graph` a graph of
        `rules`."""
        write(self.root, KERNEL_LIST, KERNEL_HEADER)
        write(self.root, "graph.xml", '<?xml version="1.1"?><query>%s'
              "</query>\n" % "".join(rules))
        self.init_git()
        done = subprocess.run(
            [sys.executable, "-I", repo_shape.__file__, self.root,
             "--test-graph", os.path.join(self.root, "graph.xml")],
            capture_output=True, text=True, check=False)
        return done.returncode, done.stdout

    def test_the_graph_checks_run_from_the_command_line(self):
        write(self.root, "dcfs/lib.cc",
              'int main() { return 0; }\nABSL_FLAG(int, x, 0, "x");\n')
        code, out = self.run_with_graph([
            graph_rule("//dcfs:lib", "cc_library", srcs=["//dcfs:lib.cc"]),
            graph_rule("//t:host_test", "cc_test", deps=["//t:lib"]),
            graph_rule("//t:lib", "cc_library", srcs=["//dcfs:main.cc"])])
        self.assertEqual(1, code, out)
        self.assertIn("dcfs/lib.cc: defines main and names a flag", out)
        self.assertIn("//t:host_test: is a host test and links", out)

    def test_a_good_tree_with_rule_files_exits_zero(self):
        add_rules(self.root)
        self.assertEqual((0, ""), self.run_cli())

    def test_a_new_loop_that_sleeps_fails(self):
        write(self.root, "tools/w.py",
              "# " + SPDX + "\nimport time\n\n"
              "while True:\n    time.sleep(1)\n")
        code, out = self.run_cli()
        self.assertEqual(1, code)
        self.assertIn("tools/w.py:4: loop sleeps (a timer); fix: ", out)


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
              "// " + SPDX + "\n// fs/ext4/namei.c:1768\n"
              "// Read, not pinned: nothing rests on it\n")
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
              'genquery(name = "tree_check_candidates",\n'
              '         expression = "%s")\n' % repo_shape.TREE_INPUT_NAMES +
              'sh_test(name = "a", size = "small")\n'
              'py_test(name = "style_checks_test", size = "small",\n'
              '        timeout = "short",\n'
              '        args = ["$(rootpaths //test/qemu:style_findings)"],\n'
              '        data = ["//test/qemu:style_findings"])\n'
              'py_test(name = "approved_macros_test", size = "small",\n'
              '        timeout = "short", data = [":all_cxx_sources"])\n'
              'filegroup(name = "all_cxx_sources", '
              'srcs = glob(["**/*.cc"]))\n')
        code, out = self.run_cli()
        self.assertEqual((1, [
            "tools/BUILD.bazel: has 1 test target(s) with no explicit size "
            "and timeout, 0 known (the list tools/repo_shape_test_tiers.txt "
            "does not grow); fix: set size and timeout on the test, the "
            "tier picked from its measured duration; "
            "see docs/rules/style/test-tiers.md"]),
                         (code, out.splitlines()))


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
            "docs/licenses.md (step 7.8) says: ours is "
            "PolyForm-Noncommercial-1.0.0, and code imported from "
            "elsewhere keeps its original licence, with a row in "
            "tools/third_party_files.txt; see "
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
            "the artifact as a pinned Bazel external (sha256-checked), "
            "or ask russ to approve "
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

    def test_a_source_at_two_versions_in_two_sets_is_refused(self):
        # The same library in the rootfs and a trixie set, or in two sets,
        # at two versions is two copies.
        write(self.root, "tools/sbom/debian_sources.tsv",
              ONE_COPY_FILES["tools/sbom/debian_sources.tsv"] +
              "bash\tbash\t5.2.37-2\t5.2.37-2\n")
        write(self.root, "third_party/debian/trixie_guest.lock",
              "bash_5.2.37-2_amd64.deb 00\n")
        self.only("third_party/debian", "bash at 2 versions",
                  "5.2.15-2 in debs.lock, trixie_host.lock, "
                  "trixie_python.lock, trixie_xfstests.lock, "
                  "trixie_xfstests_build.lock", "5.2.37-2 in trixie_guest.lock")

    def test_an_overlay_and_a_stub_are_pins_that_need_a_row(self):
        # llvm_configure lays the overlay over the llvm-raw source, and
        # empty_libraries makes a stub of a repository the overlay names:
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

    def test_an_http_file_in_the_dcfs_closure_is_its_repository(self):
        self.change(closure="sqlite3+\n+http_file+tcl\n")
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))

    def test_a_repository_that_a_module_pins_is_of_that_module(self):
        self.change(closure="sqlite3+\nsqlite3++http_file+header\n")
        self.assertEqual([], repo_shape.one_copy_of_each_library(self.root))
        self.change(closure="sqlite3+\nmystery++http_file+header\n")
        self.only("dcfs/shipped_deps.txt", "mystery++http_file+header",
                  "no pin")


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

    def test_the_fixture_repo_runs_no_background_git_work(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        repo = scratch.name
        subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
        for key, value in (("maintenance.auto", "false"), ("gc.auto", "0")):
            done = subprocess.run(["git", "config", "--get", key],
                                  cwd=repo, capture_output=True, text=True,
                                  check=True)
            self.assertEqual(value, done.stdout.strip())

    def setUp(self):
        # No background maintenance or gc in the repos: they could outlive
        # the test and race its cleanup.
        patcher = mock.patch.dict(os.environ, {
            "GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "maintenance.auto",
            "GIT_CONFIG_VALUE_0": "false", "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0"})
        patcher.start()
        self.addCleanup(patcher.stop)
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


# Every check's messages state the problem, give one fix line and name the
# anchor of the rule they enforce (steps 25.68 and 25.68b).
# Checks that take git's list of tracked files as a keyword.

def write_one_rule(root):
    """One style rule and every file rules_gen writes from it."""
    write(root, "docs/rules/style/_sections.md",
          "# Style\n\n## 1.1 A section\n\n<!-- rules: 1.1 -->\n")
    write(root, "docs/rules/style/no-timers.md",
          "---\nid: rule-no-timers\nkind: local\nmechanized: none\n"
          "audience: [author, style-review]\nstrength: rule\n"
          "section: 1.1\norder: 10\nlayout: block\n"
          "title: No timers\n---\n\n**No timers.**\n")
    write_generated(root)


# One tree change per check that makes it report at least one problem.
MUTATIONS = {
    "guest_limit_table": lambda root: write_guest_limits(root, listed=[]),
    "repository_rules_reproducible": lambda root: write(
        root, "x/r.bzl", "r = repository_rule(implementation = f)\n"),
    "fail_takes_refusals": lambda root: write(
        root, "test/qemu/x.bzl", 'def f():\n    fail("x")\n'),
    "refusal_clause": lambda root: write(
        root, "test/qemu/refusals.bzl",
        'def x_refusal(a):\n    return "raw"\n'),
    "one_copy_of_each_library": lambda root: write(
        root, ONE_COPY_LIST, "# known\n"),
    "bazel_through_the_gate": lambda root: write(
        root, "tools/x.sh", "#!/bin/bash\nbazel test //x\n"),
    "formal_model_registry": lambda root: write(
        root, MODELS_LIST, "# known\ngadget | widget/main | - | -\n"),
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
    "third_party_readmes": lambda root: write(
        root, "third_party/bare/BUILD.bazel"),
    "guest_scripts_used": lambda root: write(
        root, "test/qemu/guest/orphan.sh"),
    "guest_sleeps": lambda root: write(
        root, "test/qemu/guest/new.sh", "sleep 1\n"),
    "shell_absent_defaults": lambda root: write(
        root, "test/qemu/guest/new.sh", "n=$(count) || echo 0\n"),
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
    "no_testonly_friends": lambda root: (
        write(root, "dcfs/testonly/t.h",
              "namespace dcfs {\nint Peek(int);\n}\n"),
        write(root, "dcfs/g.h", "class G { friend int Peek(int); };\n")),
    "spdx_licenses": lambda root: write(root, "dcfs/nospdx.cc"),
    "long_lines": lambda root: write(root, "docs/long.md", "word " * 17 + "\n"),
    "split_code_spans": lambda root: write(
        root, "docs/split.md", "a `b\nc` d\n"),
    "markdown_form": lambda root: write(
        root, "docs/form.md", "```\nx\n```\n"),
    "step_numbers_in_comments": lambda root: write(
        root, "dcfs/step.cc", "// Added for step 23.2.\n"),
    "comment_names": lambda root: write(
        root, "dcfs/stale.cc", "// Asks the GoneThing.\n"),
    "ascii_only": lambda root: write(
        root, "dcfs/ascii.cc", "// \u2014\n"),
    "warning_suppressions": lambda root: write(
        root, "dcfs/BUILD.bazel",
        'cc_library(name = "x", copts = ["-Wno-foo"])\n'),
    "filesystem_choices": lambda root: write(
        root, "dcfs/chooser.cc", "bool b = type == EXT4_SUPER_MAGIC;\n"),
    "code_after_main": lambda root: write(
        root, "tools/late_test.py",
        'if __name__ == "__main__":\n    main()\n\n\nclass T:\n    pass\n'),
    "errno_outside_wrappers": lambda root: (
        write(root, "tools/repo_shape_errno.txt", "# known\n"),
        write(root, "dcfs/e.cc", "int f() { return errno; }\n")),
    "debug_logging": lambda root: write(
        root, "dcfs/dlog.cc", "void f() { DLOG(INFO) << 1; }\n"),
    "unseeded_random": lambda root: (
        write(root, "tools/repo_shape_unseeded.txt", "# none\n"),
        write(root, "dcfs/unseeded_test.cc", "absl::BitGen rng;\n")),
    "absl_std_aliases": lambda root: write(
        root, "dcfs/alias.cc", "absl::string_view f();\n"),
    "node_hash_without_reason": lambda root: write(
        root, "tools/node.cc",
        "absl::node_hash_map<int, int> by_id;\n"),
    "unsafe_buffer_pragma": lambda root: write(
        root, "dcfs/pragma.cc", "#pragma clang unsafe_buffer_usage begin\n"),
    "kernel_fact_pins": lambda root: write(
        root, "dcfs/fact.cc",
        "// The kernel keeps it (fs/fuse/dir.c: fuse_do_setattr).\n"),
    "kernel_citation_form": lambda root: write(
        root, "dcfs/cite.cc", "// fs/ext4/namei.c:1768\n"),
    "explicit_test_tier": lambda root: write(
        root, "tools/BUILD.bazel", 'sh_test(name = "a", size = "small")\n'),
    "style_findings_last": lambda root: write(
        root, "dcfs/BUILD.bazel",
        'cc_library(name = "a")\nstyle_findings_here()\n'
        'cc_library(name = "b")\n'),
    "python_frozen": lambda root: write(
        root, "tools/agents/new_tool.py", "print(1)\n"),
    "repo_line_citations": lambda root: write(
        root, "dcfs/cite_line.cc", "// dcfs/cite_line.cc:1\n"),
    "long_comment_blocks": lambda root: write(
        root, "dcfs/block.cc", "// c\n" * 11 + "int x;\n"),
    "first_person_in_docs": lambda root: write(
        root, "docs/style.md", "We do it.\n"),
    "approved_binaries": lambda root: write(root, "blob/x.bin", "\0\1\n"),
    "rule_links": lambda root: write(
        root, "docs/rules/style/mutant.md",
        "---\nid: rule-mutant\nmechanized: none\n---\n\n[x](/gone.md)\n"),
    "agents_md_rules_say_when": lambda root: (
        write(root, "docs/rules/style/mutant.md",
              "---\nid: rule-mutant\nmechanized: none\n---\n\nx\n"),
        write(root, "AGENTS.md", "1. X ([x](docs/rules/style/mutant.md)).\n")),
    "rule_waits": lambda root: write(
        root, "docs/rules/style/mutant.md",
        "---\nid: rule-mutant\nmechanized: none\nwaits_for: F99\n---\n\nx\n"),
    "followup_defects": lambda root: write(
        root, "docs/plan/followups/F3.tsv",
        "F3\t2026-11-01\tnobody\tfree text\twhat\topen\n"),
    "agents_md_links": lambda root: write(
        root, "AGENTS.md", "1. Gone ([gone](docs/rules/style/gone.md)).\n"),
    "no_alpine_labels": lambda root: write(
        root, "t/BUILD.bazel", 'cc_test(name = "t", data = ["@alpine_x//:x"])\n'),
    "carried_copies": lambda root: write(root, "tools/unlisted.c"),
    "rule_indexes_stale": lambda root: (
        write_one_rule(root),
        write(root, "docs/style.md", "# Style\n\nBy hand.\n")),
    "waiting_loops": lambda root: write(
        root, "tools/loop.py", "while True:\n    time.sleep(1)\n"),


    "scan_covers_cxx": lambda root: (
        write(root, "dcfs/BUILD.bazel", "cc_library(name = 'x')\n"),
        write(root, "dcfs/q.cc")),
    "shrink_only_markers": lambda root: write(
        root, "tools/unmarked.txt", "# a list\nrow\n"),
}

HASH = hashlib.sha256(b"int main(void) { return 0; }\n").hexdigest()


SETTINGS_HEADER = "# setting | approver and date | reason\n"
MOUNT_PARSER = '''
absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(
    std::span<const std::string> options) {
  for (const std::string &option : options) {
    if (name == "ro") {
      split.read_only = true;
    } else if (name == "fuse_opt") {
      split.fuse_options.emplace_back(*value);
    }
  }
  return split;
}
'''


class ApprovedSettingsTest(unittest.TestCase):

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name

    def problems(self, files, listed="", banned=None):
        write(self.root, "tools/approved_settings.txt",
              SETTINGS_HEADER + listed)
        if banned is not None:
            write(self.root, "tools/banned_symbols.txt", banned)
        sources = []
        for path, text in files.items():
            write(self.root, "src/" + path, text)
            sources.append((path, os.path.join(self.root, "src", path)))
        return repo_shape.approved_settings(self.root, sources)

    def test_an_unlisted_absl_flag_is_reported(self):
        problems = self.problems({
            "dcfs/a.cc": 'ABSL_FLAG(double, knob, 5, "A knob.");\n'})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:1: reads the setting `flag knob`",
                      problems[0])
        self.assertIn("docs/rules/design/knobless.md", problems[0])

    def test_a_listed_flag_is_clean(self):
        self.assertEqual([], self.problems(
            {"dcfs/a.cc": "ABSL_FLAG(std::vector<std::string>, knob, {},\n"
                          '          "A knob.");\n'},
            "flag knob | russ, 2026-12-10 | why\n"))

    def test_an_unlisted_getenv_is_reported(self):
        for call in ('std::getenv("KNOB")', 'secure_getenv("KNOB")',
                     '::getenv( "KNOB" )'):
            with self.subTest(call=call):
                problems = self.problems(
                    {"x/a.c": "int f() {\n  return %s != 0;\n}\n" % call})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("x/a.c:2: reads the setting `env KNOB`",
                              problems[0])

    def test_a_getenv_of_a_defined_name_is_reported_by_the_name(self):
        problems = self.problems({"lib/mount.c":
                                  '#define DEVICE_ENV\t"FUSE_KERN_DEVICE"\n'
                                  "const char *d = getenv(DEVICE_ENV);\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lib/mount.c:2: reads the setting `env FUSE_KERN_DEVICE`",
                      problems[0])

    # russ, 2026-12-22: "pass-through is permitted": a source whose object has
    # an `environ` line in tools/banned_symbols.txt with the pass-through
    # reason may name `environ` once, to hand the environment to a child.
    PASS_THROUGH_LINE = (
        "allow dcfs/_objs/a/* environ | pass-through to a child's exec "
        "(russ, 2026-12-22): copied for a child's environment\n")
    COPY = ("void f() {\n"
            "  for (char **e = environ; *e != nullptr; ++e) Use(*e);\n"
            "}\n")

    def test_an_environ_handed_to_a_child_is_excused_by_its_allow_line(self):
        self.assertEqual([], self.problems({"dcfs/a.cc": self.COPY},
                                           banned=self.PASS_THROUGH_LINE))

    def test_an_environ_without_the_allow_line_is_refused(self):
        for banned in (None, "", "# nothing\n"):
            with self.subTest(banned=banned):
                problems = self.problems({"dcfs/a.cc": self.COPY},
                                         banned=banned)
                self.assertTrue(any("whose name is computed" in p
                                    for p in problems), problems)

    def test_an_allow_line_for_another_object_does_not_excuse_it(self):
        problems = self.problems(
            {"dcfs/a.cc": self.COPY},
            banned=self.PASS_THROUGH_LINE.replace("/a/", "/b/"))
        self.assertTrue(any("whose name is computed" in p for p in problems),
                        problems)

    def test_an_allow_line_with_another_reason_does_not_excuse_it(self):
        problems = self.problems(
            {"dcfs/a.cc": self.COPY},
            banned="allow dcfs/_objs/a/* environ | rows: env TZ -- why\n")
        self.assertTrue(any("whose name is computed" in p for p in problems),
                        problems)

    def test_only_the_word_environ_is_excused(self):
        for read in ("__environ", "_environ"):
            with self.subTest(read=read):
                problems = self.problems(
                    {"dcfs/a.cc": self.COPY.replace("environ", read)},
                    banned=self.PASS_THROUGH_LINE)
                self.assertTrue(any("whose name is computed" in p
                                    for p in problems), problems)

    def test_another_read_beside_it_is_still_refused(self):
        for beside in ("char *v = getenv(name);\n",
                       'const char *p = "/proc/self/environ";\n',
                       "int main(int c, char **v, char **envp) {\n}\n",
                       "char **again = environ;\n"):
            with self.subTest(beside=beside):
                problems = self.problems(
                    {"dcfs/a.cc": self.COPY + beside},
                    banned=self.PASS_THROUGH_LINE)
                self.assertTrue(any("whose name is computed" in p
                                    for p in problems), problems)

    def test_a_second_file_is_not_excused_by_the_first_ones_line(self):
        problems = self.problems({"dcfs/a.cc": self.COPY,
                                  "dcfs/b.cc": self.COPY},
                                 banned=self.PASS_THROUGH_LINE)
        self.assertEqual(1, sum("whose name is computed" in p
                                for p in problems), problems)
        self.assertTrue(any(p.startswith("dcfs/b.cc:") for p in problems),
                        problems)

    def test_a_getenv_of_a_computed_name_is_reported_by_its_file(self):
        problems = self.problems({"x/a.cc": "char *v = getenv(name);\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads the setting `env * x/a.cc`", problems[0])

    def test_comments_strings_and_the_macro_itself_are_not_settings(self):
        self.assertEqual([], self.problems({
            "absl/flags/flag.h":
                "// ABSL_FLAG(int, in_a_comment, 0, \"\");\n"
                "/* getenv(\"IN_A_COMMENT\") */\n"
                "#define ABSL_FLAG(Type, name, default_value, help) \\\n"
                "  ABSL_FLAG_IMPL(Type, name, default_value, help)\n"
                "const char *s = \"getenv(x) ABSL_FLAG(int, s, 0, x)\";\n"}))

    def test_a_dcfs_mount_option_is_a_setting(self):
        problems = self.problems({"dcfs/mount_dcfs.cc": MOUNT_PARSER},
                                 "option dcfs.ro | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/mount_dcfs.cc:7: reads the setting "
                      "`option dcfs.fuse_opt`", problems[0])

    def test_a_flag_a_mount_may_set_is_an_option(self):
        problems = self.problems({"dcfs/mount_dcfs.cc":
                                  'constexpr std::string_view '
                                  'kSettableFlags[] = {\n    "v", "vmodule",'
                                  '\n};\n'},
                                 "option dcfs.v | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/mount_dcfs.cc:2: reads the setting "
                      "`option dcfs.vmodule`", problems[0])

    def test_every_option_of_the_parser_is_a_setting_but_mount8s_own(self):
        parser = (
            "absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(\n"
            "    std::span<const std::string> options) {\n"
            "  if (option == \"remount\") return split;\n"
            "  if (option == \"allow_other\") return split;\n"
            "  if (option == \"rw\") return split;\n"
            "  if (option == \"ro\") return split;\n"
            "  if (option == \"sync\") return split;\n"
            "  return split;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parser},
                                 "option ro | russ, 2026-12-21 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads the setting `option sync`", problems[0])

    def test_a_row_for_an_option_nothing_reads_is_stale(self):
        problems = self.problems({"dcfs/mount_dcfs.cc": "int x;\n"},
                                 "option nosuid | russ, 2026-12-21 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists `option nosuid`, which no shipped source reads",
                      problems[0])

    def test_an_env_row_nothing_reads_is_stale(self):
        problems = self.problems(
            {"dcfs/a.cc": 'const char *v = getenv("READ");\n'},
            "env READ | russ, 2026-12-10 | why\n"
            "env UNREAD | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists `env UNREAD`, which no shipped source reads",
                      problems[0])

    def test_a_generic_mount_flag_is_an_option_without_the_prefix(self):
        parser = (
            "FlagRequest *GenericFlagRequest(MountFlagRequest &flags,\n"
            "                                std::string_view option) {\n"
            "  if (option == \"nosuid\" || option == \"suid\") return 0;\n"
            "  return nullptr;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parser},
                                 "option nosuid | russ, 2026-12-21 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/mount_dcfs.cc:3: reads the setting "
                      "`option suid`", problems[0])

    def test_ro_of_the_option_parser_is_an_option(self):
        parser = (
            "absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(\n"
            "    std::span<const std::string> options) {\n"
            "  if (option == \"ro\") ro_named = true;\n"
            "  if (option == \"remount\") return split;\n"
            "  return split;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parser})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads the setting `option ro`", problems[0])

    def test_an_option_read_in_a_function_the_parser_calls_is_a_setting(self):
        # SplitHelperOptionsImpl was one function of 73 until 2026-12-24;
        # its parts read the options now, one call or two away.
        parts = (
            "absl::Status AddFlag(const NameValue &nv) {\n"
            "  if (nv.name == \"deep\") return Refused(nv);\n"
            "}\n"
            "absl::Status Scan(Split &split, const NameValue &nv) {\n"
            "  if (nv.name == \"near\") {\n"
            "    split.near = true;\n"
            "  }\n"
            "  return AddFlag(nv);\n"
            "}\n"
            "void Unrelated(std::string_view name) {\n"
            "  if (name == \"other\") Log(name);\n"
            "}\n"
            "absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(\n"
            "    std::span<const std::string> options) {\n"
            "  if (options.empty()) return Split();\n"
            "  RETURN_IF_ERROR(Scan(split, SplitNameValue(options[0])));\n"
            "  return split;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parts})
        self.assertEqual(
            ["dcfs/mount_dcfs.cc:2: reads the setting `option dcfs.deep`",
             "dcfs/mount_dcfs.cc:5: reads the setting `option dcfs.near`"],
            sorted(p.split(",")[0] for p in problems))

    def test_an_argument_read_in_a_function_the_parser_calls_is_one(self):
        problems = self.problems({
            "dcfs/mount_dcfs.cc":
            "std::function<void(int)> NoteSwitch(char flag) {\n"
            "  switch (flag) {\n"
            "    case 'q':\n"
            "      break;\n"
            "  }\n"
            "}\n"
            "Args ParseHelperArgsImpl(Span args) {\n"
            "  for (char flag : args[0]) NoteSwitch(flag);\n"
            "}\n"})
        self.assertEqual(
            ["dcfs/mount_dcfs.cc:3: reads the setting `arg mount.dcfs -q`"],
            [p.split(",")[0] for p in problems])

    def test_a_call_of_the_parser_and_a_file_outside_dcfs_add_no_option(self):
        self.assertEqual([], self.problems({
            "dcfs/b.cc": "auto s = SplitHelperOptionsImpl(options);\n"
                         "void f() {\n  if (name == \"x\") g();\n}\n",
            "lib/c.cc": MOUNT_PARSER}))

    def test_a_row_for_a_setting_no_longer_read_is_reported(self):
        problems = self.problems({"dcfs/a.cc": "int x;\n"},
                                 "env GONE | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/approved_settings.txt: lists `env GONE`, which "
                      "no shipped source reads", problems[0])

    def test_a_row_without_approver_or_reason_is_reported(self):
        for row in ("flag knob\n", "flag knob | russ, 2026-12-10\n",
                    "flag knob | | why\n"):
            with self.subTest(row=row):
                problems = self.problems(
                    {"dcfs/a.cc": 'ABSL_FLAG(int, knob, 0, "");\n'}, row)
                self.assertEqual(1, len(problems), problems)
                self.assertIn("three non-empty fields", problems[0])

    def test_a_plain_flags_global_is_a_flag(self):
        # Abseil's usage flags (absl/flags/internal/usage.cc) are globals
        # the parser sets, not ABSL_FLAG definitions.
        problems = self.problems({"absl/flags/internal/usage.cc":
                                  "namespace x {\nbool FLAGS_help = false;\n"
                                  "}\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("usage.cc:2: reads the setting `flag help`",
                      problems[0])

    def test_the_helpers_command_line_flags_are_settings(self):
        problems = self.problems({"dcfs/mount_dcfs.cc":
                                  "Args ParseHelperArgsImpl(Span args) {\n"
                                  "  switch (flag) {\n"
                                  "    case 'f':\n"
                                  "      break;\n"
                                  "  }\n"
                                  "}\n"
                                  "Args ParseUmountArgs(Span args) {\n"
                                  '  if (name == "--lazy") lazy = true;\n'
                                  "  if (flag == 'l') lazy = true;\n"
                                  "}\n",
                                  "dcfs/fsck.cc":
                                  "Args ParseFsckArgs(Span args) {\n"
                                  '  if (arg == "-V") {\n'
                                  "  }\n"
                                  "}\n"})
        self.assertEqual(
            ["dcfs/fsck.cc:2: reads the setting `arg fsck.dcfs -V`",
             "dcfs/mount_dcfs.cc:3: reads the setting `arg mount.dcfs -f`",
             "dcfs/mount_dcfs.cc:8: reads the setting "
             "`arg umount.fuse.dcfs --lazy`",
             "dcfs/mount_dcfs.cc:9: reads the setting "
             "`arg umount.fuse.dcfs -l`"],
            [p.split(",")[0] for p in problems])

    def test_a_computed_getenv_in_dcfs_is_refused_even_when_listed(self):
        problems = self.problems(
            {"dcfs/a.cc": "const char *v = std::getenv(key.c_str());\n"},
            "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:1: reads an environment variable whose "
                      "name is computed", problems[0])

    def test_a_wrappers_call_with_a_literal_name_is_that_name(self):
        problems = self.problems({"absl/flags/parse.cc":
                                  'GetEnvVar("FLAGS_x", value);\n'
                                  'int n = GetFromEnv("ABSL_N", 0);\n'})
        self.assertEqual(
            ["absl/flags/parse.cc:2: reads the setting `env ABSL_N`",
             "absl/flags/parse.cc:1: reads the setting `env FLAGS_x`"],
            [p.split(",")[0] for p in problems])

    def test_environ_and_getenv_by_address_are_computed_reads(self):
        for code in ("for (char **e = environ; *e; ++e) {}\n",
                     '{ "getenv", (SYSCALL)getenv, 0 },\n'):
            with self.subTest(code=code):
                problems = self.problems({"x/a.c": code})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("x/a.c:1: reads the setting `env * x/a.c`",
                              problems[0])

    def test_a_source_of_any_extension_is_read(self):
        # The aspect yields every file of srcs, hdrs and textual_hdrs, so
        # the scan reads them all, not only .cc and .h.
        for name in ("a.cxx", "a.hh", "a.hxx", "a.ipp", "a.tcc", "a.def",
                     "a.S", "a.c++"):
            with self.subTest(name=name):
                problems = self.problems(
                    {"x/" + name: 'const char *v = getenv("KNOB");\n'})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env KNOB`", problems[0])

    def test_proc_environ_outside_dcfs_is_a_read_of_the_environment(self):
        code = 'auto fd = open("/proc/self/environ", O_RDONLY);\n'
        problems = self.problems({"x/a.cc": code})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("x/a.cc:1: reads the setting `env * x/a.cc`",
                      problems[0])
        self.assertEqual([], self.problems(
            {"x/a.cc": code}, "env * x/a.cc | russ, 2026-12-10 | why\n"))

    def test_mains_third_parameter_is_a_read_of_the_environment(self):
        for code in ("int main(int argc, char **argv, char **envp) {}\n",
                     "int main(int, char *[], char *env[]) { return 0; }\n",
                     "int main(int argc,\n         char **argv,\n"
                     "         char **envp) {\n}\n"):
            with self.subTest(code=code):
                problems = self.problems({"x/a.cc": code})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env * x/a.cc`",
                              problems[0])
                problems = self.problems(
                    {"dcfs/a.cc": code},
                    "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("whose name is computed", problems[0])

    def test_a_main_with_fewer_parameters_reads_nothing(self):
        for code in ("int main(int argc, char **argv) { return 0; }\n",
                     "int main() { return 0; }\n",
                     "int main(int argc, char **argv);\n"):
            with self.subTest(code=code):
                self.assertEqual([], self.problems({"x/a.cc": code}))

    def test_a_macro_alias_of_getenv_reads_the_names_it_is_called_with(self):
        for define in ("#define GETENV getenv\n",
                       "#define GETENV(name) ::getenv(name)\n",
                       "#define GETENV(name) \\\n    std::getenv(name)\n"):
            with self.subTest(define=define):
                problems = self.problems(
                    {"x/a.cc": define + 'const char *v = GETENV("KNOB");\n'},
                    "env * x/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env KNOB`", problems[0])

    def test_a_class_row_needs_no_reader(self):
        row = ('class glibc | russ, 2026-12-22 ("Blanket exception for '
               'glibc knobs.") | glibc and the loader\n')
        self.assertEqual([], self.problems({"x/a.cc": "int x;\n"}, row))

    def test_a_class_row_needs_its_three_fields(self):
        problems = self.problems({"x/a.cc": "int x;\n"},
                                 "class glibc | russ, 2026-12-22 |\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("without three non-empty fields", problems[0])

    def test_a_class_row_listed_twice_is_reported(self):
        row = "class glibc | russ, 2026-12-22 | why\n"
        problems = self.problems({"x/a.cc": "int x;\n"}, row + row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists `class glibc` 2 times", problems[0])

    def test_a_duplicate_row_is_reported(self):
        row = "flag knob | russ, 2026-12-10 | why\n"
        problems = self.problems(
            {"dcfs/a.cc": 'ABSL_FLAG(int, knob, 0, "");\n'}, row + row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/approved_settings.txt: lists `flag knob` 2 times",
                      problems[0])

    def test_environ_in_dcfs_is_refused(self):
        for code in ("for (char **e = environ; *e; ++e) {}\n",
                     "auto f = &getenv;\n"):
            with self.subTest(code=code):
                problems = self.problems(
                    {"dcfs/a.cc": code},
                    "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.cc:1: reads an environment variable "
                              "whose name is computed", problems[0])

    def test_environ_aliases_and_proc_environ_in_dcfs_are_refused(self):
        for code in ("for (char **e = __environ; *e; ++e) {}\n",
                     "for (char **e = _environ; *e; ++e) {}\n",
                     'auto fd = open("/proc/self/environ", O_RDONLY);\n',
                     'auto fd = open("/proc/thread-self/environ", 0);\n',
                     'auto fd = open("/proc/1/environ", O_RDONLY);\n'):
            with self.subTest(code=code):
                problems = self.problems(
                    {"dcfs/a.cc": code},
                    "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.cc:1: reads an environment variable "
                              "whose name is computed", problems[0])

    def test_a_flags_global_with_qualifiers_is_a_flag(self):
        for line in ("static bool FLAGS_knob = false;\n",
                     "const bool FLAGS_knob = false;\n",
                     "ABSL_CONST_INIT bool FLAGS_knob = false;\n"):
            with self.subTest(line=line):
                problems = self.problems({"absl/a.cc": line})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `flag knob`", problems[0])

    def test_a_statement_that_uses_a_flags_global_defines_nothing(self):
        self.assertEqual([], self.problems({"absl/a.cc":
                                            "  return FLAGS_x;\n"
                                            "  std::cerr << FLAGS_w;\n"
                                            "  ok = a < FLAGS_v;\n"
                                            "  delete FLAGS_y;\n"
                                            "  throw FLAGS_z;\n"}))

    def test_a_name_that_only_contains_env_is_not_a_read(self):
        self.assertEqual([], self.problems({"x/a.cc":
                                            "Envelope e = GetEnvelope(x);\n"
                                            "ParseFromEnvelope(e);\n"}))

    def test_every_getenv_wrapper_name_is_a_read(self):
        for call in ("thread_safe_getenv", "__secure_getenv", "osGetenv",
                     "GetEnv", "GetEnvVar", "GetFromEnv"):
            with self.subTest(call=call):
                problems = self.problems(
                    {"x/a.cc": 'auto v = %s("KNOB");\n' % call})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env KNOB`", problems[0])

    def test_the_fixture_library_fails_against_the_real_list(self):
        # The Bazel fixture (tools/approved_settings_fixture.cc), collected
        # by tools/shipped_sources.bzl as the shipped binaries are: its flag
        # and its environment variable are not on the real list.
        sources = repo_shape.shipped_sources(REAL["settings_fixture"])
        self.assertIn("tools/approved_settings_fixture.cc",
                      [display for display, _ in sources])
        problems = repo_shape.approved_settings(REAL["root"], sources)
        unlisted = [p for p in problems if ": reads the setting" in p]
        self.assertEqual(2, len(unlisted), unlisted)
        self.assertIn("`env DCFS_UNAPPROVED_FIXTURE_ENV`", unlisted[0])
        self.assertIn("`flag unapproved_fixture_flag`", unlisted[1])


KERNEL_LIST = "tools/host_tests_kernel_layer.txt"
KERNEL_HEADER = "# target | approver and date | reason\n"


def graph_rule(name, rule_class, **lists):
    """One <rule> of a `bazel query --output=xml` graph (as //tools:test_graph
    writes it) with label lists named by keyword; a keyword given a string
    is a single <label> attribute (an alias's `actual`)."""
    body = "".join(
        '<label name="%s" value="%s"/>' % (attr, labels)
        if isinstance(labels, str) else
        '<list name="%s">%s</list>' % (attr, "".join(
            '<label value="%s"/>' % label for label in labels))
        for attr, labels in lists.items())
    return '<rule class="%s" name="%s">%s</rule>' % (rule_class, name, body)


class HostTestsKernelLayerTest(unittest.TestCase):
    """repo_shape.host_tests_kernel_layer: a test that does not run in a
    QEMU guest does not link the source that mounts the FUSE device
    (dcfs/main.cc: MountFuse) unless tools/host_tests_kernel_layer.txt lists
    it; the list only shrinks (docs/rules/style/tests-in-qemu.md).
    //bedrock:syscalls and //bedrock:backing_syscalls are not the kernel layer:
    //a
    call that needs a privilege fails with EPERM (russ, 2026-12-14). Nor is
    the device's reading and writing (ReadFuseDevice, DeviceMessageSource):
    thin wrappers of libraries that pure tests link."""

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name

    def problems(self, rules, listed=""):
        write(self.root, KERNEL_LIST, KERNEL_HEADER + listed)
        write(self.root, "graph.xml", '<?xml version="1.1"?><query>%s'
              "</query>\n" % "".join(rules))
        graph = repo_shape.query_graph(os.path.join(self.root, "graph.xml"))
        return repo_shape.host_tests_kernel_layer(self.root, graph)

    # A library of ours that compiles the mount's source.
    MOUNT = graph_rule("//t:lib", "cc_library", srcs=["//dcfs:main.cc"])
    # A host test that links it.
    LINKS = [
        graph_rule("//t:host_test", "cc_test", deps=["//t:lib"]),
        MOUNT,
    ]
    LAYER = "//dcfs:main.cc"

    def test_a_host_test_that_links_the_kernel_layer_is_refused(self):
        problems = self.problems(self.LINKS)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("//t:host_test: is a host test and links "
                      + self.LAYER, problems[0])
        self.assertIn("docs/rules/style/tests-in-qemu.md", problems[0])

    def test_a_host_test_that_compiles_the_mount_itself_is_refused(self):
        problems = self.problems([graph_rule(
            "//t:host_test", "cc_test", srcs=["//dcfs:main.cc"])])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("//t:host_test: is a host test and links "
                      + self.LAYER, problems[0])

    def test_a_host_test_that_links_only_the_syscall_wrappers_passes(self):
        for layer in ("//bedrock:syscalls", "//bedrock:backing_syscalls",
                      "//fusewire:session_loop"):
            with self.subTest(layer=layer):
                self.assertEqual([], self.problems([
                    graph_rule("//t:host_test", "cc_test", deps=["//t:lib"]),
                    graph_rule("//t:lib", "cc_library", deps=[layer]),
                ]))

    def test_the_mount_beside_the_syscall_wrappers_is_refused(self):
        problems = self.problems([
            graph_rule("//t:host_test", "cc_test",
                       deps=["//bedrock:syscalls", "//t:lib"]),
            self.MOUNT,
        ])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("links " + self.LAYER, problems[0])

    def test_a_host_sh_test_that_links_the_kernel_layer_is_refused(self):
        # Only run-qemu.sh makes an sh_test a guest test.
        problems = self.problems([
            graph_rule("//t:host_test", "sh_test", srcs=["//t:run.sh"],
                       deps=["//t:lib"]),
            self.MOUNT,
        ])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("//t:host_test: is a host test and links "
                      + self.LAYER, problems[0])

    def test_an_alias_of_a_kernel_library_is_followed(self):
        problems = self.problems([
            graph_rule("//t:host_test", "cc_test", deps=["//t:sys"]),
            graph_rule("//t:sys", "alias", actual="//t:lib"),
            self.MOUNT,
        ])
        self.assertEqual(1, len(problems), problems)
        self.assertIn("//t:host_test: is a host test and links "
                      + self.LAYER, problems[0])

    def test_a_listed_host_test_passes(self):
        self.assertEqual([], self.problems(
            self.LINKS, "//t:host_test | russ, 2026-12-10 | why\n"))

    def test_a_guest_test_may_carry_the_kernel_layer(self):
        # A QEMU guest test runs run-qemu.sh; its binary is in the guest.
        self.assertEqual([], self.problems([
            graph_rule("//t:guest_test", "sh_test",
                       srcs=["//test/qemu:scripts/run-qemu.sh"],
                       deps=["//t:lib"], data=["//t:bin"]),
            self.MOUNT,
            graph_rule("//t:bin", "cc_binary", deps=["//t:lib"]),
        ]))

    def test_data_and_non_tests_are_not_links(self):
        self.assertEqual([], self.problems([
            graph_rule("//t:host_test", "sh_test", data=["//t:bin"]),
            graph_rule("//t:bin", "cc_binary", deps=["//t:lib"]),
            self.MOUNT,
        ]))

    def test_a_row_for_a_test_that_no_longer_links_is_stale(self):
        problems = self.problems(
            [graph_rule("//t:host_test", "cc_test", deps=["//t:other"])],
            "//t:host_test | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/host_tests_kernel_layer.txt: lists "
                      "//t:host_test, which is not a host test that links "
                      "the kernel layer", problems[0])
        self.assertIn("remove its row", problems[0])

    def test_a_row_for_a_gone_target_is_stale(self):
        problems = self.problems(
            [], "//t:gone_test | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists //t:gone_test, which is not", problems[0])

    def test_a_row_without_three_fields_is_refused(self):
        problems = self.problems(self.LINKS, "//t:host_test | russ\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("without three non-empty fields", problems[0])

    def test_a_row_listed_twice_is_refused(self):
        row = "//t:host_test | russ, 2026-12-10 | why\n"
        problems = self.problems(self.LINKS, row + row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists //t:host_test 2 times", problems[0])

    def test_the_kernel_layer_names_a_source_of_the_tree(self):
        # The definition is a file: a rename of dcfs/main.cc that left the
        # label behind would make the check vacuous.
        self.assertEqual(("//dcfs:main.cc",), repo_shape.KERNEL_LAYER)
        for label in repo_shape.KERNEL_LAYER:
            package, _, name = label[2:].partition(":")
            self.assertTrue(
                os.path.isfile(os.path.join(REAL["root"], package, name)),
                label)


def mechanized_rule_file(mechanized):
    """A rule file's text whose front matter has this `mechanized:` value;
    the check reads no other key."""
    return ("---\nid: rule-x\nkind: local\nmechanized: %s\n---\n\nText.\n"
            % mechanized)


class RuleFileLinksTest(unittest.TestCase):
    """repo_shape.rule_links and repo_shape.rule_waits: a rule file links
    only files that exist, and waits only for rows that are open (F4031)."""

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name
        self.row("F10", "open (reopened)")
        self.row("F11", "deleted (stale)")

    def row(self, name, status):
        write(self.root, "docs/plan/followups/%s.tsv" % name,
              "%s\t2026-12-22\tx\tnow\ttext\t%s\n" % (name, status))

    def rule(self, body="Text.", waits=None, path="docs/rules/style/a.md"):
        write(self.root, path, "---\nid: rule-a\nmechanized: none\n%s---\n\n%s\n"
              % ("waits_for: %s\n" % waits if waits else "", body))

    def test_links_to_files_that_exist_pass(self):
        write(self.root, "docs/rules/style/b.md", "b\n")
        self.rule("[b](/docs/rules/style/b.md#x), [b](b.md), "
                  "[web](https://example.com/x), [here](#here)\n\n"
                  "[ref]: /docs/rules/style/b.md\n\n"
                  "```\n[code](/gone.md)\n```")
        self.assertEqual([], repo_shape.rule_links(self.root))

    def test_a_link_to_a_missing_rule_is_refused(self):
        self.rule("One.\n\nSee [gone](/docs/rules/process/gone.md).")
        found = repo_shape.rule_links(self.root)
        self.assertEqual(1, len(found), found)
        self.assertIn("docs/rules/style/a.md:8: links "
                      "docs/rules/process/gone.md, which does not exist",
                      found[0])

    def test_a_missing_relative_or_reference_link_is_refused(self):
        for body in ("[gone](gone.md)", "[g][g]\n\n[g]: gone.md"):
            with self.subTest(body=body):
                self.rule(body)
                found = repo_shape.rule_links(self.root)
                self.assertEqual(1, len(found), found)
                self.assertIn("docs/rules/style/gone.md", found[0])

    def test_a_template_is_not_a_rule_file(self):
        self.rule("[gone](/gone.md)", waits="F11",
                  path="docs/rules/style/_sections.md")
        self.assertEqual([], repo_shape.rule_links(self.root))
        self.assertEqual([], repo_shape.rule_waits(self.root))

    def test_a_rule_agents_md_links_says_when_it_applies(self):
        self.rule()
        write(self.root, "AGENTS.md", "1. A ([a](docs/rules/style/a.md)).\n")
        found = repo_shape.agents_md_rules_say_when(self.root)
        self.assertEqual(1, len(found), found)
        self.assertIn("docs/rules/style/a.md: has no applies_when", found[0])
        write(self.root, "docs/rules/style/a.md",
              "---\nid: rule-a\napplies_when: You write.\n---\n\nText.\n")
        self.assertEqual([], repo_shape.agents_md_rules_say_when(self.root))

    def test_a_rule_may_wait_for_an_open_row(self):
        self.rule(waits="[F10]")
        self.assertEqual([], repo_shape.rule_waits(self.root))

    def test_a_rule_that_waits_for_a_closed_row_is_refused(self):
        self.rule(waits="[F10, F11]")
        found = repo_shape.rule_waits(self.root)
        self.assertEqual(1, len(found), found)
        self.assertIn("docs/rules/style/a.md: waits_for names F11, which is "
                      "closed", found[0])

    def test_closing_the_row_refuses_the_rule_that_waits(self):
        self.rule(waits="F10")
        self.row("F10", "done")
        self.assertEqual(1, len(repo_shape.rule_waits(self.root)))

    def test_a_rule_that_waits_for_no_row_is_refused(self):
        for waits, expected in (("F99", "F99, which is no file of"),
                                ("[]", "an empty list")):
            with self.subTest(waits=waits):
                self.rule(waits=waits)
                found = repo_shape.rule_waits(self.root)
                self.assertEqual(1, len(found), found)
                self.assertIn(expected, found[0])


class FollowupDefectsTest(unittest.TestCase):
    """repo_shape.followup_defects: what tools/agents/followups.py finds
    wrong with a row file is a problem of the tree (F4086)."""

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name

    def row(self, owner, status):
        write(self.root, "docs/plan/followups/F1.tsv",
              "F1\t2026-12-26\t%s\tnow\ttext%s\n" % (owner, status))

    def test_a_tree_without_the_directory_passes(self):
        self.assertEqual([], repo_shape.followup_defects(self.root))

    def test_the_readme_and_the_build_file_are_no_rows(self):
        self.row("Product", "\topen")
        for name in ("README.md", "BUILD.bazel"):
            write(self.root, "docs/plan/followups/" + name, "x\ny\n")
        self.assertEqual([], repo_shape.followup_defects(self.root))

    def test_a_defect_is_refused_with_its_file(self):
        for owner, status, expected in (
                ("Main", "\topen", "owner 'Main' of an open row"),
                ("Product", "", "5 fields, want 6")):
            with self.subTest(owner=owner):
                self.row(owner, status)
                found = repo_shape.followup_defects(self.root)
                self.assertEqual(1, len(found), found)
                self.assertTrue(found[0].startswith(
                    "docs/plan/followups/F1.tsv: " + expected), found)


class MechanizedLabelsTest(unittest.TestCase):
    """repo_shape.mechanized_labels: every check a rule file's `mechanized:`
    names exists: a `//pkg:target` is a test of //tools:test_graph, a
    `repo_shape:NAME` a check of tools/repo_shape.py and a
    `style_matcher:NAME` a tools/style_matchers/NAME.query (AGENTS.md: a
    rule is a check that fails the build)."""

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name
        write(self.root, "tools/style_matchers/real_matcher.query", "m\n")

    # The tests the fixture graph holds, and a library that is not a test.
    GRAPH = [
        graph_rule("//t:real_test", "cc_test", deps=["//t:lib"]),
        graph_rule("//t:shell_test", "sh_test"),
        graph_rule("//t:lib", "cc_library"),
    ]

    def problems(self, rules):
        for path, mechanized in rules.items():
            write(self.root, path, mechanized_rule_file(mechanized))
        write(self.root, "graph.xml", '<?xml version="1.1"?><query>%s'
              "</query>\n" % "".join(self.GRAPH))
        graph = repo_shape.query_graph(os.path.join(self.root, "graph.xml"))
        return repo_shape.mechanized_labels(self.root, graph)

    def test_labels_that_name_existing_checks_pass(self):
        self.assertEqual([], self.problems({
            "docs/rules/style/a.md": "//t:real_test",
            "docs/rules/style/b.md": "repo_shape:ascii_only",
            "docs/rules/style/c.md": "style_matcher:real_matcher",
            "docs/rules/process/d.md": "none",
            "docs/rules/process/e.md":
                "[//t:shell_test, repo_shape:host_tests_kernel_layer, "
                "repo_shape:approved_settings, repo_shape:mechanized_labels]",
        }))

    def test_a_missing_target_is_refused(self):
        problems = self.problems({"docs/rules/style/a.md": "//t:gone_test"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/a.md: mechanized: names "
                      "//t:gone_test, which is no test target",
                      problems[0])
        self.assertIn("docs/rules/style/mechanize-rules.md", problems[0])

    def test_a_target_that_is_not_a_test_is_refused(self):
        problems = self.problems({"docs/rules/style/a.md": "//t:lib"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("names //t:lib, which is no test target",
                      problems[0])

    def test_a_missing_repo_shape_check_is_refused(self):
        problems = self.problems(
            {"docs/rules/design/a.md": "repo_shape:no_such_check"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/design/a.md: mechanized: names "
                      "repo_shape:no_such_check, which is no check of "
                      "tools/repo_shape.py", problems[0])

    def test_a_missing_style_matcher_is_refused(self):
        problems = self.problems(
            {"docs/rules/style/a.md": "style_matcher:no_such_matcher"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("names style_matcher:no_such_matcher, which has no "
                      "tools/style_matchers/no_such_matcher.query",
                      problems[0])

    def test_a_list_is_checked_item_by_item(self):
        problems = self.problems({"docs/rules/agents/a.md":
                                  "[//t:real_test, //t:gone_test, "
                                  "repo_shape:ascii_only, repo_shape:gone]"})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("names //t:gone_test", problems[0])
        self.assertIn("names repo_shape:gone", problems[1])

    def test_a_label_of_no_known_form_is_refused(self):
        problems = self.problems(
            {"docs/rules/style/a.md": "tools/agents/bash_guard.py"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("names tools/agents/bash_guard.py, which is neither "
                      "//pkg:target, repo_shape:NAME nor style_matcher:NAME",
                      problems[0])

    def test_an_empty_bracket_list_is_refused(self):
        # rules_gen parses `[]` as the empty list, which reads as `none`.
        for value in ("[]", "[ ]", "[,]"):
            with self.subTest(value=value):
                problems = self.problems({"docs/rules/style/a.md": value})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("docs/rules/style/a.md: mechanized: is an "
                              "empty list", problems[0])

    def test_an_indented_empty_bracket_list_is_refused(self):
        # rules_gen also reads the key with leading spaces.
        write(self.root, "docs/rules/style/a.md",
              "---\nid: rule-x\nkind: local\n mechanized: []\n---\n\nText.\n")
        problems = self.problems({})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/a.md: mechanized: is an empty list",
                      problems[0])

    def test_generated_pages_and_templates_are_not_rule_files(self):
        write(self.root, "docs/rules/style/_sections.md",
              mechanized_rule_file("//t:gone_test"))
        write(self.root, "docs/rules/mechanized.md",
              mechanized_rule_file("//t:gone_test"))
        self.assertEqual([], self.problems({}))

    def test_the_real_rule_files_fail_against_a_graph_without_their_tests(
            self):
        # The real rule files and style matchers, read against a graph that
        # holds none of their targets: every `//` label is refused, and only
        # those, so the real tree's other labels name real checks.
        problems = repo_shape.mechanized_labels(REAL["root"], {})
        self.assertTrue(problems)
        self.assertEqual([], [p for p in problems
                              if " which is no test target" not in p])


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
              "# fixture list\n# shrink-only: lines\n"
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


class RuleIndexesStaleTest(unittest.TestCase):
    """A file tools/rules_gen.py writes is what it writes now: a
    hand-written paragraph in the page is reported."""

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name
        good_tree(self.root)
        write_one_rule(self.root)

    def test_a_tree_of_current_files_is_clean(self):
        self.assertEqual([], repo_shape.rule_indexes_stale(self.root))

    def test_a_hand_written_paragraph_in_a_page_is_reported(self):
        with open(os.path.join(self.root, "docs/style.md"), "a",
                  encoding="utf-8") as f:
            f.write("\n**By hand.** Not in any rule file.\n")
        problems = repo_shape.rule_indexes_stale(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/style.md: is stale", problems[0])
        self.assertIn("bazel run //tools:rules_gen -- --write",
                      problems[0])

    def test_a_rule_file_that_does_not_parse_is_reported(self):
        write(self.root, "docs/rules/style/bare.md", "Just text.\n")
        problems = repo_shape.rule_indexes_stale(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/bare.md: has no front matter",
                      problems[0])
        self.assertIn("fix: ", problems[0])

    def test_a_missing_index_is_reported(self):
        os.remove(os.path.join(self.root, "docs/rules/mechanized.md"))
        problems = repo_shape.rule_indexes_stale(self.root)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/mechanized.md: is missing", problems[0])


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


class EveryCheckFailsItsMutationTest(CliFixture, unittest.TestCase):
    """Each check in CHECKS reports nothing on the tree every check passes
    (CliFixture's, a git repository) and at least one problem once its
    MUTATIONS entry has changed that tree: a check that always returned []
    would fail here."""

    def setUp(self):
        pass

    def tearDown(self):
        pass

    def tracked(self, check):
        """git's list of tracked files in the form `check` takes: the
        `--eol` entries for approved_binaries, the paths for the rest."""
        subprocess.run(["git", "add", "-A"], cwd=self.root, check=True)
        if check is repo_shape.approved_binaries:
            return subprocess.run(
                ["git", "ls-files", "-z", "--eol"], cwd=self.root,
                capture_output=True, text=True,
                check=True).stdout.split("\0")
        return subprocess.run(
            ["git", "ls-files"], cwd=self.root, capture_output=True,
            text=True, check=True).stdout.splitlines()

    def assert_message_has_its_parts(self, name, message):
        """`PATH: what; fix: FIX; see RULE`: the three parts, a fix that is
        not empty and a rule that begins with a file of the real tree,
        whatever built the message."""
        match = re.match(
            r"(?s)(\S[^;]*?): (.+); fix: (.+); see (\S+?),?(?:\s.*)?$",
            message)
        self.assertTrue(match, "%s: %r is not PATH: what; fix: FIX; see RULE" %
                        (name, message))
        self.assertTrue(match.group(3).strip(), (name, message))
        rule = match.group(4).split("#")[0]
        self.assertTrue(
            os.path.isfile(os.path.join(REAL["root"], rule)),
            "%s: %r cites %s, which is no file of the tree" % (
                name, message, rule))

    def test_each_check_is_clean_then_fails_its_mutation(self):
        for check in repo_shape.CHECKS:
            name = check.__name__
            with self.subTest(check=name):
                CliFixture.setUp(self)
                try:
                    self.init_git()
                    takes_tracked = ("tracked" in
                                     inspect.signature(check).parameters)

                    def run():
                        if takes_tracked:
                            return check(self.root, tracked=self.tracked(check))
                        return check(self.root)

                    self.assertEqual([], run())
                    MUTATIONS[name](self.root)
                    found = run()
                    self.assertTrue(found, name + " reports nothing")
                    for message in found:
                        self.assert_message_has_its_parts(name, message)
                finally:
                    CliFixture.tearDown(self)


class ErrorMessageTest(unittest.TestCase):

    def test_every_check_has_a_mutation(self):
        self.assertEqual(
            sorted(c.__name__ for c in repo_shape.CHECKS),
            sorted(MUTATIONS))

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

    def test_no_check_appends_a_bare_string_to_its_problems(self):
        """A message made outside problem() has no fix clause forced on it:
        what is appended to a problems list is a call (problem() or a twin
        of it), never a string, a format or an f-string."""
        with open(repo_shape.__file__, encoding="utf-8") as f:
            tree = ast.parse(f.read())
        raw = (ast.Constant, ast.BinOp, ast.JoinedStr)
        found = []
        for node in ast.walk(tree):
            if (isinstance(node, ast.Call) and
                    isinstance(node.func, ast.Attribute) and
                    node.func.attr in ("append", "extend") and
                    isinstance(node.func.value, ast.Name) and
                    "problem" in node.func.value.id and node.args):
                added = node.args[-1]
                if isinstance(added, ast.List):
                    found += [e.lineno for e in added.elts
                              if isinstance(e, raw)]
                elif isinstance(added, raw):
                    found.append(added.lineno)
        self.assertEqual([], found)


class RefusalClauseTest(unittest.TestCase):
    """refusal_clause: every *_refusal function of test/qemu/refusals.bzl
    returns None or a refusal(what, fix, rule) call whose rule is a file
    (docs/rules/style/bazel-style.md)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        write(self.root, "docs/rules/x.md",
              '# X\n\n## Section\n\nBody words.\n\n<a id="rule-x"></a>\n\n'
              '```\n## In a fence\n<a id="fenced"></a>\n```\n\n'
              '## Dup\n\n## Dup\n\n## Closed ##\n\n## C#\n')
        write(self.root, "docs/x.txt", "x\n")
        write(self.root, "test/qemu/README.md",
              "# R\n\n## Guest timeout (step 1)\n\n## Guest memory\n")
        write(self.root, "test/qemu/m.bzl",
              'def mac(arg, other):\n    """Doc.\n\n    Args:\n'
              '        arg: one,\n            two: wrapped.\n'
              '        other: three.\n    """\n\n'
              'def mac2(foo):\n    """Doc.\n\n    Args:\n\n'
              '        foo: one.\n\n    Returns:\n        x.\n    """\n\n'
              'def mac3():\n    """No args."""\n')
        write(self.root, "test/qemu/bad.bzl", "def mac(:\n")

    def tearDown(self):
        self.dir.cleanup()

    def problems(self, text):
        write(self.root, "test/qemu/refusals.bzl", text)
        return repo_shape.refusal_clause(self.root)

    def one(self, text, expected):
        found = self.problems(text)
        self.assertEqual(1, len(found), found)
        self.assertIn(expected, found[0])
        self.assertIn("; fix: ", found[0])
        self.assertIn("; see docs/rules/style/bazel-style.md", found[0])

    def test_no_refusals_file_is_clean(self):
        self.assertEqual([], repo_shape.refusal_clause(self.root))

    def test_a_refusal_function_that_returns_refusal_is_clean(self):
        self.assertEqual([], self.problems(
            'def x_refusal(a):\n'
            '    if a:\n'
            '        return refusal("what", "fix", "docs/rules/x.md")\n'
            '    if a > 1:\n'
            '        return\n'
            '    return None\n'))

    def test_a_heading_anchor_and_a_macro_arg_that_exist_are_clean(self):
        for rule in ('docs/rules/x.md, \\"Section\\"',
                     'docs/rules/x.md#section',
                     'docs/rules/x.md#rule-x',
                     'docs/rules/x.md#dup',
                     'docs/rules/x.md#dup-1',
                     'docs/rules/x.md#closed',
                     'docs/rules/x.md, \\"Closed\\"',
                     'docs/rules/x.md, \\"C#\\"',
                     'test/qemu/README.md, \\"Guest memory\\"',
                     'test/qemu/README.md#guest-timeout-step-1',
                     'test/qemu/README.md, \\"Guest timeout\\"',
                     'test/qemu/m.bzl, \\"mac: arg\\"',
                     'test/qemu/m.bzl, \\"mac: other\\"',
                     'test/qemu/m.bzl, \\"mac2: foo\\"'):
            with self.subTest(rule=rule):
                self.assertEqual([], self.problems(
                    'def x_refusal(a):\n'
                    '    return refusal("w", "f", "%s")\n' % rule))

    def test_a_repeated_heading_takes_the_next_free_number(self):
        # "Dup", "Dup 1", "Dup": GitHub gives dup, dup-1 and then dup-2,
        # since dup-1 is taken by the second heading.
        write(self.root, "docs/rules/y.md",
              "# Y\n\n## Dup\n\n## Dup 1\n\n## Dup\n\n## Dup\n")
        for anchor, clean in (("dup", True), ("dup-1", True),
                              ("dup-2", True), ("dup-3", True),
                              ("dup-4", False)):
            with self.subTest(anchor=anchor):
                found = self.problems(
                    'def x_refusal(a):\n'
                    '    return refusal("w", "f", "docs/rules/y.md#%s")\n'
                    % anchor)
                self.assertEqual(0 if clean else 1, len(found), found)

    def test_a_second_packages_refusals_file_is_read_alike(self):
        write(self.root, "formal/refusals.bzl",
              'def y_refusal(a):\n    return refusal("w", "f", '
              '"docs/rules/x.md, \\"Section\\"")\n'
              'def z_refusal(a):\n    return "raw"\n')
        found = repo_shape.refusal_clause(self.root)
        self.assertEqual(1, len(found), found)
        self.assertIn("formal/refusals.bzl:4: z_refusal returns something "
                      "other than a refusal() call", found[0])
        write(self.root, "formal/refusals.bzl",
              'def y_refusal(a):\n    return refusal("w", "f", '
              '"docs/rules/none.md")\n')
        found = repo_shape.refusal_clause(self.root)
        self.assertEqual(1, len(found), found)
        self.assertIn("formal/refusals.bzl:2: y_refusal cites "
                      "docs/rules/none.md, which is not a", found[0])

    def test_a_function_not_named_refusal_is_not_read(self):
        self.assertEqual([], self.problems(
            'def helper(a):\n    return "raw"\n'))

    def test_a_raw_string_return_is_reported(self):
        self.one('def x_refusal(a):\n    return "raw"\n',
                 "x_refusal returns something other than a refusal() call")

    def test_a_formatted_string_return_is_reported(self):
        self.one('def x_refusal(a):\n    return "a %s" % a\n',
                 "x_refusal returns something other than a refusal() call")

    def test_a_returned_local_is_reported(self):
        self.one('def x_refusal(a):\n    m = refusal("w", "f", "r")\n'
                 '    return m\n',
                 "x_refusal returns something other than a refusal() call")

    def test_another_function_called_is_reported(self):
        self.one('def x_refusal(a):\n    return other("w", "f", "r")\n',
                 "x_refusal returns something other than a refusal() call")

    def test_a_call_with_the_wrong_arguments_is_reported(self):
        for call in ('refusal("w", "f")', 'refusal("w", "f", "r", "x")',
                     'refusal(what = "w", fix = "f", rule = "r")'):
            with self.subTest(call=call):
                self.one('def x_refusal(a):\n    return %s\n' % call,
                         "x_refusal passes refusal() other than three "
                         "positional arguments")

    def test_a_rule_that_is_not_a_literal_is_reported(self):
        self.one('def x_refusal(a):\n    return refusal("w", "f", a)\n',
                 "x_refusal passes a rule that is not a string literal")

    def test_a_rule_file_that_does_not_exist_is_reported(self):
        self.one('def x_refusal(a):\n'
                 '    return refusal("w", "f", "docs/rules/none.md")\n',
                 "x_refusal cites docs/rules/none.md, which is not a "
                 ".md or .bzl file of the tree")

    def test_a_rule_file_that_is_not_md_or_bzl_is_reported(self):
        self.one('def x_refusal(a):\n'
                 '    return refusal("w", "f", "docs/x.txt")\n',
                 "x_refusal cites docs/x.txt, which is not a .md or .bzl")

    def test_a_quote_that_is_no_heading_is_reported(self):
        for quote in ("Other", "Body words", "In a fence", "Dup 1"):
            with self.subTest(quote=quote):
                self.one(
                    'def x_refusal(a):\n    return refusal("w", "f", '
                    '"docs/rules/x.md, \\"%s\\"")\n' % quote,
                    'x_refusal cites docs/rules/x.md, which has no "%s" '
                    'heading' % quote)

    def test_a_one_word_part_of_a_heading_is_reported(self):
        for quote in ("Guest", "Guest timeout (step", "Sect"):
            with self.subTest(quote=quote):
                rule = ("test/qemu/README.md" if quote.startswith("Guest")
                        else "docs/rules/x.md")
                self.one(
                    'def x_refusal(a):\n    return refusal("w", "f", '
                    '"%s, \\"%s\\"")\n' % (rule, quote),
                    'which has no "%s" heading' % quote)

    def test_a_bzl_quote_that_is_no_documented_arg_is_reported(self):
        for quote in ("mac: foo", "mac2: arg", "mac3: arg", "none: arg",
                      "arg", "mac: two"):
            with self.subTest(quote=quote):
                self.one(
                    'def x_refusal(a):\n    return refusal("w", "f", '
                    '"test/qemu/m.bzl, \\"%s\\"")\n' % quote,
                    'x_refusal cites test/qemu/m.bzl, which has no "%s" '
                    'documented as macro: arg' % quote)

    def test_a_quote_of_a_bzl_that_does_not_parse_is_reported(self):
        self.one('def x_refusal(a):\n    return refusal("w", "f", '
                 '"test/qemu/bad.bzl, \\"mac: arg\\"")\n',
                 'x_refusal cites test/qemu/bad.bzl, which has no "mac: arg"')

    def test_an_anchor_that_names_no_heading_is_reported(self):
        for rule in ("docs/rules/x.md#guest", "test/qemu/README.md#guest",
                     "docs/rules/x.md#in-a-fence", "docs/rules/x.md#dup-2",
                     "docs/rules/x.md#closed-", "docs/rules/x.md#fenced"):
            with self.subTest(rule=rule):
                self.one(
                    'def x_refusal(a):\n    return refusal("w", "f", '
                    '"%s")\n' % rule,
                    "which names no heading or anchor")

    def test_a_file_that_does_not_parse_is_reported(self):
        found = self.problems("def x_refusal(:\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("test/qemu/refusals.bzl: does not parse", found[0])
        self.assertIn("; fix: ", found[0])


class RepositoryRulesReproducibleTest(unittest.TestCase):
    """repository_rules_reproducible: each repository rule's
    implementation returns reproducible metadata, or a reason sits above
    the rule (docs/rules/style/bazel-style.md)."""

    MARKED = ("def _i(rctx):\n    return rctx.repo_metadata("
              "reproducible = True)\n")

    def problems(self, text, path="x/r.bzl"):
        with tempfile.TemporaryDirectory() as root:
            write(root, path, text)
            return repo_shape.repository_rules_reproducible(
                root, tracked=[path])

    def test_a_rule_that_returns_reproducible_metadata_is_clean(self):
        self.assertEqual([], self.problems(
            self.MARKED + "r = repository_rule(implementation = _i)\n"))

    def test_a_rule_with_a_reason_directly_above_is_clean(self):
        self.assertEqual([], self.problems(
            "# not reproducible: reads $HOME\n"
            "r = repository_rule(implementation = _i)\n"))

    def test_a_rule_without_either_is_reported(self):
        found = self.problems("r = repository_rule(implementation = _i)\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("x/r.bzl:1: ", found[0])
        self.assertIn("; fix: ", found[0])

    def test_false_is_not_reproducible(self):
        self.assertEqual(1, len(self.problems(
            "def _i(rctx):\n    return rctx.repo_metadata("
            "reproducible = False)\nr = repository_rule("
            "implementation = _i)\n")))

    def test_a_comment_or_docstring_naming_the_call_is_not_a_return(self):
        for text in (
                '"""It returns repo_metadata(reproducible = True)."""\n'
                "def _i(rctx):\n    pass\n"
                "r = repository_rule(implementation = _i)\n",
                "def _i(rctx):\n"
                "    # return rctx.repo_metadata(reproducible = True)\n"
                "    pass\nr = repository_rule(implementation = _i)\n"):
            with self.subTest(text=text):
                self.assertEqual(1, len(self.problems(text)))

    def test_of_two_rules_the_unmarked_one_is_reported(self):
        found = self.problems(
            self.MARKED + "def _j(rctx):\n    pass\n"
            "a = repository_rule(implementation = _i)\n"
            "b = repository_rule(implementation = _j)\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("x/r.bzl:6: ", found[0])

    def test_a_reason_excuses_only_the_rule_below_it(self):
        found = self.problems(
            "# not reproducible: reads $HOME\n"
            "a = repository_rule(implementation = _i)\n"
            "b = repository_rule(implementation = _j)\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("x/r.bzl:3: ", found[0])

    def test_a_return_in_a_branch_or_before_the_end_is_not_enough(self):
        for body in (
                "    if rctx.attr.x:\n        return rctx.repo_metadata("
                "reproducible = True)\n    return None\n",
                "    return None\n    return rctx.repo_metadata("
                "reproducible = True)\n"):
            with self.subTest(body=body):
                self.assertEqual(1, len(self.problems(
                    "def _i(rctx):\n" + body +
                    "r = repository_rule(implementation = _i)\n")))

    def test_the_receiver_is_the_contexts_parameter(self):
        self.assertEqual(1, len(self.problems(
            "def _i(rctx):\n    return other.repo_metadata("
            "reproducible = True)\n"
            "r = repository_rule(implementation = _i)\n")))

    def test_a_nested_function_of_the_name_does_not_stand_in(self):
        self.assertEqual(1, len(self.problems(
            "def _i(rctx):\n    return None\n"
            "def f():\n" + "".join(
                "    " + line + "\n" for line in
                self.MARKED.splitlines()) +
            "r = repository_rule(implementation = _i)\n")))

    def test_a_file_that_does_not_parse_is_reported(self):
        found = self.problems("repository_rule(\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("does not parse", found[0])

    def test_a_reason_with_no_words_does_not_excuse(self):
        self.assertEqual(1, len(self.problems(
            "# not reproducible:\nr = repository_rule("
            "implementation = _i)\n")))

    def test_another_name_ending_in_repository_rule_is_not_one(self):
        self.assertEqual([], self.problems(
            "r = my_repository_rule(implementation = _i)\n"))

    def test_a_file_without_a_repository_rule_is_not_read(self):
        self.assertEqual([], self.problems("def f():\n    pass\n"))


LOAD = 'load("//test/qemu:refusals.bzl", "x_refusal")\n'


class FailTakesRefusalsTest(unittest.TestCase):
    """fail_takes_refusals: in test/qemu's .bzl files, fail() takes a
    refusal of refusals.bzl (docs/rules/style/bazel-style.md)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name

    def tearDown(self):
        self.dir.cleanup()

    def problems(self, text, path="test/qemu/m.bzl"):
        write(self.root, path, text)
        return repo_shape.fail_takes_refusals(self.root, tracked=[path])

    def reported(self, text, expected, path="test/qemu/m.bzl"):
        found = self.problems(text, path)
        self.assertEqual(1, len(found), found)
        self.assertIn(expected, found[0])
        self.assertIn("; fix: ", found[0])
        self.assertIn("; see docs/rules/style/bazel-style.md", found[0])

    def test_a_call_of_a_loaded_refusal_is_clean(self):
        self.assertEqual([], self.problems(
            LOAD + 'def f(a):\n    fail(x_refusal(a))\n'))

    def test_a_name_bound_only_to_such_calls_is_clean(self):
        self.assertEqual([], self.problems(
            LOAD + 'def f(a):\n    r = x_refusal(a)\n    if r:\n'
            '        fail(r)\n    r = x_refusal(1)\n    if r:\n'
            '        fail(r)\n'))

    def test_fail_in_refusal_alone_is_clean_in_refusals_bzl(self):
        self.assertEqual([], self.problems(
            'def refusal(a):\n    fail(a)\n',
            "test/qemu/refusals.bzl"))

    def test_other_files_are_not_read(self):
        for path in ("third_party/llvm/llvm.bzl", "formal/BUILD.bazel",
                     "test/qemu/BUILD.bazel"):
            with self.subTest(path=path):
                self.assertEqual([], self.problems(
                    'def f():\n    fail("x")\n', path))

    def test_a_nested_directory_of_a_package_is_read(self):
        for path in ("test/qemu/sub/m.bzl", "formal/a/b/m.bzl",
                     "tools/sub/m.bzl"):
            with self.subTest(path=path):
                self.reported('def f():\n    fail("text")\n',
                              "calls fail() with something but a refusal",
                              path)

    def test_a_nested_package_that_is_not_in_the_table_is_not_read(self):
        for build in ("BUILD", "BUILD.bazel"):
            for path in ("tools/warnings/m.bzl", "test/qemu/sub/deep/m.bzl"):
                with self.subTest(build=build, path=path):
                    # A root of its own: a BUILD left by another case
                    # would make this one pass whatever `build` is.
                    with tempfile.TemporaryDirectory() as root:
                        write(root, path, 'def f():\n    fail("x")\n')
                        write(root, os.path.dirname(path) + "/" + build, "")
                        self.assertEqual([], repo_shape.fail_takes_refusals(
                            root, tracked=[path]))

    def test_a_relative_load_in_a_nested_file_is_the_packages(self):
        # A file below a package's directory with no BUILD of its own is in
        # that package, so ":refusals.bzl" is the package's file.
        for path in ("third_party/tlaplus/testonly/m.bzl",
                     "formal/a/b/m.bzl", "test/qemu/sub/m.bzl"):
            with self.subTest(path=path):
                self.assertEqual([], self.problems(
                    'load(":refusals.bzl", "y_refusal")\n'
                    'def f(a):\n    fail(y_refusal(a))\n', path))

    def test_a_package_in_the_table_is_its_own_though_nested(self):
        write(self.root, "tools/BUILD.bazel", "")
        write(self.root, "test/qemu/BUILD.bazel", "")
        self.reported('def f():\n    fail("text")\n',
                      "calls fail() with something but a refusal",
                      "tools/m.bzl")

    def test_a_second_converted_package_is_read_as_the_first(self):
        formal = 'load("//formal:refusals.bzl", "y_refusal")\n'
        for text in (
                formal + 'def f(a):\n    fail(y_refusal(a))\n',
                'load(":refusals.bzl", "y_refusal")\n'
                'def f(a):\n    fail(y_refusal(a))\n',
                LOAD + 'def f(a):\n    fail(x_refusal(a))\n'):
            with self.subTest(text=text):
                self.assertEqual([], self.problems(text, "formal/m.bzl"))
        self.reported('def f():\n    fail("text")\n',
                      "calls fail() with something but a refusal",
                      "formal/m.bzl")
        self.reported('load("//t:o.bzl", "y_refusal")\n'
                      'def f(a):\n    fail(y_refusal(a))\n',
                      "calls fail() with something but a refusal",
                      "formal/m.bzl")

    def test_every_package_of_the_table_is_read_alike(self):
        self.assertEqual(
            ["test/qemu", "formal", "third_party/tlaplus",
             "third_party/linux", "tools"],
            [directory for directory, _ in repo_shape.REFUSAL_PACKAGES])
        for directory, refusals in repo_shape.REFUSAL_PACKAGES:
            load = 'load("//%s:refusals.bzl", "y_refusal")\n' % (
                os.path.dirname(refusals))
            with self.subTest(directory=directory):
                self.assertEqual("refusals.bzl", os.path.basename(refusals))
                self.assertEqual(directory, os.path.dirname(refusals))
                self.assertEqual([], self.problems(
                    load + 'def f(a):\n    fail(y_refusal(a))\n',
                    directory + "/m.bzl"))
                self.reported('def f():\n    fail("text")\n',
                              "calls fail() with something but a refusal",
                              directory + "/m.bzl")

    def test_fail_in_a_packages_refusals_file_is_reported(self):
        self.reported('def refusal(a):\n    fail(a)\n',
                      "calls fail() in a refusals file",
                      "formal/refusals.bzl")

    def test_a_bare_string_is_reported(self):
        self.reported('def f():\n    fail("text")\n',
                      "calls fail() with something but a refusal")

    def test_a_local_string_is_reported(self):
        self.reported(LOAD + 'def f():\n    m = "text"\n    fail(m)\n',
                      "calls fail() with something but a refusal")

    def test_a_concatenation_is_reported(self):
        self.reported('def f(x):\n    fail("a" + x)\n',
                      "calls fail() with something but a refusal")

    def test_a_wrapper_of_fail_is_reported(self):
        self.reported('def die(m):\n    fail(m)\n',
                      "calls fail() with something but a refusal")

    def test_a_name_with_one_raw_binding_is_reported(self):
        self.reported(LOAD + 'def f(a):\n    r = x_refusal(a)\n'
                      '    r = "raw"\n    fail(r)\n',
                      "calls fail() with something but a refusal")

    def test_a_loop_variable_is_reported(self):
        self.reported(LOAD + 'def f(a):\n    for r in a:\n        fail(r)\n',
                      "calls fail() with something but a refusal")

    def test_a_parameter_is_reported_whatever_else_binds_it(self):
        self.reported(LOAD + 'def f(r):\n    r = x_refusal(1)\n'
                      '    fail(r)\n',
                      "calls fail() with something but a refusal")

    def test_a_name_never_bound_is_reported(self):
        self.reported('def f():\n    fail(r)\n',
                      "calls fail() with something but a refusal")

    def test_a_call_not_loaded_from_refusals_is_reported(self):
        self.reported('def x_refusal(a):\n    return a\n'
                      'def f(a):\n    fail(x_refusal(a))\n',
                      "calls fail() with something but a refusal")

    def test_a_load_not_from_refusals_is_reported(self):
        self.reported('load("//t:o.bzl", "x_refusal")\n'
                      'def f(a):\n    fail(x_refusal(a))\n',
                      "calls fail() with something but a refusal")

    def test_a_call_not_ending_refusal_is_reported(self):
        self.reported('load("//test/qemu:refusals.bzl", "virtio_devices")\n'
                      'def f(a):\n    fail(virtio_devices(a))\n',
                      "calls fail() with something but a refusal")

    def test_two_arguments_or_a_keyword_are_reported(self):
        for call in ('fail(x_refusal(1), x_refusal(2))',
                     'fail(x_refusal(1), sep = "")', 'fail()'):
            with self.subTest(call=call):
                self.reported(LOAD + 'def f():\n    %s\n' % call,
                              "calls fail() with something but a refusal")

    def test_a_parameter_or_local_named_like_a_loaded_refusal_is_reported(
            self):
        for body in ('def f(x_refusal):\n    fail(x_refusal(1))\n',
                     'def f():\n    x_refusal = lambda a: a\n'
                     '    fail(x_refusal(1))\n',
                     'def x_refusal(a):\n    return a\n'
                     'def f():\n    fail(x_refusal(1))\n'):
            with self.subTest(body=body):
                self.reported(
                    LOAD + body,
                    "rebinds x_refusal, which it loads from refusals.bzl")

    def test_an_aliased_load_is_reported(self):
        found = self.problems(
            'load(":refusals.bzl", r = "x_refusal")\n'
            'def f(a):\n    fail(r(a))\n')
        self.assertEqual(2, len(found), found)
        self.assertIn("loads x_refusal from refusals.bzl under the alias r",
                      found[0])
        self.assertIn("calls fail() with something but a refusal", found[1])

    def test_fail_used_as_a_value_is_reported(self):
        self.reported('def f():\n    g = fail\n',
                      "uses fail as a value, not a call")

    def test_fail_outside_refusal_in_refusals_bzl_is_reported(self):
        self.reported('def x_refusal(a):\n    fail("x")\n',
                      "calls fail() outside refusal()",
                      "test/qemu/refusals.bzl")
        self.reported('fail("x")\n', "calls fail() outside refusal()",
                      "test/qemu/refusals.bzl")

    def test_a_file_that_does_not_parse_is_reported(self):
        self.reported("def f(:\n", "does not parse")


FDS_LIST = "tools/repo_shape_fds_never_paths.txt"
FDS_HEADER = "# path | function | reason\n"
FDS_RULE = "docs/rules/design/fds-never-paths.md"
# Fixture wrappers, in the shapes of bedrock/syscalls.h and
# bedrock/backing_syscalls.h: a path-only call, *at calls (one of them with
# the path after the directory, as symlinkat), descriptor calls and a call
# that takes a string that is no path.
FDS_SYSCALLS_H = """namespace dcfs::syscalls {
// open(2), with a path.
absl::StatusOr<FileDescriptor> open(std::string_view path, int flags,
                                    mode_t mode = 0);
absl::StatusOr<std::string> mkdtemp(std::string_view pattern);
absl::StatusOr<FileDescriptor> mkstemp(std::string &pattern);
absl::StatusOr<struct stat> fstat(const FileDescriptor &fd);
absl::StatusOr<FileDescriptor> openat(DirFd dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);
absl::Status symlinkat(std::string_view target, DirFd newdirfd,
                       std::string_view linkpath);
void syslog(int priority, std::string_view message);
absl::Status mount(const char *source, std::string_view target,
                   const char *fstype, unsigned long flags, const void *data);
}  // namespace dcfs::syscalls
"""
FDS_BACKING_H = """namespace dcfs {
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);
absl::Status BackingTruncate(std::string_view path, off_t length);
absl::Status BackingFsync(const FileDescriptor &fd);
absl::StatusOr<int> BackingIoctl(const FileDescriptor &fd, uint64_t request,
                          auto &&...args) {
  return syscalls::ioctl(fd, request, args...);
}
}  // namespace dcfs
"""


class FdsNeverPathsTest(unittest.TestCase):
    """repo_shape.fds_never_paths: a shipped source calls a wrapper of
    bedrock/syscalls.h or bedrock/backing_syscalls.h that resolves a path from
    the current directory or from / only in a function that
    tools/repo_shape_fds_never_paths.txt lists, with its reason; the list
    only shrinks (docs/rules/design/fds-never-paths.md)."""

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name
        write(self.root, "bedrock/syscalls.h", FDS_SYSCALLS_H)
        write(self.root, "bedrock/backing_syscalls.h", FDS_BACKING_H)

    def problems(self, files, listed=""):
        write(self.root, FDS_LIST, FDS_HEADER + listed)
        sources = []
        for path, text in files.items():
            write(self.root, "src/" + path, text)
            sources.append((path, os.path.join(self.root, "src", path)))
        return repo_shape.fds_never_paths(self.root, sources)

    def test_the_path_wrappers_are_read_from_the_headers(self):
        self.assertEqual(
            ({"open", "mkdtemp", "mkstemp", "mount"}, {"openat", "symlinkat"},
             {"BackingTruncate"}, {"BackingOpenat"}),
            repo_shape.path_wrappers(self.root))

    def test_a_header_with_no_path_wrapper_is_reported(self):
        # A parse that finds nothing would pass every source: refused.
        write(self.root, "bedrock/syscalls.h", "namespace dcfs::syscalls {}\n")
        problems = self.problems({})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("bedrock/syscalls.h: declares no wrapper that takes a "
                      "path", problems[0])

    def test_an_unlisted_path_call_is_reported_with_its_function(self):
        problems = self.problems({"dcfs/a.cc":
                                  "namespace dcfs {\n"
                                  "absl::Status Serve(int x) {\n"
                                  "  auto fd = syscalls::open(\"/x\", 0);\n"
                                  "  return fd.status();\n"
                                  "}\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:3: Serve calls syscalls::open, which "
                      "resolves a path from the current directory or from /",
                      problems[0])
        self.assertIn(FDS_RULE, problems[0])

    def test_a_listed_function_is_clean(self):
        self.assertEqual([], self.problems(
            {"dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);\n"
                          "  ::bedrock::syscalls::mkdtemp(p);\n}\n"},
            "dcfs/a.cc | Start | startup: opens SOURCE\n"))

    def test_a_path_call_after_the_mount_in_run_daemon_is_reported(self):
        # dcfs/main.cc's list row is PrepareDaemon, the startup before
        # fuse_session_mount: a path call RunDaemon makes after the mount is
        # a finding, though RunDaemon calls PrepareDaemon.
        main = ("namespace dcfs {\nnamespace {\n"
                "absl::Status PrepareDaemon(const Args &args) {\n"
                "  return BackingOpenat(DirFd::Cwd(), args.source, 0)"
                ".status();\n}\n"
                "absl::Status RunDaemon(const Args &args) {\n"
                "  RETURN_IF_ERROR(PrepareDaemon(args));\n"
                "  fuse_session_mount(session, mountpoint);\n"
                "  return syscalls::open(\"/run/x\", 0).status();\n}\n"
                "}  // namespace\n}  // namespace dcfs\n"
                # After the calls, so that they keep their line numbers.
                "#include \"bedrock/backing_syscalls.h\"\n")
        listed = "dcfs/main.cc | PrepareDaemon | startup: opens SOURCE\n"
        problems = self.problems({"dcfs/main.cc": main}, listed)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/main.cc:9: RunDaemon calls syscalls::open",
                      problems[0])

    def test_the_row_must_name_the_same_file(self):
        problems = self.problems(
            {"dcfs/b.cc": "void Start() {\n  syscalls::open(p, 0);\n}\n",
             "dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);\n}\n"},
            "dcfs/a.cc | Start | startup: opens SOURCE\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/b.cc:2: Start calls syscalls::open", problems[0])

    def test_an_at_call_from_the_current_directory_is_reported(self):
        # A header's bare calls are read (a_bare_call_in_a_header_is_a_call),
        # with or without the namespace that a caller outside of it writes.
        for call in ("BackingOpenat(DirFd::Cwd(), name, O_RDONLY)",
                     "BackingOpenat(DirFd::kCwd, name, O_RDONLY)",
                     "dcfs::BackingOpenat(DirFd::Cwd(), name, O_RDONLY)",
                     "bedrock::BackingOpenat(DirFd::Cwd(), name, O_RDONLY)",
                     "::bedrock::syscalls::openat(DirFd::Cwd(), name)",
                     "syscalls::openat(DirFd::Cwd(), name)",
                     "syscalls::symlinkat(target, DirFd::Cwd(), name)"):
            with self.subTest(call=call):
                problems = self.problems(
                    {"dcfs/a.h": "void Lookup() {\n  %s;\n}\n" % call})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.h:2: Lookup calls ", problems[0])

    def test_an_at_call_with_an_absolute_path_is_reported(self):
        for path in ('"/etc/x"', 'absl::StrCat("/proc/", pid, "/stat")',
                     "ProcFdPath(fd)", "ProcFdInfoPath(fd)"):
            with self.subTest(path=path):
                problems = self.problems({"dcfs/a.h":
                                          "void Lookup() {\n"
                                          "  BackingOpenat(dir, %s, 0);\n"
                                          "}\n" % path})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.h:2: Lookup calls BackingOpenat",
                              problems[0])

    def test_an_at_call_on_a_held_directory_is_clean(self):
        self.assertEqual([], self.problems({"dcfs/a.h":
                                            "void Lookup() {\n"
                                            "  BackingOpenat(dir, name, 0);\n"
                                            "  syscalls::openat(\n"
                                            "      parent, \"child\");\n"
                                            "  BackingFsync(fd);\n"
                                            "  syscalls::fstat(fd);\n"
                                            "  syscalls::syslog(1, \"/x\");\n"
                                            "}\n"}))

    def test_comments_strings_members_and_other_namespaces_are_not_calls(self):
        self.assertEqual([], self.problems({"dcfs/a.cc":
                                            "void F() {\n"
                                            "  // syscalls::open(p, 0)\n"
                                            "  /* BackingTruncate(p, 0) */\n"
                                            "  s = \"syscalls::open(p, 0)\";\n"
                                            "  file.open(p);\n"
                                            "  ptr->open(p);\n"
                                            "  std::open(p);\n"
                                            "  other::syscalls::open(p);\n"
                                            "  BackingTruncate(p, 0);\n"
                                            "}\n"}))

    def test_a_declaration_is_not_a_call(self):
        self.assertEqual([], self.problems({"dcfs/a.h":
                                            "namespace dcfs {\n"
                                            "absl::Status BackingTruncate(\n"
                                            "    std::string_view path, "
                                            "off_t length);\n"
                                            "}\n"}))

    def test_an_include_after_the_calls_still_makes_them_calls(self):
        problems = self.problems({"dcfs/backing.cc":
                                  "namespace dcfs {\n"
                                  "absl::Status TruncateOPath(int fd) {\n"
                                  "  return BackingTruncate(ProcFdPath(fd), 0);\n"
                                  "}\n"
                                  "absl::Status Reopen(int fd) {\n"
                                  "  return BackingOpenat(DirFd::Cwd(), p, 0);\n"
                                  "}\n"
                                  # Where the include stands does not
                                  # matter to the check; here, the calls
                                  # above keep their line numbers.
                                  "#include \"bedrock/backing_syscalls.h\"\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("dcfs/backing.cc:3: TruncateOPath calls BackingTruncate",
                      problems[0])
        self.assertIn("dcfs/backing.cc:6: Reopen calls BackingOpenat", problems[1])

    def test_a_bare_call_in_a_source_that_includes_the_wrappers_is_a_call(self):
        # Flat dcfs, where the wrappers are: the include, not a namespace,
        # says a bare name may be a wrapper's.
        problems = self.problems({"dcfs/clone.cc":
                                  "#include \"bedrock/backing_syscalls.h\"\n"
                                  "namespace dcfs {\n"
                                  "absl::Status Reopen(int fd) {\n"
                                  "  return BackingOpenat(DirFd::Cwd(), p, 0);\n"
                                  "}\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/clone.cc:4: Reopen calls BackingOpenat", problems[0])

    def test_a_bare_call_in_a_header_is_a_call(self):
        # misc-include-cleaner does not read a header as a main file, so a
        # header may reach the wrappers through another header: every
        # header's bare calls are read, include or not.
        problems = self.problems({"dcfs/a.h":
                                  "namespace dcfs {\n"
                                  "inline absl::Status Cut(int fd) {\n"
                                  "  return BackingTruncate(ProcFdPath(fd), 0);\n"
                                  "}\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.h:3: Cut calls BackingTruncate", problems[0])

    def test_a_source_without_the_include_is_not_read_bare(self):
        # A .cc file that calls a wrapper includes its header itself
        # (misc-include-cleaner), so without the include a bare name is some
        # other function's (a fixture's, a helper's).
        self.assertEqual([], self.problems({"dcfs/b.cc":
                                            "namespace dcfs {\n"
                                            "absl::Status Cut(int fd) {\n"
                                            "  return BackingTruncate(p, 0);\n"
                                            "}\n"
                                            "}  // namespace dcfs\n"}))

    def test_the_wrappers_own_definitions_are_not_read(self):
        self.assertEqual([], self.problems({
            "bedrock/backing_syscalls.cc":
                "namespace dcfs {\n"
                "absl::Status BackingTruncate(std::string_view path, off_t n) {\n"
                "  return syscalls::truncate(path, n);\n}\n}\n",
            "bedrock/syscalls.cc":
                "absl::Status open(std::string_view path, int flags) {\n"
                "  return Check(::open(p, flags));\n}\n"}))

    def test_a_method_lambda_and_constructor_take_their_functions_name(self):
        problems = self.problems({"dcfs/a.cc":
                                  "Foo::Foo(int x) : a_{x}, b_(x) {\n"
                                  "  syscalls::open(p, 0);\n"
                                  "}\n"
                                  "absl::StatusOr<struct stat> Foo::Bar() "
                                  "const {\n"
                                  "  auto f = [&]() {\n"
                                  "    if (x) { syscalls::open(p, 0); }\n"
                                  "  };\n"
                                  "}\n"
                                  "class Baz {\n"
                                  " public:\n"
                                  "  void Qux() { syscalls::open(p, 0); }\n"
                                  "};\n"})
        self.assertEqual(
            ["dcfs/a.cc:2: Foo::Foo calls syscalls::open",
             "dcfs/a.cc:6: Foo::Bar calls syscalls::open",
             "dcfs/a.cc:11: Baz::Qux calls syscalls::open"],
            [p.split(", which")[0] for p in problems])

    def test_a_call_outside_any_function_is_reported_as_file_scope(self):
        problems = self.problems({"dcfs/a.cc":
                                  "auto kFd = syscalls::open(p, 0);\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:1: (file scope) calls syscalls::open",
                      problems[0])

    def test_a_row_whose_function_no_longer_calls_one_is_reported(self):
        problems = self.problems({"dcfs/a.cc": "void Start() {}\n"},
                                 "dcfs/a.cc | Start | startup: why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("%s: lists dcfs/a.cc | Start, which calls no wrapper "
                      "that resolves a path" % FDS_LIST, problems[0])

    def test_a_row_without_a_reason_is_reported(self):
        for row in ("dcfs/a.cc | Start\n", "dcfs/a.cc | Start | \n",
                    "dcfs/a.cc | | why\n"):
            with self.subTest(row=row):
                problems = self.problems(
                    {"dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);"
                                  "\n}\n"}, row)
                self.assertTrue(problems)
                self.assertIn("three non-empty fields", problems[0])

    def test_a_duplicate_row_is_reported(self):
        row = "dcfs/a.cc | Start | startup: why\n"
        problems = self.problems(
            {"dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);\n}\n"},
            row + row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists dcfs/a.cc | Start 2 times", problems[0])

    FINDING_CODE = {"dcfs/a.cc": "void Serve() {\n  syscalls::open(p, 0);\n}\n"}

    def test_a_finding_row_with_its_owner_is_clean(self):
        for owner in ("Product", "Mechanization"):
            with self.subTest(owner=owner):
                self.assertEqual([], self.problems(
                    self.FINDING_CODE,
                    "finding | dcfs/a.cc:Serve | owner: %s | fds-only, "
                    "russ 2026-12-11\n" % owner))

    def test_a_finding_row_needs_a_known_owner_and_a_ruling(self):
        for row in ("finding | dcfs/a.cc:Serve | owner: Someone | why\n",
                    "finding | dcfs/a.cc:Serve | Product | why\n",
                    "finding | dcfs/a.cc:Serve | owner: Product\n",
                    "finding | dcfs/a.cc:Serve | owner: Product | \n",
                    "finding | dcfs/a.cc | owner: Product | why\n"):
            with self.subTest(row=row):
                problems = self.problems(self.FINDING_CODE, row)
                self.assertTrue(problems)
                self.assertIn("finding | PATH:FUNCTION | owner: Product|"
                              "Mechanization | ruling", problems[0])

    def test_a_finding_row_that_matches_no_call_is_refused(self):
        # A fix removes its rows: a finding row left behind fails.
        problems = self.problems(
            {"dcfs/a.cc": "void Serve() {}\n"},
            "finding | dcfs/a.cc:Serve | owner: Product | fds-only, "
            "russ 2026-12-11\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists dcfs/a.cc | Serve, which calls no wrapper that "
                      "resolves a path", problems[0])

    def test_the_real_list_refuses_a_new_path_call(self):
        # The real headers and list: a function no row names, calling the
        # real wrappers, is reported (the list is no blanket pass).
        sources = []
        path = os.path.join(self.root, "src/dcfs/injected.cc")
        write(self.root, "src/dcfs/injected.cc",
              "void AfterMount() {\n"
              "  syscalls::stat(\"/\");\n"
              "  BackingOpenat(DirFd::Cwd(), \"x\", 0);\n"
              "}\n"
              # After the calls, so that they keep their line numbers.
              "#include \"bedrock/backing_syscalls.h\"\n")
        sources.append(("dcfs/injected.cc", path))
        problems = [p for p in repo_shape.fds_never_paths(REAL["root"],
                                                          sources)
                    if p.startswith("dcfs/injected.cc")]
        self.assertEqual(
            ["dcfs/injected.cc:2: AfterMount calls syscalls::stat",
             "dcfs/injected.cc:3: AfterMount calls BackingOpenat"],
            [p.split(", which")[0] for p in problems])


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            # Not realpath: the declared files are beside the anchor in the
            # runfiles, and its real path is the checkout.
            REAL["root"] = os.path.dirname(
                os.path.abspath(arg[len("anchor="):]))
        elif arg.startswith("settings_fixture="):
            REAL["settings_fixture"] = arg[len("settings_fixture="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


class AgentsMdLinksTest(unittest.TestCase):
    """agents_md_links: every relative link in AGENTS.md names a file in
    the tree, so a renamed or deleted rule file fails the build."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name

    def problems(self, agents, files=()):
        write(self.root, "AGENTS.md", agents)
        for path in files:
            write(self.root, path, "x\n")
        return repo_shape.agents_md_links(self.root)

    def test_a_link_to_an_existing_file_passes(self):
        self.assertEqual([], self.problems(
            "1. Test first ([test](docs/rules/style/test-first.md)).\n",
            ["docs/rules/style/test-first.md"]))

    def test_a_link_to_a_missing_file_fails(self):
        problems = self.problems(
            "1. Gone ([gone](docs/rules/style/gone.md)).\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("AGENTS.md:1: links docs/rules/style/gone.md, which "
                      "does not exist", problems[0])

    def test_an_anchor_a_url_and_a_leading_slash_are_handled(self):
        self.assertEqual([], self.problems(
            "[a](/docs/a.md#part) [b](https://example.com/x) [c](#top)\n",
            ["docs/a.md"]))
        problems = self.problems("[a](/docs/b.md#part)\n")
        self.assertIn("links docs/b.md", problems[0])

    def test_a_tree_without_agents_md_has_nothing_to_check(self):
        self.assertEqual([], repo_shape.agents_md_links(self.root))

    def test_a_link_split_over_two_lines_is_read(self):
        problems = self.problems("See [the\nrule](docs/missing.md).\n")
        self.assertIn("AGENTS.md:2: links docs/missing.md", problems[0])


class NoAlpineLabelsTest(unittest.TestCase):
    """no_alpine_labels: a build file naming an Alpine repository or package
    fails, so Alpine stays gone (F1338 S11)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = self.dir.name

    def problems(self, path, text):
        write(self.root, path, text)
        return repo_shape.no_alpine_labels(self.root, [path])

    def test_a_repository_label_in_a_build_file_fails(self):
        problems = self.problems("t/BUILD.bazel", 'data = ["@alpine_qemu//:q"]\n')
        self.assertEqual(1, len(problems), problems)
        self.assertIn("t/BUILD.bazel:1: names an Alpine", problems[0])

    def test_the_package_label_in_a_bzl_file_fails(self):
        self.assertEqual(1, len(self.problems(
            "t/x.bzl", 'load("//third_party/alpine:alpine.bzl", "p")\n')))

    def test_the_module_file_is_read(self):
        self.assertEqual(1, len(self.problems(
            "MODULE.bazel", 'alpine_package = use_repo_rule("@alpine_x//:y")\n')))

    def test_a_use_repo_of_an_alpine_name_fails(self):
        self.assertEqual(1, len(self.problems(
            "MODULE.bazel", 'use_repo(ext, "alpine_x")\n')))

    def test_an_alpine_url_under_any_name_fails(self):
        self.assertEqual(1, len(self.problems(
            "MODULE.bazel",
            'http_file(name = "x", urls = '
            '["https://dl-cdn.alpinelinux.org/alpine/x.apk"])\n')))

    def test_a_debian_label_and_other_files_pass(self):
        self.assertEqual([], self.problems(
            "t/BUILD.bazel", 'data = ["//test/env:qemu_system"]\n'))
        self.assertEqual([], self.problems("t/x.cc", '"@alpine_x//:x"\n'))


class CodeAfterMainTest(unittest.TestCase):
    """The `if __name__ == "__main__":` block is the last of a Python file: a
    test class after it is never run."""

    BLOCK = 'if __name__ == "__main__":\n    unittest.main()\n'

    def problems(self, text):
        with tempfile.TemporaryDirectory() as root:
            write(root, "tools/x_test.py", text)
            return repo_shape.code_after_main(root,
                                              tracked=["tools/x_test.py"])

    def test_a_class_after_it_is_reported(self):
        found = self.problems("import unittest\n\n" + self.BLOCK +
                              "\n\nclass Late(unittest.TestCase):\n    pass\n")
        self.assertEqual(1, len(found))
        self.assertIn("tools/x_test.py:7", found[0])
        self.assertIn("never", found[0])

    def test_nothing_after_it_or_no_such_block_is_right(self):
        for text in ("class T:\n    pass\n\n\n" + self.BLOCK,
                     self.BLOCK + "# a comment\n", "x = 1\n", ""):
            self.assertEqual([], self.problems(text), text)


class FilesystemChoicesTest(unittest.TestCase):
    """What dcfs does differently for one backing file system stands in one
    place (docs/rules/design/filesystem-choices-in-one-place.md)."""

    LIST = "tools/repo_shape_filesystem_choices.txt"

    def problems(self, text, path="dcfs/x.cc", known=""):
        with tempfile.TemporaryDirectory() as root:
            write(root, self.LIST, known)
            write(root, path, text)
            return repo_shape.filesystem_choices(root, tracked=[path])

    def test_a_name_or_a_constant_of_a_file_system_is_reported(self):
        for line in ("if (f_type == BTRFS_SUPER_MAGIC) return 1;",
                     "case XFS_SUPER_MAGIC:",
                     "uint64_t first = BTRFS_FIRST_FREE_OBJECTID;",
                     "Call<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &args);",
                     'if (type == "ext4") return 1;',
                     'return "ext2/3/4";',
                     "case MSDOS_SUPER_MAGIC:",
                     "case SOME_NEW_SUPER_MAGIC:",
                     "case CIFS_MAGIC_NUMBER:",
                     'if (type == "vfat" || type == "cifs") return 1;',
                     'if (type == "9p") return 1;',
                     'if (type == "nfs4") return 1;',
                     'if (type == "hfs") return 1;',
                     "if (f_type == 0xEF53) return 1;",
                     "if (f_type == 0x9123683e) return 1;"):
            found = self.problems("// top\n" + line + "\n")
            self.assertEqual(1, len(found), line)
            self.assertIn("dcfs/x.cc", found[0])
            self.assertIn("generic", found[0])

    def test_what_chooses_nothing_is_right(self):
        for line in ("// ext4 (EXT4_SUPER_MAGIC) commits every 5 s",
                     "#include <linux/btrfs.h>",
                     "if (f_type != PROC_SUPER_MAGIC) return;",
                     "if (f_type != kFusectlSuperMagic) return;",
                     'return "nfsd is not a file system";',
                     'LOG(ERROR) << "a stopped ext4 does";',
                     'Mount("fuse.dcfs");',
                     "int next = 0xEF531;",
                     'Trace("statx, BTRFS_IOC_GET_SUBVOL_INFO");'):
            self.assertEqual([], self.problems(line + "\n"), line)

    def test_tests_and_the_places_that_define_are_no_choice(self):
        line = "int x = BTRFS_IOC_SYNC + EXT4_SUPER_MAGIC;\n"
        for path in ("dcfs/x_test.cc", "dcfs/testonly/x.cc", "tools/x.cc",
                     "bedrock/ioctl_requests.h", "dcfs/cache_fs_regime.cc"):
            self.assertEqual([], self.problems(line, path), path)

    def test_an_allowed_name_is_allowed_in_its_file_alone(self):
        self.assertEqual([], self.problems('f("overlay");\n',
                                           "dcfs/mounts_below.cc"))
        self.assertEqual(1, len(self.problems('f("overlay");\n')))
        self.assertEqual(1, len(self.problems('f("xfs");\n',
                                              "dcfs/mounts_below.cc")))

    def test_the_list_holds_today_and_only_shrinks(self):
        two = "case XFS_SUPER_MAGIC:\ncase EXT4_SUPER_MAGIC:\n"
        self.assertEqual([], self.problems(two, known="dcfs/x.cc 2\n"))
        grown = self.problems(two, known="dcfs/x.cc 1\n")
        self.assertEqual(1, len(grown))
        stale = self.problems(two, known="dcfs/x.cc 3\n")
        self.assertIn("only shrinks", stale[0])


class NodeHashWithoutReasonTest(unittest.TestCase):
    """A node_hash_map or node_hash_set says why the keys must stay put too
    (docs/rules/style/hash-table-choice.md)."""

    def problems(self, text, path="tools/x.cc"):
        with tempfile.TemporaryDirectory() as root:
            write(root, path, text)
            return repo_shape.node_hash_without_reason(root, tracked=[path])

    def test_a_use_with_no_comment_is_reported(self):
        found = self.problems("#include \"absl/container/node_hash_map.h\"\n"
                              "\nabsl::node_hash_map<int, int> by_id;\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("tools/x.cc:3", found[0])
        self.assertIn("flat_hash_map<Key, std::unique_ptr<Value>>", found[0])

    def test_a_comment_that_names_only_the_values_is_reported(self):
        self.assertEqual(1, len(self.problems(
            "// A node map: Get returns a reference to a value.\n"
            "absl::node_hash_set<int> ids;\n")))

    def test_a_comment_above_or_on_the_line_that_names_the_keys_is_right(self):
        self.assertEqual([], self.problems(
            "// The keys stay put too: a view of each is held.\n"
            "absl::node_hash_map<std::string, int> a;\n"))
        self.assertEqual([], self.problems(
            "absl::node_hash_map<int, int> b;  // keys are viewed\n"))
        self.assertEqual([], self.problems(
            "/* A key is\n   kept by address. */\n"
            "absl::node_hash_set<int> c;\n"))

    def test_one_comment_covers_the_declarations_that_follow_it(self):
        self.assertEqual([], self.problems(
            "// Each key is viewed by the others.\n"
            "absl::node_hash_map<int, int> a;\n"
            "absl::node_hash_map<int, int> b;\n"))
        found = self.problems(
            "// Each key is viewed by the others.\n"
            "absl::node_hash_map<int, int> a;\n"
            "int x;\n"
            "absl::node_hash_map<int, int> b;\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("tools/x.cc:4", found[0])

    def test_a_comment_after_code_is_not_the_block_above(self):
        found = self.problems(
            "int x;  // the key\n"
            "absl::node_hash_map<int, int> a;\n")
        self.assertEqual(1, len(found), found)

    def test_a_name_in_a_comment_a_string_or_another_tree_is_not_a_use(self):
        self.assertEqual([], self.problems(
            "// absl::node_hash_map<int, int> is not used\n"
            "const char *s = \"absl::node_hash_set<int>\";\n"))
        self.assertEqual([], self.problems(
            "absl::node_hash_map<int, int> a;\n",
            path="tools/style_matchers/x_bad.cc"))
        self.assertEqual([], self.problems(
            "absl::node_hash_map<int, int> a;\n", path="other/x.cc"))
        self.assertEqual([], self.problems(
            "absl::node_hash_map<int, int> a;\n", path="tools/x.py"))


class DebugLoggingTest(unittest.TestCase):
    """DLOG, DVLOG and DCHECK are out: the shipped binary is the tested one
    (docs/rules/style/abseil-logging.md)."""

    def problems(self, text, path="dcfs/x.cc"):
        with tempfile.TemporaryDirectory() as root:
            write(root, path, text)
            return repo_shape.debug_logging(root, tracked=[path])

    def test_each_debug_macro_is_reported_in_code(self):
        for call in ("DLOG(INFO) << 1;", "DVLOG(2) << 1;",
                     "DCHECK(x);", "DCHECK_EQ(a, b);", "DPLOG(ERROR) << 1;",
                     "DLOG_IF(INFO, x) << 1;", "ABSL_DCHECK(x);"):
            with self.subTest(call=call):
                found = self.problems("void f() {\n  %s\n}\n" % call)
                self.assertEqual(1, len(found), found)
                self.assertIn("dcfs/x.cc:2", found[0])
                self.assertIn("LOG", found[0])

    def test_a_comment_a_string_a_longer_name_and_the_fixtures_are_not_uses(self):
        self.assertEqual([], self.problems(
            "// DLOG(INFO) is not used\nconst char *k = \"DCHECK(x)\";\n"
            "void f() { MYDCHECK(x); LOG(INFO) << 1; CHECK(x); VLOG(1); }\n"))
        self.assertEqual([], self.problems(
            "void f() { DLOG(INFO) << 1; }\n",
            path="tools/style_matchers/x_bad.cc"))
        self.assertEqual([], self.problems(
            "void f() { DLOG(INFO) << 1; }\n", path="third_party/x.cc"))


class UnseededRandomTest(unittest.TestCase):
    """No absl::BitGen without a seed, no std::random_device, getrandom,
    /dev/urandom or /dev/random, kernel uuid or awk srand() in a test (russ,
    2026-12-24: "The entirety of dircachefs must be deterministic.")."""

    LIST = "tools/repo_shape_unseeded.txt"

    def problems(self, text, path="dcfs/x_test.cc", rows="# none\n"):
        with tempfile.TemporaryDirectory() as root:
            write(root, self.LIST, rows)
            write(root, path, text)
            return repo_shape.unseeded_random(root, tracked=[path])

    def test_a_generator_made_without_a_seed_is_reported(self):
        for decl in ("absl::BitGen rng;", "absl::BitGen bitgen_;",
                     "absl::BitGen rng{};", "absl::InsecureBitGen rng;",
                     "auto g = absl::BitGen();", "std::random_device rd;",
                     "getrandom(buf, 8, 0);"):
            with self.subTest(decl=decl):
                found = self.problems("void f() {\n  %s\n}\n" % decl)
                self.assertEqual(1, len(found), found)
                self.assertIn("dcfs/x_test.cc:2", found[0])
                self.assertIn("seed", found[0])

    def test_a_seeded_generator_and_its_kin_are_not_reported(self):
        self.assertEqual([], self.problems(
            "absl::BitGen a{std::seed_seq{4, 10}};\n"
            "absl::BitGen b = SeededBitGen();\n"
            "absl::BitGen c(std::seed_seq{1});\n"
            "absl::BitGenRef ref = a;\n"
            "inline absl::BitGen SeededBitGen() { return absl::BitGen(s); }\n"
            "void f(absl::BitGen &gen, absl::BitGen *other);\n"
            "std::mt19937 fixed_by_default;\n"
            "// absl::BitGen rng; in a comment\n"
            'const char *k = "absl::BitGen rng;";\n'))

    def test_a_read_of_a_random_source_in_a_script_is_reported(self):
        for line in ("dd if=/dev/urandom of=/src/x bs=1M count=4",
                     "head -c 8 /dev/random >/tmp/x",
                     "id=$(cat /proc/sys/kernel/random/uuid)",
                     "awk 'BEGIN { srand(); print rand() }'"):
            with self.subTest(line=line):
                found = self.problems(
                    "echo start\n%s\n" % line, path="test/qemu/guest/x.sh")
                self.assertEqual(1, len(found), found)
                self.assertIn("test/qemu/guest/x.sh:2", found[0])
                self.assertIn("seedfile", found[0])

    def test_awk_with_a_seed_is_not_reported(self):
        self.assertEqual([], self.problems(
            "awk 'BEGIN { srand(7); print rand() }'\n",
            path="test/qemu/guest/x.sh"))

    def test_a_c_or_c_plus_plus_file_that_opens_a_device_is_reported(self):
        for path in ("dcfs/x_test.cc", "tools/base/x.c"):
            with self.subTest(path=path):
                found = self.problems(
                    'int fd = open("/dev/urandom", O_RDONLY);\n', path=path)
                self.assertEqual(1, len(found), found)

    def test_a_c_file_that_calls_getrandom_is_reported(self):
        found = self.problems("n = getrandom(buf, 8, 0);\n",
                              path="tools/base/x.c")
        self.assertEqual(1, len(found), found)

    def test_a_comment_is_not_a_use(self):
        self.assertEqual([], self.problems(
            "# /dev/urandom is not read here\n", path="test/qemu/guest/x.sh"))
        self.assertEqual([], self.problems("// reads /dev/urandom\n"))
        self.assertEqual([], self.problems(
            "/* reads /dev/urandom */\n * and /dev/urandom\n",
            path="tools/base/x.c"))

    def test_a_listed_file_and_a_listed_directory_are_left_out(self):
        rows = ("# rows\ndcfs/main.cc | the daemon's own\n"
                "tools/style_matchers/ | known-bad inputs\n")
        for path in ("dcfs/main.cc", "tools/style_matchers/x_bad.cc"):
            with self.subTest(path=path):
                self.assertEqual([], self.problems(
                    "absl::BitGen rng;\nchmod 666 /dev/urandom\n",
                    path=path, rows=rows))

    def test_an_unlisted_file_is_reported_and_a_row_needs_its_reason(self):
        self.assertEqual(1, len(self.problems(
            "absl::BitGen rng;\n", path="dcfs/other.cc",
            rows="dcfs/main.cc | the daemon\n")))
        found = self.problems("int x;\n", rows="dcfs/main.cc |\n")
        self.assertEqual(1, len(found), found)
        self.assertIn("no reason", found[0])


class AbslStdAliasesTest(unittest.TestCase):
    """absl::string_view and its kin are the std types: write the std name
    (docs/rules/style/std-optional-string-view.md)."""

    def problems(self, text, path="dcfs/x.cc"):
        with tempfile.TemporaryDirectory() as root:
            write(root, path, text)
            return repo_shape.absl_std_aliases(root, tracked=[path])

    def test_each_alias_is_reported_where_it_is_written(self):
        for text in ("absl::string_view f();", "absl::optional<int> g;",
                     "auto x = absl::nullopt;", "using V = absl::variant<int>;",
                     "absl::bad_optional_access e;"):
            with self.subTest(text=text):
                found = self.problems("%s\n" % text)
                self.assertEqual(1, len(found), found)
                self.assertIn("dcfs/x.cc:1", found[0])
                self.assertIn("std::", found[0])

    def test_the_std_names_comments_strings_and_other_absl_names_are_clean(self):
        self.assertEqual([], self.problems(
            "// absl::string_view was\nconst char *k = \"absl::optional\";\n"
            "std::string_view f(std::optional<int>);\n"
            "absl::Span<const int> s; absl::StatusOr<int> o;\n"))
        self.assertEqual([], self.problems(
            "absl::string_view f();\n", path="tools/style_matchers/x_bad.cc"))


class ErrnoOutsideWrappersTest(unittest.TestCase):
    """errno is read in the syscall wrappers only (docs/rules/style/
    status-only-error-channel.md); the other files that do are on a list of
    counts that only shrinks."""

    LIST = "tools/repo_shape_errno.txt"

    def problems(self, files, listed=""):
        with tempfile.TemporaryDirectory() as root:
            write(root, self.LIST, "# known\n" + listed)
            for path, text in files.items():
                write(root, path, text)
            return repo_shape.errno_outside_wrappers(
                root, tracked=list(files) + [self.LIST])

    def test_a_use_in_code_outside_a_wrapper_is_reported(self):
        found = self.problems({"dcfs/x.cc": "int f() {\n  return errno;\n}\n"})
        self.assertEqual(1, len(found), found)
        self.assertIn("dcfs/x.cc: has 1 use(s) of errno, 0 known", found[0])
        self.assertIn("ErrnoToStatus", found[0])

    def test_the_wrappers_comments_strings_and_other_names_are_clean(self):
        for path in ("bedrock/syscalls.cc", "dcfs/syscalls_flock.h",
                     "bedrock/backing_syscalls.cc", "bedrock/testonly/syscalls_extra.cc",
                     "bedrock/testonly/syscalls_extra.h",
                     "tools/style_matchers/x_bad.cc"):
            self.assertEqual([], self.problems(
                {path: "int f() { return errno; }\n"}), path)
        self.assertEqual([], self.problems({"dcfs/x.cc": (
            "// errno is read there\nconst char *k = \"errno\";\n"
            "int ioctl_errno = 0;  // and my_errno, errno_name\n"
            "int errno_name;\n#include <asm-generic/errno.h>\n")}))

    def test_the_tests_of_the_wrappers_are_not_wrappers(self):
        for path in ("dcfs/syscalls_test.cc", "dcfs/syscalls_process_test.cc",
                     "dcfs/backing_syscalls_hooks_test.cc"):
            found = self.problems({path: "int f() { return errno; }\n"})
            self.assertEqual(1, len(found), (path, found))

    def test_a_listed_count_is_accepted_and_a_wrong_one_is_reported(self):
        files = {"dcfs/x.cc": "int f() { return errno + errno; }\n"}
        self.assertEqual([], self.problems(files, "dcfs/x.cc 2 | why\n"))
        high = self.problems(files, "dcfs/x.cc 3 | why\n")
        self.assertEqual(1, len(high), high)
        self.assertIn("lists 3 for dcfs/x.cc, which has 2", high[0])
        low = self.problems(files, "dcfs/x.cc 1 | why\n")
        self.assertEqual(1, len(low), low)
        self.assertIn("has 2 use(s) of errno, 1 known", low[0])
        gone = self.problems({"dcfs/y.cc": "int g() { return 0; }\n"},
                             "dcfs/y.cc 1 | why\n")
        self.assertEqual(1, len(gone), gone)
        self.assertIn("lists 1 for dcfs/y.cc, which has 0", gone[0])


class UnsafeBufferPragmaTest(unittest.TestCase):
    """The pragma that silences -Wunsafe-buffer-usage stands in
    bedrock/span_of.h alone (docs/rules/style/span-of-factory.md)."""

    PRAGMA = "#pragma clang unsafe_buffer_usage begin\n"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        self.addCleanup(self.dir.cleanup)

    def problems(self, files):
        for path, text in files.items():
            write(self.root, path, text)
        return repo_shape.unsafe_buffer_pragma(self.root,
                                               tracked=sorted(files))

    def test_the_factory_header_may_hold_it(self):
        self.assertEqual([], self.problems({"bedrock/span_of.h": self.PRAGMA}))

    def test_any_other_file_is_reported_with_its_fix(self):
        for path in ("dcfs/a.cc", "tools/b.h", "bench/c.cc", "test/qemu/d.c"):
            found = self.problems({path: "int x;\n" + self.PRAGMA})
            self.assertEqual(1, len(found), path)
            self.assertIn(path + ":2", found[0])
            self.assertIn("SpanOf", found[0])
            self.assertIn("docs/rules/style/span-of-factory.md", found[0])

    def test_the_end_pragma_and_a_mention_in_a_comment_are_reported_once(self):
        found = self.problems({
            "dcfs/a.cc": "// a #pragma clang unsafe_buffer_usage begin\n"
                         "#pragma clang unsafe_buffer_usage end\n"})
        self.assertEqual(1, len(found))
        self.assertIn("dcfs/a.cc:2", found[0])

    def test_a_file_that_is_not_c_or_c_plus_plus_is_not_read(self):
        self.assertEqual([], self.problems({"docs/x.md": self.PRAGMA}))


class WarningSuppressionsTest(unittest.TestCase):
    """A warning is suppressed at the narrowest scope that works
    (docs/rules/style/suppress-narrowly.md)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        self.addCleanup(self.dir.cleanup)

    def problems(self, files, entries=()):
        for path, text in files.items():
            write(self.root, path, text)
        with mock.patch.object(repo_shape, "SUPPRESSION_ENTRIES", entries):
            return repo_shape.warning_suppressions(self.root,
                                                   tracked=sorted(files))

    def test_a_pragma_in_our_code_is_refused_with_its_fix(self):
        for text in ('#pragma clang diagnostic ignored "-Wfoo"\n',
                     '  #  pragma GCC diagnostic push\n',
                     '#pragma GCC system_header\n',
                     '#pragma clang system_header\n',
                     '#define QUIET _Pragma("clang diagnostic push")\n',
                     '_Pragma ( "GCC diagnostic ignored \\"-Wx\\"")\n'):
            found = self.problems({"dcfs/a.cc": "int x;\n" + text})
            self.assertEqual(1, len(found), text)
            self.assertIn("dcfs/a.cc:2", found[0])
            self.assertIn("SUPPRESSION_ENTRIES", found[0])
            self.assertIn("docs/rules/style/suppress-narrowly.md", found[0])

    def test_a_pragma_in_a_string_or_a_comment_is_not_one(self):
        self.assertEqual([], self.problems({
            "dcfs/a.cc": '"#pragma clang diagnostic ignored \\"-Wx\\"\\n"\n'
                         '// #pragma GCC diagnostic ignored "-Wx"\n'}))

    def test_a_no_flag_or_dash_w_in_a_build_file_is_refused(self):
        for path, text in (
                ("dcfs/BUILD.bazel", '    copts = ["-Wno-foo"],\n'),
                ("tools/x.bzl", '    "-w",\n'),
                (".bazelrc", "build --copt=-Wno-foo\n"),
                (".bazelrc", "build --per_file_copt=.*,-external/.*@-w\n")):
            found = self.problems({path: text})
            self.assertEqual(1, len(found), (path, text))
            self.assertIn(path + ":1", found[0])

    def test_a_comment_or_another_flag_is_not_a_suppression(self):
        self.assertEqual([], self.problems({
            "dcfs/BUILD.bazel": '# -Wno-foo goes away\n'
                                'copts = ["-Werror", "-Wall", "-wrapv"],\n'
                                'x = 1  # -w means off\n'}))

    def test_code_that_is_not_ours_is_not_judged(self):
        self.assertEqual([], self.problems({
            "third_party/cthon04/BUILD.cthon04": 'copts = ["-w"],\n',
            "third_party/x/BUILD.bazel": 'copts = ["-Wno-foo"],\n',
            ".bazelrc": "build --per_file_copt=google_benchmark[+]/@-Wno-bar\n"
                        "build --per_file_copt=[+]liburing/@-Wno-bar\n"}))

    def test_an_entry_allows_its_line_and_a_stale_one_is_refused(self):
        entries = (("tools/BUILD.bazel", "-Wno-foo", "target t", "why"),)
        self.assertEqual([], self.problems(
            {"tools/BUILD.bazel": 'copts = ["-Wno-foo"],\n'}, entries))
        found = self.problems({"tools/BUILD.bazel": 'copts = [],\n'},
                              entries)
        self.assertEqual(1, len(found))
        self.assertIn("tools/BUILD.bazel", found[0])
        self.assertIn("suppresses nothing", found[0])

    def test_an_entry_allows_its_flag_and_no_other_on_the_line(self):
        entries = (("tools/BUILD.bazel", "-Wno-foo", "target t", "why"),)
        for copts in ('["-Wno-foo", "-Wno-bar"]', '["-w", "-Wno-foo"]',
                      '["-Wno-foo", "-Wno-foo-too"]'):
            found = self.problems(
                {"tools/BUILD.bazel": "copts = %s,\n" % copts}, entries)
            self.assertEqual(1, len(found), copts)
            self.assertIn("tools/BUILD.bazel:1", found[0])

    def test_an_entry_allows_one_line_only(self):
        entries = ((".bazelrc", "-Wno-foo", "one line", "why"),)
        found = self.problems(
            {".bazelrc": "build --copt=-Wno-foo\ntest --copt=-Wno-foo\n"},
            entries)
        self.assertEqual(1, len(found))
        self.assertIn(".bazelrc:2", found[0])

    def test_an_entry_of_a_file_that_is_not_there_is_not_judged(self):
        self.assertEqual([], self.problems(
            {"dcfs/a.cc": "int x;\n"},
            (("tools/gone.cc", "#pragma", "scope", "why"),)))

    def test_an_entry_of_a_file_gone_from_this_repository_is_refused(self):
        found = self.problems(
            {"tools/repo_shape.py": "", "dcfs/a.cc": "int x;\n"},
            (("tools/gone.cc", "#pragma", "scope", "why"),))
        self.assertEqual(1, len(found))
        self.assertIn("tools/gone.cc", found[0])


if __name__ == "__main__":
    main()
