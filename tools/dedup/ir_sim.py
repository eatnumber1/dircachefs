# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Duplicate code by LLVM IR similarity: clang, then llvm-sim.

`run` compiles one C++ file to optimized IR with the pinned clang and gives
the IR to the pinned llvm-sim; `function_groups` names the functions of each
similarity group llvm-sim found.

What I read of llvm-sim (LLVM 22.1.8, llvm/tools/llvm-sim/llvm-sim.cpp, the
tag llvmorg-22.1.8; its `--help` lists only `-o <filename>` and the
positional IR file, no other flag):

- It takes one IR file (`-` is stdin) and writes JSON to `-o` (default
  stdout): an object whose keys are the group numbers "1", "2", ... and whose
  values are arrays of `{"start": N, "end": M}`, one per similar section.
- N and M number the instructions of the whole module from 1, walking the
  functions, their blocks and `instructionsWithoutDebug()` in module order.
  `end` is the number of the section's last instruction, `C.back()` in
  `exportToFile`, so a range is inclusive (`instruction_ranges` and
  `function_groups` treat it so).
  The file has no function or line in its output, so `function_groups` counts
  the instructions of each function in the printed IR to map a number back.
- It sets no similarity threshold: `main` calls
  `IRSimilarityIdentifier::findSimilarity` with its defaults.
"""

import collections
import json
import os
import re
import subprocess

Result = collections.namedtuple("Result", ["ir", "sim_json"])

# The same flags for every file, so the IR is a function of the source alone:
# no debug info (line numbers would only add noise to the similarity), value
# names discarded (the default of a release clang, spelled out so that the
# build of the compiler does not matter), no exceptions or RTTI (no landing
# pads, no typeinfo) and the target named, not the host's.
CLANG_FLAGS = [
    "--target=x86_64-unknown-linux-gnu",
    "-x", "c++", "-std=c++20", "-O2", "-g0", "-fdiscard-value-names",
    "-fno-exceptions", "-fno-rtti", "-S", "-emit-llvm",
]

_DEFINE = re.compile(r'^define\b.*?@("[^"]*"|[^\s(]+)\(')


def _run(argv, cwd=None):
    done = subprocess.run(
        argv, cwd=cwd, capture_output=True, check=False)
    if done.returncode != 0:
        raise RuntimeError(
            f"{argv[0]} exited {done.returncode}: "
            f"{done.stderr.decode(errors='replace')}")


def run(clang, llvm_sim, source, workdir):
    """Compiles `source` to IR and runs llvm-sim on it; both outputs."""
    ir_path = os.path.join(workdir, "out.ll")
    sim_path = os.path.join(workdir, "sim.json")
    # The working directory is the source's, and the source is named by its
    # base name, so the IR's source_filename does not depend on where Bazel
    # put the file.
    _run([clang] + CLANG_FLAGS +
         [os.path.basename(source), "-o", ir_path],
         cwd=os.path.dirname(source))
    _run([llvm_sim, ir_path, "-o", sim_path])
    with open(ir_path, "rb") as ir, open(sim_path, "rb") as sim:
        return Result(ir.read().decode(), sim.read().decode())


def instruction_ranges(ir):
    """{function name: (first, last)}: the numbers llvm-sim gives its
    instructions (llvm-sim.cpp: from 1, in module order).

    An instruction of the printed IR is a line indented by two spaces. The
    indented lines that are not one: a closing `]` of a switch's case list
    (the cases themselves are indented by four). A line of a function body
    at column 0 is a label or the closing brace.
    """
    ranges = {}
    number = 0
    name = None
    for line in ir.splitlines():
        match = _DEFINE.match(line)
        if match:
            name = match.group(1)
            first = number + 1
            continue
        if name is None:
            continue
        if line == "}":
            ranges[name] = (first, number)
            name = None
        elif line.startswith("  ") and not line.startswith("   "):
            body = line.strip()
            if body.startswith("]") or body.startswith(";"):
                continue
            if "@llvm.dbg." in body:
                raise ValueError(f"debug intrinsic in IR: {body}")
            number += 1
    return ranges


def function_groups(ir, sim_json):
    """The function names of each llvm-sim group, in group order.

    A group names a function once however many of its sections are in it
    (two sections of one function are a group of one name).
    """
    ranges = instruction_ranges(ir)

    def owner(position):
        for name, (first, last) in ranges.items():
            if first <= position <= last:
                return name
        raise ValueError(f"instruction {position} is in no function")

    groups = []
    found = json.loads(sim_json)
    for key in sorted(found, key=int):
        names = set()
        for section in found[key]:
            first, last = owner(section["start"]), owner(section["end"])
            if first != last:
                raise ValueError(
                    f"group {key}: a section spans {first} and {last}")
            names.add(first)
        groups.append(tuple(sorted(names)))
    return groups
