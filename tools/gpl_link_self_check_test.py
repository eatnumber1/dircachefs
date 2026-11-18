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
        gpl_or_agpl = sorted(
            (prefix, spdx) for prefix, spdx in self.decl.items()
            if spdx.startswith("GPL") or spdx.startswith("AGPL"))
        # The loop below is vacuous if the table declares no GPL or AGPL id:
        # the table must still be able to fail on a linked GPL.
        self.assertTrue(
            gpl_or_agpl,
            "the table declares no GPL or AGPL id: the walk could not fail "
            "on a linked GPL")
        for prefix, spdx in gpl_or_agpl:
            # /synthetic, not synthetic: a prefix that ends in a name
            # character names the target or file itself, not a longer name
            # that begins with it (the boundary of resolve).
            label = prefix + "/synthetic"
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

    def test_the_xfstests_repo_is_declared_under_its_canonical_name(self):
        # F419 review, finding 2: xfstests is fetched with
        # http_archive(name = "xfstests"), so its canonical labels are
        # @@+http_archive+xfstests//..., not @@xfstests//...; the table must
        # declare the canonical name, or the walk reports a linked xfstests
        # label undeclared instead of its declared GPL-2.0.
        status, value = gpl_link.resolve(
            "@@+http_archive+xfstests//:fsstress", self.decl, self.exempt)
        self.assertEqual(("declared", "GPL-2.0"), (status, value))

    def test_a_permissive_prefix_cannot_mask_a_longer_name(self):
        # The boundary (F419 review, finding 1): a prefix that ends in a
        # name character names the target or file itself, not a longer name
        # that begins with it, so a permissive prefix cannot mask a GPL file
        # that is undeclared (the @@numactl+//:numa case: numactl.c,
        # numademo.c, memhog.c, migratepages.c are GPL-2.0 in the pinned
        # source) or one that is declared GPL (the declaration must win and
        # fail the walk).
        decl = {"@@r+//:lib": "LGPL-2.1-only"}
        label = "@@r+//:libtool.c"
        status, value = gpl_link.resolve(label, decl, {})
        self.assertEqual(
            ("undeclared", None), (status, value),
            "the permissive prefix must not mask a longer name")
        problems = "\n".join(gpl_link.walk([label], decl, {}))
        self.assertIn(label, problems)
        self.assertIn("declare it", problems)
        decl["@@r+//:libtool.c"] = "GPL-2.0-only"
        status, value = gpl_link.resolve(label, decl, {})
        self.assertEqual(("declared", "GPL-2.0-only"), (status, value))
        problems = "\n".join(gpl_link.walk([label], decl, {}))
        self.assertIn(label, problems)
        self.assertIn("GPL-2.0-only", problems)

    def test_an_exempt_and_decl_tie_goes_to_decl(self):
        # The same prefix in decl and exempt: the tie goes to decl, the safe
        # direction (a label that is code is treated as code, so a GPL
        # declaration cannot be silenced by an exempt entry of equal
        # length).
        decl = {"@@r+//:lib": "GPL-2.0-only"}
        exempt = {"@@r+//:lib": "a label with no linked code"}
        status, value = gpl_link.resolve("@@r+//:lib", decl, exempt)
        self.assertEqual(("declared", "GPL-2.0-only"), (status, value))
        problems = "\n".join(gpl_link.walk(["@@r+//:lib"], decl, exempt))
        self.assertIn("GPL-2.0-only", problems)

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

    def test_our_own_code_is_declared_polyform_and_allowed(self):
        ours = "PolyForm-Noncommercial-1.0.0"
        self.assertEqual(ours, self.decl["@@//"])
        self.assertEqual("allowed", gpl_link.classify(ours))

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
