#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of reach.py: which tests saw which side of a condition."""

import io
import json
import os
import tempfile
import unittest
from contextlib import redirect_stderr

import reach


def lcov(*records):
    """One coverage.dat: records are (file, [(line, branch, count)],
    [(line, count)])."""
    out = []
    for path, branches, lines in records:
        out.append("SF:" + path)
        out += ["DA:%d,%s" % (n, c) for n, c in lines]
        out += ["BRDA:%d,%d,%d,%s" % (n, b // 2, b, c)
                for n, b, c in branches]
        out.append("end_of_record")
    return "\n".join(out) + "\n"


class Tree:
    """A workspace with dcfs/a.cc of ten lines, a testlogs directory and a
    build event file naming the tests of the run."""

    def __init__(self, case):
        self.dir = tempfile.mkdtemp(dir=os.environ.get("TEST_TMPDIR"))
        self.work = os.path.join(self.dir, "work")
        self.logs = os.path.join(self.dir, "testlogs")
        self.bep = os.path.join(self.dir, "bep.json")
        os.makedirs(os.path.join(self.work, "dcfs"))
        with open(os.path.join(self.work, "dcfs/a.cc"), "w") as f:
            f.write("x\n" * 10)
        self.events = []

    def test(self, label, text=None, status="PASSED", named=True):
        if text is not None:
            package, name = label[2:].split(":")
            path = os.path.join(self.logs, package, name)
            os.makedirs(path, exist_ok=True)
            with open(os.path.join(path, "coverage.dat"), "w") as f:
                f.write(text)
        if named:
            self.events.append({
                "id": {"testSummary": {"label": label}},
                "testSummary": {"overallStatus": status}})

    def build(self):
        with open(self.bep, "w") as f:
            f.write("\n".join(json.dumps(e) for e in self.events) + "\n")
        with redirect_stderr(io.StringIO()) as err:
            made = reach.build(self.logs, self.bep, self.work)
        self.err = err.getvalue()
        return made

    def sides(self, made, line):
        info = made["lines"]["dcfs/a.cc:%d" % line]
        return {k: sorted(made["tests"][i] for i in info[k])
                for k in ("true", "false", "ran") if k in info}


class ReachTest(unittest.TestCase):
    def test_each_side_names_the_tests_that_saw_it(self):
        t = Tree(self)
        t.test("//t:a", lcov(("dcfs/a.cc", [(3, 0, 5), (3, 1, 0)],
                              [(3, 5)])))
        t.test("//t:b", lcov(("dcfs/a.cc", [(3, 0, "-"), (3, 1, 2)],
                              [(3, 2)])))
        t.test("//t:c", lcov(("dcfs/a.cc", [(3, 0, "-"), (3, 1, "-")],
                              [(3, "0")])))
        got = t.sides(t.build(), 3)
        self.assertEqual(got, {"true": ["//t:a"], "false": ["//t:b"],
                               "ran": ["//t:a", "//t:b"]})

    def test_conditions_of_one_line_are_a_union(self):
        t = Tree(self)
        t.test("//t:a", lcov(("dcfs/a.cc", [(4, 0, 1), (4, 1, 0),
                                            (4, 2, 0), (4, 3, 7)],
                              [(4, 1)])))
        got = t.sides(t.build(), 4)
        self.assertEqual(got["true"], ["//t:a"])
        self.assertEqual(got["false"], ["//t:a"])

    def test_the_same_file_twice_in_one_test_is_a_union(self):
        t = Tree(self)
        one = ("dcfs/a.cc", [(4, 0, 1), (4, 1, 0)], [(4, 1)])
        two = ("dcfs/a.cc", [(4, 0, 0), (4, 1, 3)], [(4, 3)])
        t.test("//t:a", lcov(one, two))
        got = t.sides(t.build(), 4)
        self.assertEqual((got["true"], got["false"]),
                         (["//t:a"], ["//t:a"]))

    def test_a_line_without_branches_has_only_those_that_ran_it(self):
        t = Tree(self)
        t.test("//t:a", lcov(("dcfs/a.cc", [], [(5, 1)])))
        self.assertEqual(t.sides(t.build(), 5), {"ran": ["//t:a"]})

    def test_a_file_the_run_did_not_name_is_never_read(self):
        # An output base keeps the coverage.dat of tests that the last run
        # did not run, with the line numbers of another tree.
        t = Tree(self)
        t.test("//t:a", lcov(("dcfs/a.cc", [(3, 0, 1), (3, 1, 0)],
                              [(3, 1)])))
        t.test("//t:old", lcov(("dcfs/a.cc", [(3, 0, 9), (3, 1, 9)],
                                [(3, 9)])), named=False)
        made = t.build()
        self.assertEqual(made["tests"], ["//t:a"])
        self.assertNotIn("//t:old", made["unknown"])

    def test_a_file_of_another_tree_is_unknown(self):
        t = Tree(self)
        t.test("//t:a", lcov(("dcfs/a.cc", [(3, 0, 1), (3, 1, 0)],
                              [(3, 1)])))
        t.test("//t:stale", lcov(("dcfs/a.cc", [(40, 0, 1), (40, 1, 1)],
                                  [(40, 1)])))
        t.test("//t:gone", lcov(("dcfs/removed.cc", [], [(1, 1)])))
        made = t.build()
        self.assertEqual(made["tests"], ["//t:a"])
        self.assertEqual(made["unknown"], ["//t:gone", "//t:stale"])
        self.assertIn("//t:stale", t.err)

    def test_a_test_without_a_usable_file_is_unknown(self):
        t = Tree(self)
        t.test("//t:a", lcov(("dcfs/a.cc", [(3, 0, 1), (3, 1, 0)],
                              [(3, 1)])))
        t.test("//t:nofile")
        t.test("//t:skipped", lcov(("dcfs/a.cc", [], [(3, 1)])),
               status="NO_STATUS")
        t.test("//t:cut_off", lcov(("dcfs/a.cc", [(3, 0, "-"), (3, 1, "-")],
                                    [(3, 0)])))
        t.test("//t:other_files", lcov(("tools/x.cc", [], [(1, 1)])))
        made = t.build()
        self.assertEqual(made["unknown"], [
            "//t:cut_off", "//t:nofile", "//t:other_files", "//t:skipped"])

    def test_a_sharded_test_is_unknown(self):
        t = Tree(self)
        t.test("//t:s")
        shard = os.path.join(t.logs, "t/s/shard_1_of_2")
        os.makedirs(shard)
        with open(os.path.join(shard, "coverage.dat"), "w") as f:
            f.write(lcov(("dcfs/a.cc", [], [(3, 1)])))
        self.assertEqual(t.build()["unknown"], ["//t:s"])

    def test_a_uml_twin_inherits_the_lines_of_its_qemu_target(self):
        t = Tree(self)
        t.test("//test/qemu:m_test", lcov(
            ("dcfs/a.cc", [(3, 0, 1), (3, 1, 0)], [(3, 1)])))
        t.test("//test/qemu:m_test_uml")
        made = t.build()
        self.assertEqual(t.sides(made, 3)["true"],
                         ["//test/qemu:m_test", "//test/qemu:m_test_uml"])
        self.assertEqual(made["unknown"], [])

    def test_no_line_of_the_event_file_is_ever_printed(self):
        t = Tree(self)
        t.events.append({"started": {"command": "SECRET-KEY"}})
        t.test("//t:a", None)
        t.build()
        self.assertNotIn("SECRET-KEY", t.err)


if __name__ == "__main__":
    unittest.main()
