# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The pinned SQLite source tree is the release the BCR amalgamation is.

@sqlite_src (the canonical sqlite-src zip, third_party/sqlite_src/README.md)
builds the test fixture; @sqlite (the BCR amalgamation) is dcfs's own
SQLite. They are two repositories on purpose, and nothing but this test
ties their pins together: the tree's manifest.uuid is the Fossil check-in
hash, and the amalgamation's SQLITE_SOURCE_ID ends with the same hash.
Neither says anything about the other, so a re-pin of one alone fails here.

Usage: identity_test.py MANIFEST_UUID SOURCE_ID_PROGRAM
"""

import re
import subprocess
import sys
import unittest

MANIFEST, PROGRAM = sys.argv[1:3]
del sys.argv[1:]

_HASH = re.compile(r"[0-9a-f]{64}")


def problem(manifest_uuid, source_id):
    """Returns why the two do not agree, or None when they do.

    A check that read nothing gives no answer (docs/rules/process/
    fail-no-answer.md): an empty or malformed input is a problem, never a pass.
    """
    uuid = manifest_uuid.strip()
    if not _HASH.fullmatch(uuid):
        return "manifest.uuid is not a 64-digit hash: %r" % manifest_uuid
    words = source_id.split()
    if len(words) != 3 or not _HASH.fullmatch(words[2]):
        return "SQLITE_SOURCE_ID is not 'DATE TIME HASH': %r" % source_id
    if words[2] != uuid:
        return "tree %s is not the amalgamation's %s" % (uuid, words[2])
    return None


class ProblemTest(unittest.TestCase):
    H = "bf7c7f30031888f4e796e429ab3978879485813aaca6f641c7b33e4e09459bcc"

    def test_same_hash_agrees(self):
        self.assertIsNone(problem(self.H + "\n", "2026-07-24 19:02:57 " + self.H))

    def test_other_hash_is_a_problem(self):
        other = "0" * 64
        self.assertIn("is not", problem(other, "2026-07-24 19:02:57 " + self.H))

    def test_degenerate_inputs_give_no_answer(self):
        good = "2026-07-24 19:02:57 " + self.H
        for uuid, sid in [("", good), ("\n", good), (self.H, ""),
                          (self.H, "garbage"), ("abc", good),
                          (self.H, "2026-07-24 " + self.H)]:
            self.assertIsNotNone(problem(uuid, sid), (uuid, sid))


class PinnedTreeTest(unittest.TestCase):
    def test_tree_is_the_amalgamations_release(self):
        with open(MANIFEST, encoding="utf-8") as f:
            uuid = f.read()
        sid = subprocess.run([PROGRAM], check=True, capture_output=True,
                             text=True).stdout
        self.assertIsNone(problem(uuid, sid))


if __name__ == "__main__":
    unittest.main()
