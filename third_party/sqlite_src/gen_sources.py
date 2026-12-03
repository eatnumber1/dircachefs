# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The generated sources of SQLite's test fixture, by the steps of the tree's
own main.mk (the rules named below), without make: lemon's parse.c, opcodes,
the keyword hash, the combined tclsqlite, fts5.c and the amalgamation
sqlite3.c. Run by the genrule in BUILD.sqlite_src; README.md says what it
leaves out.

Usage: gen_sources.py OUT_DIR SRC_FILE... -- GENERATED_FILE...
Environment: TOP (the tree), TCLSH, LEMON, MKSOURCEID, MKKEYWORDHASH.

Python, not shell: a build-graph tool that reads and writes text
(docs/rules/style/cpp-over-shell.md).
"""

import os
import shutil
import subprocess
import sys
import tempfile

# What autosetup's configure writes for Linux with glibc (the HAVE_ macros
# os_unix.c, date.c and func.c test); main.mk's SRC lists sqlite_cfg.h.
SQLITE_CFG_H = """\
#define HAVE_FDATASYNC 1
#define HAVE_GMTIME_R 1
#define HAVE_ISNAN 1
#define HAVE_LOCALTIME_R 1
#define HAVE_LSTAT 1
#define HAVE_MALLOC_USABLE_SIZE 1
#define HAVE_POSIX_FALLOCATE 1
#define HAVE_STRCHRNUL 1
#define HAVE_USLEEP 1
#define HAVE_UTIME 1
"""

OUTPUTS = ("sqlite3.c", "sqlite3.h", "sqlite3ext.h", "tclsqlite-ex.c",
           "opcodes.h", "parse.h", "keywordhash.h", "pragma.h", "fts5.h",
           "sqlite_cfg.h")


def split_args(argv):
    """(out, sources, generated) from `OUT SRC... -- GENERATED...`."""
    out, rest = argv[0], argv[1:]
    cut = rest.index("--")
    return out, rest[:cut], rest[cut + 1:]


def main(argv):
    out, sources, generated = split_args(argv)
    top = os.path.abspath(os.environ["TOP"])
    tclsh = os.path.abspath(os.environ["TCLSH"])
    lemon = os.path.abspath(os.environ["LEMON"])
    mksourceid = os.path.abspath(os.environ["MKSOURCEID"])
    mkkeywordhash = os.path.abspath(os.environ["MKKEYWORDHASH"])
    out = os.path.abspath(out)
    # tclsh looks for init.tcl in TCL_LIBRARY from the work directory below.
    os.environ["TCL_LIBRARY"] = os.path.abspath(os.environ["TCL_LIBRARY"])

    def tcl(script, *args, stdin=None, stdout=None):
        subprocess.run([tclsh, os.path.join(top, script), *args], check=True,
                       stdin=stdin, stdout=stdout)

    # The tools run in a work directory, as make runs them in its build
    # directory.
    with tempfile.TemporaryDirectory() as work:
        os.chdir(work)
        # main.mk: lemon copies lempar.c next to the tool; sqlite3.h runs
        # $PWD/mksourceid.
        shutil.copy(lemon, "lemon")
        shutil.copy(os.path.join(top, "tool/lempar.c"), ".")
        shutil.copy(mksourceid, "mksourceid")
        with open("sqlite_cfg.h", "w", encoding="utf-8") as f:
            f.write(SQLITE_CFG_H)

        tcl("tool/mksqlite3h.tcl", top, "-o", "sqlite3.h")
        shutil.copy(os.path.join(top, "src/parse.y"), ".")
        subprocess.run(["./lemon", "-S", "parse.y"], check=True)
        with open("opcodes.h", "wb") as dst:
            parse_h = open("parse.h", "rb").read()
            vdbe_c = open(os.path.join(top, "src/vdbe.c"), "rb").read()
            subprocess.run([tclsh, os.path.join(top, "tool/mkopcodeh.tcl")],
                           input=parse_h + vdbe_c, stdout=dst, check=True)
        with open("opcodes.c", "wb") as dst:
            tcl("tool/mkopcodec.tcl", "opcodes.h", stdout=dst)
        tcl("tool/mkpragmatab.tcl")
        with open("keywordhash.h", "wb") as dst:
            subprocess.run([mkkeywordhash], check=True, stdout=dst)
        tcl("tool/mkctimec.tcl")
        tcl("tool/mkshellc.tcl", "shell.c")
        tcl("tool/mkcombo.tcl", os.path.join(top, "ext/qrf/qrf.h"),
            os.path.join(top, "ext/qrf/qrf.c"),
            os.path.join(top, "src/tclsqlite.c"), "-o", "tclsqlite-ex.c")
        shutil.copy(os.path.join(top, "ext/fts5/fts5parse.y"), ".")
        if os.path.exists("fts5parse.h"):
            os.remove("fts5parse.h")
        subprocess.run(["./lemon", "-S", "fts5parse.y"], check=True)
        tcl("ext/fts5/tool/mkfts5c.tcl")
        shutil.copy(os.path.join(top, "ext/fts5/fts5.h"), ".")

        # main.mk: .target_source.
        os.mkdir("tsrc")
        for name in sources:
            shutil.copy(os.path.join(top, name), "tsrc")
        for name in generated:
            shutil.copy(name, "tsrc")
        for name in ("sqlite.h.in", "parse.y"):
            os.remove(os.path.join("tsrc", name))
        with open("tsrc/vdbe.c", "rb") as src, open("vdbe.new", "wb") as dst:
            tcl("tool/vdbe-compress.tcl", stdin=src, stdout=dst)
        os.replace("vdbe.new", "tsrc/vdbe.c")
        for name in ("fts5.c", "fts5.h"):
            shutil.copy(name, "tsrc")

        # main.mk: sqlite3.c (AMALGAMATION_GEN_FLAGS = --linemacros=0).
        tcl("tool/mksqlite3c.tcl", "--linemacros=0")
        shutil.copy("tsrc/sqlite3ext.h", ".")

        for name in OUTPUTS:
            shutil.copy(name, os.path.join(out, name))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
