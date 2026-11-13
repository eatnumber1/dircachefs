# SPDX-License-Identifier: MIT
"""No Alpine package is resolved against an index fetched earlier (F895).

On 2026-11-13 lane-34's cached `@alpine_index` named git-2.54.0-r0.apk, which
Alpine's mirror no longer had, and `@alpine_lane_git` failed on it: a package
repository resolved against an index repository fetched at another time. A
package repository fetches the signed index itself, in the same fetch that
downloads its apks, so what it resolves is what the mirror has now. This test
pins that shape in MODULE.bazel: no shared index repository, and every
`alpine_package` call names the branch it resolves against.

Usage: fresh_index_test.py MODULE.bazel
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


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])
