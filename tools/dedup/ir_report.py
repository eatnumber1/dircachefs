# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Prints the report of duplicate function groups (the action of
ir_dups_report in ir.bzl).

    ir_report --merged MERGED.ll --sim SIM.json --out REPORT \
        --ir SOURCE=FILE.ll ...

MERGED.ll is llvm-link's module of the FILE.ll modules and SIM.json is
llvm-sim's output on it. The text depends on their contents only, not on the
order of the `--ir` arguments.
"""

import argparse

import ir_groups


def _read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--merged", required=True)
    parser.add_argument("--sim", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--ir", action="append", default=[])
    args = parser.parse_args(argv)

    files = {}
    for spec in args.ir:
        source, separator, path = spec.partition("=")
        if not separator or not source or not path:
            raise ValueError(f"--ir wants SOURCE=FILE, got {spec!r}")
        files[source] = _read(path)
    groups = ir_groups.maximal_groups(
        ir_groups.read_sim_json(_read(args.sim)))
    found = ir_groups.duplicates(_read(args.merged), files, groups)
    with open(args.out, "w", encoding="utf-8") as out:
        out.write(ir_groups.format_report(found))


if __name__ == "__main__":
    import sys
    main(sys.argv[1:])
