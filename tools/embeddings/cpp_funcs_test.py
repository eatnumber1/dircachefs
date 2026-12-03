# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for cpp_funcs.py (step 25.27-exp)."""

import os
import tempfile
import unittest

import cpp_funcs

SOURCE = r'''
#include <string>
namespace dcfs {
namespace {
// A comment with a brace { that is not code.
int Plain(int a) {
  const char *s = "}{";
  return a + 1;
}
}  // namespace

class Widget {
 public:
  int Get() const { return v_; }
  void Set(int v) {
    auto f = [&] { v_ = v; };
    f();
  }
 private:
  int v_ = 0;
};

enum class Color { kRed, kBlue };

TEST(Suite, Name) {
  EXPECT_EQ(1, 1);
}

std::string Widget::Describe() const noexcept {
  return R"x(})x";
}
}  // namespace dcfs
'''


class ExtractTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.dir.name, "a.cc")
        with open(self.path, "w", encoding="utf-8") as f:
            f.write(SOURCE)
        self.funcs = {f["name"]: f for f in cpp_funcs.extract(self.path)}

    def tearDown(self):
        self.dir.cleanup()

    def test_finds_functions_methods_and_gtests(self):
        self.assertEqual(
            sorted(self.funcs),
            ["Get", "Plain", "Set", "TEST(Suite,Name)", "Widget::Describe"])

    def test_gtest_is_marked(self):
        self.assertEqual(self.funcs["TEST(Suite,Name)"]["kind"], "gtest")
        self.assertEqual(self.funcs["Plain"]["kind"], "function")

    def test_braces_in_comments_and_strings_do_not_count(self):
        body = self.funcs["Plain"]["body"]
        self.assertIn("return a + 1;", body)
        self.assertNotIn("A comment", body)

    def test_lambda_stays_inside_its_function(self):
        self.assertIn("auto f", self.funcs["Set"]["body"])
        self.assertNotIn("f", [name for name in self.funcs if name == "f"])

    def test_raw_string_with_brace(self):
        self.assertIn('R"x(})x"', self.funcs["Widget::Describe"]["body"])

    def test_line_numbers(self):
        self.assertEqual(self.funcs["Plain"]["start"], 6)
        self.assertEqual(self.funcs["Plain"]["end"], 9)


if __name__ == "__main__":
    unittest.main()
