# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Names the file in each local function of an LLVM IR module.

    ir_localize --source dcfs/a.cc --in RAW.ll --out FILE.ll

`define internal i32 @helper(...)` becomes `@"helper [dcfs/a.cc]"`, at its
definition and at every use. Two files that both define a local `helper`
then link without a collision: llvm-link renames a colliding local function
itself, and the number it appends does not say which file a function came from
(ir_groups.py `function_files` reads the path from the name instead).
The text between `[` and `]` is the SOURCE argument.

The rewrite is textual: an `@name` anywhere in the module, a string constant
included, that names a local function of the module is renamed.
"""

import argparse
import re

_DEFINE = re.compile(r'^define\b([^@]*)@("[^"]*"|[^\s(]+)\(')
_SYMBOL = re.compile(r'@("[^"]*"|[-a-zA-Z$._][-a-zA-Z$._0-9]*)')
_LOCAL = re.compile(r"\b(?:internal|private)\b")


def _bare(name):
    return name[1:-1] if name.startswith('"') else name


def localize(ir, source):
    """`ir` with each local function renamed to `"name [source]"`."""
    local = set()
    for line in ir.splitlines():
        found = _DEFINE.match(line)
        if found and _LOCAL.search(found.group(1)):
            local.add(_bare(found.group(2)))

    def rename(match):
        name = _bare(match.group(1))
        return f'@"{name} [{source}]"' if name in local else match.group(0)

    return _SYMBOL.sub(rename, ir)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True)
    parser.add_argument("--in", dest="input", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    with open(args.input, encoding="utf-8") as f:
        text = f.read()
    with open(args.out, "w", encoding="utf-8") as out:
        out.write(localize(text, args.source))


if __name__ == "__main__":
    import sys
    main(sys.argv[1:])
