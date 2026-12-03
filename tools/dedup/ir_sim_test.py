# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""llvm-sim finds the same logic written differently.

The fixture holds `SumScaled` and `AccumulateWeighted` (the same logic, other
names, locals and loop spelling) and the unrelated `Scramble`. The pinned clang
compiles it to optimized IR and the pinned llvm-sim groups the similar
sections; the test names the functions of each group.
"""

import os
import sys
import tempfile
import unittest

import ir_sim

CLANG = None
LLVM_SIM = None
FIXTURE = None


class IrSimTest(unittest.TestCase):

    def run_once(self, workdir):
        return ir_sim.run(CLANG, LLVM_SIM, FIXTURE, workdir)

    def test_similar_functions_share_a_group_and_the_unrelated_one_none(self):
        with tempfile.TemporaryDirectory() as workdir:
            result = self.run_once(workdir)
        groups = ir_sim.function_groups(result.ir, result.sim_json)
        self.assertEqual(
            [g for g in groups if "Scramble" in g], [],
            msg=f"groups: {sorted(set(groups))}")
        self.assertIn(
            frozenset({"SumScaled", "AccumulateWeighted"}),
            [frozenset(g) for g in groups],
            msg=f"groups: {sorted(set(groups))}")

    def test_two_runs_give_identical_bytes(self):
        with tempfile.TemporaryDirectory() as first:
            one = self.run_once(first)
        with tempfile.TemporaryDirectory() as second:
            two = self.run_once(second)
        self.assertEqual(one.ir, two.ir)
        self.assertEqual(one.sim_json, two.sim_json)


if __name__ == "__main__":
    CLANG, LLVM_SIM, FIXTURE = (os.path.abspath(a) for a in sys.argv[1:4])
    del sys.argv[1:4]
    unittest.main()
