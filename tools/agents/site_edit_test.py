# SPDX-License-Identifier: MIT
"""Tests for site_edit.py (plan steps 25.97 and 25.97b): fakes for clang-tidy,
clang-query, git, Bazel, the decider and the small model; no live model and no
real clang-tidy."""

import collections
import contextlib
import datetime
import io
import json
import os
import sys
import tempfile
import unittest

import site_edit

CHECK = "cppcoreguidelines-avoid-magic-numbers"

FOO_CC = """\
#include "dcfs/foo.h"

namespace dcfs {

std::string Foo::Pack() const {
  std::string out;
  out.reserve(24);
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<char>(i & 0xFF));
  }
  return out;
}

int Bar() { return 16; }

int table[7];

}  // namespace dcfs
"""

FOO_H = """\
#pragma once
inline int Width() { return 80; }
"""

BAR_CC = """\
#include "dcfs/foo.h"
int Baz() { return Width(); }
"""

FLAGS = "-Idcfs\n-std=c++23\n"

# What the decider decided for each literal of the fixture: the name and the
# comment line that site_edit gives the small model verbatim.
NAMES = {
    "24": "kSerializedSize", "16": "kBar", "80": "kWidth", "0xFF": "kLowByte",
    "8": "kLoopCount", "7": "kTableSize",
}
COMMENTS = {
    "24": "// 24: the size of the serialized id, uuid.size() + "
          "sizeof(subvol_id).",
}
DECIDER = "anthropic/claude-opus-5-5"
DECIDED_AT = datetime.datetime(
    2026, 10, 23, 11, 0, 0, tzinfo=datetime.timezone.utc)


def column(source, line, literal, nth=0):
    """The 1-based column of the nth occurrence of `literal` on a line."""
    text = source.splitlines()[line - 1]
    start = -1
    for _ in range(nth + 1):
        start = text.index(literal, start + 1)
    return start + 1


def tidy_finding(path, line, col, literal, check=CHECK):
    return (
        "%s:%d:%d: warning: %s is a magic number; consider replacing it with "
        "a named constant [%s]\n   %d | source\n      | ^\n"
        % (path, line, col, literal, check, line)
    )


def query_match(number, path, first, last, source_line):
    return (
        'Match #%d:\n\n%s:%d:1:{%d:1-%d:2}: note: "function" binds here\n'
        "   %d | %s\n      | ^~~~\n\n"
        % (number, path, first, first, last, first, source_line)
    )


FOO_TIDY = "".join(
    [
        tidy_finding("./dcfs/foo.h", 2, column(FOO_H, 2, "80"), "80"),
        tidy_finding(
            "/WS/dcfs/foo.cc", 7, column(FOO_CC, 7, "24"), "24"
        ),
        tidy_finding(
            "/WS/dcfs/foo.cc", 8, column(FOO_CC, 8, "8"), "8"
        ),
        tidy_finding(
            "/WS/dcfs/foo.cc", 9, column(FOO_CC, 9, "0xFF"), "0xFF"
        ),
        tidy_finding(
            "/WS/dcfs/foo.cc", 14, column(FOO_CC, 14, "16"), "16"
        ),
        tidy_finding(
            "/WS/dcfs/foo.cc", 16, column(FOO_CC, 16, "7"), "7"
        ),
        # Another check's finding and one in a header we do not own.
        tidy_finding("/WS/dcfs/foo.cc", 7, 3, "x", check="misc-other"),
        tidy_finding("external/abseil-cpp+/absl/x.h", 5, 3, "9"),
    ]
)

FOO_QUERY = "".join(
    [
        query_match(
            1, "./dcfs/foo.h", 2, 2, "inline int Width() { return 80; }"),
        query_match(
            2, "./dcfs/foo.cc", 5, 12, "std::string Foo::Pack() const {"),
        query_match(3, "./dcfs/foo.cc", 14, 14, "int Bar() { return 16; }"),
    ]
)

BAR_TIDY = tidy_finding("./dcfs/foo.h", 2, column(FOO_H, 2, "80"), "80")
BAR_QUERY = query_match(
    1, "./dcfs/foo.h", 2, 2, "inline int Width() { return 80; }"
) + query_match(2, "./dcfs/bar.cc", 2, 2, "int Baz() { return Width(); }")


class FakeRun:
    """Stands for clang-tidy, clang-query, git and Bazel."""

    def __init__(self, workspace):
        self.workspace = workspace
        self.calls = []
        self.tidy = {}
        self.query = {}
        self.ls_files = {}
        self.changed = ""
        self.bazel_status = 0

    def __call__(self, argv, cwd):
        self.calls.append((argv, cwd))
        tool = os.path.basename(argv[0])
        if tool in ("clang-tidy", "clang-query"):
            source = [a for a in argv if a.endswith((".cc", ".h"))][-1]
            table = self.tidy if tool == "clang-tidy" else self.query
            text = table[os.path.relpath(source, self.workspace)]
            text = text.replace("/WS/", self.workspace + "/")
            return site_edit.Completed(1 if tool == "clang-tidy" else 0, text)
        if tool == "git" and argv[1] == "ls-files":
            return site_edit.Completed(0, self.ls_files[argv[-1]])
        if tool == "git" and argv[1] == "diff":
            return site_edit.Completed(0, self.changed)
        raise AssertionError("unexpected command %r" % (argv,))

    def stream(self, argv, cwd):
        self.calls.append((argv, cwd))
        return self.bazel_status


ModelCall = collections.namedtuple("ModelCall", "argv cwd timeout")


class FakeModel:
    """Answers in order; an item is an Outcome or a callable of the prompt."""

    def __init__(self, answers):
        self.answers = list(answers)
        self.calls = []

    def __call__(self, argv, cwd, timeout):
        self.calls.append(ModelCall(argv, cwd, timeout))
        answer = self.answers.pop(0)
        if callable(answer):
            answer = answer(argv[-1])
        if isinstance(answer, str):
            answer = site_edit.ModelOutcome(0, answer, "", False)
        return answer


class SiteEditTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.workspace = os.path.join(tmp.name, "ws")
        self.execroot = os.path.join(tmp.name, "execroot")
        self.ledger = os.path.join(tmp.name, "ledger.jsonl")
        self.write("dcfs/foo.cc", FOO_CC)
        self.write("dcfs/foo.h", FOO_H)
        self.write("dcfs/bar.cc", BAR_CC)
        self.write("dcfs/BUILD.bazel", "# build\n")
        for name in ("foo", "bar"):
            flags = os.path.join(
                self.execroot, "bazel-out", "k8-fastbuild", "bin", "dcfs",
                "_style", name, "dcfs", name + ".cc.flags.txt")
            os.makedirs(os.path.dirname(flags))
            with open(flags, "w", encoding="utf-8") as f:
                f.write(FLAGS)
        self.run_tool = FakeRun(self.workspace)
        self.run_tool.tidy["dcfs/foo.cc"] = FOO_TIDY
        self.run_tool.query["dcfs/foo.cc"] = FOO_QUERY
        self.run_tool.tidy["dcfs/bar.cc"] = BAR_TIDY
        self.run_tool.query["dcfs/bar.cc"] = BAR_QUERY
        self.clock = iter(
            datetime.datetime(2026, 10, 23, 12, 0, 0,
                              tzinfo=datetime.timezone.utc)
            + datetime.timedelta(seconds=5 * k) for k in range(1000))

    def path(self, rel):
        return os.path.join(self.workspace, rel)

    def write(self, rel, text):
        full = self.path(rel)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w", encoding="utf-8") as f:
            f.write(text)

    def read(self, rel):
        with open(self.path(rel), encoding="utf-8") as f:
            return f.read()

    def sites(self, paths=("dcfs/foo.cc",)):
        found, problems = site_edit.list_sites(
            site_edit.RULES["magic-numbers"], list(paths), self.workspace,
            self.execroot, self.run_tool)
        self.assertEqual(problems, [])
        return found

    def site(self, line):
        return [s for s in self.sites() if s["line"] == line][0]

    def ledger_rows(self):
        with open(self.ledger, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def decision(self, site, kind="name", name=None, comment=None,
                 reason=""):
        """The decisions-ledger row of the decider for a site."""
        literal = site["literal"]
        decision = site_edit.Decision(
            kind,
            (name or NAMES.get(literal, "kValue")) if kind == "name" else None,
            tuple(comment or [COMMENTS.get(
                literal, "// %s: the fixture's source." % literal)])
            if kind == "name" else (),
            reason)
        return site_edit.decision_row(
            site_edit.RULES["magic-numbers"], site, DECIDER, DECIDED_AT,
            decision)

    def decisions(self, sites):
        return [self.decision(s) for s in sites if s["function"]]

    def batch(self, sites, model, limit=10, timeout=600, decisions=None):
        if decisions is None:
            decisions = self.decisions(sites)
        return site_edit.run_batch(
            site_edit.RULES["magic-numbers"], sites, decisions,
            "totoro/qwen3.5-9b", limit, self.workspace, self.ledger, model,
            lambda: next(self.clock), timeout)


class SitesTest(SiteEditTest):

    def test_lists_a_site_with_its_function(self):
        site = self.site(7)
        self.assertEqual(
            site,
            {
                "rule": "magic-numbers",
                "file": "dcfs/foo.cc",
                "line": 7,
                "column": column(FOO_CC, 7, "24"),
                "literal": "24",
                "function": "Foo::Pack",
                "first_line": 5,
                "last_line": 12,
                "text": "".join(FOO_CC.splitlines(keepends=True)[4:12]),
            },
        )

    def test_lists_every_finding_of_the_check_in_the_file_and_its_headers(self):
        found = [(s["file"], s["line"], s["literal"]) for s in self.sites()]
        self.assertEqual(
            found,
            [
                ("dcfs/foo.cc", 7, "24"),
                ("dcfs/foo.cc", 8, "8"),
                ("dcfs/foo.cc", 9, "0xFF"),
                ("dcfs/foo.cc", 14, "16"),
                ("dcfs/foo.cc", 16, "7"),
                ("dcfs/foo.h", 2, "80"),
            ],
        )

    def test_a_site_in_a_header_has_the_header_function(self):
        site = [s for s in self.sites() if s["file"] == "dcfs/foo.h"][0]
        self.assertEqual(
            (site["function"], site["first_line"], site["text"]),
            ("Width", 2, "inline int Width() { return 80; }\n"),
        )

    def test_a_site_outside_any_function_has_none(self):
        site = self.site(16)
        self.assertEqual(
            (site["function"], site["first_line"], site["last_line"],
             site["text"]),
            (None, None, None, None),
        )

    def test_a_header_site_seen_from_two_files_is_listed_once(self):
        found = self.sites(["dcfs/foo.cc", "dcfs/bar.cc"])
        self.assertEqual(
            [s["file"] for s in found].count("dcfs/foo.h"), 1)

    def test_runs_tidy_with_the_magic_number_check_and_the_builds_flags(self):
        self.sites()
        argv, cwd = [
            c for c in self.run_tool.calls
            if os.path.basename(c[0][0]) == "clang-tidy"][0]
        option = [a for a in argv if a.startswith("--config=")][0]
        config = json.loads(option[len("--config="):])
        self.assertEqual(config["Checks"], "-*," + CHECK)
        self.assertEqual(
            config["CheckOptions"][CHECK + ".IgnoredIntegerValues"], "0;1;2")
        self.assertEqual(argv[argv.index("--") + 1:], ["-Idcfs", "-std=c++23"])
        self.assertEqual(cwd, self.execroot)

    def test_a_directory_is_its_cc_files_from_git(self):
        self.run_tool.ls_files["dcfs"] = (
            "dcfs/foo.cc\0dcfs/bar.cc\0dcfs/foo.h\0dcfs/BUILD.bazel\0")
        found = self.sites(["dcfs"])
        self.assertEqual(
            sorted({s["file"] for s in found}), ["dcfs/foo.cc", "dcfs/foo.h"])
        tidied = [
            os.path.basename(c[0][c[0].index("--") - 1])
            for c in self.run_tool.calls
            if os.path.basename(c[0][0]) == "clang-tidy"]
        self.assertEqual(tidied, ["foo.cc", "bar.cc"])

    def test_a_file_without_flags_is_a_problem_and_the_rest_are_listed(self):
        self.write("dcfs/orphan.cc", "int x;\n")
        self.run_tool.ls_files["dcfs"] = "dcfs/orphan.cc\0dcfs/foo.cc\0"
        found, problems = site_edit.list_sites(
            site_edit.RULES["magic-numbers"], ["dcfs"], self.workspace,
            self.execroot, self.run_tool)
        self.assertEqual(
            sorted({s["file"] for s in found}), ["dcfs/foo.cc", "dcfs/foo.h"])
        self.assertEqual(len(problems), 1)
        self.assertIn("dcfs/orphan.cc", problems[0])

    def test_a_file_clang_cannot_parse_is_a_problem(self):
        self.run_tool.tidy["dcfs/foo.cc"] = (
            "./dcfs/foo.h:1:10: error: 'x.h' file not found "
            "[clang-diagnostic-error]\n")
        found, problems = site_edit.list_sites(
            site_edit.RULES["magic-numbers"], ["dcfs/foo.cc"], self.workspace,
            self.execroot, self.run_tool)
        self.assertEqual(found, [])
        self.assertEqual(len(problems), 1)
        self.assertIn("file not found", problems[0])

    def test_a_literal_the_source_does_not_hold_is_a_problem(self):
        self.write("dcfs/foo.cc", FOO_CC.replace("reserve(24)", "reserve(25)"))
        found, problems = site_edit.list_sites(
            site_edit.RULES["magic-numbers"], ["dcfs/foo.cc"], self.workspace,
            self.execroot, self.run_tool)
        self.assertEqual(found, [])
        self.assertIn("24", problems[0])
        self.assertIn("dcfs/foo.cc:7", problems[0])


class PromptTest(SiteEditTest):

    def prompt(self, line=7):
        site = self.site(line)
        return site_edit.build_prompt(
            site_edit.RULES["magic-numbers"], site, self.decision(site))

    def test_prompt_holds_the_rule_the_site_and_the_function(self):
        prompt = self.prompt()
        for expected in (
            "Every bound, limit or size constant says where its value comes "
            "from",
            "dcfs/foo.cc",
            "line 7",
            "`24`",
            "std::string Foo::Pack() const {",
            "out.reserve(24);",
            "unified diff",
            "--- a/dcfs/foo.cc",
            "+++ b/dcfs/foo.cc",
        ):
            self.assertIn(expected, prompt)

    def test_prompt_names_only_its_own_literal(self):
        self.assertIn("only this one", self.prompt())

    def test_prompt_gives_the_name_and_the_comment_verbatim(self):
        prompt = self.prompt()
        self.assertIn("kSerializedSize", prompt)
        self.assertIn(COMMENTS["24"], prompt)
        self.assertIn("constexpr", prompt)

    def test_prompt_gives_a_comment_of_several_lines_in_order(self):
        site = self.site(7)
        comment = ["// 24: the first line of the source,", "// the second."]
        prompt = site_edit.build_prompt(
            site_edit.RULES["magic-numbers"], site,
            self.decision(site, comment=comment))
        self.assertIn("\n".join(comment) + "\n", prompt)

    def test_prompt_leaves_the_choice_of_name_and_source_to_the_decider(self):
        prompt = self.prompt()
        self.assertNotIn("kLikeThis", prompt)
        self.assertNotIn("Source unknown", prompt)

    def test_a_site_without_a_function_has_no_prompt(self):
        site = self.site(16)
        with self.assertRaisesRegex(site_edit.SiteError, "no enclosing"):
            site_edit.build_prompt(
                site_edit.RULES["magic-numbers"], site,
                self.decision(self.site(7)))

    def test_a_decision_without_a_name_has_no_prompt(self):
        site = self.site(7)
        for kind in ("no-constant", "no-source", "undecided"):
            with self.subTest(kind=kind):
                with self.assertRaisesRegex(site_edit.SiteError, "no name"):
                    site_edit.build_prompt(
                        site_edit.RULES["magic-numbers"], site,
                        self.decision(site, kind=kind, reason="why"))


GOOD_DIFF = """\
--- a/dcfs/foo.cc
+++ b/dcfs/foo.cc
@@ -5,4 +5,6 @@
 std::string Foo::Pack() const {
   std::string out;
-  out.reserve(24);
+  // 24: the size of the serialized id, uuid.size() + sizeof(subvol_id).
+  constexpr size_t kSerializedSize = 24;
+  out.reserve(kSerializedSize);
   for (int i = 0; i < 8; ++i) {
     out.push_back(static_cast<char>(i & 0xFF));
"""


RESERVE_REPLACEMENT = (
    "+  // 24: the size of the serialized id, uuid.size() + "
    "sizeof(subvol_id).\n"
    "+  constexpr size_t kSerializedSize = 24;\n"
    "+  out.reserve(kSerializedSize);\n")

BAR_DIFF = (
    "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -1 +1 @@\n"
    "-int Bar() { return 16; }\n"
    "+int Bar() {\n+  // 16: the fixture's source.\n"
    "+  constexpr int kBar = 16;\n+  return kBar;\n+}\n")

WIDTH_DIFF = (
    "--- a/dcfs/foo.h\n+++ b/dcfs/foo.h\n@@ -2 +2 @@\n"
    "-inline int Width() { return 80; }\n"
    "+inline int Width() {\n+  // 80: the fixture's source.\n"
    "+  constexpr int kWidth = 80;\n+  return kWidth;\n+}\n")


class ApplyTest(SiteEditTest):

    def apply(self, answer, line=7):
        site = self.site(line)
        site_edit.apply_answer(
            site, answer, self.workspace, self.decision(site))

    def assertRejected(self, answer, reason, line=7):
        before = {
            name: self.read(name)
            for name in ("dcfs/foo.cc", "dcfs/foo.h", "dcfs/bar.cc")}
        with self.assertRaisesRegex(site_edit.Rejected, reason):
            self.apply(answer, line)
        for name, text in before.items():
            self.assertEqual(self.read(name), text, name)

    def test_applies_a_diff_of_the_function(self):
        self.apply(GOOD_DIFF)
        lines = FOO_CC.splitlines(keepends=True)
        expected = "".join(
            lines[:6]
            + [
                "  // 24: the size of the serialized id, uuid.size() + "
                "sizeof(subvol_id).\n",
                "  constexpr size_t kSerializedSize = 24;\n",
                "  out.reserve(kSerializedSize);\n",
            ]
            + lines[7:]
        )
        self.assertEqual(self.read("dcfs/foo.cc"), expected)
        self.assertEqual(self.read("dcfs/foo.h"), FOO_H)

    def test_applies_a_diff_inside_a_code_fence(self):
        self.apply("```diff\n" + GOOD_DIFF + "```\n")
        self.assertIn("kSerializedSize", self.read("dcfs/foo.cc"))

    def test_hunk_header_numbers_do_not_matter_only_the_context(self):
        self.apply(GOOD_DIFF.replace("@@ -5,4 +5,6 @@", "@@ -99,9 +1,2 @@"))
        self.assertIn("kSerializedSize", self.read("dcfs/foo.cc"))

    def test_an_empty_context_line_may_have_lost_its_space(self):
        text = "int F() {\n  int a = 1;\n\n  return a + 24;\n}\n"
        self.write("dcfs/blank.cc", text)
        site = dict(
            self.site(14), file="dcfs/blank.cc", line=4, column=14,
            literal="24", function="F", first_line=1, last_line=5, text=text)
        diff = (
            "--- a/dcfs/blank.cc\n+++ b/dcfs/blank.cc\n@@ -2,3 +2,3 @@\n"
            "   int a = 1;\n\n-  return a + 24;\n"
            "+  // 24: fixture.\n+  constexpr int kN = 24;\n"
            "+  return a + kN;\n\n")
        site_edit.apply_answer(
            site, diff, self.workspace,
            self.decision(site, name="kN", comment=["// 24: fixture."]))
        self.assertEqual(
            self.read("dcfs/blank.cc"),
            "int F() {\n  int a = 1;\n\n  // 24: fixture.\n"
            "  constexpr int kN = 24;\n  return a + kN;\n}\n")

    def test_a_site_in_a_header_edits_the_header(self):
        site = [s for s in self.sites() if s["file"] == "dcfs/foo.h"][0]
        site_edit.apply_answer(
            site, WIDTH_DIFF, self.workspace, self.decision(site))
        self.assertIn("kWidth", self.read("dcfs/foo.h"))
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_rejects_prose(self):
        self.assertRejected("Sure! Here is the change.", "not a unified diff")

    def test_rejects_an_empty_answer(self):
        self.assertRejected("", "not a unified diff")

    def test_rejects_prose_before_the_diff(self):
        self.assertRejected("Here:\n" + GOOD_DIFF, "not a unified diff")

    def test_rejects_another_file(self):
        self.assertRejected(
            GOOD_DIFF.replace("dcfs/foo.cc", "dcfs/bar.cc"), "dcfs/bar.cc")

    def test_rejects_two_files(self):
        self.assertRejected(
            GOOD_DIFF
            + GOOD_DIFF.replace("dcfs/foo.cc", "dcfs/foo.h"),
            "more than one file")

    def test_rejects_context_that_is_not_in_the_function(self):
        self.assertRejected(
            GOOD_DIFF.replace("   std::string out;", "   std::string outt;"),
            "does not match")

    def test_rejects_a_hunk_in_another_function(self):
        diff = (
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -14 +14 @@\n"
            "-int Bar() { return 16; }\n"
            "+int Bar() { return 17; }\n")
        self.assertRejected(diff, "does not match")

    def test_rejects_a_diff_that_leaves_the_sites_line_alone(self):
        diff = (
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -5,3 +5,3 @@\n"
            " std::string Foo::Pack() const {\n"
            "-  std::string out;\n"
            "+  std::string result;\n"
            "   out.reserve(24);\n")
        self.assertRejected(diff, "line 7")

    def test_rejects_a_diff_that_changes_nothing(self):
        self.assertRejected(
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -7 +7 @@\n"
            "-  out.reserve(24);\n+  out.reserve(24);\n", "changes nothing")

    def test_rejects_a_hunk_with_no_context_to_place_it(self):
        self.assertRejected(
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -7,0 +7,1 @@\n"
            "+  int x;\n", "no line to place")

    def test_rejects_context_that_occurs_twice(self):
        self.write("dcfs/foo.cc", FOO_CC.replace(
            "  return out;", "  out.reserve(24);"))
        diff = (
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -99 +99 @@\n"
            "-  out.reserve(24);\n" + RESERVE_REPLACEMENT)
        with self.assertRaisesRegex(site_edit.Rejected, "more than one place"):
            self.apply(diff)

    def test_the_hunk_header_picks_between_two_places(self):
        self.write("dcfs/foo.cc", FOO_CC.replace(
            "  return out;", "  out.reserve(24);"))
        diff = (
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -7 +7 @@\n"
            "-  out.reserve(24);\n" + RESERVE_REPLACEMENT)
        self.apply(diff)
        lines = self.read("dcfs/foo.cc").splitlines()
        self.assertEqual(
            (lines[8], lines[12]),
            ("  out.reserve(kSerializedSize);", "  out.reserve(24);"))

    def test_rejects_a_function_that_changed_since_the_site_was_listed(self):
        site = self.site(7)
        self.write("dcfs/foo.cc", FOO_CC.replace("std::string out;",
                                                 "std::string out;  // x"))
        before = self.read("dcfs/foo.cc")
        with self.assertRaisesRegex(site_edit.Rejected, "changed since"):
            site_edit.apply_answer(
                site, GOOD_DIFF, self.workspace, self.decision(site))
        self.assertEqual(self.read("dcfs/foo.cc"), before)

    def test_a_site_without_a_function_is_rejected(self):
        site = self.site(16)
        with self.assertRaisesRegex(site_edit.Rejected, "no enclosing"):
            site_edit.apply_answer(
                site, GOOD_DIFF, self.workspace,
                self.decision(self.site(7)))

    def test_rejects_an_answer_without_the_given_comment(self):
        self.assertRejected(
            GOOD_DIFF.replace(
                "+  // 24: the size of the serialized id, uuid.size() + "
                "sizeof(subvol_id).\n", ""),
            "does not hold the comment")

    def test_rejects_an_answer_that_words_the_comment_differently(self):
        self.assertRejected(
            GOOD_DIFF.replace("the size of", "the length of"),
            "does not hold the comment")

    def test_rejects_an_answer_that_drops_part_of_a_longer_comment(self):
        site = self.site(7)
        decision = self.decision(site, comment=[
            "// 24: the size of the serialized id,",
            "// uuid.size() + sizeof(subvol_id)."])
        with self.assertRaisesRegex(site_edit.Rejected, "comment"):
            site_edit.apply_answer(site, GOOD_DIFF, self.workspace, decision)
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_applies_a_longer_comment_in_order(self):
        site = self.site(7)
        decision = self.decision(site, comment=[
            "// 24: the size of the serialized id,",
            "// uuid.size() + sizeof(subvol_id)."])
        diff = GOOD_DIFF.replace(
            "+  // 24: the size of the serialized id, uuid.size() + "
            "sizeof(subvol_id).\n",
            "+  // 24: the size of the serialized id,\n"
            "+  // uuid.size() + sizeof(subvol_id).\n").replace(
            "@@ -5,4 +5,6 @@", "@@ -5,4 +5,7 @@")
        site_edit.apply_answer(site, diff, self.workspace, decision)
        self.assertIn("  // uuid.size() + sizeof(subvol_id).\n",
                      self.read("dcfs/foo.cc"))

    def test_the_comment_may_be_indented_as_the_function_is(self):
        self.apply(GOOD_DIFF.replace("+  // 24:", "+      // 24:"))
        self.assertIn("      // 24:", self.read("dcfs/foo.cc"))

    def test_rejects_a_comment_that_is_not_directly_above_the_declaration(
            self):
        self.assertRejected(
            GOOD_DIFF.replace(
                "+  constexpr size_t kSerializedSize = 24;\n",
                "+  std::string tmp;\n"
                "+  constexpr size_t kSerializedSize = 24;\n"),
            "does not hold the comment")

    def test_rejects_an_answer_that_declares_another_name(self):
        self.assertRejected(
            GOOD_DIFF.replace("kSerializedSize", "kSize"),
            "does not declare kSerializedSize")

    def test_rejects_an_answer_that_only_uses_the_name(self):
        self.assertRejected(
            GOOD_DIFF.replace(
                "+  constexpr size_t kSerializedSize = 24;\n", ""),
            "does not declare kSerializedSize")

    def test_rejects_a_declaration_that_is_not_constexpr(self):
        self.assertRejected(
            GOOD_DIFF.replace("constexpr size_t", "size_t"),
            "does not declare kSerializedSize")

    def test_a_longer_name_that_holds_the_given_one_is_not_it(self):
        self.assertRejected(
            GOOD_DIFF.replace("kSerializedSize", "kSerializedSizeBytes"),
            "does not declare kSerializedSize")

    def test_rejects_an_answer_that_keeps_the_literal_on_the_sites_line(self):
        self.assertRejected(
            GOOD_DIFF.replace("out.reserve(kSerializedSize);",
                              "out.reserve(24);"),
            "still has the literal 24")

    def test_the_literal_may_stay_in_the_declaration(self):
        # GOOD_DIFF's declaration holds the 24.
        self.apply(GOOD_DIFF)
        self.assertIn("kSerializedSize = 24;", self.read("dcfs/foo.cc"))

    def test_a_longer_number_that_holds_the_literal_is_not_the_literal(self):
        self.apply(GOOD_DIFF.replace("out.reserve(kSerializedSize);",
                                     "out.reserve(kSerializedSize + 240);"))
        self.assertIn("kSerializedSize + 240", self.read("dcfs/foo.cc"))

    def test_a_decision_without_a_name_cannot_be_applied(self):
        site = self.site(7)
        for kind in ("no-constant", "no-source", "undecided"):
            with self.subTest(kind=kind):
                with self.assertRaisesRegex(site_edit.Rejected, "no name"):
                    site_edit.apply_answer(
                        site, GOOD_DIFF, self.workspace,
                        self.decision(site, kind=kind, reason="why"))
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_keeps_a_missing_final_newline(self):
        self.write("dcfs/foo.h", FOO_H.rstrip("\n"))
        site = [s for s in self.sites() if s["file"] == "dcfs/foo.h"][0]
        site_edit.apply_answer(
            site, WIDTH_DIFF, self.workspace, self.decision(site))
        self.assertEqual(
            self.read("dcfs/foo.h"),
            "#pragma once\ninline int Width() {\n"
            "  // 80: the fixture's source.\n  constexpr int kWidth = 80;\n"
            "  return kWidth;\n}")


class RunBatchTest(SiteEditTest):

    def test_applies_and_records_each_site(self):
        sites = [s for s in self.sites() if s["literal"] in ("16", "80")]
        model = FakeModel([BAR_DIFF, WIDTH_DIFF])
        rows = self.batch(sites, model)
        self.assertEqual([r["outcome"] for r in rows], ["applied", "applied"])
        self.assertIn("return kBar", self.read("dcfs/foo.cc"))
        self.assertIn("return kWidth", self.read("dcfs/foo.h"))
        self.assertEqual(self.ledger_rows(), rows)

    def test_runs_opencode_closed_book_from_its_directory(self):
        model = FakeModel(["nonsense"])
        self.batch([self.site(14)], model)
        call = model.calls[0]
        self.assertEqual(
            call.argv[:-1],
            ["opencode", "run", "--agent", "closed-book", "--model",
             "totoro/qwen3.5-9b"])
        self.assertIn("int Bar() { return 16; }", call.argv[-1])
        self.assertEqual(call.cwd, "/tmp/opencode/cli")
        self.assertEqual(call.timeout, 600)

    def test_a_rejection_is_recorded_and_the_next_site_runs(self):
        # The last site of the file goes first.
        model = FakeModel([BAR_DIFF, "I cannot do that."])
        rows = self.batch([self.site(7), self.site(14)], model)
        self.assertEqual(
            [r["outcome"] for r in rows], ["applied", "rejected"])
        self.assertIn("not a unified diff", rows[1]["reason"])
        self.assertEqual(self.read("dcfs/foo.cc").count("kBar"), 2)

    def test_a_timeout_is_recorded_and_skipped(self):
        model = FakeModel([
            site_edit.ModelOutcome(-9, "", "", True),
            "nonsense",
        ])
        rows = self.batch([self.site(14), self.site(7)], model)
        self.assertEqual(
            [r["outcome"] for r in rows], ["timeout", "rejected"])
        self.assertEqual(rows[0]["reason"], "no answer in 600 s")
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_a_failing_model_command_is_recorded_with_its_error(self):
        model = FakeModel([site_edit.ModelOutcome(1, "", "no such model\n",
                                                  False)])
        rows = self.batch([self.site(14)], model)
        self.assertEqual(rows[0]["outcome"], "model-failed")
        self.assertIn("exit 1: no such model", rows[0]["reason"])

    def test_stops_after_limit_sites(self):
        model = FakeModel(["x", "x", "x"])
        rows = self.batch(self.sites()[:4], model, limit=2)
        self.assertEqual(len(rows), 2)
        self.assertEqual(len(model.calls), 2)
        self.assertEqual(len(self.ledger_rows()), 2)

    def test_goes_through_a_file_from_its_last_site_up(self):
        model = FakeModel(["x"] * 5)
        self.batch(self.sites(), model)
        lines = [
            r["line"] for r in self.ledger_rows() if r["file"] == "dcfs/foo.cc"]
        self.assertEqual(lines, [16, 14, 9, 8, 7])

    def test_a_site_without_a_function_is_skipped_and_not_counted(self):
        model = FakeModel(["x"])
        rows = self.batch([self.site(16), self.site(14)], model, limit=1)
        self.assertEqual(
            [(r["line"], r["outcome"]) for r in rows],
            [(16, "no-function"), (14, "rejected")])
        self.assertEqual(len(model.calls), 1)

    def test_deferral_follows_an_applied_edit_in_the_same_function(self):
        diff = (
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -9 +9 @@\n"
            "-    out.push_back(static_cast<char>(i & 0xFF));\n"
            "+    // 0xFF: the fixture's source.\n"
            "+    constexpr int kLowByte = 0xFF;\n"
            "+    out.push_back(static_cast<char>(i & kLowByte));\n")
        model = FakeModel([diff])
        rows = self.batch([self.site(7), self.site(8), self.site(9)], model)
        self.assertEqual(
            [(r["line"], r["outcome"]) for r in rows],
            [(9, "applied"), (8, "deferred"), (7, "deferred")])
        self.assertEqual(len(model.calls), 1)
        self.assertIn("same function", rows[1]["reason"])

    def test_ledger_rows_say_what_was_tried(self):
        model = FakeModel(["x"])
        self.batch([self.site(14)], model)
        row = self.ledger_rows()[0]
        self.assertEqual(
            {k: row[k] for k in (
                "rule", "model", "file", "line", "column", "literal",
                "function", "outcome", "seconds")},
            {
                "rule": "magic-numbers",
                "model": "totoro/qwen3.5-9b",
                "file": "dcfs/foo.cc",
                "line": 14,
                "column": column(FOO_CC, 14, "16"),
                "literal": "16",
                "function": "Bar",
                "outcome": "rejected",
                "seconds": 5.0,
            },
        )
        self.assertTrue(row["time"].startswith("2026-10-23T12:00:05"))

    def test_the_ledger_is_appended_to(self):
        self.batch([self.site(14)], FakeModel(["x"]))
        self.batch([self.site(14)], FakeModel(["x"]))
        self.assertEqual(len(self.ledger_rows()), 2)

    def test_a_site_with_no_decision_is_skipped_and_not_counted(self):
        model = FakeModel(["x"])
        rows = self.batch(
            [self.site(14), self.site(7)], model, limit=1,
            decisions=[self.decision(self.site(7))])
        self.assertEqual(
            [(r["line"], r["outcome"]) for r in rows],
            [(14, "no-decision"), (7, "rejected")])
        self.assertIn("run decide", rows[0]["reason"])
        self.assertEqual(len(model.calls), 1)

    def test_a_site_whose_decision_has_no_name_is_never_sent(self):
        for kind, reason in (("no-constant", "an array bound of the idiom"),
                             ("no-source", "the contract is not in the repo"),
                             ("undecided", "answer did not parse")):
            with self.subTest(kind=kind):
                model = FakeModel([])
                site = self.site(14)
                rows = self.batch(
                    [site], model, decisions=[
                        self.decision(site, kind=kind, reason=reason)])
                self.assertEqual(rows[0]["outcome"], "no-name")
                self.assertIn(kind, rows[0]["reason"])
                self.assertIn(reason, rows[0]["reason"])
                self.assertEqual(model.calls, [])
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_the_small_model_is_given_the_decided_name_and_comment(self):
        model = FakeModel(["x"])
        site = self.site(14)
        self.batch([site], model, decisions=[
            self.decision(site, name="kBarCount", comment=[
                "// 16: first line.", "// second line."])])
        prompt = model.calls[0].argv[-1]
        self.assertIn("kBarCount", prompt)
        self.assertIn("// 16: first line.\n// second line.\n", prompt)
        self.assertNotIn("kLikeThis", prompt)
        self.assertNotIn("Source unknown", prompt)

    def test_an_answer_that_ignores_the_decision_is_rejected_with_the_reason(
            self):
        model = FakeModel([BAR_DIFF.replace("kBar", "kOther")])
        rows = self.batch([self.site(14)], model)
        self.assertEqual(rows[0]["outcome"], "rejected")
        self.assertIn("does not declare kBar", rows[0]["reason"])
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_the_decision_is_found_after_edits_moved_the_site(self):
        site = self.site(14)
        decision = self.decision(site)
        moved = dict(site, line=16, first_line=16, last_line=16)
        self.assertEqual(site_edit.find_decision([decision], moved), decision)

    def test_a_decision_is_for_its_file_function_literal_and_line_text(self):
        site = self.site(14)
        decision = self.decision(site)
        for field, value in (("file", "dcfs/other.cc"), ("function", "Baz"),
                             ("literal", "17"), ("line_text", "int B();")):
            with self.subTest(field=field):
                self.assertIsNone(site_edit.find_decision(
                    [dict(decision, **{field: value})], site))

    def test_the_last_decision_for_a_site_wins(self):
        site = self.site(14)
        first = self.decision(site, name="kFirst")
        second = self.decision(site, kind="no-source", reason="missing")
        third = self.decision(site, name="kThird")
        self.assertEqual(
            site_edit.find_decision([first, second], site), second)
        self.assertEqual(
            site_edit.find_decision([first, second, third], site), third)

    def test_a_ledger_named_without_a_directory_is_made_in_the_cwd(self):
        before = os.getcwd()
        self.addCleanup(os.chdir, before)
        os.chdir(os.path.dirname(self.workspace))
        self.ledger = "l.jsonl"
        self.batch([self.site(14)], FakeModel(["x"]))
        self.assertEqual(len(self.ledger_rows()), 1)
        self.assertTrue(
            os.path.exists(os.path.join(os.path.dirname(self.workspace),
                                        "l.jsonl")))

    def test_the_ledger_directory_is_made(self):
        self.ledger = os.path.join(
            os.path.dirname(self.ledger), "deeper", "site-edit", "l.jsonl")
        self.batch([self.site(14)], FakeModel(["x"]))
        self.assertEqual(len(self.ledger_rows()), 1)


DECIDER_NAME_ANSWER = (
    "name: kSerializedSize\n"
    "// 24: the size of the serialized id, uuid.size() + sizeof(subvol_id).\n")


class DecideTest(SiteEditTest):

    def setUp(self):
        super().setUp()
        self.decisions_path = os.path.join(
            os.path.dirname(self.ledger), "decisions.jsonl")

    def decide(self, sites, model, limit=10, timeout=600):
        return site_edit.decide_batch(
            site_edit.RULES["magic-numbers"], sites, DECIDER, limit,
            self.workspace, self.decisions_path, model,
            lambda: next(self.clock), timeout)

    def rows(self):
        with open(self.decisions_path, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def test_records_a_name_with_its_comment(self):
        rows = self.decide([self.site(7)], FakeModel([DECIDER_NAME_ANSWER]))
        self.assertEqual(self.rows(), rows)
        row = rows[0]
        self.assertEqual(
            {k: row[k] for k in (
                "rule", "decider", "file", "line", "column", "literal",
                "function", "line_text", "decision", "name", "comment")},
            {
                "rule": "magic-numbers",
                "decider": DECIDER,
                "file": "dcfs/foo.cc",
                "line": 7,
                "column": column(FOO_CC, 7, "24"),
                "literal": "24",
                "function": "Foo::Pack",
                "line_text": "  out.reserve(24);",
                "decision": "name",
                "name": "kSerializedSize",
                "comment": [COMMENTS["24"]],
            })
        self.assertEqual(row["seconds"], 5.0)
        self.assertTrue(row["time"].startswith("2026-10-23T12:00:05"))

    def test_a_comment_of_several_lines_is_kept_in_order(self):
        rows = self.decide([self.site(7)], FakeModel([
            "name: kSerializedSize\n// 24: the first line,\n"
            "// the second.\n"]))
        self.assertEqual(rows[0]["decision"], "name")
        self.assertEqual(
            rows[0]["comment"], ["// 24: the first line,", "// the second."])

    def test_records_no_constant_with_its_reason(self):
        rows = self.decide([self.site(7)], FakeModel([
            "no constant: the 24 is the size of a literal in the test\n"]))
        self.assertEqual(
            (rows[0]["decision"], rows[0]["reason"], rows[0].get("name")),
            ("no-constant", "the 24 is the size of a literal in the test",
             None))

    def test_records_no_source_with_what_is_missing(self):
        rows = self.decide([self.site(7)], FakeModel([
            "no source: no man page or measurement gives the 24\n"]))
        self.assertEqual(
            (rows[0]["decision"], rows[0]["reason"], rows[0].get("name")),
            ("no-source", "no man page or measurement gives the 24", None))

    def test_surrounding_blank_lines_do_not_matter(self):
        rows = self.decide([self.site(7)], FakeModel([
            "\n\n" + DECIDER_NAME_ANSWER + "\n\n"]))
        self.assertEqual(rows[0]["decision"], "name")

    def test_a_copied_example_is_undecided(self):
        answers = {
            "the example as it stands":
                "name: kName\n// The value and where it comes from.\n",
            "the example name with a real comment":
                "name: kName\n// 24: the size of the header.\n",
            "a real name with the example comment":
                "name: kSerializedSize\n"
                "// The value and where it comes from.\n",
        }
        for label, answer in answers.items():
            with self.subTest(label):
                if os.path.exists(self.decisions_path):
                    os.unlink(self.decisions_path)
                rows = self.decide([self.site(7)], FakeModel([answer]))
                self.assertEqual(rows[0]["decision"], "undecided")
                self.assertIn("example", rows[0]["reason"])

    def test_an_answer_that_does_not_parse_is_undecided(self):
        answers = {
            "prose": "I think the name should be kSerializedSize.",
            "empty": "",
            "a line before the decision":
                "Here is my decision:\n" + DECIDER_NAME_ANSWER,
            "a lowercase name":
                "name: serializedSize\n// 24: the size.\n",
            "a name not in Google style": "name: K_SIZE\n// 24: the size.\n",
            "a name with no comment": "name: kSerializedSize\n",
            "a comment that is not a comment":
                "name: kSerializedSize\n24: the size.\n",
            "an empty comment": "name: kSerializedSize\n//\n",
            "a comment with a blank line between":
                "name: kSerializedSize\n// 24: a.\n\n// b.\n",
            "a fenced answer": "```\n" + DECIDER_NAME_ANSWER + "```\n",
            "no constant with no reason": "no constant:\n",
            "no constant with a second line":
                "no constant: because\nand more\n",
            "no source with no reason": "no source:",
            "no source with a second line":
                "no source: missing\n// 24: a.\n",
            "an unknown decision": "maybe: kSerializedSize\n",
        }
        for label, answer in answers.items():
            with self.subTest(label):
                if os.path.exists(self.decisions_path):
                    os.unlink(self.decisions_path)
                rows = self.decide([self.site(7)], FakeModel([answer]))
                self.assertEqual(rows[0]["decision"], "undecided")
                self.assertEqual(rows[0].get("name"), None)
                self.assertEqual(rows[0]["answer"], answer)
                self.assertTrue(rows[0]["reason"])

    def test_runs_opencode_ro_review_from_its_directory(self):
        model = FakeModel([DECIDER_NAME_ANSWER])
        self.decide([self.site(7)], model)
        call = model.calls[0]
        self.assertEqual(
            call.argv[:-1],
            ["opencode", "run", "--agent", "ro-review", "--model", DECIDER])
        self.assertEqual(call.cwd, "/tmp/opencode/cli")
        self.assertEqual(call.timeout, 600)

    def test_a_timeout_and_a_failed_command_are_recorded_and_skipped(self):
        rows = self.decide([self.site(14), self.site(7)], FakeModel([
            site_edit.ModelOutcome(-9, "", "", True),
            site_edit.ModelOutcome(1, "", "no such model\n", False)]))
        self.assertEqual([r["decision"] for r in rows],
                         ["timeout", "decider-failed"])
        self.assertEqual(rows[0]["reason"], "no answer in 600 s")
        self.assertIn("exit 1: no such model", rows[1]["reason"])

    def test_stops_after_limit_sites(self):
        model = FakeModel([DECIDER_NAME_ANSWER] * 3)
        rows = self.decide(self.sites()[:4], model, limit=2)
        self.assertEqual(len(rows), 2)
        self.assertEqual(len(model.calls), 2)
        self.assertEqual(len(self.rows()), 2)

    def test_a_site_without_a_function_is_recorded_and_not_counted(self):
        model = FakeModel([DECIDER_NAME_ANSWER])
        rows = self.decide([self.site(16), self.site(14)], model, limit=1)
        self.assertEqual(
            [(r["line"], r["decision"]) for r in rows],
            [(16, "no-function"), (14, "name")])
        self.assertEqual(len(model.calls), 1)

    def test_a_site_that_has_a_decision_is_not_asked_again(self):
        self.decide([self.site(14)], FakeModel([DECIDER_NAME_ANSWER]))
        self.decide([self.site(9)], FakeModel(["no constant: reason\n"]))
        self.decide([self.site(8)], FakeModel(["no source: reason\n"]))
        model = FakeModel([DECIDER_NAME_ANSWER])
        rows = self.decide(
            [self.site(14), self.site(9), self.site(8), self.site(7)], model)
        self.assertEqual([(r["line"], r["decision"]) for r in rows],
                         [(7, "name")])
        self.assertEqual(len(model.calls), 1)

    def test_a_site_that_was_undecided_is_asked_again(self):
        self.decide([self.site(14)], FakeModel(["nonsense"]))
        self.decide([self.site(14)], FakeModel(
            [site_edit.ModelOutcome(-9, "", "", True)]))
        model = FakeModel([DECIDER_NAME_ANSWER])
        rows = self.decide([self.site(14)], model)
        self.assertEqual(rows[0]["decision"], "name")
        self.assertEqual(len(model.calls), 1)

    def test_the_decisions_ledger_is_appended_to_and_its_directory_made(self):
        self.decisions_path = os.path.join(
            os.path.dirname(self.ledger), "deeper", "site-edit", "d.jsonl")
        self.decide([self.site(14)], FakeModel(["x"]))
        self.decide([self.site(9)], FakeModel(["x"]))
        self.assertEqual(len(self.rows()), 2)

    def test_the_prompt_holds_the_rule_the_site_and_where_to_look(self):
        model = FakeModel([DECIDER_NAME_ANSWER])
        self.decide([self.site(7)], model)
        prompt = model.calls[0].argv[-1]
        for expected in (
            "Every bound, limit or size constant says where its value comes "
            "from",
            "dcfs/foo.cc",
            "line 7",
            "`24`",
            "std::string Foo::Pack() const {",
            "out.reserve(24);",
            # The workspace the decider may read: it runs from another
            # directory.
            self.workspace,
        ):
            self.assertIn(expected, prompt)

    def test_the_prompt_says_how_to_name_and_not_to_invent_a_source(self):
        model = FakeModel([DECIDER_NAME_ANSWER])
        self.decide([self.site(7)], model)
        prompt = model.calls[0].argv[-1]
        for expected in (
            "Google style",
            "kName",
            "no source:",
            "no constant:",
            "name:",
            "do not invent",
        ):
            self.assertIn(expected, prompt)

    def test_the_prompt_has_no_diff_format(self):
        model = FakeModel([DECIDER_NAME_ANSWER])
        self.decide([self.site(7)], model)
        self.assertNotIn("unified diff", model.calls[0].argv[-1])

    def test_a_site_without_a_function_has_no_decision_prompt(self):
        with self.assertRaisesRegex(site_edit.SiteError, "no enclosing"):
            site_edit.build_decision_prompt(
                site_edit.RULES["magic-numbers"], self.site(16),
                self.workspace)


class RunModelTest(unittest.TestCase):

    def test_a_command_that_cannot_start_is_a_failure(self):
        outcome = site_edit.run_model(
            ["/nonexistent/opencode"], os.getcwd(), 600)
        self.assertEqual(outcome.returncode, 127)
        self.assertIn("/nonexistent/opencode", outcome.stderr)

    def test_returns_what_the_command_printed(self):
        outcome = site_edit.run_model(
            [sys.executable, "-c",
             "import sys; print('out'); print('err', file=sys.stderr); "
             "sys.exit(3)"],
            os.getcwd(), 600)
        self.assertEqual(
            outcome, site_edit.ModelOutcome(3, "out\n", "err\n", False))

    def test_the_command_sees_its_working_directory_as_pwd(self):
        # opencode run asks its background service to resolve the caller's
        # directory from PWD, which the driver would otherwise pass on from
        # its own shell.
        with tempfile.TemporaryDirectory() as directory:
            outcome = site_edit.run_model(
                [sys.executable, "-c",
                 "import os; print(os.environ['PWD'], os.getcwd())"],
                directory, 600)
            self.assertEqual(
                outcome.stdout.split(),
                [directory, os.path.realpath(directory)])

    def test_the_command_keeps_the_rest_of_the_environment(self):
        with tempfile.TemporaryDirectory() as directory:
            outcome = site_edit.run_model(
                [sys.executable, "-c",
                 "import os; print(os.environ['PATH'])"], directory, 600)
        self.assertEqual(outcome.stdout, os.environ["PATH"] + "\n")

    def test_kills_a_command_that_outlasts_its_limit(self):
        # The command never ends by itself, so the verdict does not depend on
        # how fast the host is; the limit only bounds the wait.
        outcome = site_edit.run_model(
            [sys.executable, "-c", "import time; time.sleep(3600)"],
            os.getcwd(), 1)
        self.assertTrue(outcome.timed_out)


class CliCase(SiteEditTest):

    def cli(self, *args, stdin=""):
        out, err = io.StringIO(), io.StringIO()
        env = site_edit.Env(
            run=self.run_tool, stream=self.run_tool.stream,
            model=getattr(self, "model", None),
            now=lambda: next(self.clock), stdin=io.StringIO(stdin),
            stdout=out, stderr=err,
            environ={"HOME": os.path.dirname(self.workspace)})
        code = site_edit.main(
            ["--workspace", self.workspace, "--execroot", self.execroot]
            + list(args), env)
        return code, out.getvalue(), err.getvalue()

    def site_file(self, line):
        path = os.path.join(os.path.dirname(self.workspace), "site.json")
        with open(path, "w", encoding="utf-8") as f:
            f.write(json.dumps(self.site(line)) + "\n")
        return path

    def decisions_file(self, sites, path=None):
        """A decisions ledger holding a name decision for each site."""
        path = path or os.path.join(
            os.path.dirname(self.workspace), "decisions.jsonl")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            for site in sites:
                f.write(json.dumps(self.decision(site)) + "\n")
        return path

    def answer_file(self, text):
        path = os.path.join(os.path.dirname(self.workspace), "answer.diff")
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path


class CliTest(CliCase):

    def test_sites_prints_one_json_line_each(self):
        code, out, err = self.cli("sites", "dcfs/foo.cc")
        self.assertEqual(code, 0, err)
        rows = [json.loads(line) for line in out.splitlines()]
        self.assertEqual(
            [(r["file"], r["line"]) for r in rows],
            [("dcfs/foo.cc", 7), ("dcfs/foo.cc", 8), ("dcfs/foo.cc", 9),
             ("dcfs/foo.cc", 14), ("dcfs/foo.cc", 16), ("dcfs/foo.h", 2)])

    def test_sites_with_a_problem_prints_the_rest_and_exits_1(self):
        self.run_tool.tidy["dcfs/bar.cc"] = (
            "./dcfs/foo.h:1:10: error: 'x.h' file not found "
            "[clang-diagnostic-error]\n")
        code, out, err = self.cli("sites", "dcfs/foo.cc", "dcfs/bar.cc")
        self.assertEqual(code, 1)
        self.assertEqual(len(out.splitlines()), 6)
        self.assertIn("dcfs/bar.cc", err)

    def test_prompt_prints_the_prompt_of_a_site_file(self):
        code, out, err = self.cli(
            "prompt", self.site_file(14), "--decisions",
            self.decisions_file([self.site(14)]))
        self.assertEqual(code, 0, err)
        self.assertIn("int Bar() { return 16; }", out)

    def test_prompt_reads_the_site_from_stdin_on_a_dash(self):
        code, out, err = self.cli(
            "prompt", "-", "--decisions", self.decisions_file(
                [self.site(14)]),
            stdin=json.dumps(self.site(14)))
        self.assertEqual(code, 0, err)
        self.assertIn("int Bar() { return 16; }", out)

    def test_prompt_of_a_site_without_a_function_exits_1(self):
        code, out, err = self.cli(
            "prompt", self.site_file(16), "--decisions",
            self.decisions_file([self.site(14)]))
        self.assertEqual((code, out), (1, ""))
        self.assertIn("no enclosing", err)

    def test_apply_applies_a_good_answer(self):
        code, out, err = self.cli(
            "apply", self.site_file(7), self.answer_file(GOOD_DIFF),
            "--decisions", self.decisions_file([self.site(7)]))
        self.assertEqual(code, 0, err)
        self.assertIn("kSerializedSize", self.read("dcfs/foo.cc"))

    def test_apply_rejects_a_bad_answer_with_the_reason(self):
        code, out, err = self.cli(
            "apply", self.site_file(7), self.answer_file("no"),
            "--decisions", self.decisions_file([self.site(7)]))
        self.assertEqual(code, 1)
        self.assertIn("rejected: answer is not a unified diff", err)
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_run_needs_a_model_and_a_limit(self):
        for args in (["run", "dcfs/foo.cc", "--limit", "1"],
                     ["run", "dcfs/foo.cc", "--model", "a/b"]):
            with contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    self.cli(*args)
            self.assertEqual(raised.exception.code, 2)

    def test_an_unknown_rule_is_a_usage_error(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as raised:
                self.cli("sites", "--rule", "nope", "dcfs/foo.cc")
        self.assertEqual(raised.exception.code, 2)

    def test_run_lists_asks_applies_and_summarizes(self):
        self.model = FakeModel([BAR_DIFF])
        code, out, err = self.cli(
            "run", "dcfs/foo.cc", "--model", "totoro/qwen3.5-9b", "--limit",
            "1", "--ledger", self.ledger, "--decisions",
            self.decisions_file([self.site(14)]))
        self.assertEqual(code, 0, err)
        self.assertIn("return kBar", self.read("dcfs/foo.cc"))
        self.assertIn("applied 1", out)
        self.assertEqual(
            [r["outcome"] for r in self.ledger_rows()],
            ["no-function", "applied"])
        self.assertEqual(self.model.calls[0].timeout, 600)

    def test_run_reads_the_default_decisions_ledger(self):
        self.model = FakeModel([BAR_DIFF])
        default = site_edit.default_decisions(
            "magic-numbers", {"HOME": os.path.dirname(self.workspace)})
        self.decisions_file([self.site(14)], default)
        code, out, err = self.cli(
            "run", "dcfs/foo.cc", "--model", "totoro/qwen3.5-9b", "--limit",
            "1", "--ledger", self.ledger)
        self.assertEqual(code, 0, err)
        self.assertIn("applied 1", out)

    def test_run_counts_the_sites_it_has_no_decision_for(self):
        self.model = FakeModel([])
        code, out, err = self.cli(
            "run", "dcfs/foo.cc", "--model", "totoro/qwen3.5-9b", "--limit",
            "1", "--ledger", self.ledger, "--decisions",
            self.decisions_file([]))
        self.assertEqual(code, 0, err)
        self.assertIn("no-decision 5", out)
        self.assertEqual(self.model.calls, [])

    def test_prompt_with_a_decision_gives_its_name(self):
        code, out, err = self.cli(
            "prompt", self.site_file(14), "--decisions",
            self.decisions_file([self.site(14)]))
        self.assertEqual(code, 0, err)
        self.assertIn("kBar", out)

    def test_prompt_without_a_decision_exits_1(self):
        code, out, err = self.cli(
            "prompt", self.site_file(14), "--decisions",
            self.decisions_file([]))
        self.assertEqual((code, out), (1, ""))
        self.assertIn("no decision", err)

    def test_apply_checks_the_answer_against_the_decision(self):
        decisions = self.decisions_file([self.site(7)])
        code, out, err = self.cli(
            "apply", self.site_file(7),
            self.answer_file(GOOD_DIFF.replace("kSerializedSize", "kSize")),
            "--decisions", decisions)
        self.assertEqual(code, 1)
        self.assertIn("rejected: the diff does not declare kSerializedSize",
                      err)
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_apply_without_a_decision_exits_1(self):
        code, out, err = self.cli(
            "apply", self.site_file(7), self.answer_file(GOOD_DIFF),
            "--decisions", self.decisions_file([]))
        self.assertEqual(code, 1)
        self.assertIn("no decision", err)
        self.assertEqual(self.read("dcfs/foo.cc"), FOO_CC)

    def test_the_default_ledger_is_under_the_cache_directory(self):
        self.assertEqual(
            site_edit.default_ledger(
                "magic-numbers", {"HOME": "/home/alice"}),
            "/home/alice/.cache/dcfs/site-edit/magic-numbers.jsonl")


class DecideCliTest(CliCase):

    CHAIN = (
        "[dcfs-reviewer]\n"
        'models = ["anthropic/claude-opus-5-5", "openai/gpt-5-codex"]\n')

    def setUp(self):
        super().setUp()
        self.home = os.path.dirname(self.workspace)
        self.model = FakeModel([DECIDER_NAME_ANSWER] * 10)
        self.decisions = os.path.join(self.home, "decisions.jsonl")
        self.write_home(".config/dcfs/model_chains.toml", self.CHAIN)

    def write_home(self, rel, text):
        path = os.path.join(self.home, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)

    def mark(self, marks):
        self.write_home(
            ".cache/dcfs/model_availability.json",
            json.dumps({"marks": {
                target: {"until": None, "reason": reason}
                for target, reason in marks.items()}}))

    def decide(self, *paths):
        return self.cli("decide", "--limit", "1", "--decisions",
                        self.decisions, *paths)

    def test_decides_with_the_first_model_of_the_reviewer_chain(self):
        code, out, err = self.decide("dcfs/foo.cc")
        self.assertEqual(code, 0, err)
        argv = self.model.calls[0].argv
        self.assertEqual(argv[argv.index("--model") + 1],
                         "anthropic/claude-opus-5-5")
        self.assertEqual(argv[argv.index("--agent") + 1], "ro-review")
        self.assertEqual(err, "")

    def test_decides_with_the_next_model_when_the_first_is_exhausted(self):
        self.mark({"anthropic": "credit balance is too low"})
        code, out, err = self.decide("dcfs/foo.cc")
        self.assertEqual(code, 0)
        argv = self.model.calls[0].argv
        self.assertEqual(argv[argv.index("--model") + 1],
                         "openai/gpt-5-codex")
        self.assertIn("pick: skipped anthropic/claude-opus-5-5", err)

    def test_an_exhausted_chain_stops_with_picks_message(self):
        self.mark({"anthropic": "credit balance is too low",
                   "openai": "free usage cap"})
        code, out, err = self.decide("dcfs/foo.cc")
        self.assertEqual(code, 3)
        self.assertIn("role dcfs-reviewer: every model in its chain is "
                      "exhausted; stop and report, do not substitute a "
                      "weaker model", err)
        self.assertEqual(self.model.calls, [])
        self.assertFalse(os.path.exists(self.decisions))
        # Not even the sites were listed.
        self.assertEqual(self.run_tool.calls, [])

    def test_a_missing_chain_file_stops_with_its_message(self):
        os.unlink(os.path.join(self.home, ".config/dcfs/model_chains.toml"))
        code, out, err = self.decide("dcfs/foo.cc")
        self.assertEqual(code, 2)
        self.assertIn("model_chains.toml", err)
        self.assertEqual(self.model.calls, [])

    def test_prints_one_line_of_counts_and_the_ledger(self):
        code, out, err = self.cli(
            "decide", "--limit", "2", "--decisions", self.decisions,
            "dcfs/foo.cc")
        self.assertEqual(code, 0, err)
        self.assertEqual(
            out, "name 2, no-constant 0, no-source 0, undecided 0, "
            "timeout 0, decider-failed 0, no-function 1; decisions %s\n"
            % self.decisions)

    def test_decide_needs_a_limit_and_a_path(self):
        for args in (["decide", "dcfs/foo.cc"], ["decide", "--limit", "1"]):
            with contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    self.cli(*args)
            self.assertEqual(raised.exception.code, 2)

    def test_decide_takes_no_model(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as raised:
                self.cli("decide", "--limit", "1", "--model", "a/b",
                         "dcfs/foo.cc")
        self.assertEqual(raised.exception.code, 2)

    def test_a_problem_listing_the_sites_exits_1_after_deciding_the_rest(self):
        self.run_tool.tidy["dcfs/bar.cc"] = (
            "./dcfs/foo.h:1:10: error: 'x.h' file not found "
            "[clang-diagnostic-error]\n")
        code, out, err = self.decide("dcfs/foo.cc", "dcfs/bar.cc")
        self.assertEqual(code, 1)
        self.assertIn("dcfs/bar.cc", err)
        self.assertEqual(len(self.model.calls), 1)

    def test_the_default_decisions_ledger_is_under_the_cache_directory(self):
        self.assertEqual(
            site_edit.default_decisions(
                "magic-numbers", {"HOME": "/home/alice"}),
            "/home/alice/.cache/dcfs/site-edit/"
            "magic-numbers.decisions.jsonl")
        code, out, err = self.cli("decide", "--limit", "1", "dcfs/foo.cc")
        self.assertEqual(code, 0, err)
        self.assertTrue(os.path.exists(os.path.join(
            self.home, ".cache/dcfs/site-edit/"
            "magic-numbers.decisions.jsonl")))


class VerifyTest(CliCase):

    def test_tests_the_packages_of_the_changed_sources(self):
        self.write("dcfs/sub/deeper/x.cc", "int x;\n")
        self.write("tools/y.h", "int y;\n")
        self.write("tools/BUILD.bazel", "# build\n")
        self.run_tool.changed = (
            "dcfs/foo.cc\ndcfs/sub/deeper/x.cc\ntools/y.h\ndocs/x.md\n")
        code, out, err = self.cli("verify")
        self.assertEqual(code, 0, err)
        argv, cwd = self.run_tool.calls[-1]
        self.assertEqual(
            argv,
            ["bazel", "test", "--config=fast", "//dcfs:all", "//tools:all"])
        self.assertEqual(cwd, self.workspace)

    def test_asks_git_for_the_changes_since_the_base(self):
        self.run_tool.changed = "dcfs/foo.cc\n"
        self.cli("verify", "--base", "main")
        argv, _ = self.run_tool.calls[0]
        self.assertEqual(argv[:4], ["git", "diff", "--name-only", "main"])

    def test_exits_with_the_status_of_bazel(self):
        self.run_tool.changed = "dcfs/foo.cc\n"
        self.run_tool.bazel_status = 3
        code, _, _ = self.cli("verify")
        self.assertEqual(code, 3)

    def test_no_changed_source_is_no_verdict(self):
        self.run_tool.changed = "docs/x.md\n"
        code, out, err = self.cli("verify")
        self.assertEqual(code, 2)
        self.assertIn("no changed C++ source", err)
        self.assertEqual(len(self.run_tool.calls), 1)


if __name__ == "__main__":
    unittest.main()
