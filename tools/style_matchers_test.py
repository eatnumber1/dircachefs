# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The fixtures of the matchers and of .clang-tidy (step 25.21, F4044).

Each matcher in tools/style_matchers/ must report every line its known-bad
fixture marks with `// HIT` and nothing in its known-good one; the
configuration of clang-tidy must report the marked lines of tidy_bad.cc and
nothing in tidy_good.cc; and every matcher file names the style section it
enforces. See style_checks.py (fixture_problems, matcher_file_problems).

Arguments: macros=PATH (tools/approved_macros.txt: the allowances the
style checks apply to the tidy findings), the matcher files (*.query), the
fixtures (*.cc), the output files of //tools/style_matchers:matcher_findings
and :tidy_findings.
"""

import os
import re
import sys
import unittest

import style_checks

ARGS = {"outputs": [], "queries": [], "sources": [], "macros": "",
        "outputs_parse": []}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


class StyleMatchersTest(unittest.TestCase):

    def test_matchers_report_their_bad_fixture_and_not_their_good_one(self):
        sources = {
            style_checks.normalize(path): read(path) for path in ARGS["sources"]
        }
        findings, _, failures = style_checks.read_outputs(
            ARGS["outputs"], style_checks.allowed_macros(read(ARGS["macros"])),
            sources)
        if failures:
            self.fail("\n".join(failures))
        # `assert` is read from the sources (assert_findings), not matched.
        findings = findings + style_checks.assert_findings(sources)
        problems = style_checks.fixture_problems(findings, sources)
        if problems:
            self.fail("\n" + "\n".join(problems))

    def test_every_fixture_source_is_analysed(self):
        """A good fixture only has to have no report, so a fixture that no
        target compiles passes unseen: each fixture has an output."""
        analysed = style_checks.analysed_files(ARGS["outputs"])
        missing = sorted(
            style_checks.normalize(path) for path in ARGS["sources"]
            if style_checks.normalize(path) not in analysed)
        self.assertEqual(
            [], missing, "no clang-tidy output for these fixtures; fix: "
            "make a target of tools/style_matchers/BUILD.bazel compile each "
            "one, and list it in :matcher_findings")

    def test_the_generated_configuration_takes_every_matcher_file(self):
        """The configuration clang-tidy gets is made from the files as they are
        (style_checks.gen_config): a file with no match, a command a custom
        check does not take, or a rule that is never bound is refused here,
        and a check for each rule is in it."""
        queries = {
            os.path.basename(path)[:-len(".query")]: read(path)
            for path in ARGS["queries"]
        }
        config = style_checks.gen_config("Checks: >\n  -*,\n  misc-*\n",
                                         queries)
        for rule in style_checks.MATCHER_RULES:
            self.assertIn("  - Name: %s\n" % rule.replace("_", "-"), config)
        self.assertIn("  - Name: function\n", config)

    def test_the_door_matchers_read_the_door_layer_files(self):
        """The file regex of door_twin_call.query must match the real Backing*
        files, whatever directory prefix the compiler shows, and not a
        look-alike."""
        for name in ("door_twin_call",):
            query = read(next(path for path in ARGS["queries"]
                              if path.endswith(name + ".query")))
            regex = re.search(r'isExpansionInFileMatching\("([^"]*backing_syscalls'
                              r'[^"]*)"\)', query)
            self.assertTrue(
                regex, name + ".query has no Backing*-layer file regex; "
                "fix: give it an isExpansionInFileMatching(...) filter "
                "naming the backing_syscalls files")
            for path in ("bedrock/backing_syscalls.cc",
                         "bedrock/backing_syscalls.h",
                         "./bedrock/backing_syscalls.cc",
                         "/x/execroot/_main/bedrock/backing_syscalls.cc"):
                self.assertTrue(re.search(regex.group(1), path),
                                "%s misses %s; fix: widen its file regex in "
                                "tools/style_matchers/%s.query"
                                % (name, path, name))
            for path in ("dcfs/backing.cc", "dcfs/backing_syscalls_test.cc",
                         "bedrock/syscalls.cc"):
                self.assertFalse(re.search(regex.group(1), path),
                                 "%s matches %s; fix: narrow its file regex in "
                                "tools/style_matchers/%s.query"
                                % (name, path, name))

    def test_the_char_pointer_matcher_reads_the_exit_files(self):
        """The exit-file regex of char_pointer_string.query must match the
        real exits and not a look-alike: backing_syscalls.{h,cc}, the
        syscalls*.h headers and the tests of the exits are checked."""
        query = read(next(path for path in ARGS["queries"]
                          if path.endswith("char_pointer_string.query")))
        regex = re.search(r'isExpansionInFileMatching\("([^"]*dcfs/\(syscalls'
                          r'[^"]*)"\)', query)
        self.assertTrue(regex, "char_pointer_string.query has no exit regex; "
                        "fix: give it an isExpansionInFileMatching(...) "
                        "regex naming the exit files")
        for path in ("bedrock/syscalls.cc", "dcfs/syscalls_flock.cc",
                     "bedrock/syscalls_process.cc", "dcfs/sqlite.cc",
                     "dcfs/sqlite_files_at.cc",
                     "fusewire/fuse_request.cc", "./bedrock/syscalls.cc",
                     "/x/execroot/_main/dcfs/sqlite.cc"):
            self.assertTrue(re.search(regex.group(1), path),
                            "the exit regex misses " + path +
                            "; fix: widen the exit regex in "
                            "tools/style_matchers/char_pointer_string.query")
        for path in ("bedrock/syscalls.h", "dcfs/syscalls_flock.h",
                     "bedrock/syscalls_process.h", "dcfs/sqlite.h",
                     "fusewire/fuse_request.h", "bedrock/backing_syscalls.cc",
                     "bedrock/backing_syscalls.h", "dcfs/fuse_ops.cc",
                     "dcfs/syscalls_test.cc", "dcfs/syscalls_process_test.cc",
                     "dcfs/sqlite_test.cc", "fusewire/fuse_request_test.cc",
                     "dcfs/sqlite_files_at.h", "dcfs/sqlite_files_at_test.cc",
                     "dcfs/main.cc", "bench/syscalls.cc"):
            self.assertFalse(re.search(regex.group(1), path),
                             "the exit regex matches " + path +
                           "; fix: narrow the exit regex in "
                           "tools/style_matchers/char_pointer_string.query")
        caller = re.search(r'isExpansionInFileMatching\("([^"]*waitexit_test'
                           r'[^"]*)"\)', query)
        self.assertTrue(caller, "char_pointer_string.query has no testutil"
                                " caller regex; fix: give it an "
                                "isExpansionInFileMatching(...) regex "
                                "naming test/qemu/waitexit_test.cc")
        for path in ("test/qemu/waitexit_test.cc",
                     "./test/qemu/waitexit_test.cc",
                     "/x/execroot/_main/test/qemu/waitexit_test.cc"):
            self.assertTrue(re.search(caller.group(1), path),
                            "the testutil caller regex misses " + path +
                            "; fix: widen the caller regex in "
                            "tools/style_matchers/char_pointer_string.query")
        for path in ("test/qemu/waitexit_test.h", "test/qemu/waitexit.cc",
                     "test/qemu/uml_runner.cc", "dcfs/waitexit_test.cc",
                     "test/qemu/guest/waitexit_test.cc"):
            self.assertFalse(re.search(caller.group(1), path),
                             "the testutil caller regex matches " + path +
                            "; fix: narrow the caller regex in "
                            "tools/style_matchers/char_pointer_string.query")

    def test_the_raw_syscall_matcher_exempts_the_wrapper_files(self):
        """The file regex of raw_syscall.query must match the files of the
        wrappers, whatever directory prefix the compiler shows, and not a
        look-alike: the Backing* layer and the other tests are judged."""
        query = read(next(path for path in ARGS["queries"]
                          if path.endswith("raw_syscall.query")))
        regex = re.search(r'let rawWrapperFile unless\(isExpansionInFileMatching'
                          r'\("([^"]*)"\)\)', query)
        self.assertTrue(regex, "raw_syscall.query has no wrapper-file regex; "
                        "fix: give it a let rawWrapperFile "
                        "unless(isExpansionInFileMatching(...)) regex")
        for path in ("bedrock/syscalls.cc", "bedrock/syscalls.h",
                     "bedrock/syscalls_process.cc",
                     "bedrock/syscalls_process.h",
                     "dcfs/syscalls_flock.cc", "dcfs/syscalls_flock.h",
                     "bedrock/testonly/syscalls_extra.cc",
                     "bedrock/testonly/syscalls_extra.h",
                     "tools/banned_symbols_fixture.cc",
                     "./bedrock/syscalls.cc",
                     "/buildbuddy-execroot/bedrock/syscalls.cc",
                     "/x/execroot/_main/dcfs/syscalls_flock.h"):
            self.assertTrue(re.search(regex.group(1), path),
                            "the wrapper regex misses " + path +
                            "; fix: widen the rawWrapperFile regex in "
                            "tools/style_matchers/raw_syscall.query")
        for path in ("bedrock/backing_syscalls.h",
                     "bedrock/backing_syscalls.cc",
                     "dcfs/syscalls_test.cc", "dcfs/syscalls_extra.cc",
                     "dcfs/testonly/syscalls_extra_test.cc",
                     "dcfs/testonly/files.cc", "test/qemu/syscalls.cc",
                     "test/qemu/bedrock/syscalls.cc", "x/bedrock/syscalls.cc",
                     "third_party/y/dcfs/syscalls_flock.h",
                     "/home/u/dcfs/testonly/syscalls_extra.cc",
                     "dcfs/fake_syscalls.cc", "tools/banned_symbols_fixture.h",
                     "tools/banned_symbols.cc"):
            self.assertFalse(re.search(regex.group(1), path),
                             "the wrapper regex matches " + path +
                           "; fix: narrow the rawWrapperFile regex in "
                           "tools/style_matchers/raw_syscall.query")

    def test_every_matcher_has_a_file_naming_its_style_section(self):
        texts = {
            os.path.basename(path)[:-len(".query")]: read(path)
            for path in ARGS["queries"]
        }
        problems = style_checks.matcher_file_problems(texts)
        if problems:
            self.fail("\n" + "\n".join(problems))

    def test_a_header_that_does_not_compile_alone_is_refused(self):
        """The lint parses each header of a target that has a source file, as
        its own translation unit (`-fsyntax-only -x c++-header`): the fixture
        header uses size_t and includes nothing, and the refusal names the
        header and says what to do."""
        parsed = [path for path in ARGS["outputs_parse"]
                  if path.endswith("not_self_contained.h.parse.txt")]
        self.assertEqual(1, len(parsed), ARGS["outputs_parse"])
        failures = style_checks.header_failures(
            read(parsed[0]), "tools/warnings/testonly/not_self_contained.h")
        self.assertEqual(1, len(failures), failures)
        self.assertIn("tools/warnings/testonly/not_self_contained.h:9",
                      failures[0])
        self.assertIn("unknown type name 'size_t'", failures[0])
        self.assertIn("include what the header uses", failures[0])

    def test_every_matcher_that_asks_for_a_type_has_an_alias_fixture(self):
        texts = {
            os.path.basename(path)[:-len(".query")]: read(path)
            for path in ARGS["queries"]
        }
        sources = {
            style_checks.normalize(path): read(path) for path in ARGS["sources"]
        }
        problems = style_checks.alias_fixture_problems(texts, sources)
        if problems:
            self.fail("\n" + "\n".join(problems))


class QueryFormsTest(unittest.TestCase):

    def test_the_pinned_clang_query_takes_the_forms_the_scanner_assumes(self):
        """forms/forms.query run by the pinned clang-query over a fixture:
        `l` and `m` are `let` and `match`, with leading blanks; a `#` begins
        a comment anywhere outside a string, to the end of the line, also
        after a command and inside a matcher, whose text goes on at the next
        line; a command goes on over lines while its parentheses are open,
        and a `.bind` on the next line goes on the matcher. These are what
        style_checks.py's _commands and _tokens read the matchers as."""
        bound = set(re.findall(r'"(\w+)" binds here', read(ARGS["forms"])))
        self.assertEqual({
            "l_and_m_with_leading_blanks", "trailing_comment", "two_lines",
            "hash_in_a_matcher", "after_the_hash_in_a_matcher",
            "let_with_trailing_comment"
        }, bound, read(ARGS["forms"]))


def main():
    rest = [sys.argv[0]]
    for arg in sys.argv[1:]:
        if arg.startswith("macros="):
            ARGS["macros"] = arg[len("macros="):]
        elif arg.endswith(".parse.txt"):
            ARGS["outputs_parse"].append(arg)
        elif arg.endswith(".tidy.txt") and "/not_self_contained" in arg:
            continue  # the fixture of the header parse, read there
        elif arg.endswith(".tidy.txt"):
            ARGS["outputs"].append(arg)
        elif arg.endswith("query_forms.txt"):
            ARGS["forms"] = arg
        elif arg.endswith((".flags.txt", ".expected.txt")):
            # The compile flags of each file, for tools/style_fix.py (25.23):
            # not this test's.
            continue
        elif arg.endswith(".query"):
            ARGS["queries"].append(arg)
        elif arg.endswith(".cc"):
            ARGS["sources"].append(arg)
        else:
            rest.append(arg)
    unittest.main(argv=rest)


if __name__ == "__main__":
    main()
