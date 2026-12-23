# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The //dcfs:syscalls_flock dependents golden (plan step 26.46).

//dcfs:flock_users (a genquery of the direct dependents of the flock(2)
wrapper) is compared with dcfs/flock_users.txt. A cache database is locked
only through //dcfs:instance_lock, the one definition of what a new instance
needs from the one before it, so that the umount helper cannot wait on
anything but what the next start checks. The real graph must match the
golden; a graph with one more dependent and a golden with one line removed
must each fail, with the diff and the sentence.
"""

import sys
import unittest

import backing_syscalls_users

GOLDEN = "dcfs/flock_users.txt"
MESSAGE = ("a target that depends on //dcfs:syscalls_flock is a deliberate "
           "edit of dcfs/flock_users.txt: a cache database is locked only "
           "through //dcfs:instance_lock (dcfs/instance_lock.h); fix: use "
           "InstanceLock; only a reviewed new user is added to the list; "
           "see docs/rules/style/flock-gate.md")

ARGS = {}


def read(key):
    with open(ARGS[key], encoding="utf-8") as f:
        return f.read()


def compare(graph_text, golden_text):
    return backing_syscalls_users.compare(graph_text, golden_text, GOLDEN,
                                          MESSAGE)


class FlockUsersTest(unittest.TestCase):

    def test_dependents_match_the_golden(self):
        self.assertEqual("", compare(read("graph"), read("golden")))

    def test_the_daemon_and_fsck_are_not_allowed(self):
        # They take the instance lock through //dcfs:instance_lock.
        golden = backing_syscalls_users.labels(read("golden"))
        self.assertNotIn("//dcfs:main", golden)
        self.assertNotIn("//dcfs:fsck", golden)

    def test_an_extra_dependent_fails_with_diff_and_sentence(self):
        problem = compare(read("graph") + "//dcfs:fsck\n", read("golden"))
        self.assertIn("+//dcfs:fsck", problem)
        self.assertIn("deliberate edit of dcfs/flock_users.txt", problem)
        self.assertIn("fix: use InstanceLock", problem)
        self.assertIn("see docs/rules/style/flock-gate.md", problem)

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
