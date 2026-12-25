# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of the mutation operators and the arid nodes on a C++ fixture.

The fixture (fixture.cc) is compiled by the pinned clang with the command
line mutate.py builds for dcfs/ (`ast_dump_command`), so the AST under test
is clang's own; the test is hermetic (the compiler is a Bazel data
dependency, the fixture includes no header).
"""

import collections
import os
import subprocess
import sys
import tempfile
import unittest

import arid
import mutate
import operators

ARGS = {}  # clang_files, fixture, arid: filled from the command line


def find_clang():
    for path in ARGS["clang_files"]:
        if path.endswith("/bin/clang"):
            return path
    raise RuntimeError("no bin/clang in %r" % ARGS["clang_files"])


class Fixture(unittest.TestCase):
    """Base: the fixture and its AST, built once."""

    @classmethod
    def setUpClass(cls):
        if "loaded" in ARGS:
            cls.source, cls.functions, cls.arid = ARGS["loaded"]
            return
        with open(ARGS["fixture"], "rb") as f:
            cls.source = f.read().decode("latin-1")
        base = [find_clang(), "--no-default-config", "-nostdinc",
                "-std=c++20"]
        p = subprocess.run(
            mutate.ast_dump_command(base, ARGS["fixture"]),
            capture_output=True, check=False)
        if p.returncode != 0:
            raise RuntimeError(p.stderr.decode())
        functions = mutate.parse_stream(p.stdout.decode(), ARGS["fixture"])
        cls.functions = {fn["name"]: fn for fn in functions}
        cls.arid = arid.Arid.load(ARGS["arid"])
        ARGS["loaded"] = (cls.source, cls.functions, cls.arid)

    def sites(self, name, operator=None, filter_arid=False,
              ops=operators.ALL, skipped=None):
        fn = self.functions[name]
        found = operators.sites_in(fn, self.source, ops, skipped)
        if filter_arid:
            if self.arid.function_reason(name):
                return []
            spans = self.arid.spans(fn, self.source)
            found = [s for s in found if not arid.overlaps(s, spans)]
        return [s for s in found if operator in (None, s.operator)]

    def pairs(self, name, operator=None, filter_arid=False, ops=operators.ALL):
        return [(s.before, s.replacement)
                for s in self.sites(name, operator, filter_arid, ops)]


class SitesTest(Fixture):

    def test_mutated_text_is_what_the_site_says(self):
        for name in self.functions:
            for s in self.sites(name):
                self.assertEqual(self.source[s.start:s.end], s.before, name)


class RelationalTest(Fixture):

    def test_less_than_becomes_less_or_equal(self):
        self.assertEqual(self.pairs("Relational"), [("<", "<=")])

    def test_the_site_is_the_operator_token(self):
        (site,) = self.sites("Relational")
        mutated = (self.source[:site.start] + site.replacement
                   + self.source[site.end:])
        self.assertIn("return a <= b;", mutated)

    def test_every_pair(self):
        r = operators.RelationalReplacement.REPLACEMENTS
        self.assertEqual(r, {"<": "<=", "<=": "<", ">": ">=", ">=": ">",
                             "==": "!=", "!=": "=="})


class LogicalTest(Fixture):

    def test_and_becomes_or(self):
        self.assertEqual(self.pairs("Logical"), [("&&", "||")])
        self.assertEqual(operators.LogicalReplacement.REPLACEMENTS["||"],
                         "&&")


class NegationTest(Fixture):

    def test_if_while_for_and_conditional_conditions_are_negated(self):
        self.assertEqual(
            [(s.op, s.replacement) for s in self.sites("Negations", "negate")],
            [("negate-if", "!(a)"), ("negate-while", "!(a)"),
             ("negate-for", "!(i < 3)"), ("negate-?:", "!(a)")])


class EnumSwapTest(Fixture):

    def test_found_becomes_negative(self):
        self.assertEqual(self.pairs("Swaps"),
                         [("Kind::kFound", "Kind::kNegative")])


class ConstantTest(Fixture):

    def test_a_literal_in_arithmetic_is_nudged(self):
        self.assertEqual(self.pairs("Constants", "constant"),
                         [("7", "8"), ("7", "6"), ("7", "0")])

    def test_a_literal_in_a_comparison_is_nudged(self):
        self.assertEqual(self.pairs("Negations", "constant"),
                         [("3", "4"), ("3", "2"), ("3", "0")])

    def test_a_literal_outside_conditions_and_arithmetic_is_not(self):
        self.assertEqual(self.pairs("ConstantsOutsideArithmetic"), [])

    def test_one_becomes_two_and_zero(self):
        # N - 1 and 0 coincide for 1: no duplicate.
        self.assertEqual(self.pairs("Other", "constant")[3:],
                         [("1", "2"), ("1", "0")])


class StatementDeletionTest(Fixture):

    def test_calls_assignments_and_increments_are_deleted(self):
        self.assertEqual(
            [(s.op, s.before) for s in self.sites("Statements")],
            [("delete-call End", "m.End()"),
             ("delete-statement", "a = 5"),
             ("delete-statement", "++a"),
             ("delete-call Touch", "Touch(a)"),
             ("delete-call Mark", "(void)m.Mark(a)")])
        self.assertEqual({s.replacement for s in self.sites("Statements")},
                         {"(void)0"})

    def test_a_void_call_without_braces_is_deleted(self):
        self.assertEqual(self.pairs("Unbraced", "delete-statement"),
                         [("m.End()", "(void)0")])

    def test_a_status_phase_call_used_as_a_value_becomes_ok(self):
        self.assertEqual(
            self.pairs("Marks", "delete-statement"),
            [("m.Mark(1)", "absl::OkStatus()"),
             ("BeginThing()", "absl::OkStatus()")])


class DropBranchTest(Fixture):
    """`drop-branch`: a condition that never, or always, holds."""

    OPS = operators.OPTIONAL
    QUIET = ["-Weverything", "-Werror", "-Wno-c++98-compat",
             "-Wno-c++98-compat-pedantic", "-Wno-padded"]
    # Self-contained, with prototypes, so -Weverything finds nothing in it
    # unmutated (the fixture does not build clean: it is only parsed).
    SNIPPET = """
#define PICK(x) (x)
namespace dcfs {
struct Handle { explicit operator bool() const; };
Handle OpenHandle(int a);
int NextOf(int a);
int Spread(int a);
int Spread(int a) {
  if (a < 2) {
    a = NextOf(a);
  }
  if (NextOf(a) > 2) {
    return 1;
  } else {
    return 2;
  }
}
int Early(int a);
int Early(int a) {
  if (int next = NextOf(a); next > 2) {
    return next;
  }
  if (int next = NextOf(a)) {
    return next;
  }
  if (Handle handle = OpenHandle(a)) {
    return 2;
  } else {
    return 3;
  }
}
int Cond(int a);
int Cond(int a) { return NextOf(a) ? 3 : 4; }
int Counted(int a);
int Counted(int a) {
  for (int i = 0; i < a; ++i) {
    if (NextOf(i) > 2) {
      return i;
    }
  }
  return 0;
}
int Wrapped(int a);
int Wrapped(int a) { return PICK(NextOf(a) ? 5 : 6); }
}  // namespace dcfs
"""

    def drop(self, name, skipped=None):
        return self.sites(name, "drop-branch", ops=self.OPS, skipped=skipped)

    def test_an_if_has_a_mutant_that_never_holds_and_one_that_always_does(self):
        self.assertEqual(
            [(s.op, s.before, s.replacement) for s in self.drop("Branches")],
            [("drop-branch never if", "a < b", "(a < b) && false"),
             ("drop-branch always if", "a < b", "(a < b) || true"),
             ("drop-branch never if", "NextOf(a) > 2",
              "(NextOf(a) > 2) && false"),
             ("drop-branch always if", "NextOf(a) > 2",
              "(NextOf(a) > 2) || true")])

    def test_the_condition_is_still_evaluated(self):
        # A call in X keeps its effects; a variable only X reads stays used.
        for s in self.drop("Branches"):
            self.assertIn(s.before, s.replacement)

    def test_a_conditional_operator_is_mutated_too(self):
        self.assertEqual(
            [(s.op, s.replacement) for s in self.drop("Conditional")],
            [("drop-branch never ?:", "(NextOf(a)) && false"),
             ("drop-branch always ?:", "(NextOf(a)) || true")])

    def test_an_initializer_stays_and_only_the_condition_changes(self):
        self.assertEqual(
            self.pairs("InitializedIf", "drop-branch", ops=self.OPS),
            [("next > 2", "(next > 2) && false"),
             ("next > 2", "(next > 2) || true")])

    def test_a_declared_variable_stays_and_is_the_condition_after_it(self):
        self.assertEqual(
            self.pairs("DeclaredIf", "drop-branch", ops=self.OPS),
            [("int next = NextOf(a)",
              "int next = NextOf(a); (next) && false"),
             ("int next = NextOf(a)",
              "int next = NextOf(a); (next) || true"),
             ("Handle handle = OpenHandle(a)",
              "Handle handle = OpenHandle(a); (handle) && false"),
             ("Handle handle = OpenHandle(a)",
              "Handle handle = OpenHandle(a); (handle) || true")])

    def test_a_loop_has_none(self):
        self.assertEqual(self.drop("NoLoopBranch"), [])

    def test_what_has_no_form_is_counted_and_makes_no_mutant(self):
        skipped = collections.Counter()
        self.assertEqual(self.drop("NoForm", skipped), [])
        self.assertEqual(skipped, {
            "drop-branch: if constexpr or consteval": 1,
            "drop-branch: a constant condition": 1,
            "drop-branch: a declaration and an initializer": 1})

    def test_a_macro_that_hides_an_if_is_not_touched(self):
        # RETURN_IF_ERROR: its if is spelled in the header (status-return
        # makes the mutants of its error arm).
        self.assertEqual(self.drop("FromMacro"), [])

    def test_it_is_not_in_the_default_set(self):
        self.assertNotIn("drop-branch", [op.name for op in operators.ALL])
        self.assertEqual(self.sites("Branches", "drop-branch"), [])
        self.assertEqual(
            mutate.chosen_operators(["drop-branch"]), operators.OPTIONAL)
        self.assertEqual(mutate.chosen_operators([]), operators.ALL)
        with self.assertRaises(SystemExit):
            mutate.chosen_operators(["no-such-operator"])

    def test_the_pragma_is_the_first_line_of_this_operators_mutants_only(self):
        mutated = operators.mutated_source(
            "int a;\n", "drop-branch", 4, 5, "b")
        self.assertEqual(mutated.splitlines()[0],
                         '#pragma clang diagnostic ignored '
                         '"-Wunreachable-code-aggressive"')
        self.assertEqual(mutated.splitlines()[1], "#line 1")
        self.assertEqual(mutated.splitlines()[2:], ["int b;"])
        self.assertEqual(
            operators.mutated_source("int a;\n", "negate", 4, 5, "b"),
            "int b;\n")

    def compile(self, source, directory):
        path = os.path.join(directory, "snippet.cc")
        with open(path, "w", encoding="latin-1") as f:
            f.write(source)
        return subprocess.run(
            [find_clang(), "--no-default-config", "-nostdinc", "-std=c++20",
             "-fsyntax-only", "-x", "c++"] + self.QUIET + [path],
            capture_output=True, check=False)

    def mutants_of_the_snippet(self, directory):
        path = os.path.join(directory, "snippet.cc")
        with open(path, "w", encoding="latin-1") as f:
            f.write(self.SNIPPET)
        base = [find_clang(), "--no-default-config", "-nostdinc",
                "-std=c++20"]
        p = subprocess.run(mutate.ast_dump_command(base, path),
                           capture_output=True, check=True)
        out = []
        for fn in mutate.parse_stream(p.stdout.decode(), path):
            out.extend(operators.sites_in(fn, self.SNIPPET, self.OPS))
        return out

    def test_every_mutant_builds_under_the_projects_warnings(self):
        with tempfile.TemporaryDirectory() as directory:
            base = self.compile(self.SNIPPET, directory)
            self.assertEqual(base.returncode, 0, base.stderr.decode())
            found = self.mutants_of_the_snippet(directory)
            self.assertEqual(len(found), 16)
            for s in found:
                mutated = operators.mutated_source(
                    self.SNIPPET, s.operator, s.start, s.end, s.replacement)
                p = self.compile(mutated, directory)
                self.assertEqual(p.returncode, 0, (s.op, s.before,
                                                   p.stderr.decode()))

    def test_without_the_pragma_the_dead_branch_does_not_build(self):
        # Why the pragma is there: -Wunreachable-code is an error here.
        with tempfile.TemporaryDirectory() as directory:
            (s,) = [s for s in self.mutants_of_the_snippet(directory)
                    if s.op == "drop-branch never if"
                    and s.before == "a < 2"]
            bare = (self.SNIPPET[:s.start] + s.replacement
                    + self.SNIPPET[s.end:])
            p = self.compile(bare, directory)
            self.assertNotEqual(p.returncode, 0)
            self.assertIn("unreachable-code", p.stderr.decode())


class NegativeTest(Fixture):
    """Each operator leaves alone a function it has nothing to do with."""

    def test_operators_do_not_fire_without_their_construct(self):
        none = [("Constants", "relational"), ("Constants", "logical"),
                ("Constants", "negate"), ("Constants", "enum-swap"),
                ("Relational", "logical"), ("Relational", "negate"),
                ("Relational", "enum-swap"), ("Logical", "relational"),
                ("Logical", "enum-swap"), ("Swaps", "relational"),
                ("Swaps", "negate"), ("Swaps", "logical")]
        for name, operator in none:
            self.assertEqual(self.pairs(name, operator), [], (name, operator))

    def test_a_comparison_of_a_literal_is_not_a_logical_mutant(self):
        self.assertEqual(self.pairs("Negations", "logical"), [])


class StatusReturnTest(Fixture):

    def test_an_error_return_becomes_ok(self):
        self.assertEqual(self.pairs("ErrorOut", "status-return"),
                         [('absl::InternalError("boom")', "absl::OkStatus()")])
        self.assertEqual(self.pairs("Marks", "status-return"),
                         [("status", "absl::OkStatus()")])

    def test_an_ok_return_becomes_an_error(self):
        self.assertEqual(
            self.pairs("OkOut", "status-return"),
            [("absl::OkStatus()", 'absl::InternalError("mutant")')])

    def test_a_statusor_value_becomes_an_error(self):
        self.assertEqual(
            self.pairs("ValueOut", "status-return"),
            [("a", 'absl::InternalError("mutant")')])

    def test_a_returned_status_of_a_statusor_function_is_left_alone(self):
        self.assertEqual(self.pairs("StatusOut", "status-return"), [])

    def test_a_lambda_return_is_not_the_functions(self):
        self.assertEqual(self.pairs("Inner", "status-return"), [])

    def test_other_functions_are_left_alone(self):
        self.assertEqual(self.pairs("Relational", "status-return"), [])


class ArgumentSwapTest(Fixture):

    def test_two_same_typed_arguments_swap(self):
        self.assertEqual(self.pairs("Swapping", "swap-args"),
                         [("x, y", "y, x")])

    def test_identical_arguments_and_different_types_do_not(self):
        # TwoSame(x, x) and TwoSame(x, z) (an int and a long) are skipped.
        self.assertEqual(len(self.sites("Swapping", "swap-args")), 1)


class AridTest(Fixture):

    def test_a_mutant_in_a_log_stream_is_not_generated(self):
        kept = self.pairs("Logging", filter_arid=True)
        self.assertEqual(kept, [("==", "!=")])  # the CHECK's condition only
        self.assertGreater(len(self.pairs("Logging")), len(kept))

    def test_a_check_condition_is_mutated_but_not_its_message(self):
        before = [b for b, _ in self.pairs("Logging")]
        after = [b for b, _ in self.pairs("Logging", filter_arid=True)]
        self.assertIn("!=", before)
        self.assertNotIn("!=", after)
        self.assertIn("==", after)

    def test_diagnostic_functions_have_no_mutants(self):
        for name in ("ToString", "DebugString", "AbslStringify"):
            self.assertTrue(self.pairs(name), name)
            self.assertEqual(self.pairs(name, filter_arid=True), [], name)
        self.assertTrue(self.pairs("Other", filter_arid=True))

    def test_an_error_builder_message_is_arid_but_its_return_is_not(self):
        # `return MakeBuilder() << ... << (a < 3);` (a temporary builder):
        # the message's comparison is text, the returned error is code.
        kept = self.pairs("Messages", filter_arid=True)
        self.assertEqual([p[1] for p in kept], ["absl::OkStatus()"])
        self.assertNotIn("<", [b for b, _ in kept])
        self.assertIn("<", [b for b, _ in self.pairs("Messages")])

    def test_a_multi_line_log_statement_is_arid(self):
        kept = self.pairs("LoggingMultiline", filter_arid=True)
        self.assertEqual(kept, [("a = a + 1", "(void)0"), ("1", "2"),
                                ("1", "0")])

    def test_a_macro_in_a_comment_or_string_is_not_a_log_statement(self):
        src = ('void f() {\n  // LOG(INFO) << x;\n  s = "LOG(INFO) << y";\n'
               '  a = a < b;\n  LOG(INFO) << z;\n}\n')
        a = arid.Arid.parse("macro LOG | text\n")
        spans = a.text_spans(src, {})
        self.assertEqual([src[s:e] for s, e, _ in spans], ["LOG(INFO) << z"])

    def test_nodes_of_a_header_macro_are_not_mutants(self):
        # RETURN_IF_ERROR (fixture_macros.h): the `if (!status_.ok())` and
        # `return status_` of its body spell in the header.
        found = self.sites("FromMacro")
        self.assertEqual([(s.op, s.before) for s in found],
                         [("delete-call BeginThing", "BeginThing()"),
                          ("ok->error", "absl::OkStatus()")])

    def test_no_site_lies_outside_its_function(self):
        for name, fn in self.functions.items():
            lo, hi, _ = operators.span(fn)
            for s in self.sites(name):
                self.assertTrue(lo <= s.start and s.end <= hi, (name, s))

    def test_collect_mutants_applies_the_arid_rules(self):
        fns = list(self.functions.values())
        rules = [("all", [])]
        plain = mutate.collect_mutants(fns, self.source, "f.cc", rules)
        # Overloads share a name, and may hold the same text: each mutant
        # still has an identity of its own (its key and nth), the same one
        # when only some of the functions are looked at.
        same = [dict(fn, name="Overloaded") for fn in fns]
        whole = mutate.collect_mutants(same, self.source, "f.cc", rules)
        name = lambda m: (m["key"], m["nth"])
        self.assertGreater(max(m["nth"] for m in whole), 1)
        self.assertEqual(len(whole), len({name(m) for m in whole}))
        lines = mutate.function_lines(same[-1], self.source)
        part = mutate.collect_mutants(same, self.source, "f.cc", rules,
                                      hunks=[lines])
        self.assertTrue(part)
        self.assertLessEqual(
            {(m["start"],) + name(m) for m in part},
            {(m["start"],) + name(m) for m in whole})
        pruned = mutate.collect_mutants(fns, self.source, "f.cc", rules,
                                        self.arid)
        self.assertLess(len(pruned), len(plain))
        self.assertFalse([m for m in pruned if m["function"] in (
            "ToString", "DebugString", "AbslStringify")])

    def test_every_rule_has_a_reason(self):
        with self.assertRaises(arid.AridError):
            arid.Arid.parse("macro LOG\n")
        with self.assertRaises(arid.AridError):
            arid.Arid.parse("macro LOG | \n")
        with self.assertRaises(arid.AridError):
            arid.Arid.parse("nonsense LOG | because\n")
        with open(ARGS["arid"], encoding="utf-8") as f:
            arid.Arid.parse(f.read())

    def test_regex_rules_may_hold_a_bar(self):
        a = arid.Arid.parse("function-regex ^A$|^B | why\n")
        self.assertEqual(a.function_reason("B"), "why")
        self.assertIsNone(a.function_reason("C"))


if __name__ == "__main__":
    # `$(rootpaths ...)` expands to several arguments: the first is
    # `clang_files=PATH`, the rest are bare paths of the same filegroup.
    rest = []
    ARGS["clang_files"] = []
    for arg in sys.argv[1:]:
        key, eq, value = arg.partition("=")
        if eq and key == "clang_files":
            ARGS["clang_files"].append(value)
        elif eq and key in ("fixture", "arid"):
            ARGS[key] = value
        elif "/" in arg and not arg.startswith("-"):
            ARGS["clang_files"].append(arg)
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)
