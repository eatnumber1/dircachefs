# SPDX-License-Identifier: MIT
"""Self-check of the GPL-no-linking walk (plan step 26.1 pattern).

Runs the resolver against the real tools/licenses.json, so the test fails
when the table stops being able to fail: a GPL or AGPL declaration must
still fail the walk, the kernel UAPI id must still be allowed, the longest
prefix must still win, and an undeclared label must still be a failure.
"""

import os
import sys
import tempfile
import unittest

import gpl_link

ARGS = {}


def write(root, path, text=""):
    full = os.path.join(root, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8") as f:
        f.write(text)


class GplLinkSelfCheckTest(unittest.TestCase):

    def setUp(self):
        with open(ARGS["table"], encoding="utf-8") as f:
            self.decl, self.exempt = gpl_link.load_table(f.read())

    def test_every_gpl_or_agpl_declaration_fails_the_walk(self):
        for prefix, spdx in sorted(self.decl.items()):
            if not (spdx.startswith("GPL") or spdx.startswith("AGPL")):
                continue
            label = prefix + "synthetic"
            status, value = gpl_link.resolve(label, self.decl, self.exempt)
            self.assertEqual(
                ("declared", spdx), (status, value),
                "the synthetic label of %s must resolve to its declaration"
                % prefix)
            self.assertEqual(
                "forbidden", gpl_link.classify(spdx),
                "%s must classify forbidden" % spdx)
            problems = "\n".join(
                gpl_link.walk([label], self.decl, self.exempt))
            self.assertIn(label, problems, "the walk must name %s" % label)
            self.assertIn(spdx, problems,
                          "the walk must name the id %s" % spdx)

    def test_the_kernel_uapi_id_is_allowed(self):
        self.assertEqual(
            "allowed", gpl_link.classify("GPL-2.0 WITH Linux-syscall-note"))

    def test_an_agpl_id_is_forbidden(self):
        # The table declares no AGPL today; the branch must hold anyway.
        self.assertEqual("forbidden", gpl_link.classify("AGPL-3.0-only"))

    def test_an_unknown_id_fails_the_walk(self):
        # A declaration with an id that is neither in the allowed set nor
        # GPL or AGPL must fail the walk: allow it or forbid it on purpose.
        decl = dict(self.decl)
        decl["@@unknownrepo+"] = "MPL-2.0"
        label = "@@unknownrepo+//:synthetic.c"
        problems = "\n".join(gpl_link.walk([label], decl, self.exempt))
        self.assertIn(label, problems)
        self.assertIn("not in the allowed set", problems)

    def test_the_longest_prefix_wins(self):
        # The real case: fuse_kernel.h is (GPL-2.0 WITH Linux-syscall-note)
        # OR BSD-2-Clause and dcfs elects BSD-2-Clause, which must beat the
        # LGPL-2.1-only of the include/ directory.
        status, value = gpl_link.resolve(
            "@@libfuse+//:include/fuse_kernel.h", self.decl, self.exempt)
        self.assertEqual(("declared", "BSD-2-Clause"), (status, value))
        status, value = gpl_link.resolve(
            "@@libfuse+//:include/fuse.h", self.decl, self.exempt)
        self.assertEqual(("declared", "LGPL-2.1-only"), (status, value))

    def test_undeclared_is_a_failure(self):
        label = "@@nosuchrepo+//:synthetic.c"
        status, value = gpl_link.resolve(label, self.decl, self.exempt)
        self.assertEqual(("undeclared", None), (status, value))
        problems = "\n".join(gpl_link.walk([label], self.decl, self.exempt))
        self.assertIn(label, problems)
        self.assertIn("declare it", problems)

    def test_exempt_labels_are_skipped(self):
        labels = ["@@bazel_tools//tools/cpp:compiler", "@@platforms//os:linux"]
        for label in labels:
            status, _ = gpl_link.resolve(label, self.decl, self.exempt)
            self.assertEqual("exempt", status, label)
        self.assertEqual(
            [], gpl_link.walk(labels, self.decl, self.exempt))

    def test_every_declared_id_is_allowed_or_forbidden(self):
        for spdx in sorted(set(self.decl.values())):
            self.assertIn(
                gpl_link.classify(spdx), ("allowed", "forbidden"),
                "%s must be allowed or forbidden on purpose" % spdx)

    def test_the_tree_walk_finds_the_shipped_binaries(self):
        with tempfile.TemporaryDirectory() as root, \
                tempfile.TemporaryDirectory() as outside:
            write(root, "BUILD.bazel",
                  'cc_binary(\n'
                  '    name = "shipped_one",\n'
                  '    srcs = ["one.cc"],\n'
                  ')\n'
                  'cc_binary(\n'
                  '    name = "test_only_one",\n'
                  '    testonly = 1,\n'
                  '    srcs = ["two.cc"],\n'
                  ')\n'
                  'cc_binary(\n'
                  '    name = "test_only_two",\n'
                  '    testonly = True,\n'
                  '    srcs = ["three.cc"],\n'
                  ')\n')
            write(root, "sub/BUILD.bazel",
                  'cc_binary(\n'
                  '    name = "shipped_two",\n'
                  '    srcs = ["four.cc"],\n'
                  ')\n')
            # A bazel-* symlink to a directory with a cc_binary (outside the
            # tree, as a real bazel-out is): build output, not source, so the
            # walk skips it.
            write(outside, "BUILD.bazel",
                  'cc_binary(\n'
                  '    name = "not_shipped",\n'
                  '    srcs = ["five.cc"],\n'
                  ')\n')
            os.symlink(outside, os.path.join(root, "bazel-out"))
            # A dot directory with a cc_binary (as a transient copy of the
            # tree under .review/tmp is): not a Bazel package, so the walk
            # skips it.
            write(root, ".scratch/BUILD.bazel",
                  'cc_binary(\n'
                  '    name = "not_a_package",\n'
                  '    srcs = ["six.cc"],\n'
                  ')\n')
            self.assertEqual(
                ["@@//:shipped_one", "@@//sub:shipped_two"],
                gpl_link.find_shipped_binaries(root))


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("table",):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
