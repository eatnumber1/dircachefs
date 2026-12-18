# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of the banned-symbols gate (plan steps 26.1 and 26.8).

Runs the real checker and the real deny list over a tiny program that calls
realpath(3): the gate must fail, name the symbol and its rule, an `allow`
line must silence exactly the origin and symbol it names, and one with `via`
exactly the functions it names.
"""

import fnmatch
import sys
import unittest

import banned_symbols

# nm, objdump, deny_list, objects, binary: filled from the command line
ARGS = {}


def deny_text():
    with open(ARGS["deny_list"], encoding="utf-8") as f:
        return f.read()


def run_check(text):
    return banned_symbols.check(
        ARGS["nm"], ARGS["objdump"],
        banned_symbols.read_objects(ARGS["objects"]), ARGS["binary"], text)


def fixture_origin():
    return banned_symbols.read_objects(ARGS["objects"])[0][0]


class BannedSymbolsSelfCheckTest(unittest.TestCase):

    def test_program_calling_realpath_fails_naming_symbol_and_rule(self):
        problems = run_check(deny_text())
        self.assertTrue(
            any("realpath" in p and "no paths after startup" in p
                for p in problems), problems)

    def test_a_banned_symbol_refusal_says_the_whole_fix(self):
        problems = run_check(deny_text())
        self.assertIn(
            "banned symbol realpath referenced by %s: no paths after "
            "startup; fix: remove it from our code; a use that does not "
            "break the rule (a syscalls wrapper, startup-only code, a "
            "test-only wrapper, a third-party library) takes an allow line "
            "in tools/banned_symbols.txt saying why, with a `Grows:` "
            "trailer (docs/rules/process/test-weakening.md); a crash symbol "
            "in dcfs's own code needs russ's approval (docs/style.md 1.6b)"
            % fixture_origin(), problems)

    def test_program_that_sleeps_fails_naming_the_no_timers_rule(self):
        problems = run_check(deny_text())
        self.assertTrue(
            any("symbol sleep " in p and "no timers" in p for p in problems),
            problems)

    def test_symbol_defined_in_binary_but_referenced_by_no_object_fails(self):
        problems = run_check(deny_text())
        self.assertIn(
            "banned symbol nftw64 is in the linked binary but no scanned "
            "object references it (pulled in by the C or C++ runtime): no "
            "paths after startup; fix: remove it from our code; a use that "
            "does not break the rule (a syscalls wrapper, startup-only code, "
            "a test-only wrapper, a third-party library) takes an allow line "
            "in tools/banned_symbols.txt saying why, with a `Grows:` "
            "trailer (docs/rules/process/test-weakening.md); a crash symbol "
            "in dcfs's own code needs russ's approval (docs/style.md 1.6b)",
            problems)
        allowed = run_check(deny_text() + "allow <runtime> nftw64 | test\n")
        self.assertFalse([p for p in allowed if "nftw64" in p], allowed)
        # Nothing references it, so no function can match a `via`.
        via = run_check(deny_text() + "allow <runtime> nftw64 via * | test\n")
        self.assertTrue([p for p in via if "nftw64" in p], via)

    def test_empty_deny_list_passes(self):
        # Control: the failure above comes from the deny list.
        self.assertEqual([], run_check(""))

    def test_allow_line_silences_its_origin_only(self):
        text = deny_text()
        allowed = run_check(
            text + "allow %s realpath | test\n" % fixture_origin())
        self.assertFalse([p for p in allowed if "realpath" in p], allowed)
        other = run_check(text + "allow nowhere/* realpath | test\n")
        self.assertTrue([p for p in other if "realpath" in p], other)

    def test_via_line_silences_the_functions_it_names_only(self):
        # The fixture's main calls sleep.
        text = deny_text()
        allowed = run_check(
            text + "allow %s sleep via main | test\n" % fixture_origin())
        self.assertFalse([p for p in allowed if "symbol sleep " in p], allowed)
        used = set()
        other = banned_symbols.check(
            ARGS["nm"], ARGS["objdump"],
            banned_symbols.read_objects(ARGS["objects"]), ARGS["binary"],
            text + "allow %s sleep via Other* | test\n" % fixture_origin(),
            used)
        self.assertTrue(
            [p for p in other if "symbol sleep " in p and " in main:" in p],
            other)
        self.assertFalse([a for a in used if a[1] == "sleep"], used)

    def test_via_line_does_not_silence_a_reference_from_data(self):
        # The fixture refers to usleep from a variable, in no function's code.
        allowed = run_check(
            deny_text() + "allow %s usleep via * | test\n" % fixture_origin())
        self.assertTrue(
            [p for p in allowed
             if "symbol usleep " in p and " from data (" in p],
            allowed)

    def test_via_line_does_not_silence_data_beside_code(self):
        # main calls alarm, and a variable refers to it too: the line covers
        # main's call, not the variable.
        allowed = run_check(
            deny_text() + "allow %s alarm via main | test\n" % fixture_origin())
        problems = [p for p in allowed if "symbol alarm " in p]
        self.assertTrue([p for p in problems if " from data (" in p], allowed)
        self.assertFalse([p for p in problems if " in main:" in p], allowed)

    def test_the_exit_allow_names_the_one_exit_function_not_a_longer_name(self):
        # The one intentional crash (dcfs/backing.cc, in an anonymous
        # namespace): a function whose name only starts with the same words
        # is not it, so it may not call _Exit.
        _, allows = banned_symbols.parse_deny_list(deny_text())
        vias = [via for _, symbol, via, _ in allows
                if symbol == "_ZN4dcfs8syscalls5_ExitEi" and via]
        self.assertEqual(1, len(vias), vias)
        prefix = "_ZN4dcfs12_GLOBAL__N_1"
        suffix = "ERKN4absl6StatusE"
        self.assertTrue(
            fnmatch.fnmatchcase(
                prefix + "32ExitAfterFailedCredentialRestore" + suffix,
                vias[0]), vias)
        for other in ("37ExitAfterFailedCredentialRestoreLater",
                      "38PreExitAfterFailedCredentialRestore"):
            self.assertFalse(
                fnmatch.fnmatchcase(prefix + other + suffix, vias[0]),
                (other, vias))

    def test_malformed_lines_are_rejected(self):
        for bad in ("ban realpath\n", "allow realpath | why\n", "x | y\n",
                    "allow a b via | why\n", "allow a b c d | why\n"):
            with self.assertRaises(banned_symbols.DenyListError):
                banned_symbols.parse_deny_list(bad)


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("nm", "objdump", "deny_list", "objects",
                           "binary"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
