# SPDX-License-Identifier: MIT
"""A file:// download with no sha256 is fetched again, not served by URL (F895).

The fresh-index fix (alpine.bzl) downloads the APKINDEX and the apks with no
sha256 and relies on Bazel not serving such a download from its repository
cache by URL: a hit by URL would bring back an index naming a build the mirror
had dropped (F895). The repository @download_probe (download_probe.bzl)
downloads one file:// URL twice in one fetch, changing the file between the
downloads, in both call shapes of alpine.bzl (no sha256; blocking and `block =
False`), and records what it read. Bazel's docs say "By default caching uses
the checksum (`sha256` or `integrity`)"
(https://bazel.build/rules/lib/builtins/repository_ctx#download) but not what
happens with none. Bazel 9.2.0's source says it: in
DownloadManager.downloadInExecutor every cache read sits inside `if
(checksum.isPresent())`, and with no checksum the result is only written, under
its own SHA-256, never read; the condition of every cache read is the checksum, not the scheme, so a file:// URL takes the branch an https URL takes. The one scheme check seen, the refusal of a plain http:// URL with no checksum, passes file:// and https:// alike. Not read: UrlRewriter.amend, called before that decision, and the Downloader implementations. The claim is the cache decision only; a web-fetch agent read the source for us and I did not re-read it. This test is the guard against a Bazel upgrade changing it
(docs/plan/notes/alpine-pin-design-2026-11-13.md, "The cache invariant").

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
