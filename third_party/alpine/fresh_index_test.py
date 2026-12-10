# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""No Alpine package is resolved against an index fetched earlier (F895).

A package repository fetches the signed index itself, in the same fetch that
downloads its apks (docs/plan/notes/alpine-pin-design-2026-11-13.md). This test
pins that shape in MODULE.bazel: no shared index repository, and every
`alpine_package` call names the branch it resolves against.

A refetch of alpine_package resolves against the mirror as it is (F896).
@fresh_fetch_probe (fresh_fetch_probe.bzl) fetched alpine_package twice, in one
fetch, against a fixture mirror: first with hello 1.0-r0, then with that build
dropped and hello 2.0-r0 in its place. The second fetch must name the new
build; one that used an index kept from the first would fail the fetch, on an
apk the mirror no longer has.

Usage: fresh_index_test.py MODULE.bazel OBSERVED
"""

import re
import sys
import unittest


def _calls(text):
    """The argument text of each alpine_package call, comments removed."""
    text = re.sub(r'(?m)#.*$', '', text)
    return re.findall(r'(?m)^alpine_package\(\n(.*?)^\)\n', text, re.S)


class FreshIndexTest(unittest.TestCase):
    """MODULE.bazel names no shared index and a branch per package."""

    @classmethod
    def setUpClass(cls):
        with open(sys.argv[1], encoding='utf-8') as f:
            cls.text = f.read()
        cls.calls = _calls(cls.text)

    def test_the_module_has_alpine_package_calls(self):
        self.assertTrue(self.calls, 'no alpine_package call found')

    def test_there_is_no_shared_index_repository(self):
        code = re.sub(r'(?m)#.*$', '', self.text)
        self.assertNotIn('alpine_index', code)

    def test_every_package_names_its_branch_and_no_index(self):
        for call in self.calls:
            name = re.search(r'name = "(\w+)"', call).group(1)
            with self.subTest(name):
                self.assertRegex(call, r'\bbranch = ')
                self.assertNotRegex(call, r'\bindex = ')


class FreshFetchTest(unittest.TestCase):
    """Each fetch names the build the mirror had when it ran."""

    def test_each_fetch_names_the_build_of_its_own_index(self):
        with open(sys.argv[2], encoding='utf-8') as f:
            observed = f.read()
        self.assertEqual('hello 1.0-r0\nhello 2.0-r0\n', observed)


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])
