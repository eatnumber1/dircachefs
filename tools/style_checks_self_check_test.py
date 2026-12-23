# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of tools/style_checks.py (plan step 25.21).

Canned clang-tidy and clang-query outputs and fixture sources: the parsers,
the function a finding is keyed by, the allowlist comparison (new findings
and stale lines both fail), the deny-list reasons and the fixture rules must
each report what they are for and nothing on a good input.
"""

import os
import re
import tempfile
import unittest

import style_checks

TIDY = """\
dcfs/a.cc:12:3: error: do not use 'else' after 'return' [readability-else-after-return,-warnings-as-errors]
   12 |   } else {
      |     ^~~~~~
./dcfs/a.h:5:1: error: two checks [misc-a,misc-b,-warnings-as-errors]
external/abseil-cpp+/absl/x.h:1:1: error: not ours [misc-a,-warnings-as-errors]
"""

QUERY = """\
Match #1:

./dcfs/a.cc:10:1:{10:1-20:2}: note: "function" binds here
   10 |  absl::Status Backing::Open(const Path &p) {
      |  ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Match #2:

/work/execroot/_main/dcfs/a.cc:14:5:{14:5-14:30}: note: "banned_std" binds here
   14 |    std::function<void()> f;
      |    ^~~~~~~~~~~~~~~~~~~~~~~

Match #3:

./dcfs/a.cc:15:5:{15:5-15:9}: note: "captured" binds here
   15 |    int count;
      |    ^~~~~~~~
"""

# A thin_syscall_twin site outside OURS (any file outside its trees): the
# twin rule's trees are the matcher's own filter, so its finding is judged
# there, while every other rule's is not.
TWIN_OUTSIDE_OURS = """\
Match #1:

./test/other/c.cc:273:39:{273:39-273:60}: note: \
"thin_syscall_twin" binds here
  273 |    dcfs::syscalls::readv(fd, &in, 1);
      |    ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Match #2:

./test/other/c.cc:126:3:{126:3-126:30}: note: \
"banned_std" binds here
  126 |    std::function<void()> f;
      |    ^~~~~~~~~~~~~~~~~~~~~~~
"""


MACRO_USAGE = "[cppcoreguidelines-macro-usage]"
MACROS = "\n".join([
    "./dcfs/a.h:3:9: warning: function-like macro 'RET_CHECK_EQ' used; "
    "consider a 'constexpr' template function " + MACRO_USAGE,
    "./dcfs/a.h:4:9: warning: variadic macro 'LOG_ALL' used; consider using "
    "a 'constexpr' variadic template function " + MACRO_USAGE,
    "./dcfs/a.h:5:9: warning: macro 'kLimit' used to declare a constant; "
    "consider using a 'constexpr' constant " + MACRO_USAGE,
    "./dcfs/a.h:6:9: warning: not a macro finding [misc-a]",
    "external/abseil-cpp+/absl/x.h:1:1: warning: function-like macro 'THEIRS' "
    "used; consider a 'constexpr' template function " + MACRO_USAGE,
]) + "\n"


class ParsingTest(unittest.TestCase):

    def test_macro_names_come_from_the_diagnostics(self):
        self.assertEqual({"RET_CHECK_EQ", "LOG_ALL", "kLimit"},
                         style_checks.macro_names(MACROS))
        self.assertEqual(set(), style_checks.macro_names(TIDY))

    def test_tidy_findings_are_split_per_check_and_drop_the_error_marker(self):
        findings, failures = style_checks.parse_tidy(TIDY)
        self.assertEqual([], failures)
        self.assertEqual(
            [("dcfs/a.cc", 12, "readability-else-after-return"),
             ("dcfs/a.h", 5, "misc-a"), ("dcfs/a.h", 5, "misc-b"),
             ("external/abseil-cpp+/absl/x.h", 1, "misc-a")],
            [(f.file, f.line, f.rule) for f in findings])

    def test_an_unparsable_file_is_a_failure(self):
        _, failures = style_checks.parse_tidy(
            "Error while processing dcfs/a.cc.\n"
            "dcfs/a.cc:1:10: fatal error: 'x.h' file not found\n")
        self.assertEqual(2, len(failures))

    def test_a_path_outside_the_workspace_is_a_failure_not_dropped(self):
        # A finding under a prefix normalize does not know (an executor's
        # own exec root) must not be dropped as "not ours" (it was: the
        # remote run reported nothing).
        line = "/unknown-root/dcfs/a.cc:12:3: error: x [misc-a]\n"
        findings, failures = style_checks.parse_tidy(line)
        self.assertEqual([], findings)
        self.assertEqual(1, len(failures))
        query = ("/unknown-root/dcfs/a.cc:14:5:{14:5-14:30}: note: "
                 "\"banned_std\" binds here\n")
        findings, _, failures = style_checks.parse_query(query)
        self.assertEqual([], findings)
        self.assertEqual(1, len(failures))

    def test_the_buildbuddy_exec_root_is_stripped(self):
        self.assertEqual(
            "dcfs/a.cc",
            style_checks.normalize("/buildbuddy-execroot/dcfs/a.cc"))

    def test_query_findings_and_functions(self):
        # A name bound inside a matcher ("captured") is not a rule.
        findings, functions, failures = style_checks.parse_query(QUERY)
        self.assertEqual([], failures)
        self.assertEqual([("dcfs/a.cc", 10, 20, "Backing::Open")], functions)
        self.assertEqual([("dcfs/a.cc", 14, "banned_std")],
                         [(f.file, f.line, f.rule) for f in findings])

    def test_a_query_that_could_not_parse_the_file_is_a_failure(self):
        _, _, failures = style_checks.parse_query(
            "dcfs/a.cc:1:10: fatal error: 'x.h' file not found\n")
        self.assertEqual(1, len(failures))

    def test_function_name_is_the_identifier_before_the_first_parenthesis(self):
        name = style_checks.function_name
        self.assertEqual("Backing::Open", name("absl::Status Backing::Open("))
        self.assertEqual("operator==", name("bool operator==(const A &a) {"))
        self.assertEqual("Foo::~Foo", name("Foo::~Foo() {"))
        self.assertEqual("template <class T>", name("template <class T>"))

    def test_the_innermost_function_holding_a_line_names_a_finding(self):
        functions = {("dcfs/a.cc", 1, 40, "Outer"),
                     ("dcfs/a.cc", 10, 20, "Outer::Inner")}
        enclosing = style_checks.enclosing_function
        self.assertEqual("Outer::Inner",
                         enclosing(functions, "dcfs/a.cc", 15))
        self.assertEqual("Outer", enclosing(functions, "dcfs/a.cc", 30))
        self.assertEqual(style_checks.FILE_SCOPE,
                         enclosing(functions, "dcfs/a.cc", 50))
        self.assertEqual(style_checks.FILE_SCOPE,
                         enclosing(functions, "dcfs/b.cc", 15))


class ReadOutputsTest(unittest.TestCase):

    def test_outputs_are_read_deduplicated_and_clang_diagnostics_fail(self):
        with tempfile.TemporaryDirectory() as root:
            paths = []
            for name, text in (
                    ("a.cc.tidy.txt",
                     "dcfs/a.h:5:1: error: x [misc-a,-warnings-as-errors]\n"
                     "dcfs/a.h:9:1: error: y [clang-diagnostic-unused-variable]\n"),
                    ("b.cc.tidy.txt",
                     "dcfs/a.h:5:1: error: x [misc-a,-warnings-as-errors]\n"),
                    ("a.cc.query.txt", QUERY)):
                path = os.path.join(root, name)
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
                paths.append(path)
            findings, functions, failures = style_checks.read_outputs(paths)
        self.assertEqual(
            [("dcfs/a.cc", 14, "banned_std"), ("dcfs/a.h", 5, "misc-a")],
            [(f.file, f.line, f.rule) for f in findings])
        self.assertEqual({("dcfs/a.cc", 10, 20, "Backing::Open")}, functions)
        self.assertEqual(1, len(failures))
        self.assertIn("dcfs/a.h:9: clang-diagnostic-unused-variable", failures[0])

    def test_a_thin_syscall_twin_site_outside_ours_is_not_judged(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "c.cc.query.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(TWIN_OUTSIDE_OURS)
            findings, _, _ = style_checks.read_outputs([path])
        # Its matcher says `ours` like the others, so a path outside OURS is
        # not ours to judge (it was the one exception while the matcher had
        # a filter of its own).
        self.assertEqual([], [(f.file, f.line, f.rule) for f in findings])


class AllowlistTest(unittest.TestCase):

    KEY = ("dcfs/a.cc", "Backing::Open", "banned_std")

    def test_a_new_finding_and_a_stale_line_both_fail(self):
        allowed = style_checks.parse_allowlist(
            "# comment\n\ndcfs/a.cc|Backing::Open|banned_std|2\n"
            "dcfs/b.cc|operator||misc-a|1\n")
        self.assertEqual(2, allowed[self.KEY])
        self.assertEqual(1, allowed[("dcfs/b.cc", "operator|", "misc-a")])
        self.assertEqual([], style_checks.compare({self.KEY: 2}, {self.KEY: 2}))
        new = style_checks.compare({self.KEY: 3}, {self.KEY: 2})
        self.assertEqual(1, len(new))
        self.assertTrue(new[0].startswith("new: dcfs/a.cc|Backing::Open|"))
        stale = style_checks.compare({self.KEY: 1}, {self.KEY: 2})
        self.assertEqual(1, len(stale))
        self.assertTrue(stale[0].startswith("stale: "))
        self.assertEqual(1, len(style_checks.compare({}, {self.KEY: 2})))
        self.assertEqual(1, len(style_checks.compare({self.KEY: 1}, {})))

    def test_report_only_rules_never_fail(self):
        report_key = ("dcfs/a.cc", "F", "pointer_without_nullability")
        enforced, report = style_checks.split_report_only(
            {self.KEY: 1, report_key: 4})
        self.assertEqual({self.KEY: 1}, enforced)
        self.assertEqual({report_key: 4}, report)

    def test_the_status_matchers_fail_the_build(self):
        # status_dropped and status_uninitialized are enforced, their
        # findings of the day on the allowlist; pointer_without_nullability
        # (hundreds of findings) and door_twin_call (a list of calls, not of
        # faults) are the report-only ones.
        counts = {("dcfs/a.cc", "F", "status_dropped"): 1,
                  ("dcfs/a.cc", "G", "status_uninitialized"): 2}
        enforced, report = style_checks.split_report_only(counts)
        self.assertEqual(counts, enforced)
        self.assertEqual({}, report)
        self.assertEqual(
            frozenset({"pointer_without_nullability", "door_twin_call"}),
            style_checks.REPORT_ONLY)


THIN_QUERY = """\
Match #1:

./dcfs/a.cc:10:1:{10:1-20:2}: note: "function" binds here
   10 |  absl::StatusOr<size_t> ReadPipe(int fd) {
      |  ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Match #2:

./dcfs/a.cc:14:5:{14:5-14:30}: note: "thin_syscall_twin" binds here
   14 |    syscalls::read(fd, buf, 16);
      |    ^~~~~~~~~~~~~~~~~~~~~~~~~~~
"""

THIN_KEY = ("dcfs/a.cc", "ReadPipe", "thin_syscall_twin")


class ThinSyscallTwinTest(unittest.TestCase):
    """A call of a thin syscalls:: function that has a Backing* twin (25.57):
    its sites are compared with tools/thin_syscall_twin_sites.txt, a list of
    its own that only shrinks, and never with tools/style_checks_allow.txt."""

    def run_with(self, allowlist, thin_allowlist):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "a.cc.query.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(THIN_QUERY)
            problems, report = style_checks.run(
                [path], allowlist, "Checks: 'misc-a'\nWarningsAsErrors: '*'\n",
                {}, "", thin_allowlist)
        return problems, report

    def test_the_rule_is_a_matcher_and_its_counts_are_split_off(self):
        self.assertIn("thin_syscall_twin", style_checks.MATCHER_RULES)
        other = ("dcfs/a.cc", "F", "banned_std")
        rest, thin = style_checks.split_thin_twin({THIN_KEY: 1, other: 2})
        self.assertEqual({other: 2}, rest)
        self.assertEqual({THIN_KEY: 1}, thin)

    def test_a_listed_site_passes(self):
        problems, report = self.run_with(
            "", "dcfs/a.cc|ReadPipe|thin_syscall_twin|1\n")
        self.assertEqual([], problems)
        self.assertTrue([r for r in report if "thin_syscall_twin" in r])

    def test_an_unlisted_site_fails_and_names_its_own_list(self):
        problems, _ = self.run_with("", "")
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith(
            "new: dcfs/a.cc|ReadPipe|thin_syscall_twin|1"), problems)
        self.assertIn("tools/thin_syscall_twin_sites.txt", problems[0])
        self.assertNotIn("tools/style_checks_allow.txt", problems[0])

    def test_a_site_listed_only_in_the_style_allowlist_still_fails(self):
        problems, _ = self.run_with(
            "dcfs/a.cc|ReadPipe|thin_syscall_twin|1\n", "")
        self.assertTrue([p for p in problems if p.startswith("new: ")],
                        problems)

    def test_a_site_that_is_gone_is_stale(self):
        problems, _ = self.run_with(
            "", "dcfs/a.cc|ReadPipe|thin_syscall_twin|1\n"
            "dcfs/b.cc|Gone|thin_syscall_twin|1\n")
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith(
            "stale: dcfs/b.cc|Gone|thin_syscall_twin|1"), problems)
        self.assertIn("tools/thin_syscall_twin_sites.txt", problems[0])


WALK_QUERY = """\
Match #1:

./dcfs/a.cc:10:1:{10:1-20:2}: note: "function" binds here
   10 |  absl::Status Cache::Evict(int n) {
      |  ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Match #2:

./dcfs/a.cc:12:31:{12:31-12:37}: note: "unordered_walk" binds here
   12 |    for (const auto &[id, f] : files_) {
      |                               ^~~~~~

Match #3:

./dcfs/a.cc:15:22:{15:22-15:40}: note: "unordered_walk" binds here
   15 |    absl::c_for_each(*ctx.fills.inflight, Run);
      |                      ^~~~~~~~~~~~~~~~~~

Match #4:

./tools/b.cc:12:25:{12:25-12:29}: note: "unordered_walk" binds here
   12 |    for (const auto &x : seen) {
      |                         ^~~~
"""
WALK_FILES = ("dcfs/a.cc|Cache::Evict(files_)|unordered_walk|1\n"
              "dcfs/a.cc|Cache::Evict(ctx.fills.inflight)|unordered_walk|1\n")


class UnorderedWalkTest(unittest.TestCase):
    """A walk of an Abseil or std hash table in dcfs/ (F3003): keyed by
    function and container, compared with tools/unordered_walk_sites.txt,
    a list of its own that only shrinks and gives each line a reason."""

    def run_with(self, walk_allowlist, allowlist=""):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "a.cc.query.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(WALK_QUERY)
            return style_checks.run(
                [path], allowlist, "Checks: 'misc-a'\nWarningsAsErrors: '*'\n",
                {}, "", "", walk_allowlist_text=walk_allowlist)

    def test_the_rule_is_a_matcher_and_its_counts_are_split_off(self):
        self.assertIn("unordered_walk", style_checks.MATCHER_RULES)
        other = ("dcfs/a.cc", "F", "banned_std")
        walk = ("dcfs/a.cc", "F(files_)", "unordered_walk")
        rest, walks = style_checks.split_unordered_walk({walk: 1, other: 2})
        self.assertEqual({other: 2}, rest)
        self.assertEqual({walk: 1}, walks)

    def test_the_container_is_read_under_the_caret(self):
        def read(line, name):
            # The two lines clang-query prints, each after its `| `.
            return style_checks.container_at(
                "  " + line, "  " + " " * line.index(name) + "^~~~")

        self.assertEqual("files_", read("   for (auto &x : files_) {",
                                        "files_"))
        self.assertEqual("ctx.fills.inflight",
                         read("   for (auto &x : *ctx.fills.inflight) {",
                              "*ctx"))
        self.assertEqual("a->b_", read("  for (x : a->b_) {", "a->b_"))
        self.assertEqual("Table()", read("  for (x : Table()) {", "Table"))
        self.assertEqual("?", read("  for (x : {1, 2}) {", "{1"))
        self.assertEqual("?", style_checks.container_at("  x", ""))

    def test_listed_sites_pass_and_only_dcfs_is_judged(self):
        problems, report = self.run_with(
            "# shrink-only: bar-count\n"
            "# a sum: addition does not care about the order\n"
            "dcfs/a.cc|Cache::Evict(files_)|unordered_walk|1\n"
            "# a lookup of each key in another table, no effect\n"
            "dcfs/a.cc|Cache::Evict(ctx.fills.inflight)|unordered_walk|1\n")
        self.assertEqual([], problems)
        self.assertTrue([r for r in report if "unordered_walk" in r])

    def test_an_unlisted_walk_fails_and_says_how_to_fix_it(self):
        problems, _ = self.run_with("")
        self.assertEqual(2, len(problems), problems)
        self.assertTrue(problems[0].startswith(
            "new: dcfs/a.cc|Cache::Evict(ctx.fills.inflight)|"
            "unordered_walk|1 (0 known) -- walk a sorted copy"), problems)
        self.assertIn("SortedKeys", problems[0])
        self.assertIn("reason in the comment directly above", problems[0])
        self.assertIn("tools/unordered_walk_sites.txt", problems[0])
        self.assertNotIn("tools/style_checks_allow.txt", problems[0])

    def test_a_walk_listed_only_in_the_style_allowlist_still_fails(self):
        problems, _ = self.run_with("", allowlist=WALK_FILES)
        self.assertTrue([p for p in problems if p.startswith("new: ")],
                        problems)

    def test_a_walk_that_is_gone_is_stale(self):
        problems, _ = self.run_with(
            "# shrink-only: bar-count\n"
            "# a sum, order does not matter\n"
            "dcfs/a.cc|Cache::Evict(files_)|unordered_walk|1\n"
            "# a max, order does not matter\n"
            "dcfs/a.cc|Cache::Evict(ctx.fills.inflight)|unordered_walk|1\n"
            "# a sum, order does not matter\n"
            "dcfs/a.cc|Cache::Evict(gone_)|unordered_walk|1\n")
        self.assertEqual(1, len(problems), problems)
        self.assertTrue(problems[0].startswith(
            "stale: dcfs/a.cc|Cache::Evict(gone_)|unordered_walk|1"),
                        problems)
        self.assertIn("tools/unordered_walk_sites.txt", problems[0])

    def test_a_line_with_no_reason_above_it_is_refused(self):
        problems, _ = self.run_with(
            "# The header of the list, then its marker:\n"
            "# shrink-only: bar-count\n"
            "dcfs/a.cc|Cache::Evict(files_)|unordered_walk|1\n"
            "# a sum, order does not matter\n"
            "dcfs/a.cc|Cache::Evict(ctx.fills.inflight)|unordered_walk|1\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("unordered_walk_sites.txt:3:", problems[0])
        self.assertIn("has no reason above it", problems[0])

    def test_a_reason_is_not_shared_by_two_lines(self):
        problems = style_checks.unordered_walk_problems(
            "# one reason for the first line only\n"
            "dcfs/a.cc|A(x)|unordered_walk|1\n"
            "dcfs/a.cc|B(y)|unordered_walk|1\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn(":3:", problems[0])


DOOR_QUERY = """\
Match #1:

./dcfs/backing_syscalls.cc:20:3:{20:3-20:30}: note: "door_twin_call" binds here
   20 |   return syscalls::read(fd, buf, count);
      |          ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Match #2:

./dcfs/backing_syscalls.h:30:10:{30:10-31:40}: note: "door_twin_call" binds here
   30 |   return syscalls::name_to_handle_at(dirfd,
      |          ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
"""


class TwinListTest(unittest.TestCase):
    """thin_syscall_twin.query names the thin twin of every
    Backing* function and nothing else (25.57). The Backing* functions are
    found by the door_twin_call matcher, which reports each syscalls:: call
    made inside a Backing* function of dcfs/backing_syscalls.{h,cc}, so a function declared
    with `inline`, with another return type or over several lines is found
    too."""

    QUERY = ('match callExpr(callee(functionDecl(hasAnyName('
             '"::dcfs::syscalls::read", "::dcfs::syscalls::name_to_handle_at"'
             '))))\n')

    def called(self, text=DOOR_QUERY):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "a.cc.query.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            findings, _, _ = style_checks.read_outputs([path])
        return style_checks.door_called_names(findings)

    def test_the_names_come_from_the_calls_of_the_door_matcher(self):
        self.assertIn("door_twin_call", style_checks.MATCHER_RULES)
        self.assertIn("door_twin_call", style_checks.REPORT_ONLY)
        self.assertEqual({"read", "name_to_handle_at"}, self.called())

    def test_a_complete_list_has_no_problem(self):
        self.assertEqual(
            [], style_checks.twin_list_problems(self.QUERY, self.called()))

    def test_a_door_function_the_header_regex_missed_is_a_problem(self):
        # inline absl::Status Fdatasync(int fd) { ... }: a column-0
        # regex over the header never saw it; its call is in the matcher's
        # output, so its twin must be in the list.
        text = DOOR_QUERY + """
Match #3:

./dcfs/backing_syscalls.cc:40:10:{40:10-40:36}: note: "door_twin_call" binds here
   40 |   return syscalls::fdatasync(fd);
      |          ^~~~~~~~~~~~~~~~~~~~
"""
        problems = style_checks.twin_list_problems(self.QUERY,
                                                   self.called(text))
        self.assertEqual(1, len(problems), problems)
        self.assertIn("syscalls::fdatasync", problems[0])

    def test_a_listed_name_no_door_function_calls_is_a_problem(self):
        query = self.QUERY.replace("::read", "::pread")
        problems = style_checks.twin_list_problems(query, self.called())
        self.assertEqual(2, len(problems), problems)
        self.assertTrue([p for p in problems if "syscalls::pread" in p])
        self.assertTrue([p for p in problems if "syscalls::read" in p])

    def test_an_empty_list_or_no_door_call_is_a_problem(self):
        self.assertEqual(
            1, len(style_checks.twin_list_problems("", self.called())))
        self.assertEqual(
            1, len(style_checks.twin_list_problems(self.QUERY, set())))

    def test_run_checks_the_list_when_given_the_query(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "a.cc.query.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(DOOR_QUERY)
            config = "Checks: 'misc-a'\nWarningsAsErrors: '*'\n"
            problems, _ = style_checks.run([path], "", config, {}, "", "",
                                           self.QUERY)
            self.assertEqual([], problems)
            problems, _ = style_checks.run([path], "", config, {}, "", "",
                                           self.QUERY.replace("::read", "::x"))
            self.assertEqual(2, len(problems), problems)


RAW_FIX = ("; fix: make the `let rawLibc` list of "
           "tools/style_matchers/raw_syscall.query and "
           "tools/raw_syscalls_names.txt name the same functions, each once; "
           "see docs/rules/style/no-raw-syscalls.md")


class RawNamesTest(unittest.TestCase):
    """raw_syscall.query's list of libc names is raw_syscalls_names.txt, kept
    in two files because a clang-query script cannot read one."""

    QUERY = ('# comment "::ignored"\n'
             'let rawLibc namedDecl(hasAnyName("open", "close", "time"))\n'
             'let other namedDecl(hasAnyName("::unrelated", "unrelated2"))\n')
    NAMES = "# a comment\nopen\nclose\n\ntime\n"

    def test_the_same_names_are_no_problem(self):
        self.assertEqual(
            [], style_checks.raw_names_problems(self.QUERY, self.NAMES))

    def test_a_name_missing_from_the_query_is_a_problem(self):
        problems = style_checks.raw_names_problems(
            self.QUERY, self.NAMES + "fsync\n")
        self.assertEqual(1, len(problems), problems)
        self.assertEqual(
            ["raw_syscall.query does not list fsync, which "
             "raw_syscalls_names.txt names" + RAW_FIX], problems)

    def test_a_name_missing_from_the_file_is_a_problem(self):
        problems = style_checks.raw_names_problems(
            self.QUERY, "open\nclose\n")
        self.assertEqual(1, len(problems), problems)
        self.assertEqual(
            ["raw_syscall.query lists time, which raw_syscalls_names.txt "
             "does not name" + RAW_FIX], problems)

    def test_a_name_twice_in_the_file_is_a_problem(self):
        problems = style_checks.raw_names_problems(
            self.QUERY, self.NAMES + "open\n")
        self.assertEqual(1, len(problems), problems)
        self.assertEqual(
            ["raw_syscalls_names.txt names open twice" + RAW_FIX], problems)

    def test_no_list_or_no_names_is_a_problem(self):
        self.assertEqual(
            1, len(style_checks.raw_names_problems("", self.NAMES)))
        self.assertEqual(
            1, len(style_checks.raw_names_problems(self.QUERY, "# none\n")))

    def test_run_checks_the_names_when_given_the_query(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "a.cc.query.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write("")
            config = "Checks: 'misc-a'\nWarningsAsErrors: '*'\n"
            problems, _ = style_checks.run(
                [path], "", config, {}, "", "", None, "", self.QUERY,
                self.NAMES)
            self.assertEqual([], problems)
            problems, _ = style_checks.run(
                [path], "", config, {}, "", "", None, "", self.QUERY,
                "open\n")
            self.assertEqual(2, len(problems), problems)


class ConfigTest(unittest.TestCase):

    def test_a_denied_check_needs_its_reason(self):
        good = ("# Denied:\n#   misc-a: because.\nChecks: >\n  -*,\n  misc-*,\n"
                "  -misc-a\nWarningsAsErrors: '*'\n")
        self.assertEqual([], style_checks.tidy_denials(good))
        bad = good.replace("#   misc-a: because.\n", "")
        self.assertEqual(
            [".clang-tidy denies misc-a with no `#   misc-a: reason` line"],
            style_checks.tidy_denials(bad))
        self.assertEqual([".clang-tidy has no Checks"],
                         style_checks.tidy_denials("WarningsAsErrors: '*'\n"))
        quoted = "Checks: '-*,misc-*,-misc-a'\nWarningsAsErrors: '*'\n"
        self.assertEqual(1, len(style_checks.tidy_denials(quoted)))


class FixtureTest(unittest.TestCase):

    BAD = "int f() {\n  return 1;  // HIT\n}\n"

    def finding(self, path, line, rule):
        return style_checks.Finding(path, line, 1, rule, "")

    def problems(self, findings, sources):
        return style_checks.fixture_problems(findings, sources)

    def test_a_bad_fixture_must_have_exactly_its_marked_reports(self):
        path = "tools/style_matchers/banned_std_bad.cc"
        hit = self.finding(path, 2, "banned_std")
        self.assertEqual([], self.problems([hit], {path: self.BAD}))
        self.assertEqual(1, len(self.problems([], {path: self.BAD})))
        extra = self.finding(path, 1, "banned_std")
        self.assertEqual(1, len(self.problems([hit, extra], {path: self.BAD})))
        other = self.finding(path, 1, "misc-a")
        self.assertEqual([], self.problems([hit, other], {path: self.BAD}))

    def test_a_good_fixture_must_have_no_report_of_its_rule(self):
        for name in ("banned_std_good.cc", "banned_std_exempt_test.cc",
                     "testonly/banned_std_exempt.cc"):
            path = "tools/style_matchers/" + name
            hit = self.finding(path, 1, "banned_std")
            self.assertEqual([], self.problems([], {path: "int x;\n"}))
            self.assertEqual(1, len(self.problems([hit], {path: "int x;\n"})))

    def test_a_paths_fixture_is_checked_as_a_bad_file_of_its_rule(self):
        path = "tools/style_matchers/banned_std_paths/dcfs/y.cc"
        marked = "int f() {\n  return 1;  // HIT\n}\n"
        hit = self.finding(path, 2, "banned_std")
        self.assertEqual([], self.problems([hit], {path: marked}))
        self.assertEqual(1, len(self.problems([], {path: marked})))
        unmarked = self.finding(path, 1, "banned_std")
        self.assertEqual(
            1, len(self.problems([unmarked], {path: "int x;\n"})))
        self.assertEqual([], self.problems([], {path: "int x;\n"}))

    def test_the_tidy_fixtures(self):
        bad = "tools/style_matchers/tidy_bad.cc"
        good = "tools/style_matchers/tidy_good.cc"
        text = "int f() {  // HIT misc-a\n}\n"
        self.assertEqual(
            [], self.problems([self.finding(bad, 1, "misc-a")], {bad: text}))
        self.assertEqual(1, len(self.problems([], {bad: text})))
        self.assertEqual([], self.problems([], {good: "int x;\n"}))
        self.assertEqual(
            1, len(self.problems([self.finding(good, 1, "misc-b")],
                                 {good: "int x;\n"})))

    def test_a_fixture_of_no_matcher_is_a_problem(self):
        path = "tools/style_matchers/nothing_bad.cc"
        self.assertEqual(1, len(self.problems([], {path: "int x;\n"})))

    def test_matcher_files_name_their_style_section_and_are_all_there(self):
        texts = {rule: "# docs/style.md 1.2: why.\nmatch x, ours\n"
                 for rule in style_checks.MATCHER_RULES}
        texts["00_functions"] = (
            'let ours isExpansionInFileMatching("%s")\n'
            % style_checks.OURS_FILTER)
        self.assertEqual([], style_checks.matcher_file_problems(texts))
        texts["banned_std"] = "# a comment\nmatch x, ours\n"
        texts["stray"] = "# docs/style.md\nmatch x, ours\n"
        del texts["status_uninitialized"]
        self.assertEqual(3, len(style_checks.matcher_file_problems(texts)))

    def test_the_path_filter_of_the_matchers_is_one_copy_of_ours(self):
        let = 'let ours isExpansionInFileMatching("%s")\n' % (
            style_checks.OURS_FILTER)
        first = {"00_functions": let + "match x, ours\n"}

        def problems(**more):
            return style_checks.path_filter_problems(dict(first, **more))

        ok = dict(
            a="match y, ours\n",
            b="let ex isExpansionInFileMatching(\"x\")\n"
              "match z, ours, unless(ex), unless(isExpansionInFileMatching"
              "(\"(^|/)dcfs/syscalls[.]cc$\"))\n",
            c="# a comment: isExpansionInFileMatching(\"x\")\n"
              "match q, ours, hasName(\"isExpansionInMainFile\")\n")
        self.assertEqual([], problems(**ok))
        # A filter of a matcher's own, in the spellings that narrowed
        # silently: fewer trees, a reordered list, a blank in the call, the
        # main file only, system headers, `unless(unless(...))`.
        for call in ('isExpansionInFileMatching("(^|/)(dcfs|tools)/")',
                     'isExpansionInFileMatching("(^|/)dcfs/")',
                     'isExpansionInFileMatching("(^|/)(tools|dcfs|bench)/")',
                     'isExpansionInFileMatching( "x")',
                     "isExpansionInMainFile()",
                     "isExpansionInSystemHeader()",
                     'unless(unless(isExpansionInFileMatching("x")))'):
            self.assertEqual(
                1, len(problems(a="match y, ours, %s\n" % call)),
                call)
            self.assertEqual(
                1, len(problems(a="  m y, ours, %s\n" % call)), call)
        # clang-query takes `l` and leading blanks too: such a let narrows
        # every later file of the session; a let used in another file,
        # directly or through a let of its own, is the same filter.
        self.assertEqual(1, len(problems(
            a="  l narrow isExpansionInMainFile()\nmatch y, ours\n",
            b="match z, ours, narrow\n")))
        self.assertEqual(1, len(problems(
            a="l one isExpansionInMainFile()\n"
              "  l two allOf(one, anything())\nmatch y, ours, two\n")))
        # A let that exempts, used negated twice, includes.
        self.assertEqual(1, len(problems(
            a="let ex unless(isExpansionInMainFile())\n"
              "match y, ours, unless(ex)\n")))
        # Strings and comments: a quote, a paren and a location name inside a
        # string, an escaped quote, and a comment line hide nothing and show
        # nothing; a trailing comment shows nothing either.
        self.assertEqual([], problems(
            a='match y, ours, hasName("a\\"b(isExpansionInMainFile")\n'
              '# unless(\n'))
        self.assertEqual(1, len(problems(
            a='match y, ours, hasName("a\\"b("), isExpansionInMainFile() '
              '# unless(\n')))
        self.assertEqual([], problems(
            a='match y, ours # isExpansionInMainFile()\n'))
        # What the pinned clang-query does (style_matchers_test, forms): a
        # `#` begins a comment outside a string, also inside a matcher; a
        # command goes on over lines while its parentheses are open.
        self.assertEqual(1, len(problems(
            a="match y(ours,\n  isExpansionInMainFile())\n")))
        self.assertEqual(1, len(problems(
            a="match y(ours, unless(anything() # )\n"
              "  ), isExpansionInMainFile())\n")))
        self.assertEqual([], problems(
            a="match y(ours # isExpansionInMainFile(\n  )\n"))
        self.assertEqual([], problems(
            a="match y(ours, hasName(\"#\"))\n"))
        self.assertEqual(1, len(problems(
            a="match y(ours, hasName(\"#\"), isExpansionInMainFile())\n")))
        # A matcher with no `ours` reports in every header.
        self.assertEqual(1, len(problems(a="match y\n")))
        # The one copy: missing, wrong, a second, or `ours` redefined (also
        # as `l` or with blanks) elsewhere.
        self.assertEqual(1, len(style_checks.path_filter_problems(
            {"00_functions": "match x\n"})))
        self.assertEqual(1, len(style_checks.path_filter_problems(
            {"00_functions": let.replace("debian|", "") + "match x, ours\n"})))
        self.assertEqual(1, len(problems(a=let + "match y, ours\n")))
        self.assertEqual(1, len(problems(
            a=" l ours anything()\nmatch y, ours\n")))
        # The Backing* layer's scope is its own.
        self.assertEqual([], problems(
            door_twin_call='match y, isExpansionInFileMatching("x")\n'))

    def test_header_filter_of_clang_tidy_is_ours(self):
        expected = "^(\\./)?" + style_checks.OURS.pattern[1:]
        with open(os.environ["CLANG_TIDY"], encoding="utf-8") as f:
            yaml = re.search(r"^HeaderFilterRegex: '(.*)'$", f.read(), re.M)
        self.assertEqual(expected, yaml.group(1))

    def test_a_suppression_names_its_checks_and_gives_a_reason(self):
        good = {
            "dcfs/g.cc": (
                "int a;  // NOLINT(misc-a): the linker resolves this name\n"
                "// The linker resolves this name, so it is external.\n"
                "// NOLINTNEXTLINE(misc-a,misc-b)\n"
                "int b;\n"
                "// A macro cannot take the braces the check wants.\n"
                "int c;  // NOLINTBEGIN(bugprone-x.y)\n"
                "int d;  /* NOLINT(misc-a) the macro needs it here */\n"
                "// NOLINTEND\n"),
        }
        self.assertEqual([], style_checks.suppression_problems(good))
        bad = {
            "dcfs/b.cc": (
                "int a;  // NOLINT\n"
                "int b;  // NOLINT(misc-a)\n"
                "int c;  // NOLINT(*): because of reasons here\n"
                "int d;  // NOLINTNEXTLINE(misc-a): short\n"
                "int e;\n"
                "// NOLINTBEGIN\n"
                "int f;\n"
                "// NOLINT(misc-a)\n"
                "int g;  // NOLINT(misc-a)\n"
                "int h;  // NOLINT(misc-a): a real reason here\n"),
        }
        problems = style_checks.suppression_problems(bad)
        self.assertEqual(
            ["dcfs/b.cc:%d" % n for n in (1, 2, 3, 4, 6, 8, 9)],
            [p.split(": ")[0] for p in problems])

    def test_a_nolint_outside_a_comment_is_not_a_suppression(self):
        good = {
            "dcfs/s.cc": (
                'const char *a = "// NOLINT";\n'
                'const char *b = R"(\n'
                '// NOLINT\n'
                ')";\n'
                "char c = '\"'; int n = 1'000;\n"
                'const char *d = "a \\" NOLINT";\n'),
        }
        self.assertEqual([], style_checks.suppression_problems(good))

    def test_a_comment_that_mentions_nolint_is_a_directive(self):
        # Clang-tidy honours it, so it needs its check and reason too.
        bad = {"dcfs/m.cc": "int a;  // we avoid NOLINT here\n"
                            "/* a block\n   NOLINT */\n"}
        self.assertEqual(
            ["dcfs/m.cc:1", "dcfs/m.cc:3"],
            [p.split(": ")[0] for p in style_checks.suppression_problems(bad)])

    def test_run_reports_suppression_problems(self):
        problems, _ = style_checks.run(
            [], "", "Checks: 'misc-a'\nWarningsAsErrors: '*'\n",
            {"dcfs/b.cc": "int a;  // NOLINT\n"}, "", "")
        self.assertEqual(1, len([p for p in problems if "NOLINT" in p]))

    def test_run_reads_the_macro_findings_of_the_tidy_output(self):
        # One clang-tidy run: its output holds every macro-usage finding, the
        # approved ones too. An allowance of the list drops its macro's
        # findings and is stale when none is there; any other is refused.
        listed = ("RET_CHECK_EQ|exempt|2026-10-19|r|russ\n"
                  "STALE|exempt|2026-10-19|r|russ\n"
                  "NONE|exempt|2026-10-19||russ\n")
        with tempfile.TemporaryDirectory() as tmp:
            tidy = os.path.join(tmp, "a.h.tidy.txt")
            with open(tidy, "w", encoding="utf-8") as f:
                f.write(TIDY + MACROS)
            problems, report = style_checks.run(
                [tidy], "dcfs/a.cc|a.cc|readability-else-after-return"
                "|1\ndcfs/a.h|<file scope>|misc-a|1\n", "", {}, listed, "")
        stale = [p for p in problems if "stale" in p and "allowance" in p]
        self.assertEqual(1, len(stale), problems)
        self.assertIn("STALE", stale[0])
        # LOG_ALL and kLimit are refused (two findings of one key); the
        # allowed RET_CHECK_EQ is not counted.
        self.assertEqual(
            1, len([p for p in problems if p.startswith(
                "new: dcfs/a.h|<file scope>|cppcoreguidelines-macro-usage|2 ")]),
            problems)
        self.assertTrue([r for r in report if "macro-usage" in r], report)

    def test_the_findings_of_an_approved_macro_are_dropped_on_reading(self):
        with tempfile.TemporaryDirectory() as tmp:
            tidy = os.path.join(tmp, "a.h.tidy.txt")
            with open(tidy, "w", encoding="utf-8") as f:
                f.write(MACROS)
            kept, _, _ = style_checks.read_outputs([tidy])
            dropped, _, _ = style_checks.read_outputs(
                [tidy], style_checks.allowed_macros(
                    "RET_CHECK_EQ|exempt|2026-10-19|r|russ\n"
                    "NONE|exempt|2026-10-19||russ\n"))
        self.assertEqual(["LOG_ALL", "RET_CHECK_EQ", "kLimit"],
                         sorted(re.search("'(\\w+)'", f.message).group(1)
                                for f in kept
                                if f.rule == "cppcoreguidelines-macro-usage"))
        self.assertEqual(["LOG_ALL", "kLimit"],
                         sorted(re.search("'(\\w+)'", f.message).group(1)
                                for f in dropped
                                if f.rule == "cppcoreguidelines-macro-usage"))


class UnanalysedTargetTest(unittest.TestCase):
    """A C++ target the aspect never saw fails by name (25.21)."""

    EXPECTED = ("//dcfs:a dcfs/a.cc\n//dcfs:a_variant dcfs/a.cc\n"
                "//dcfs:ubsan_test dcfs/ubsan_test.cc\n")

    def test_a_target_with_no_output_is_named(self):
        problems = style_checks.unanalysed_problems(
            self.EXPECTED, ["dcfs/_style/a/dcfs/a.cc.query.txt"])
        self.assertEqual(
            ["//dcfs:ubsan_test is not analysed by the style checks (no "
             "clang-query output for dcfs/ubsan_test.cc): the aspect made no "
             "output for the target; look at _shadow and _build_of in "
             "tools/style_checks.bzl (a target built only in a sanitizer "
             "configuration is analysed through them), and at its "
             "target_compatible_with; "
             "see docs/rules/style/structural-style-checks.md"], problems)

    def test_a_target_with_the_sources_of_an_analysed_one_is_covered(self):
        problems = style_checks.unanalysed_problems(
            "//dcfs:a dcfs/a.cc\n//dcfs:a_variant dcfs/a.cc\n",
            ["bazel-out/k8-fastbuild/bin/dcfs/_style/a/dcfs/a.cc.query.txt"])
        self.assertEqual([], problems)


class SanitizerCoptsTest(unittest.TestCase):
    """The shadows' sanitizer flags are .bazelrc's (style_checks.bzl)."""

    BZL = ('_SANITIZER_COPTS = {"asan": ["-fsanitize=address", "-g"],'
           ' "ubsan": ["-fsanitize=undefined"],'
           ' "msan": ["-fsanitize=memory"]}\n')
    RC = ("build:asan --copt -fsanitize=address\nbuild:asan --copt -g\n"
          "build:asan --linkopt -x\nbuild:ubsan --copt -fsanitize=undefined\n"
          "build:msan --copt -fsanitize=memory\n")

    def test_matching_lines_pass(self):
        self.assertEqual([], style_checks.sanitizer_copt_problems(
            self.BZL, self.RC))

    def test_a_differing_copt_is_named(self):
        rc = self.RC.replace("-fsanitize=undefined", "-fsanitize=vptr")
        problems = style_checks.sanitizer_copt_problems(self.BZL, rc)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("ubsan", problems[0])

    def test_a_differing_msan_copt_is_named(self):
        rc = self.RC + "build:msan --copt -g\n"
        problems = style_checks.sanitizer_copt_problems(self.BZL, rc)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("msan", problems[0])

    def test_the_repository_agrees(self):
        with open(os.environ["STYLE_BZL"], encoding="utf-8") as f:
            bzl = f.read()
        with open(os.environ["BAZELRC"], encoding="utf-8") as f:
            rc = f.read()
        self.assertEqual([], style_checks.sanitizer_copt_problems(bzl, rc))


class SanitizedTransitionTest(unittest.TestCase):
    """The flags test/qemu/sanitized.bzl adds are .bazelrc's, in both
    sanitizer configs: a drift would build the guest's dcfs unsanitized."""

    BZL = ('SANITIZER_COPTS = {"asan": ["-fsanitize=address"],'
           ' "ubsan": ["-fsanitize=undefined"]}\n'
           'SANITIZER_LINKOPTS = {"asan": ["-fsanitize=address"],'
           ' "ubsan": ["-fsanitize=undefined", "-x"]}\n')
    RC = ("build:asan --copt -fsanitize=address\n"
          "build:asan --linkopt -fsanitize=address\n"
          "build:ubsan --copt -fsanitize=undefined\n"
          "build:ubsan --linkopt -fsanitize=undefined\n"
          "build:ubsan --linkopt -x\n")

    def test_matching_lines_pass(self):
        self.assertEqual([], style_checks.sanitized_transition_problems(
            self.BZL, self.RC))

    def test_a_differing_copt_is_named(self):
        rc = self.RC.replace("--copt -fsanitize=undefined", "--copt -g")
        problems = style_checks.sanitized_transition_problems(self.BZL, rc)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("SANITIZER_COPTS", problems[0])
        self.assertIn("ubsan", problems[0])

    def test_a_differing_linkopt_is_named(self):
        rc = self.RC + "build:asan --linkopt -y\n"
        problems = style_checks.sanitized_transition_problems(self.BZL, rc)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("SANITIZER_LINKOPTS", problems[0])
        self.assertIn("asan", problems[0])

    def test_what_the_transition_reproduces_besides_the_tables_passes(self):
        rc = (self.RC + "build:asan --strip=never\n"
              "build:asan --//test/qemu:sanitizer=asan\n"
              "build:ubsan --strip=never\n"
              "build:ubsan --//test/qemu:sanitizer=ubsan\n")
        self.assertEqual([], style_checks.sanitized_transition_problems(
            self.BZL, rc))

    def test_a_line_of_another_kind_is_named(self):
        for line in ("build:asan --features=asan\n",
                     "build:ubsan --define=x=y\n",
                     "build:asan --per_file_copt=a@-O0\n",
                     "build:asan --host_copt -g\n",
                     "build:ubsan --strip=sometimes\n",
                     "build:asan --//test/qemu:sanitizer=ubsan\n"):
            problems = style_checks.sanitized_transition_problems(
                self.BZL, self.RC + line)
            self.assertEqual(1, len(problems), (line, problems))
            self.assertIn(line.strip(), problems[0])

    def test_the_equals_form_of_a_copt_is_named(self):
        problems = style_checks.sanitized_transition_problems(
            self.BZL, self.RC + "build:asan --copt=-fno-foo\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("--copt=-fno-foo", problems[0])

    def test_a_missing_table_is_named(self):
        problems = style_checks.sanitized_transition_problems("", self.RC)
        self.assertEqual(2, len(problems), problems)

    def test_the_repository_agrees(self):
        with open(os.environ["SANITIZED_BZL"], encoding="utf-8") as f:
            bzl = f.read()
        with open(os.environ["BAZELRC"], encoding="utf-8") as f:
            rc = f.read()
        self.assertEqual([], style_checks.sanitized_transition_problems(
            bzl, rc))


class UnsanitizedTransitionTest(unittest.TestCase):
    """The flags test/qemu/unsanitized.bzl strips from a third-party helper are
    build:msan's: a drift would leave the helper instrumented."""

    BZL = ('_MSAN_COPTS = ["-fsanitize=memory", "-g"]\n'
           '_MSAN_LINKOPTS = ["-fsanitize=memory"]\n')
    RC = ("build:msan --strip=never\n"
          "build:msan --copt -fsanitize=memory\n"
          "build:msan --copt -g\n"
          "build:msan --linkopt -fsanitize=memory\n"
          "build:msan --custom_malloc=//x:y\n"
          "build:msan --//test/qemu:sanitizer=msan\n")

    def test_matching_lines_pass(self):
        self.assertEqual([], style_checks.unsanitized_transition_problems(
            self.BZL, self.RC))

    def test_a_copt_added_to_the_config_is_named(self):
        rc = self.RC + "build:msan --copt -fno-omit-frame-pointer\n"
        problems = style_checks.unsanitized_transition_problems(self.BZL, rc)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("_MSAN_COPTS", problems[0])

    def test_a_linkopt_added_to_the_config_is_named(self):
        rc = self.RC + "build:msan --linkopt -x\n"
        problems = style_checks.unsanitized_transition_problems(self.BZL, rc)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("_MSAN_LINKOPTS", problems[0])

    def test_a_line_of_another_kind_is_named(self):
        for line in ("build:msan --features=x\n", "build:msan --define=a=b\n"):
            problems = style_checks.unsanitized_transition_problems(
                self.BZL, self.RC + line)
            self.assertEqual(1, len(problems), (line, problems))
            self.assertIn(line.strip(), problems[0])

    def test_a_flag_list_of_another_command_is_named(self):
        for line in ("test:msan --copt -DX\n", "common:msan --linkopt -x\n",
                     "coverage:msan --custom_malloc=//a:b\n",
                     "test:msan --copt=-DY\n"):
            problems = style_checks.unsanitized_transition_problems(
                self.BZL, self.RC + line)
            self.assertEqual(1, len(problems), (line, problems))
            self.assertIn(line.strip(), problems[0])

    def test_other_flags_of_another_command_pass(self):
        rc = self.RC + "test:msan --test_env=MSAN_OPTIONS=a=b\n"
        self.assertEqual([], style_checks.unsanitized_transition_problems(
            self.BZL, rc))

    def test_a_missing_table_is_named(self):
        problems = style_checks.unsanitized_transition_problems("", self.RC)
        self.assertEqual(2, len(problems), problems)

    def test_the_repository_agrees(self):
        with open(os.environ["UNSANITIZED_BZL"], encoding="utf-8") as f:
            bzl = f.read()
        with open(os.environ["BAZELRC"], encoding="utf-8") as f:
            rc = f.read()
        self.assertEqual([], style_checks.unsanitized_transition_problems(
            bzl, rc))


if __name__ == "__main__":
    unittest.main()
