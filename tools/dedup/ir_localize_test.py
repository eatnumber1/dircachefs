# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A local function carries its file in its name, at its definition and uses.

The three-file case is the one a per-collision counter gets wrong: after
two earlier collisions the third file's `helper` would not be `helper.2`.
"""

import os
import tempfile
import unittest

import ir_localize

IR = """\
define internal i32 @helper(i32 %0) {
  ret i32 %0
}

define i32 @Api(i32 %0) {
  %2 = call i32 @helper(i32 %0)
  %3 = call i32 @external(i32 %2)
  ret i32 %3
}

declare i32 @external(i32)
"""


class IrLocalizeTest(unittest.TestCase):

    def test_a_local_function_is_renamed_at_definition_and_use(self):
        out = ir_localize.localize(IR, "dcfs/a.cc")
        self.assertIn('define internal i32 @"helper [dcfs/a.cc]"(', out)
        self.assertIn('call i32 @"helper [dcfs/a.cc]"(', out)
        self.assertNotIn("@helper", out)

    def test_an_external_function_and_a_declaration_are_not(self):
        out = ir_localize.localize(IR, "dcfs/a.cc")
        self.assertIn("define i32 @Api(", out)
        self.assertIn("call i32 @external(", out)
        self.assertIn("declare i32 @external(", out)

    def test_three_files_give_three_names(self):
        names = [
            ir_localize.localize(IR, p)
            for p in ("dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc")]
        for path, out in zip(("dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc"), names):
            self.assertIn(f'@"helper [{path}]"', out)
        self.assertEqual(len({n for n in names}), 3)

    def test_a_quoted_local_name_is_renamed(self):
        ir = ('define internal void @"odd name"() {\n  ret void\n}\n'
              'define void @F() {\n  call void @"odd name"()\n  ret void\n}\n')
        out = ir_localize.localize(ir, "x.cc")
        self.assertEqual(out.count('@"odd name [x.cc]"'), 2)

    def test_the_command_line_reads_and_writes_files(self):
        with tempfile.TemporaryDirectory() as d:
            raw, out = os.path.join(d, "raw.ll"), os.path.join(d, "out.ll")
            with open(raw, "w") as f:
                f.write(IR)
            ir_localize.main(["--source", "s.cc", "--in", raw, "--out", out])
            with open(out) as f:
                self.assertEqual(f.read(), ir_localize.localize(IR, "s.cc"))


if __name__ == "__main__":
    unittest.main()
