# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""sources.bzl is what the pinned Makefile.in says.

Usage: lists_test.py MAKEFILE_IN SOURCES_BZL
"""

import re
import sys
import unittest

MAKEFILE_IN, SOURCES_BZL = sys.argv[1:3]
del sys.argv[1:]

# The object lists of unix/Makefile.in the build takes, in the order the
# overlay lists them, and tclLoadNone (configure --disable-load).
OBJECT_LISTS = ["GENERIC_OBJS", "UNIX_OBJS", "NOTIFY_OBJS", "OO_OBJS",
                "TOMMATH_OBJS"]


def objects(text, name):
    text = text.replace("\\\n", " ")
    m = re.search(r"^%s\s*=\s*(.*)$" % name, text, re.M)
    if not m:
        raise AssertionError("no %s in Makefile.in" % name)
    return [w[:-2] for w in m.group(1).split() if w.endswith(".o")]


class SourcesTest(unittest.TestCase):
    def test_every_object_is_a_listed_source(self):
        with open(MAKEFILE_IN, encoding="utf-8") as f:
            mk = f.read()
        with open(SOURCES_BZL, encoding="utf-8") as f:
            bzl = f.read()
        m = re.search(r"^TCL_SRCS = \[\n(.*?)^\]", bzl, re.M | re.S)
        self.assertIsNotNone(m)
        listed = {re.sub(r"^.*/|\.c$", "", s)
                  for s in re.findall(r'"(.*)",', m.group(1))}
        wanted = {o for n in OBJECT_LISTS for o in objects(mk, n)}
        wanted.add("tclLoadNone")
        self.assertGreater(len(wanted), 150)  # not an empty comparison
        self.assertEqual(sorted(wanted - listed), [])
        self.assertEqual(sorted(listed - wanted), [])


if __name__ == "__main__":
    unittest.main()
