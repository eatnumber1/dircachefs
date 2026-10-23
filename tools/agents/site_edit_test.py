# SPDX-License-Identifier: MIT
"""Tests for site_edit.py (plan step 25.97): fakes for clang-tidy, clang-query,
git, Bazel and the model; no live model and no real clang-tidy."""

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

    def batch(self, sites, model, limit=10, timeout=600):
        return site_edit.run_batch(
            site_edit.RULES["magic-numbers"], sites, "totoro/qwen3.5-9b",
            limit, self.workspace, self.ledger, model, lambda: next(self.clock),
            timeout)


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

    def test_prompt_holds_the_rule_the_site_and_the_function(self):
        prompt = site_edit.build_prompt(
            site_edit.RULES["magic-numbers"], self.site(7))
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
        prompt = site_edit.build_prompt(
            site_edit.RULES["magic-numbers"], self.site(7))
        self.assertIn("only this one", prompt)

    def test_a_site_without_a_function_has_no_prompt(self):
        with self.assertRaisesRegex(site_edit.SiteError, "no enclosing"):
            site_edit.build_prompt(
                site_edit.RULES["magic-numbers"], self.site(16))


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


class ApplyTest(SiteEditTest):

    def apply(self, answer, line=7):
        site_edit.apply_answer(self.site(line), answer, self.workspace)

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
            "   int a = 1;\n\n-  return a + 24;\n+  return a + kN;\n\n")
        site_edit.apply_answer(site, diff, self.workspace)
        self.assertEqual(
            self.read("dcfs/blank.cc"),
            "int F() {\n  int a = 1;\n\n  return a + kN;\n}\n")

    def test_a_site_in_a_header_edits_the_header(self):
        diff = (
            "--- a/dcfs/foo.h\n+++ b/dcfs/foo.h\n@@ -2 +2 @@\n"
            "-inline int Width() { return 80; }\n"
            "+inline int Width() { constexpr int kWidth = 80; "
            "return kWidth; }\n")
        site = [s for s in self.sites() if s["file"] == "dcfs/foo.h"][0]
        site_edit.apply_answer(site, diff, self.workspace)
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
            "-  out.reserve(24);\n+  out.reserve(kSize);\n")
        with self.assertRaisesRegex(site_edit.Rejected, "more than one place"):
            self.apply(diff)

    def test_the_hunk_header_picks_between_two_places(self):
        self.write("dcfs/foo.cc", FOO_CC.replace(
            "  return out;", "  out.reserve(24);"))
        diff = (
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -7 +7 @@\n"
            "-  out.reserve(24);\n+  out.reserve(kSize);\n")
        self.apply(diff)
        lines = self.read("dcfs/foo.cc").splitlines()
        self.assertEqual((lines[6], lines[10]),
                         ("  out.reserve(kSize);", "  out.reserve(24);"))

    def test_rejects_a_function_that_changed_since_the_site_was_listed(self):
        site = self.site(7)
        self.write("dcfs/foo.cc", FOO_CC.replace("std::string out;",
                                                 "std::string out;  // x"))
        before = self.read("dcfs/foo.cc")
        with self.assertRaisesRegex(site_edit.Rejected, "changed since"):
            site_edit.apply_answer(site, GOOD_DIFF, self.workspace)
        self.assertEqual(self.read("dcfs/foo.cc"), before)

    def test_a_site_without_a_function_is_rejected(self):
        with self.assertRaisesRegex(site_edit.Rejected, "no enclosing"):
            self.apply(GOOD_DIFF, 16)

    def test_keeps_a_missing_final_newline(self):
        self.write("dcfs/foo.h", FOO_H.rstrip("\n"))
        site = [s for s in self.sites() if s["file"] == "dcfs/foo.h"][0]
        diff = (
            "--- a/dcfs/foo.h\n+++ b/dcfs/foo.h\n@@ -2 +2 @@\n"
            "-inline int Width() { return 80; }\n"
            "+inline int Width() { return kWidth; }\n")
        site_edit.apply_answer(site, diff, self.workspace)
        self.assertEqual(
            self.read("dcfs/foo.h"),
            "#pragma once\ninline int Width() { return kWidth; }")


class RunBatchTest(SiteEditTest):

    def test_applies_and_records_each_site(self):
        sites = [s for s in self.sites() if s["literal"] in ("16", "80")]
        model = FakeModel([
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -1 +1 @@\n"
            "-int Bar() { return 16; }\n+int Bar() { return kBar; }\n",
            "--- a/dcfs/foo.h\n+++ b/dcfs/foo.h\n@@ -2 +2 @@\n"
            "-inline int Width() { return 80; }\n"
            "+inline int Width() { return kWidth; }\n",
        ])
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
        model = FakeModel([
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -1 +1 @@\n"
            "-int Bar() { return 16; }\n+int Bar() { return kBar; }\n",
            "I cannot do that.",
        ])
        rows = self.batch([self.site(7), self.site(14)], model)
        self.assertEqual(
            [r["outcome"] for r in rows], ["applied", "rejected"])
        self.assertIn("not a unified diff", rows[1]["reason"])
        self.assertEqual(self.read("dcfs/foo.cc").count("kBar"), 1)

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
        code, out, err = self.cli("prompt", self.site_file(14))
        self.assertEqual(code, 0, err)
        self.assertIn("int Bar() { return 16; }", out)

    def test_prompt_reads_the_site_from_stdin_on_a_dash(self):
        code, out, err = self.cli(
            "prompt", "-", stdin=json.dumps(self.site(14)))
        self.assertEqual(code, 0, err)
        self.assertIn("int Bar() { return 16; }", out)

    def test_prompt_of_a_site_without_a_function_exits_1(self):
        code, out, err = self.cli("prompt", self.site_file(16))
        self.assertEqual((code, out), (1, ""))
        self.assertIn("no enclosing", err)

    def test_apply_applies_a_good_answer(self):
        code, out, err = self.cli(
            "apply", self.site_file(7), self.answer_file(GOOD_DIFF))
        self.assertEqual(code, 0, err)
        self.assertIn("kSerializedSize", self.read("dcfs/foo.cc"))

    def test_apply_rejects_a_bad_answer_with_the_reason(self):
        code, out, err = self.cli(
            "apply", self.site_file(7), self.answer_file("no"))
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
        self.model = FakeModel([
            "--- a/dcfs/foo.cc\n+++ b/dcfs/foo.cc\n@@ -1 +1 @@\n"
            "-int Bar() { return 16; }\n+int Bar() { return kBar; }\n"])
        code, out, err = self.cli(
            "run", "dcfs/foo.cc", "--model", "totoro/qwen3.5-9b", "--limit",
            "1", "--ledger", self.ledger)
        self.assertEqual(code, 0, err)
        self.assertIn("return kBar", self.read("dcfs/foo.cc"))
        self.assertIn("applied 1", out)
        self.assertEqual(
            [r["outcome"] for r in self.ledger_rows()],
            ["no-function", "applied"])
        self.assertEqual(self.model.calls[0].timeout, 600)

    def test_the_default_ledger_is_under_the_cache_directory(self):
        self.assertEqual(
            site_edit.default_ledger(
                "magic-numbers", {"HOME": "/home/alice"}),
            "/home/alice/.cache/dcfs/site-edit/magic-numbers.jsonl")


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
