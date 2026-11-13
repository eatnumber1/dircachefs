# SPDX-License-Identifier: MIT
"""A file:// download with no sha256 is fetched again, not served by URL (F895).

alpine.bzl downloads the APKINDEX and the apks with no sha256 and relies on
Bazel not serving such a download from its repository cache by URL. The
repository @download_probe downloads one file:// URL twice in one fetch,
changing the file between, in both call shapes of alpine.bzl, and records what
it read. Why this stands for https URLs: design note
docs/plan/notes/alpine-pin-design-2026-11-13.md, "The cache invariant".
Bazel 9.2.0's downloader/DownloadManager.java (sha256 b596549a...), in
downloadInExecutor (:191), has every cache read inside `if
(checksum.isPresent())` (:240-322) and no scheme test. This test covers a
file:// URL only; UrlRewriter and the Downloader implementations were not read.

Usage: download_cache_test.py OBSERVED
"""

import sys
import unittest


class DownloadCacheTest(unittest.TestCase):
    """The second download of one URL, in each shape, sees the new content."""

    def test_a_file_download_with_no_sha256_is_fetched_again(self):
        with open(sys.argv[1], encoding='utf-8') as f:
            observed = f.read()
        self.assertEqual(observed, 'one\ntwo\none\ntwo\n')


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])
