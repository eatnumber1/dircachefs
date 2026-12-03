# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for site_edit.py (plan steps 25.97 and 25.97c): fakes for clang-tidy,
clang-query and git; no real clang-tidy."""

import contextlib
import io
import json
import os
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
    """Stands for clang-tidy, clang-query and git."""

    def __init__(self, workspace):
        self.workspace = workspace
        self.calls = []
        self.tidy = {}
        self.query = {}
        self.ls_files = {}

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
        raise AssertionError("unexpected command %r" % (argv,))


class SiteEditTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.workspace = os.path.join(tmp.name, "ws")
        self.execroot = os.path.join(tmp.name, "execroot")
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

    def path(self, rel):
        return os.path.join(self.workspace, rel)

    def write(self, rel, text):
        full = self.path(rel)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w", encoding="utf-8") as f:
            f.write(text)

    def sites(self, paths=("dcfs/foo.cc",)):
        found, problems = site_edit.list_sites(
            site_edit.RULES["magic-numbers"], list(paths), self.workspace,
            self.execroot, self.run_tool)
        self.assertEqual(problems, [])
        return found

    def site(self, line):
        return [s for s in self.sites() if s["line"] == line][0]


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


class CliTest(SiteEditTest):

    def cli(self, *args):
        out, err = io.StringIO(), io.StringIO()
        env = site_edit.Env(
            run=self.run_tool, stdout=out, stderr=err,
            environ={})
        code = site_edit.main(
            ["--workspace", self.workspace, "--execroot", self.execroot]
            + list(args), env)
        return code, out.getvalue(), err.getvalue()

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

    def test_an_unknown_rule_is_a_usage_error(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as raised:
                self.cli("sites", "--rule", "nope", "dcfs/foo.cc")
        self.assertEqual(raised.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
