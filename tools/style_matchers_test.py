# SPDX-License-Identifier: MIT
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

    def test_every_matcher_has_a_file_naming_its_style_section(self):
        texts = {
            os.path.basename(path)[:-len(".query")]: read(path)
            for path in ARGS["queries"]
        }
        problems = style_checks.matcher_file_problems(texts)
        if problems:
            self.fail("\n" + "\n".join(problems))


def main():
    rest = [sys.argv[0]]
    for arg in sys.argv[1:]:
        if arg.endswith((".tidy.txt", ".query.txt")):
            ARGS["outputs"].append(arg)
        elif arg.endswith((".flags.txt", ".macros.txt")):
            # The compile flags of each file, for tools/style_fix.py (25.23),
            # and macro-usage's output (25.64): not this test's.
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
