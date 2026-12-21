# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The style checks over our C++ (plan step 25.21).

Reads the clang-tidy and clang-query outputs that //tools:style_checks.bzl
produced for the trees of OURS (style_checks.py): dcfs/, bench/, tools/,
test/qemu/ and the C++ of third_party/ -- and fails on a
finding that tools/style_checks_allow.txt does not list, and on a listed one
that is gone (the list only shrinks), and on a NOLINT with no named check or
no reason (25.30). The report of every rule, report-only ones included, is
printed. See style_checks.py.

Arguments: allowlist=PATH thin_allowlist=PATH (the sites of
thin_syscall_twin, 25.57) walk_allowlist=PATH (the sites of unordered_walk,
F3003) tidy_config=PATH macros=PATH (the approved
macros: an allowance macro-usage no longer reports fails, 25.64), the matcher
files (*.query; thin_syscall_twin.query's list of names is checked against the
Backing* functions), then the output files and each package's `*.expected.txt`,
the files every C++ target needs analysed: a target with none (a
constrained one the aspect never saw) fails by name.
"""

import sys
import unittest

import style_checks

ARGS = {"outputs": [], "sources": [], "expected": []}


class StyleChecksTest(unittest.TestCase):

    def test_no_new_finding_and_no_stale_allowlist_line(self):
        with open(ARGS["allowlist"], encoding="utf-8") as f:
            allowlist = f.read()
        with open(ARGS["thin_allowlist"], encoding="utf-8") as f:
            thin_allowlist = f.read()
        with open(ARGS["walk_allowlist"], encoding="utf-8") as f:
            walk_allowlist = f.read()
        with open(ARGS["twin_query"], encoding="utf-8") as f:
            twin_query = f.read()
        with open(ARGS["raw_query"], encoding="utf-8") as f:
            raw_query = f.read()
        with open(ARGS["raw_names"], encoding="utf-8") as f:
            raw_names = f.read()
        with open(ARGS["tidy_config"], encoding="utf-8") as f:
            tidy_config = f.read()
        with open(ARGS["macros"], encoding="utf-8") as f:
            macros = f.read()
        sources = {}
        for path in ARGS["sources"]:
            with open(path, encoding="utf-8") as f:
                sources[style_checks.normalize(path)] = f.read()
        expected = ""
        for path in ARGS["expected"]:
            with open(path, encoding="utf-8") as f:
                expected += f.read()
        problems, report = style_checks.run(ARGS["outputs"], allowlist,
                                            tidy_config, sources, macros,
                                            thin_allowlist, twin_query,
                                            expected, raw_query, raw_names,
                                            walk_allowlist)
        print("\n".join(report))
        if problems:
            self.fail("\n" + "\n".join(problems))


def main():
    rest = [sys.argv[0]]
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("allowlist", "thin_allowlist", "walk_allowlist",
                           "tidy_config",
                           "macros", "raw_names"):
            ARGS[key] = value
        elif arg.endswith((".tidy.txt", ".query.txt", ".macros.txt")):
            ARGS["outputs"].append(arg)
        elif arg.endswith("thin_syscall_twin.query"):
            ARGS["twin_query"] = arg
        elif arg.endswith("raw_syscall.query"):
            ARGS["raw_query"] = arg
        elif arg.endswith(".query"):
            continue
        elif arg.endswith(".expected.txt"):
            # What each package's style_findings wants analysed (25.21).
            ARGS["expected"].append(arg)
        elif arg.endswith((".cc", ".h")):
            ARGS["sources"].append(arg)
        elif arg.endswith(".flags.txt"):
            # The compile flags of each file, for tools/style_fix.py (25.23).
            continue
        else:
            rest.append(arg)
    unittest.main(argv=rest)


if __name__ == "__main__":
    main()
