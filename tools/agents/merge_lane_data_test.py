# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The pinned Google guides that //tools/agents:merge_lane gets as data.

argv: --pinned-file=<rlocationpath of cppguide.html>, the argument the binary
has (BUILD.bazel). merge_lane resolves it in the runfiles tree (runfile) and
hands its directory to repo_shape.py; the directory must hold every guide.
"""

import os
import sys
import types
import unittest

import merge_lane
import pinned_guides

ARGS = {}


class MergeLaneDataTest(unittest.TestCase):

    def test_the_runfiles_path_of_the_archive_holds_every_guide(self):
        path = merge_lane.runfile(ARGS["pinned_file"], os.environ)

        env = types.SimpleNamespace(pinned_guides=os.path.dirname(path))

        self.assertIsNone(merge_lane.guides_problem(env))

    def test_the_files_merge_lane_checks_are_the_ones_the_reader_reads(self):
        # merge_lane cannot import the reader (python3 -I leaves tools/ off
        # the path), so it names the files itself.
        self.assertEqual(
            sorted(file for file, _, _ in pinned_guides.GUIDES.values()),
            sorted(merge_lane.GUIDE_FILES))


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("--pinned-file="):
            ARGS["pinned_file"] = arg[len("--pinned-file="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
