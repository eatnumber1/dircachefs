# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The banned-symbols gate over the shipped //dcfs:main (plan step 26.8)."""

import fnmatch
import sys
import unittest

import banned_symbols

# nm, objdump, deny_list, objects, binary: filled from the command line
ARGS = {}


class BannedSymbolsTest(unittest.TestCase):

    def test_shipped_binary_references_no_banned_symbol(self):
        with open(ARGS["deny_list"], encoding="utf-8") as f:
            deny_text = f.read()
        problems = banned_symbols.check(
            ARGS["nm"], ARGS["objdump"],
            banned_symbols.read_objects(ARGS["objects"]), ARGS["binary"],
            deny_text)
        self.assertEqual([], problems, "\n" + "\n".join(problems))

    def test_every_allow_line_is_used(self):
        # A stale allowance would silently permit a future reference.
        with open(ARGS["deny_list"], encoding="utf-8") as f:
            deny_text = f.read()
        used = set()
        banned_symbols.check(
            ARGS["nm"], ARGS["objdump"],
            banned_symbols.read_objects(ARGS["objects"]), ARGS["binary"],
            deny_text, used)
        _, allows = banned_symbols.parse_deny_list(deny_text)
        unused = [a for a in allows if a not in used]
        self.assertEqual(
            [], unused,
            "allow lines that match nothing; fix: delete them from "
            "tools/banned_symbols.txt")

    def test_env_allow_lines_and_approved_env_rows_match(self):
        # Every environment read the link shows is a row of
        # tools/approved_settings.txt, and every env row has a reader.
        with open(ARGS["deny_list"], encoding="utf-8") as f:
            deny_text = f.read()
        with open(ARGS["settings"], encoding="utf-8") as f:
            settings_text = f.read()
        problems = banned_symbols.env_row_problems(deny_text, settings_text)
        self.assertEqual([], problems, "\n" + "\n".join(problems))

    def test_every_unscanned_link_input_is_in_a_class(self):
        # The toolchain's archives and the shared libraries are not among
        # the scanned objects: each the binary links belongs to a class of
        # approved_settings.txt (glibc, llvm_runtime), by `input` lines.
        with open(ARGS["deny_list"], encoding="utf-8") as f:
            deny_text = f.read()
        archives = [(path.removeprefix("external/").removeprefix("../"), path) for path in ARGS["archives"]]
        linked = banned_symbols.linked_archives(
            ARGS["nm"], ARGS["readobj"], ARGS["binary"], archives)
        inputs = banned_symbols.parse_inputs(deny_text)
        self.assertEqual(
            [], banned_symbols.unclassed_inputs(linked, inputs),
            "link inputs in no class; fix: add an `input CLASS GLOB` line "
            "to tools/banned_symbols.txt, with russ's class")
        # libunwind reads LIBUNWIND_PRINT_* with getenv: covered by name.
        self.assertTrue(
            any(name.endswith("/libunwind.a") for name in linked), linked)
        used = {glob for _, glob, _ in inputs
                if any(fnmatch.fnmatchcase(n, glob) for n in linked)}
        self.assertEqual(
            [], [glob for _, glob, _ in inputs if glob not in used],
            "input lines that match no linked input; fix: delete them")


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key == "archive":
            ARGS.setdefault("archives", []).append(value)
        elif sep and key in ("nm", "objdump", "readobj", "deny_list",
                             "objects", "binary", "settings"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
