# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The //bedrock:fd_raw dependents golden.

//dcfs:fd_raw_users (a genquery of the direct dependents of the passkey of
FileDescriptor's number) is compared with dcfs/fd_raw_users.txt. A dependent
is a holder of the passkey, which tools/style_matchers/raw_fd_access.query
also lists, so that no code but the syscall layer and the adapters of the libc
boundary can get an int out of a descriptor. The real graph must match the
golden; a graph with one more dependent and a golden with one line removed
must each fail, with the diff and the sentence.
"""

import sys
import unittest

import backing_syscalls_users

GOLDEN = "dcfs/fd_raw_users.txt"
MESSAGE = ("a target that depends on //bedrock:fd_raw is a deliberate edit of "
           "dcfs/fd_raw_users.txt: only the syscall layer and the adapters of "
           "the libc boundary read a descriptor's number (docs/style.md 1.2), "
           "and tools/style_matchers/raw_fd_access.query lists their files")

ARGS = {}


def read(key):
    with open(ARGS[key], encoding="utf-8") as f:
        return f.read()


def compare(graph_text, golden_text):
    return backing_syscalls_users.compare(graph_text, golden_text, GOLDEN,
                                          MESSAGE)


class FdRawUsersTest(unittest.TestCase):

    def test_dependents_match_the_golden(self):
        self.assertEqual("", compare(read("graph"), read("golden")))

    def test_the_daemon_is_not_allowed(self):
        golden = backing_syscalls_users.labels(read("golden"))
        self.assertNotIn("//dcfs:main", golden)
        self.assertNotIn("//dcfs:backing", golden)

    def test_an_extra_dependent_fails_with_diff_and_sentence(self):
        problem = compare(read("graph") + "//dcfs:backing\n", read("golden"))
        self.assertIn("+//dcfs:backing", problem)
        self.assertIn("deliberate edit of dcfs/fd_raw_users.txt", problem)

    def test_a_golden_missing_a_line_fails(self):
        names = backing_syscalls_users.labels(read("golden"))
        self.assertTrue(names)
        problem = compare(read("graph"), "\n".join(names[1:]) + "\n")
        self.assertIn("+" + names[0], problem)


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("graph", "golden"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
