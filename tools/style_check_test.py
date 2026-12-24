# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The scoped style check (`bazel run //tools:style_check -- FILE...`).

Three groups of tests: the verdict over canned tool outputs
(style_checks.run_scoped), the choice of targets, translation units and
scope for the files and targets named on the command line (style_check.plan,
with a scripted `bazel query`), and the verdict over the real clang-tidy
outputs of the matchers' known-bad and known-good fixtures.

Arguments: allowlist=PATH tidy_config=PATH macros=PATH (the approved
macros), then the output files of
//tools/style_matchers:matcher_findings and :tidy_findings and the fixtures.
"""

import json
import os
import stat
import sys
import tempfile
import unittest
from unittest import mock

import style_check
import style_checks

ARGS = {"outputs": [], "sources": []}

TIDY_A = (
    "dcfs/a.cc:12:3: error: do not use 'else' after 'return' "
    "[readability-else-after-return,-warnings-as-errors]\n"
    "dcfs/other.cc:3:1: error: another file [misc-a,-warnings-as-errors]\n")

def custom(path, line, col, rule, text, message=None):
    """A custom check's diagnostic as clang-tidy prints it (rule `banned_std`
    is the check `custom-banned-std`)."""
    return ("%s:%d:%d: error: %s [custom-%s,-warnings-as-errors]\n"
            "%5d | %s\n      | %s\n"
            % (path, line, col, message or rule, rule.replace("_", "-"), line,
               text, " " * (col - 1) + "^"))


OPEN_HEADER = "absl::Status Backing::Open(const Path &p) {"
A_SOURCE = "\n" * 9 + "\n".join(
    [OPEN_HEADER] + ["  int x%d;" % i for i in range(9)] + ["}"]) + "\n"
QUERY_A = (custom("dcfs/a.cc", 10, 1, "function", OPEN_HEADER,
                  "function_with_body") +
           custom("dcfs/a.cc", 10, OPEN_HEADER.index("{") + 1, "function",
                  OPEN_HEADER, "function_body"))

ALLOWLIST = """\
# comment
dcfs/a.cc|Backing::Open|readability-else-after-return|1
dcfs/other.cc|Elsewhere|misc-a|1
dcfs/a.h|Inline|misc-b|1
"""

CONFIG = "Checks: '-*,misc-a'\nHeaderFilterRegex: x\n"


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


class ScopedVerdictTest(unittest.TestCase):

    def verdict(self, scope, tidy=TIDY_A, query=QUERY_A, allowlist=ALLOWLIST,
                sources=None, thin_allowlist="", walk_allowlist="",
                macros=""):
        with tempfile.TemporaryDirectory() as root:
            # One output holds the checks and the matchers: query is what the
            # custom checks printed, after the other checks' findings.
            path = os.path.join(root, "a.cc.tidy.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(tidy + query)
            return style_checks.run_scoped(
                [path], scope, allowlist, CONFIG,
                {"dcfs/a.cc": A_SOURCE} if sources is None else sources,
                thin_allowlist, walk_allowlist, macros)

    def test_a_finding_the_allowlist_does_not_list_is_refused(self):
        problems = self.verdict({"dcfs/a.cc"}, allowlist="")
        self.assertEqual(
            ["new: dcfs/a.cc|Backing::Open|readability-else-after-return|1 "
             "(0 known) -- fix it; do not add it to "
             "tools/style_checks_allow.txt; fix: change the code so the check "
             "is satisfied; only where it cannot, NOLINT("
             "readability-else-after-return) with the reason beside it; see "
             ".clang-tidy and docs/rules/style/structural-style-checks.md"],
            problems)

    def test_a_macro_finding_refuses_a_new_macro_with_russs_approval(self):
        tidy = ("dcfs/a.cc:12:3: warning: macro 'kLimit' used to declare a "
                "constant "
                "[cppcoreguidelines-macro-usage,-warnings-as-errors]\n")
        problems = self.verdict({"dcfs/a.cc"}, tidy=tidy, allowlist="")
        self.assertEqual(
            ["new: dcfs/a.cc|Backing::Open|cppcoreguidelines-macro-usage|1 "
             "(0 known) -- fix it; do not add it to "
             "tools/style_checks_allow.txt; fix: use no new macro: one needs "
             "russ's approval, and is reported instead of added to "
             "tools/approved_macros.txt; see docs/style.md, macros are "
             "discouraged"],
            problems)

    def test_an_approved_macro_passes_and_another_is_refused(self):
        tidy = ("dcfs/a.cc:12:3: warning: function-like macro 'CONCAT' used; "
                "consider a 'constexpr' template function "
                "[cppcoreguidelines-macro-usage,-warnings-as-errors]\n"
                "dcfs/a.cc:13:3: warning: macro 'kLimit' used to declare a "
                "constant "
                "[cppcoreguidelines-macro-usage,-warnings-as-errors]\n")
        problems = self.verdict(
            {"dcfs/a.cc"}, tidy=tidy, allowlist="",
            macros="CONCAT|exempt|2026-10-19|pastes|russ\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("cppcoreguidelines-macro-usage|1 (0 known)", problems[0])
        self.assertIn("use no new macro", problems[0])

    def test_a_listed_finding_passes(self):
        self.assertEqual([], self.verdict({"dcfs/a.cc"}))

    def test_a_finding_in_a_file_outside_the_scope_is_not_judged(self):
        self.assertEqual(
            [], self.verdict(
                {"dcfs/a.cc"},
                allowlist="dcfs/a.cc|Backing::Open|"
                          "readability-else-after-return|1\n"))

    def test_a_listed_finding_that_is_gone_is_stale(self):
        problems = self.verdict({"dcfs/a.cc"}, tidy="")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("stale: dcfs/a.cc|Backing::Open|", problems[0])

    def test_allowlist_lines_of_files_outside_the_scope_are_not_stale(self):
        self.assertEqual(
            [], self.verdict({"dcfs/a.cc"}, tidy=TIDY_A.splitlines()[0] + "\n"))

    def test_a_header_in_the_scope_is_never_stale(self):
        # Its findings may come from the translation units of other targets.
        self.assertEqual([], self.verdict({"dcfs/a.h"}, tidy=""))

    def test_a_matcher_finding_is_refused(self):
        query = QUERY_A + custom("dcfs/a.cc", 14, 5, "banned_std",
                           '    std::function<void()> f;')
        problems = self.verdict({"dcfs/a.cc"}, query=query)
        self.assertEqual(1, len(problems), problems)
        self.assertEqual(
            ["new: dcfs/a.cc|Backing::Open|banned_std|1 (0 known) -- fix it; "
             "do not add it to tools/style_checks_allow.txt; fix: "
             "use absl::AnyInvocable or absl::FunctionRef for "
             "std::function; for std::unordered_*, std::map and std::set "
             "(multi forms too) absl::flat_hash_map or flat_hash_set "
             "unless the order is read, absl::btree_map or btree_set if it"
             " is (flat_hash_map<K, std::unique_ptr<V>> if values must "
             "keep their address, node_hash_* only if the keys must too; a"
             " btree moves its elements as well); absl::StrCat for "
             "std::to_string; absl::SimpleAtoi or SimpleAtod for "
             "std::sto*, which throw and we build with -fno-exceptions "
             "(they differ from the C parses in a sign, trailing "
             "text and overflow: check what the text looks like); a lambda"
             " or absl::bind_front for std::bind; absl::Time and "
             "absl::Duration for std::chrono (never to wait); "
             "see docs/rules/style/banned-std-names.md"],
            problems)

    def test_every_matcher_has_a_fix_and_a_rule_file_that_exists(self):
        self.assertEqual(set(style_checks.MATCHER_RULES),
                         set(style_checks.MATCHER_FIXES))
        for rule, (fix, rule_file) in style_checks.MATCHER_FIXES.items():
            self.assertTrue(fix, rule)
            self.assertTrue(os.path.isfile(rule_file),
                            "%s cites %s, which is no file" % (rule, rule_file))

    def test_a_flag_outside_main_finding_cites_its_rule_file(self):
        query = QUERY_A + custom("dcfs/a.cc", 14, 5, "flags_outside_main",
                           '    absl::GetFlag(FLAGS_x);')
        problems = self.verdict({"dcfs/a.cc"}, query=query)
        self.assertEqual(
            ["new: dcfs/a.cc|Backing::Open|flags_outside_main|1 (0 known) "
             "-- fix it; do not add it to tools/style_checks_allow.txt; "
             "fix: define and read flags only in the source file of a "
             "program's main, and pass the value down as a parameter; see "
             "docs/rules/style/flags-in-main-only.md"],
            problems)

    THIN_QUERY = QUERY_A + custom("dcfs/a.cc", 14, 5, "thin_syscall_twin",
                                '    syscalls::read(fd, buf, 16);')
    THIN_LINE = "dcfs/a.cc|Backing::Open|thin_syscall_twin|1\n"

    def test_a_thin_twin_finding_in_the_scope_is_refused_by_its_own_list(self):
        problems = self.verdict({"dcfs/a.cc"}, query=self.THIN_QUERY)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("new: dcfs/a.cc|Backing::Open|thin_syscall_twin|1",
                      problems[0])
        self.assertIn("tools/thin_syscall_twin_sites.txt", problems[0])

    def test_a_listed_thin_twin_site_passes(self):
        self.assertEqual([], self.verdict({"dcfs/a.cc"}, query=self.THIN_QUERY,
                                          thin_allowlist=self.THIN_LINE))

    def test_a_thin_twin_site_in_the_style_allowlist_is_still_refused(self):
        problems = self.verdict({"dcfs/a.cc"}, query=self.THIN_QUERY,
                                allowlist=ALLOWLIST + self.THIN_LINE)
        self.assertTrue([p for p in problems if p.startswith("new: ")],
                        problems)

    def test_a_thin_twin_site_outside_the_scope_is_not_judged(self):
        self.assertEqual([], self.verdict(
            {"dcfs/other.cc"}, tidy="", allowlist="", query=self.THIN_QUERY))

    def test_a_thin_twin_site_that_is_gone_is_stale_in_its_list(self):
        problems = self.verdict({"dcfs/a.cc"}, thin_allowlist=self.THIN_LINE)
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith("stale: " + self.THIN_LINE[:-3]),
                        problems)
        self.assertIn("tools/thin_syscall_twin_sites.txt", problems[0])

    def test_thin_twin_lines_of_other_files_are_not_stale(self):
        self.assertEqual([], self.verdict(
            {"dcfs/a.cc"},
            thin_allowlist="dcfs/other.cc|Elsewhere|thin_syscall_twin|1\n"))

    WALK_QUERY = QUERY_A + custom("dcfs/a.cc", 14, 20, "unordered_walk",
                                '    for (auto &x : files_) {')
    WALK_LINE = ("# a sum, order does not matter\n"
                 "dcfs/a.cc|Backing::Open(files_)|unordered_walk|1\n")

    def test_an_unordered_walk_in_the_scope_is_refused_by_its_own_list(self):
        problems = self.verdict({"dcfs/a.cc"}, query=self.WALK_QUERY)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("new: dcfs/a.cc|Backing::Open(files_)|unordered_walk|1",
                      problems[0])
        self.assertIn("tools/unordered_walk_sites.txt", problems[0])

    def test_a_listed_unordered_walk_passes(self):
        self.assertEqual([], self.verdict(
            {"dcfs/a.cc"}, query=self.WALK_QUERY,
            walk_allowlist=self.WALK_LINE))

    def test_an_unordered_walk_that_is_gone_is_stale_in_its_list(self):
        problems = self.verdict({"dcfs/a.cc"}, walk_allowlist=self.WALK_LINE)
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith("stale: dcfs/a.cc|"), problems)
        self.assertIn("tools/unordered_walk_sites.txt", problems[0])

    def test_a_report_only_rule_never_fails(self):
        query = QUERY_A + custom("dcfs/a.cc", 14, 5,
                                 "door_twin_call", '    Foo();')
        self.assertEqual([], self.verdict({"dcfs/a.cc"}, query=query))

    def test_a_dropped_status_the_allowlist_does_not_list_is_refused(self):
        query = QUERY_A + custom("dcfs/a.cc", 14, 5, "status_dropped",
                           '    if (!s.ok()) return false;')
        problems = self.verdict({"dcfs/a.cc"}, query=query)
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith(
            "new: dcfs/a.cc|Backing::Open|status_dropped|1"), problems)

    def test_a_file_the_tools_could_not_parse_is_refused(self):
        problems = self.verdict(
            {"dcfs/a.cc"},
            tidy="dcfs/a.cc:1:10: fatal error: 'x.h' file not found\n")
        self.assertTrue(any("file not found" in p for p in problems),
                        problems)

    def test_a_bare_nolint_in_the_scope_is_refused(self):
        sources = {"dcfs/a.cc": A_SOURCE.replace("  int x0;",
                                                 "  int x0;  // NOLINT"),
                   "dcfs/other.cc": "int y;  // NOLINT\n"}
        problems = self.verdict({"dcfs/a.cc"}, sources=sources)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:11", problems[0])

    def test_the_tidy_config_denials_are_checked(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "a.cc.tidy.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write("")
            problems = style_checks.run_scoped(
                [path], {"dcfs/a.cc"}, "", "Checks: '-*,-misc-a'\nOther: 1\n",
                {}, "")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("denies misc-a", problems[0])


COMPLEXITY = "readability-function-cognitive-complexity"


def complexity_tidy(*values):
    """clang-tidy's report of functions of dcfs/a.cc over the threshold, one
    per value, all at the line of Backing::Open."""
    return "".join(
        "dcfs/a.cc:10:19: error: function 'Backing::Open' has cognitive "
        "complexity of %d (threshold 15) [%s,-warnings-as-errors]\n" %
        (value, COMPLEXITY) for value in values)


class ComplexityValueTest(unittest.TestCase):
    """The allowlist rows of readability-function-cognitive-complexity hold
    the measured value, not a count: it can only go down, and a function
    over the threshold that is not listed is refused (russ, 2026-12-24)."""

    ROW = "dcfs/a.cc|Backing::Open|%s|%d\n" % (COMPLEXITY, 73)

    def verdict(self, tidy, allowlist):
        return ScopedVerdictTest.verdict(
            self, {"dcfs/a.cc"}, tidy=tidy,
            allowlist="# c\n" + allowlist)

    def test_a_value_that_is_right_passes(self):
        self.assertEqual([], self.verdict(complexity_tidy(73), self.ROW))

    def test_a_value_that_rises_is_refused_with_both_numbers(self):
        self.assertEqual(
            ["raised: dcfs/a.cc|Backing::Open|%s has cognitive complexity "
             "80, the row says 73; fix: break the function up until it is at "
             "most 15, do not raise the row; see "
             "docs/rules/style/function-shape-mechanized.md" % COMPLEXITY],
            self.verdict(complexity_tidy(80), self.ROW))

    def test_a_value_that_falls_is_stale_with_the_line_to_write(self):
        self.assertEqual(
            ["stale: dcfs/a.cc|Backing::Open|%s|73 is now 60: write "
             "`dcfs/a.cc|Backing::Open|%s|60` in "
             "tools/style_checks_allow.txt (the list only shrinks)" %
             (COMPLEXITY, COMPLEXITY)],
            self.verdict(complexity_tidy(60), self.ROW))

    def test_a_function_at_or_under_the_threshold_leaves_its_row_stale(self):
        problems = self.verdict("", self.ROW)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("stale: dcfs/a.cc|Backing::Open|", problems[0])
        self.assertIn("delete the row", problems[0])

    def test_two_functions_of_one_name_have_a_row_each(self):
        rows = self.ROW + "dcfs/a.cc|Backing::Open|%s|20\n" % COMPLEXITY
        self.assertEqual([], self.verdict(complexity_tidy(20, 73), rows))
        problems = self.verdict(complexity_tidy(20, 75), rows)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("has cognitive complexity 75, the row says 73",
                      problems[0])

    def test_a_new_function_over_the_threshold_is_refused(self):
        self.assertEqual(
            ["new: dcfs/a.cc|Backing::Open|%s|16 -- the function is over the "
             "threshold of 15 and has no row; fix: break it up, do not add "
             "it to tools/style_checks_allow.txt; see "
             "docs/rules/style/function-shape-mechanized.md" % COMPLEXITY],
            self.verdict(complexity_tidy(16), ""))

    def test_a_second_function_of_a_listed_name_is_new(self):
        problems = self.verdict(complexity_tidy(73, 30), self.ROW)
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith("new: "), problems)
        self.assertIn("|30 --", problems[0])


class FakeQuery:
    """A scripted `bazel query`: expression -> labels, in order."""

    def __init__(self, answers):
        self.answers = answers
        self.asked = []

    def __call__(self, expression):
        self.asked.append(expression)
        return self.answers.get(expression, [])


OWNER = 'kind("cc_(library|binary|test) rule", same_pkg_direct_rdeps(%s))'
KIND = 'kind("cc_(library|binary|test) rule", %s)'
SRCS = "labels(srcs, %s)"
HDRS = "labels(hdrs, %s)"


class PlanTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        os.makedirs(os.path.join(self.root, "dcfs", "sub"))
        for path in ("BUILD.bazel", "dcfs/BUILD.bazel", "dcfs/a.cc",
                     "dcfs/a.h", "dcfs/b.cc", "dcfs/hdr.h", "dcfs/sub/c.cc",
                     "dcfs/sub/BUILD.bazel", "README.md"):
            open(os.path.join(self.root, path), "w").close()
        self.query = FakeQuery({
            OWNER % "//dcfs:a.cc": ["//dcfs:a"],
            OWNER % "//dcfs:a.h": ["//dcfs:a"],
            OWNER % "//dcfs:b.cc": ["//dcfs:a"],
            OWNER % "//dcfs:hdr.h": ["//dcfs:hdr"],
            OWNER % "//dcfs/sub:c.cc": ["//dcfs/sub:c", "//dcfs/sub:c_variant"],
            KIND % "//dcfs:a": ["//dcfs:a"],
            SRCS % "//dcfs:a": ["//dcfs:a.cc", "//dcfs:b.cc", "@absl//x:y.cc"],
            HDRS % "//dcfs:a": ["//dcfs:a.h"],
            HDRS % "//dcfs:hdr": ["//dcfs:hdr.h"],
            SRCS % "//dcfs/sub:c": ["//dcfs/sub:c.cc"],
        })

    def plan(self, *args):
        return style_check.plan(list(args), self.root, self.query)

    def test_a_source_file_runs_its_own_translation_unit_only(self):
        plan = self.plan("dcfs/a.cc")
        self.assertEqual(["//dcfs:a"], plan.targets)
        self.assertEqual(["style_tu@dcfs/a.cc"], plan.groups)
        self.assertEqual({"dcfs/a.cc"}, plan.scope)
        self.assertEqual([style_check.Unit("//dcfs:a", "dcfs/a.cc")],
                         plan.units)

    def test_a_header_runs_the_translation_units_of_its_target(self):
        plan = self.plan("dcfs/a.h")
        self.assertEqual(["style_tu@dcfs/a.cc", "style_tu@dcfs/b.cc"],
                         plan.groups)
        self.assertEqual({"dcfs/a.h"}, plan.scope)

    def test_the_header_of_a_header_only_target_is_its_own_unit(self):
        plan = self.plan("dcfs/hdr.h")
        self.assertEqual(["style_tu@dcfs/hdr.h"], plan.groups)
        self.assertEqual({"dcfs/hdr.h"}, plan.scope)

    def test_a_target_runs_every_unit_and_judges_every_file(self):
        plan = self.plan("//dcfs:a")
        self.assertEqual(["//dcfs:a"], plan.targets)
        self.assertEqual(["style_tu@dcfs/a.cc", "style_tu@dcfs/b.cc"],
                         plan.groups)
        self.assertEqual({"dcfs/a.cc", "dcfs/a.h", "dcfs/b.cc"}, plan.scope)

    def test_a_file_in_a_subpackage_uses_that_package(self):
        plan = self.plan("dcfs/sub/c.cc")
        self.assertEqual(["//dcfs/sub:c"], plan.targets)

    def test_files_and_targets_are_merged_without_repeats(self):
        plan = self.plan("dcfs/a.cc", "//dcfs:a", "dcfs/b.cc")
        self.assertEqual(["//dcfs:a"], plan.targets)
        self.assertEqual(["style_tu@dcfs/a.cc", "style_tu@dcfs/b.cc"],
                         plan.groups)
        self.assertEqual({"dcfs/a.cc", "dcfs/a.h", "dcfs/b.cc"}, plan.scope)

    def test_a_file_no_cc_target_uses_is_refused(self):
        with self.assertRaisesRegex(ValueError, "README.md.*no C"):
            self.plan("README.md")

    def test_a_file_that_does_not_exist_is_refused(self):
        with self.assertRaisesRegex(ValueError, "dcfs/nope.cc.*not a file"):
            self.plan("dcfs/nope.cc")

    def test_a_label_that_is_no_cc_target_is_refused(self):
        with self.assertRaisesRegex(ValueError, "//dcfs:data.*no C"):
            self.plan("//dcfs:data")

    def test_no_argument_is_refused(self):
        with self.assertRaisesRegex(ValueError, "usage"):
            self.plan()

    def test_the_build_command_applies_the_aspect_to_the_targets(self):
        self.assertEqual(
            ["build", "--remote_download_outputs=toplevel",
             "--aspects=//tools:style_checks.bzl%style_aspect",
             "--aspects_parameters=tidy=yes",
             "--output_groups=style_tu@dcfs/a.cc,style_tu@dcfs/b.cc",
             "//dcfs:a"],
            style_check.build_command(self.plan("dcfs/a.h", "dcfs/b.cc")))

    def test_the_outputs_are_where_the_aspect_declares_them(self):
        units = [style_check.Unit("//dcfs:a", "dcfs/a.cc"),
                 style_check.Unit("//:root", "root.cc")]
        self.assertEqual(
            ["/b/dcfs/_style/a/dcfs/a.cc.tidy.txt",
             "/b/_style/root/root.cc.tidy.txt"],
            style_check.output_paths("/b", units))


class GenConfigModeTest(unittest.TestCase):
    """`style_check.py gen-config OUT TIDY QUERY...`: the build action that
    makes the configuration clang-tidy runs the matchers with."""

    def run_mode(self, queries):
        with tempfile.TemporaryDirectory() as root:
            tidy = os.path.join(root, "clang-tidy")
            with open(tidy, "w", encoding="utf-8") as f:
                f.write("Checks: >\n  -*,\n  misc-*\nWarningsAsErrors: '*'\n")
            paths = []
            for name, text in queries.items():
                path = os.path.join(root, name + ".query")
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
                paths.append(path)
            out = os.path.join(root, "out.yaml")
            code = style_check.main(["gen-config", out, tidy] + paths)
            return code, read(out) if os.path.exists(out) else None

    def test_it_writes_the_configuration(self):
        code, text = self.run_mode({
            "00_functions": 'let ours x()\nmatch a().bind("function_body")\n',
            "banned_std": 'match b().bind("banned_std")\n'})
        self.assertEqual(0, code)
        self.assertIn("  - Name: banned-std\n", text)
        self.assertIn("Checks: >\n  -*,\n  custom-*,\n  misc-*\n", text)

    def test_a_refused_file_fails_the_action_and_writes_nothing(self):
        code, text = self.run_mode({
            "00_functions": 'let ours x()\nmatch a().bind("function_body")\n',
            "banned_std": "let only x()\n"})
        self.assertEqual(1, code)
        self.assertIsNone(text)


class GateTest(unittest.TestCase):
    """Every Bazel command of the check runs through the gate of the
    workspace (tools/agents/bazel_gate.py), never as plain `bazel`."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        root = self.directory.name
        self.workspace = os.path.join(root, "workspace")
        os.makedirs(os.path.join(self.workspace, "tools", "agents"))
        self.calls = os.path.join(root, "calls")
        self.bin = os.path.join(root, "bin")
        os.makedirs(self.bin)
        # Both stand-ins log their name and arguments and print one line.
        self.stand_in(os.path.join(self.workspace, "tools", "agents",
                                   "bazel_gate.py"), "gate", status=0)
        self.stand_in(os.path.join(self.bin, "bazel"), "plain", status=0)
        patch = mock.patch.dict(os.environ, {
            "PATH": self.bin + os.pathsep + os.environ["PATH"],
            "STAND_IN_CALLS": self.calls})
        patch.start()
        self.addCleanup(patch.stop)

    def stand_in(self, path, name, status):
        with open(path, "w", encoding="utf-8") as f:
            f.write("#!%s\nimport json, os, sys\n"
                    "with open(os.environ['STAND_IN_CALLS'], 'a') as f:\n"
                    "    f.write(json.dumps([%r] + sys.argv[1:]) + '\\n')\n"
                    "print('out of %s')\nsys.exit(%d)\n" %
                    (sys.executable, name, name, status))
        os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR)

    def logged(self):
        with open(self.calls, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def test_a_command_is_run_by_the_gate_not_as_plain_bazel(self):
        out = style_check.bazel(
            self.workspace, ["info", "bazel-bin"], True)

        self.assertEqual(self.logged(), [["gate", "bazel", "info",
                                          "bazel-bin"]])
        self.assertEqual(out, "out of gate\n")

    def test_the_build_command_runs_through_the_gate_too(self):
        style_check.bazel(self.workspace, ["build", "//dcfs:a"], False)

        self.assertEqual(self.logged(), [["gate", "bazel", "build",
                                          "//dcfs:a"]])

    def test_a_gate_that_fails_is_an_error_not_an_answer(self):
        self.stand_in(os.path.join(self.workspace, "tools", "agents",
                                   "bazel_gate.py"), "gate", status=1)

        with self.assertRaisesRegex(ValueError, "exited 1"):
            style_check.bazel(self.workspace, ["info", "bazel-bin"], True)


class FixtureTest(unittest.TestCase):
    """The tools' real outputs for the matchers' known-bad and good files."""

    def verdict(self, fixture):
        path = "tools/style_matchers/" + fixture
        sources = {style_checks.normalize(p): read(p)
                   for p in ARGS["sources"]
                   if style_checks.normalize(p) == path}
        return style_checks.run_scoped(
            ARGS["outputs"], {path}, read(ARGS["allowlist"]),
            read(ARGS["tidy_config"]), sources, "",
            macros_text=read(ARGS["macros"]))

    def test_the_known_bad_tidy_file_is_refused(self):
        problems = self.verdict("tidy_bad.cc")
        self.assertTrue(any("readability-else-after-return" in p
                            for p in problems), problems)

    def test_the_known_good_tidy_file_passes(self):
        self.assertEqual([], self.verdict("tidy_good.cc"))

    def test_the_known_bad_matcher_file_is_refused(self):
        problems = self.verdict("banned_std_bad.cc")
        self.assertTrue(any("|banned_std|" in p for p in problems), problems)

    def test_the_known_good_matcher_file_passes(self):
        self.assertEqual([], self.verdict("banned_std_good.cc"))


def main():
    rest = [sys.argv[0]]
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("allowlist", "tidy_config", "macros"):
            ARGS[key] = value
        elif arg.endswith(".tidy.txt"):
            ARGS["outputs"].append(arg)
        elif arg.endswith((".flags.txt", ".expected.txt")):
            continue
        elif arg.endswith(".cc"):
            ARGS["sources"].append(arg)
        else:
            rest.append(arg)
    unittest.main(argv=rest)


if __name__ == "__main__":
    main()
