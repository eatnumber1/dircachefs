# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The action that prints the report: llvm-link's module, llvm-sim's JSON and
the per-file modules in, the text out.

Small hand-written IR: `A` of a.cc and `B` of b.cc are the same three
instructions.
"""

import json
import os
import tempfile
import unittest

import ir_report

A_CC = """\
define i32 @A(i32 %0) {
  %2 = add i32 %0, 1
  %3 = mul i32 %2, 3
  ret i32 %3
}
"""
B_CC = A_CC.replace("@A", "@B")
MERGED = A_CC + B_CC

# Instructions 1-3 are A, 4-6 are B; llvm-sim says the whole of both, and
# also the last two instructions of each (a suffix of the same group).
SIM = json.dumps({
    "1": [{"start": 1, "end": 3}, {"start": 4, "end": 6}],
    "2": [{"start": 2, "end": 3}, {"start": 5, "end": 6}],
})

EXPECTED = (
    "1 group of similar functions\n"
    "\n"
    "3 instructions\n"
    "  dcfs/a.cc:A\n"
    "  dcfs/b.cc:B\n")


class IrReportTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def write(self, name, text):
        path = os.path.join(self.dir.name, name)
        with open(path, "w") as f:
            f.write(text)
        return path

    def run_report(self, out="report.txt", ir_args=None):
        a = self.write("a.ll", A_CC)
        b = self.write("b.ll", B_CC)
        argv = [
            "--merged", self.write("merged.ll", MERGED),
            "--sim", self.write("sim.json", SIM),
            "--out", os.path.join(self.dir.name, out),
        ]
        argv += ir_args if ir_args is not None else [
            "--ir", f"dcfs/a.cc={a}", "--ir", f"dcfs/b.cc={b}"]
        ir_report.main(argv)
        with open(os.path.join(self.dir.name, out)) as f:
            return f.read()

    def test_prints_the_maximal_groups_with_file_and_function(self):
        self.assertEqual(self.run_report(), EXPECTED)

    def test_two_runs_give_identical_bytes(self):
        self.assertEqual(self.run_report("one.txt"), self.run_report("two.txt"))

    def test_the_order_of_the_ir_arguments_does_not_matter(self):
        a = self.write("a.ll", A_CC)
        b = self.write("b.ll", B_CC)
        self.assertEqual(
            self.run_report(ir_args=["--ir", f"dcfs/b.cc={b}",
                                     "--ir", f"dcfs/a.cc={a}"]),
            EXPECTED)

    def test_an_ir_argument_without_a_source_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "SOURCE=FILE"):
            self.run_report(ir_args=["--ir", "just-a-path"])


if __name__ == "__main__":
    unittest.main()
