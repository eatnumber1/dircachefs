# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""lists.bzl is what the pinned main.mk says.

The Bazel build cannot read main.mk, so its source lists are copied into
lists.bzl (third_party/sqlite_src/README.md, "Regenerating the lists"). This
test parses main.mk's SRC, TESTSRC and TESTFIXTURE_FLAGS and compares: a re-pin
that adds a test source or a flag fails here, naming the difference, rather
than building a fixture that quietly lacks it.

Usage: lists_test.py MAIN_MK LISTS_BZL
"""

import re
import sys
import unittest

MAIN_MK, LISTS_BZL = sys.argv[1:3]
del sys.argv[1:]


def make_list(text, name):
    """The words a make variable gets from `NAME = ...` and `NAME += ...`."""
    words = []
    lines = text.replace("\\\n", " ").split("\n")
    for line in lines:
        m = re.match(r"^%s\s*(\+?=)\s*(.*)$" % re.escape(name), line)
        if m:
            words += m.group(2).split()
    return words


def bzl_list(text, name):
    m = re.search(r"^%s = \[\n(.*?)^\]" % name, text, re.M | re.S)
    if not m:
        raise AssertionError("no list %s in lists.bzl" % name)
    return re.findall(r'^\s*"(.*)",$', m.group(1), re.M)


class ListsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(MAIN_MK, encoding="utf-8") as f:
            cls.mk = f.read()
        with open(LISTS_BZL, encoding="utf-8") as f:
            cls.bzl = f.read()

    def strip_top(self, words):
        return [w.replace("$(TOP)/", "") for w in words]

    def test_testsrc(self):
        want = self.strip_top(make_list(self.mk, "TESTSRC"))
        self.assertGreater(len(want), 50)  # not an empty comparison
        self.assertEqual(bzl_list(self.bzl, "TESTSRC"), want)

    def test_src_is_generated_plus_listed(self):
        want = self.strip_top(make_list(self.mk, "SRC"))
        self.assertGreater(len(want), 100)
        got = bzl_list(self.bzl, "SQLITE_SRC")
        generated = set(bzl_list(self.bzl, "GENERATED_SRC"))
        self.assertEqual([w for w in want if w not in generated], got)
        # Every generated name main.mk lists is one gen_sources.py makes.
        self.assertEqual(generated & set(want), generated)

    def test_fixture_flags(self):
        flags = make_list(self.mk, "TESTFIXTURE_FLAGS")
        want = [f.replace('""', "") for f in flags]
        self.assertGreater(len(want), 10)
        self.assertEqual(bzl_list(self.bzl, "TESTFIXTURE_FLAGS"), want)


if __name__ == "__main__":
    unittest.main()
