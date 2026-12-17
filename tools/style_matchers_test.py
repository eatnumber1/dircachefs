# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The fixtures of the clang-query matchers and of .clang-tidy (step 25.21).

Each matcher in tools/style_matchers/ must report every line its known-bad
fixture marks with `// HIT` and nothing in its known-good one; the
configuration of clang-tidy must report the marked lines of tidy_bad.cc and
nothing in tidy_good.cc; and every matcher file names the style section it
enforces. See style_checks.py (fixture_problems, matcher_file_problems).

Arguments: the matcher files (*.query), the fixtures (*.cc), the output
files of //tools/style_matchers:matcher_findings and :tidy_findings.
"""

import os
import re
import sys
import unittest

import style_checks

ARGS = {"outputs": [], "queries": [], "sources": []}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


class StyleMatchersTest(unittest.TestCase):

    def test_matchers_report_their_bad_fixture_and_not_their_good_one(self):
        findings, _, failures = style_checks.read_outputs(ARGS["outputs"])
        if failures:
            self.fail("\n".join(failures))
        sources = {
            style_checks.normalize(path): read(path) for path in ARGS["sources"]
        }
        problems = style_checks.fixture_problems(findings, sources)
        if problems:
            self.fail("\n" + "\n".join(problems))

    def test_the_door_matchers_read_the_door_layer_files(self):
        """The file regex of backing_door_guard.query and that of
        door_twin_call.query must match the real door files, whatever
        directory prefix the compiler shows, and not a look-alike."""
        for name in ("backing_door_guard", "door_twin_call"):
            query = read(next(path for path in ARGS["queries"]
                              if path.endswith(name + ".query")))
            regex = re.search(r'isExpansionInFileMatching\("([^"]*backing_syscalls'
                              r'[^"]*)"\)', query)
            self.assertTrue(regex, name + ".query has no door-layer file regex")
            for path in ("dcfs/backing_syscalls.cc", "dcfs/backing_syscalls.h",
                         "./dcfs/backing_syscalls.cc",
                         "/x/execroot/_main/dcfs/backing_syscalls.cc"):
                self.assertTrue(re.search(regex.group(1), path),
                                "%s misses %s" % (name, path))
            for path in ("dcfs/backing.cc", "dcfs/backing_syscalls_test.cc",
                         "dcfs/syscalls.cc"):
                self.assertFalse(re.search(regex.group(1), path),
                                 "%s matches %s" % (name, path))

    def test_the_definition_matcher_reads_the_header_in_the_source_tu(self):
        """door_defined_in_tu.query reports declarations of the real door
        header, wants their bodies in the door header or source, and runs
        only in the translation unit of the real door source: its three file
        regexes must match those files and not a look-alike."""
        query = read(next(path for path in ARGS["queries"]
                          if path.endswith("door_defined_in_tu.query")))
        regexes = re.findall(r'isExpansionInFileMatching\("([^"]*)"\)', query)
        self.assertEqual(3, len(regexes), regexes)
        header, body, source = regexes
        for prefix in ("", "./", "/x/execroot/_main/"):
            for name in ("dcfs/backing_syscalls.h", "dcfs/backing_syscalls.cc"):
                self.assertTrue(re.search(body, prefix + name), "body: " + name)
        for path in ("dcfs/backing.h", "dcfs/backing.cc",
                     "dcfs/backing_syscalls.inc", "dcfs/syscalls.cc",
                     "dcfs/backing_syscalls_test.cc"):
            self.assertFalse(re.search(body, path), "body regex: " + path)
        for prefix in ("", "./", "/x/execroot/_main/"):
            self.assertTrue(re.search(header, prefix + "dcfs/backing_syscalls.h"))
            self.assertTrue(re.search(source, prefix + "dcfs/backing_syscalls.cc"))
        for path in ("dcfs/backing_syscalls.cc", "dcfs/backing.h",
                     "dcfs/syscalls.h", "dcfs/backing_syscalls_test.h"):
            self.assertFalse(re.search(header, path), "header regex: " + path)
        for path in ("dcfs/backing_syscalls.h", "dcfs/backing.cc",
                     "dcfs/backing_syscalls_test.cc", "dcfs/syscalls.cc"):
            self.assertFalse(re.search(source, path), "source regex: " + path)

    def test_the_char_pointer_matcher_reads_the_exit_files(self):
        """The exit-file regex of char_pointer_string.query must match the
        real exits and not a look-alike: backing_syscalls.{h,cc}, the
        syscalls*.h headers and the tests of the exits are checked."""
        query = read(next(path for path in ARGS["queries"]
                          if path.endswith("char_pointer_string.query")))
        regex = re.search(r'isExpansionInFileMatching\("([^"]*dcfs/\(syscalls'
                          r'[^"]*)"\)', query)
        self.assertTrue(regex, "char_pointer_string.query has no exit regex")
        for path in ("dcfs/syscalls.cc", "dcfs/syscalls_flock.cc",
                     "dcfs/syscalls_process.cc", "dcfs/sqlite.cc",
                     "dcfs/sqlite_files_at.cc",
                     "dcfs/fuse_request.cc", "./dcfs/syscalls.cc",
                     "/x/execroot/_main/dcfs/sqlite.cc"):
            self.assertTrue(re.search(regex.group(1), path),
                            "the exit regex misses " + path)
        for path in ("dcfs/syscalls.h", "dcfs/syscalls_flock.h",
                     "dcfs/syscalls_process.h", "dcfs/sqlite.h",
                     "dcfs/fuse_request.h", "dcfs/backing_syscalls.cc",
                     "dcfs/backing_syscalls.h", "dcfs/fuse_ops.cc",
                     "dcfs/syscalls_test.cc", "dcfs/syscalls_process_test.cc",
                     "dcfs/sqlite_test.cc", "dcfs/fuse_request_test.cc",
                     "dcfs/sqlite_files_at.h", "dcfs/sqlite_files_at_test.cc",
                     "dcfs/main.cc", "bench/syscalls.cc"):
            self.assertFalse(re.search(regex.group(1), path),
                             "the exit regex matches " + path)
        caller = re.search(r'isExpansionInFileMatching\("([^"]*waitexit_test'
                           r'[^"]*)"\)', query)
        self.assertTrue(caller, "char_pointer_string.query has no testutil"
                                " caller regex")
        for path in ("test/qemu/waitexit_test.cc",
                     "./test/qemu/waitexit_test.cc",
                     "/x/execroot/_main/test/qemu/waitexit_test.cc"):
            self.assertTrue(re.search(caller.group(1), path),
                            "the testutil caller regex misses " + path)
        for path in ("test/qemu/waitexit_test.h", "test/qemu/waitexit.cc",
                     "test/qemu/uml_runner.cc", "dcfs/waitexit_test.cc",
                     "test/qemu/guest/waitexit_test.cc"):
            self.assertFalse(re.search(caller.group(1), path),
                             "the testutil caller regex matches " + path)
        fuse = re.search(r'isExpansionInFileMatching\("([^"]*dcfs/fuse_ops'
                         r'[^"]*)"\)', query)
        self.assertTrue(fuse, "char_pointer_string.query has no fuse_ops regex")
        for path in ("dcfs/fuse_ops.cc", "./dcfs/fuse_ops.cc",
                     "/x/execroot/_main/dcfs/fuse_ops.cc"):
            self.assertTrue(re.search(fuse.group(1), path),
                            "the fuse_ops regex misses " + path)
        for path in ("dcfs/fuse_ops.h", "dcfs/fuse_ops_test.cc",
                     "dcfs/fuse_request.cc", "dcfs/main.cc"):
            self.assertFalse(re.search(fuse.group(1), path),
                             "the fuse_ops regex matches " + path)

    def test_every_matcher_has_a_file_naming_its_style_section(self):
        texts = {
            os.path.basename(path)[:-len(".query")]: read(path)
            for path in ARGS["queries"]
        }
        problems = style_checks.matcher_file_problems(texts)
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
        if arg.endswith((".tidy.txt", ".query.txt")):
            ARGS["outputs"].append(arg)
        elif arg.endswith("query_forms.txt"):
            ARGS["forms"] = arg
        elif arg.endswith((".flags.txt", ".macros.txt", ".expected.txt")):
            # The compile flags of each file, for tools/style_fix.py (25.23),
            # and macro-usage's output (25.64): not this test's.
            continue
        elif arg.endswith(".query"):
            ARGS["queries"].append(arg)
        elif arg.endswith((".cc", ".h")):
            # A fixture header: door_defined_in_tu reports in one.
            ARGS["sources"].append(arg)
        else:
            rest.append(arg)
    unittest.main(argv=rest)


if __name__ == "__main__":
    main()
