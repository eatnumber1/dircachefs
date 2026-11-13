# SPDX-License-Identifier: MIT
"""A download with no sha256 is fetched again, not served by URL (F895).

The fresh-index fix (alpine.bzl) downloads the APKINDEX and the apks with no
sha256 and relies on Bazel not serving such a download from its repository
cache by URL: a hit by URL would bring back the 2026-11-13 failure, an index
naming a build the mirror had dropped. The repository @download_probe
(download_probe.bzl) downloads one file:// URL twice in one fetch, changing
the file between the downloads, and records what it read. Bazel's docs say the
cache is keyed by checksum: "By default caching uses the checksum (sha256 or
integrity)"
(https://bazel.build/rules/lib/builtins/repository_ctx#download, as read by
the style review of F895); this test is the guard that a Bazel upgrade does
not change it. It shows only a file:// URL within one fetch: the https case
and an unforced re-fetch are not shown
(docs/plan/notes/alpine-pin-design-2026-11-13.md, "The cache invariant").

Usage: download_cache_test.py OBSERVED
"""

import sys
import unittest


class DownloadCacheTest(unittest.TestCase):
    """The second download of the same URL returns the changed content."""

    def test_a_download_with_no_sha256_is_not_served_by_url(self):
        with open(sys.argv[1], encoding='utf-8') as f:
            observed = f.read()
        self.assertEqual(observed, 'one\ntwo\n')


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])
