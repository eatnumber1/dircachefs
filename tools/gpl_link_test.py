# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""No AGPL, GPL or LGPL is linked into a shipped binary.

The rule is docs/rules/licenses/gpl-no-linking.md (F419).

Walks the link inputs of every shipped binary (the union of the
//tools:link_inputs_* genqueries, one per shipped binary: deps() of every
cc_binary that is not testonly, a conservative superset of the link
inputs) against tools/licenses.json: every label must declare a
licence (the longest matching prefix wins) and no declared AGPL, GPL or LGPL
id may be linked (GPL-2.0 WITH Linux-syscall-note, the kernel UAPI headers,
is the only exception, and there is no ledger: russ, 2026-12-22). The walk
reads each binary's own link inputs (one genquery per shipped binary). The SHIPPED_BINARIES list of
tools/BUILD.bazel is checked against a walk of the BUILD files (the
cc_binary rules that are not testonly, found through MODULE.bazel's real
path), so a new shipped binary is walked.
"""

import os
import sys
import unittest

import gpl_link

ARGS = {}
ROOT = {}


class GplLinkTest(unittest.TestCase):
    # A failed ledger comparison lists every row to add or remove.
    maxDiff = None

    def setUp(self):
        with open(ARGS["table"], encoding="utf-8") as f:
            self.decl, self.exempt = gpl_link.load_table(f.read())
        # The link inputs of each shipped binary, by binary, and their union.
        self.inputs = {}
        for binary, path in ARGS.get("inputs", []):
            with open(path, encoding="utf-8") as f:
                self.inputs[binary] = [line for line in f.read().splitlines()
                                       if line.strip()]
        self.labels = sorted(
            {label for labels in self.inputs.values() for label in labels})
        # A genquery that returned nothing (an empty SHIPPED_BINARIES, a
        # broken inputs= argument) must not pass the walk vacuously: a check
        # that ran on nothing gives no answer.
        self.assertTrue(self.labels, "no link inputs were queried")
        # The known shipped binaries must appear: the walk runs on the
        # binaries, not on a subset of their inputs.
        self.assertIn("@@//dcfs:main", self.labels)

    def test_the_shipped_binaries_list_matches_the_tree(self):
        build = [gpl_link.canonical(b)
                 for b in ARGS["build_binaries"].split(",")]
        self.assertEqual(
            "", gpl_link.compare_binaries(
                build, gpl_link.find_shipped_binaries(ROOT["root"])))

    def test_every_link_input_is_declared_and_allowed(self):
        # Per binary, so a failure says which one links the label. No GPL or
        # LGPL label may be among them: there is no ledger (F440).
        for binary, labels in sorted(self.inputs.items()):
            self.assertTrue(labels, "no link inputs of %s" % binary)
            self.assertEqual(
                [], gpl_link.walk(labels, self.decl, self.exempt), binary)

    def test_no_shipped_binary_links_glibc_statically(self):
        # F1627: the statically linked builds are testonly.
        self.assertEqual(
            "", gpl_link.static_glibc_problems(
                gpl_link.find_static_binaries(ROOT["root"])))


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("table", "build_binaries", "ledger"):
            ARGS[key] = value
        elif sep and key == "inputs":
            binary, _, path = value.partition("|")
            ARGS.setdefault("inputs", []).append((binary, path))
        elif sep and key == "anchor":
            ROOT["root"] = os.path.dirname(os.path.abspath(value))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
