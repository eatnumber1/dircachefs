# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The pieces of the duplicate report that need no compiler.

Small hand-written IR and llvm-sim JSON: collapsing nested groups to maximal
ones, mapping an instruction range to its function and file, and the report's
order.
"""

import json
import unittest

import ir_groups

# Instructions are numbered from 1 over the whole module: `Foo` is 1-3, `Bar`
# of a.cc 4-5, `Bar` of b.cc 6-8 (local functions carry their file).
MERGED = """\
; ModuleID = 'merged'
declare i32 @puts(ptr)

define i32 @Foo(i32 %0) {
  %2 = add i32 %0, 1
  %3 = mul i32 %2, 3
  ret i32 %3
}

define internal i32 @"Bar [dcfs/a.cc]"(i32 %0) {
  %2 = add i32 %0, 1
  ret i32 %2
}

define internal i32 @"Bar [dcfs/b.cc]"(i32 %0) {
  %2 = add i32 %0, 1
  %3 = mul i32 %2, 3
  ret i32 %3
}
"""


def group(*sections):
    return [tuple(s) for s in sections]


class MaximalGroupsTest(unittest.TestCase):

    def test_a_suffix_of_a_group_with_the_same_occurrences_is_dropped(self):
        whole = group((1, 10), (21, 30))
        suffix = group((5, 10), (25, 30))
        self.assertEqual(ir_groups.maximal_groups([suffix, whole]), [whole])

    def test_a_prefix_of_a_group_with_the_same_occurrences_is_dropped(self):
        whole = group((1, 10), (21, 30))
        prefix = group((1, 4), (21, 24))
        self.assertEqual(ir_groups.maximal_groups([whole, prefix]), [whole])

    def test_a_subgroup_with_more_occurrences_is_kept(self):
        whole = group((1, 10), (21, 30))
        wider = group((5, 10), (25, 30), (50, 55))
        self.assertEqual(
            ir_groups.maximal_groups([whole, wider]), [whole, wider])

    def test_two_sections_in_one_section_of_the_larger_group_are_kept(self):
        whole = group((1, 10), (21, 30))
        repeated = group((1, 3), (4, 6), (21, 23))
        self.assertEqual(
            ir_groups.maximal_groups([whole, repeated]), [whole, repeated])

    def test_a_group_inside_only_some_sections_of_the_larger_is_kept(self):
        whole = group((1, 10), (21, 30))
        other = group((5, 10), (40, 45))
        self.assertEqual(
            ir_groups.maximal_groups([whole, other]), [whole, other])

    def test_nesting_is_followed_through_a_chain(self):
        whole = group((1, 10), (21, 30))
        middle = group((3, 10), (23, 30))
        small = group((7, 10), (27, 30))
        self.assertEqual(
            ir_groups.maximal_groups([small, middle, whole]), [whole])

    def test_the_same_group_twice_is_one(self):
        whole = group((1, 10), (21, 30))
        self.assertEqual(
            ir_groups.maximal_groups([whole, list(reversed(whole))]),
            [whole])

    def test_sections_of_a_group_come_out_sorted(self):
        self.assertEqual(
            ir_groups.maximal_groups([group((21, 30), (1, 10))]),
            [group((1, 10), (21, 30))])


class SimGroupsTest(unittest.TestCase):

    def test_reads_the_inclusive_ranges_of_every_group(self):
        found = json.dumps({
            "2": [{"start": 6, "end": 8}, {"start": 1, "end": 3}],
            "1": [{"start": 4, "end": 5}],
        })
        self.assertEqual(
            ir_groups.read_sim_json(found),
            [group((4, 5)), group((1, 3), (6, 8))])


class FunctionFilesTest(unittest.TestCase):

    def test_a_function_defined_in_one_file_belongs_to_it(self):
        files = {
            "dcfs/a.cc": "define i32 @A() {\n  ret i32 0\n}\n",
            "dcfs/b.cc": "define i32 @B() {\n  ret i32 0\n}\n",
        }
        self.assertEqual(
            ir_groups.function_files(files, ["A", "B"]),
            {"A": "dcfs/a.cc", "B": "dcfs/b.cc"})

    def test_a_function_in_several_files_belongs_to_the_first(self):
        # An inline function of a header is linkonce_odr in every user and
        # llvm-link keeps one.
        text = "define linkonce_odr i32 @H() {\n  ret i32 0\n}\n"
        files = {"dcfs/b.cc": text, "dcfs/a.cc": text}
        self.assertEqual(
            ir_groups.function_files(files, ["H"]), {"H": "dcfs/a.cc"})

    def test_a_local_function_belongs_to_the_file_in_its_name(self):
        def text(path):
            return ('define internal i32 @"Bar [%s]"() {\n'
                    '  ret i32 0\n}\n' % path)
        files = {p: text(p) for p in ("dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc")}
        names = ['"Bar [%s]"' % p for p in files]
        self.assertEqual(
            ir_groups.function_files(files, names),
            {n: p for n, p in zip(names, files)})

    def test_a_local_function_its_file_does_not_define_is_an_error(self):
        files = {"dcfs/a.cc": "define i32 @A() {\n  ret i32 0\n}\n"}
        with self.assertRaisesRegex(ValueError, "dcfs/a.cc does not define"):
            ir_groups.function_files(files, ['"Bar [dcfs/a.cc]"'])

    def test_a_function_no_file_defines_is_an_error(self):
        files = {"dcfs/a.cc": "define i32 @A() {\n  ret i32 0\n}\n"}
        with self.assertRaisesRegex(ValueError, "Nowhere.*no file"):
            ir_groups.function_files(files, ["Nowhere"])


class DuplicatesTest(unittest.TestCase):

    FILES = {
        "dcfs/a.cc": "define i32 @Foo() {\n  ret i32 0\n}\n"
                     "define internal i32 @\"Bar [dcfs/a.cc]\"() {\n"
                     "  ret i32 0\n}\n",
        "dcfs/b.cc": "define internal i32 @\"Bar [dcfs/b.cc]\"() {\n"
                     "  ret i32 0\n}\n",
    }

    def test_a_range_maps_to_its_function_and_file(self):
        found = ir_groups.duplicates(
            MERGED, self.FILES, [group((1, 3), (6, 8))])
        self.assertEqual(
            found,
            [ir_groups.Duplicate(
                size=3, members=("dcfs/a.cc:Foo", "dcfs/b.cc:Bar"))])

    def test_the_instruction_count_is_the_size_of_the_group(self):
        found = ir_groups.duplicates(
            MERGED, self.FILES, [group((4, 5), (1, 2))])
        self.assertEqual([d.size for d in found], [2])

    def test_a_group_inside_one_function_is_not_a_function_group(self):
        self.assertEqual(
            ir_groups.duplicates(MERGED, self.FILES, [group((1, 1), (2, 2))]),
            [])

    def test_a_section_across_two_functions_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "spans"):
            ir_groups.duplicates(MERGED, self.FILES, [group((3, 4), (6, 7))])

    def test_a_range_past_the_module_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "99.*no function"):
            ir_groups.duplicates(MERGED, self.FILES, [group((1, 99))])


class ReportTest(unittest.TestCase):

    def test_bigger_groups_first_then_by_name(self):
        dups = [
            ir_groups.Duplicate(3, ("dcfs/z.cc:Z", "dcfs/y.cc:Y")),
            ir_groups.Duplicate(9, ("dcfs/q.cc:Q", "dcfs/r.cc:R")),
            ir_groups.Duplicate(3, ("dcfs/a.cc:A", "dcfs/b.cc:B")),
        ]
        self.assertEqual(
            ir_groups.format_report(dups),
            "3 groups of similar functions\n"
            "\n"
            "9 instructions\n"
            "  dcfs/q.cc:Q\n"
            "  dcfs/r.cc:R\n"
            "\n"
            "3 instructions\n"
            "  dcfs/a.cc:A\n"
            "  dcfs/b.cc:B\n"
            "\n"
            "3 instructions\n"
            "  dcfs/y.cc:Y\n"
            "  dcfs/z.cc:Z\n")

    def test_the_order_of_the_input_does_not_matter(self):
        dups = [
            ir_groups.Duplicate(3, ("dcfs/z.cc:Z", "dcfs/y.cc:Y")),
            ir_groups.Duplicate(9, ("dcfs/q.cc:Q", "dcfs/r.cc:R")),
            ir_groups.Duplicate(3, ("dcfs/a.cc:A", "dcfs/b.cc:B")),
        ]
        self.assertEqual(
            ir_groups.format_report(dups),
            ir_groups.format_report(list(reversed(dups))))

    def test_a_group_listed_twice_is_listed_once(self):
        one = ir_groups.Duplicate(3, ("dcfs/a.cc:A", "dcfs/b.cc:B"))
        self.assertEqual(
            ir_groups.format_report([one, one]),
            ir_groups.format_report([one]))

    def test_no_groups_still_has_a_header(self):
        self.assertEqual(
            ir_groups.format_report([]), "0 groups of similar functions\n")


if __name__ == "__main__":
    unittest.main()
