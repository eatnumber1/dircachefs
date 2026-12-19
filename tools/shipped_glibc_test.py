# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The shipped dcfs binary depends dynamically on glibc and on nothing else.

F1627 (russ, 2026-12-19): one dcfs binary ships, glibc linked dynamically
and everything else (libc++, Abseil, SQLite, ...) static. So the
binary's DT_NEEDED entries are glibc's libraries only, and the highest
GLIBC_ symbol version it requires is GLIBC_FLOOR, the oldest glibc it
runs on (the README's install section cites it). Both are read from
//dcfs:main with the toolchain's llvm-readelf.
"""

import re
import subprocess
import sys
import unittest

# The glibc floor: the highest GLIBC_ version the shipped binary requires.
# The one place it is written; README.md, "Building", cites this file.
GLIBC_FLOOR = "2.38"

# The libraries of glibc's own that the binary may name. Since glibc 2.34
# libpthread, libdl and librt are inside libc.so.6, so none is needed.
GLIBC_LIBRARIES = re.compile(
    r"libc\.so\.6|libm\.so\.6|ld-linux-[a-z0-9_-]+\.so\.[0-9]+")

ARGS = {}


def needed(dynamic_table):
    """The sonames of the (NEEDED) entries of llvm-readelf's --dynamic-table."""
    return re.findall(
        r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", dynamic_table)


def needed_problems(sonames):
    """One line per needed library that is not one of glibc's."""
    return ["%s is a dynamic dependency that is not glibc's; fix: link it "
            "statically" % soname
            for soname in sonames if not GLIBC_LIBRARIES.fullmatch(soname)]


def highest_glibc_version(dyn_syms):
    """The highest X.Y[.Z] of a name@GLIBC_X.Y[.Z] in --dyn-syms, or None."""
    versions = [tuple(int(part) for part in v.split("."))
                for v in re.findall(r"@GLIBC_([0-9]+(?:\.[0-9]+)+)", dyn_syms)]
    if not versions:
        return None
    return ".".join(str(part) for part in max(versions))


def readelf(option):
    return subprocess.run([ARGS["readelf"], option, ARGS["binary"]],
                          check=True, capture_output=True,
                          text=True).stdout


class ShippedGlibcTest(unittest.TestCase):

    def test_the_binary_needs_only_glibc_libraries(self):
        sonames = needed(readelf("--dynamic-table"))
        self.assertTrue(sonames, "the binary names no library: not dynamic")
        self.assertEqual([], needed_problems(sonames))

    def test_the_highest_glibc_version_is_the_floor(self):
        self.assertEqual(GLIBC_FLOOR,
                         highest_glibc_version(readelf("--dyn-syms")))

    def test_a_seeded_foreign_library_is_found(self):
        table = (" 0x0000000000000001 (NEEDED)  Shared library: "
                 "[libc.so.6]\n"
                 " 0x0000000000000001 (NEEDED)  Shared library: "
                 "[libfuse3.so.3]\n"
                 " 0x0000000000000001 (NEEDED)  Shared library: "
                 "[ld-linux-x86-64.so.2]\n")
        self.assertEqual(
            ["libfuse3.so.3 is a dynamic dependency that is not glibc's; "
             "fix: link it statically"],
            needed_problems(needed(table)))

    def test_a_seeded_newer_version_is_the_highest(self):
        syms = ("1: 0 FUNC GLOBAL DEFAULT UND read@GLIBC_2.2.5 (2)\n"
                "2: 0 FUNC GLOBAL DEFAULT UND a@GLIBC_2.38 (3)\n"
                "3: 0 FUNC GLOBAL DEFAULT UND b@GLIBC_2.4 (4)\n"
                "4: 0 FUNC GLOBAL DEFAULT UND c@GLIBC_2.100 (5)\n")
        self.assertEqual("2.100", highest_glibc_version(syms))
        self.assertIsNone(highest_glibc_version("1: 0 FUNC x\n"))


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("readelf", "binary"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
