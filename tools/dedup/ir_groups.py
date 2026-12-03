# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""From llvm-sim's groups of one linked module to a report of function groups.

llvm-sim (see ir_sim.py) numbers the instructions of one module and names
sections by number. For the whole tree the modules of all files are linked
first (llvm-link, the cross-module similarity llvm-sim's header asks for), so
this module turns a number back into a function and a file:

- `read_sim_json` reads llvm-sim's output;
- `maximal_groups` drops the groups that a larger group already says;
- `function_files` says which file a function of the linked module came from;
- `duplicates` maps the sections to `file:function` and
- `format_report` prints them in an order that depends on the groups only.

Everything here is a function of its arguments (no clock, no environment, no
file order), so a report is byte-identical on every run.
"""

import bisect
import collections
import json
import re

import ir_sim

Duplicate = collections.namedtuple("Duplicate", ["size", "members"])

# ir_localize.py renames each local function `f` of a file to `"f [path]"`
# before the link, so that no two local functions collide and llvm-link
# renames none: the name says the file. (llvm-link would otherwise rename a
# collision to `f.N` with a counter of the destination module's symbol table,
# which is not the index of the defining file.)
_LOCALIZED = re.compile(r'^"(.*) \[(.*)\]"$')


def split_name(name):
    """(path, function) of a name of the linked module: the path is None for
    a name ir_localize.py did not rename."""
    found = _LOCALIZED.match(name)
    if found:
        return found.group(2), found.group(1)
    return None, name


def read_sim_json(text):
    """llvm-sim's groups as lists of inclusive (start, end) tuples, sorted,
    in the order of the group numbers."""
    found = json.loads(text)
    return [
        sorted((s["start"], s["end"]) for s in found[key])
        for key in sorted(found, key=int)
    ]


def maximal_groups(groups):
    """`groups` without the ones a larger group says already.

    A group G is dropped when another group H has, for each section of G, a
    section that contains it, and no two sections of G share one: wherever G
    repeats, H repeats, with the same count or more. A smaller group with
    more occurrences than H, or with two sections inside one section of H (a
    repeat within it), is not said by H and stays. A group that appears twice
    stays once. The groups that stay keep their order, with sorted sections.
    """
    unique = []
    seen = set()
    for group in groups:
        group = tuple(sorted(group))
        if group not in seen:
            seen.add(group)
            unique.append(group)

    flat = sorted(
        (start, end, index)
        for index, group in enumerate(unique)
        for start, end in group)
    starts = [start for start, _, _ in flat]
    longest = max((end - start for start, end, _ in flat), default=0)

    def containers(section):
        """{group index: the section of that group containing `section`}.

        The sections of one group do not overlap, so there is at most one
        per group.
        """
        start, end = section
        found = {}
        at = bisect.bisect_right(starts, start) - 1
        while at >= 0 and starts[at] >= start - longest:
            other_start, other_end, index = flat[at]
            if other_end >= end:
                found[index] = (other_start, other_end)
            at -= 1
        return found

    kept = []
    for index, group in enumerate(unique):
        per_section = [containers(section) for section in group]
        candidates = set(per_section[0]) - {index}
        for found in per_section[1:]:
            candidates &= set(found)
        dominated = any(
            len({found[other] for found in per_section}) == len(group)
            for other in candidates)
        if not dominated:
            kept.append(list(group))
    return kept


def function_files(files, names):
    """{name: path} for the function names of the linked module.

    `files` is {path: IR text of that file's module, as ir_localize.py wrote
    it}, `names` the names of the linked module's functions. A local function
    carries its path in its name (`split_name`), which the file must define.
    A function that several files define (an inline function of a header is
    linkonce_odr in each user) belongs to the first path in sorted order,
    because llvm-link keeps one definition. A name no file explains is an
    error, not a guess.
    """
    definers = collections.defaultdict(list)
    for path in sorted(files):
        for name in ir_sim.instruction_ranges(files[path]):
            definers[name].append(path)
    found = {}
    for name in names:
        path, _ = split_name(name)
        if path is not None:
            if path not in definers.get(name, ()):
                raise ValueError(f"{name}: {path} does not define it")
            found[name] = path
        elif name in definers:
            found[name] = definers[name][0]
        else:
            raise ValueError(f"{name}: no file defines it")
    return found


def duplicates(merged_ir, files, groups):
    """The groups that name two or more functions, as `Duplicate`s in the
    order of `groups`.

    `merged_ir` is the linked module llvm-sim read and `files` the modules
    that were linked (`function_files`). The size is the instruction count of
    a section (all sections of a group are as long as each other). A group
    whose sections all lie in one function repeats code within it, not
    between functions, and is left out.

    llvm-sim does not make a section cross a function: its mapper
    (IRInstructionMapper::convertToUnsignedVec in LLVM's
    llvm/lib/Analysis/IRSimilarityIdentifier.cpp) maps the instructions of
    one basic block at a time and ends each block with an illegal value that
    no candidate contains. So a section is inside one block, hence one
    function. This was recalled from that source, not re-read with the
    pinned LLVM; the ValueError is the guard if it is wrong, and
    test_a_section_across_two_functions_is_an_error covers it.
    """
    ranges = ir_sim.instruction_ranges(merged_ir)
    owners = function_files(files, ranges)
    spans = sorted(
        (first, last, name) for name, (first, last) in ranges.items())
    firsts = [first for first, _, _ in spans]

    def owner(position):
        at = bisect.bisect_right(firsts, position) - 1
        if at < 0 or position > spans[at][1]:
            raise ValueError(f"instruction {position} is in no function")
        return spans[at][2]

    found = []
    for group in groups:
        names = set()
        for start, end in group:
            first, last = owner(start), owner(end)
            if first != last:
                raise ValueError(
                    f"a section spans {first} and {last}: {start}-{end}")
            names.add(f"{owners[first]}:{split_name(first)[1]}")
        if len(names) >= 2:
            start, end = group[0]
            found.append(Duplicate(end - start + 1, tuple(sorted(names))))
    return found


def format_report(dups):
    """The groups, biggest first and then by their members, as text."""
    ordered = sorted(
        {Duplicate(d.size, tuple(sorted(d.members))) for d in dups},
        key=lambda d: (-d.size, d.members))
    count = len(ordered)
    lines = [f"{count} group{'' if count == 1 else 's'} of similar functions\n"]
    for dup in ordered:
        lines.append(f"\n{dup.size} instructions\n")
        lines.extend(f"  {member}\n" for member in dup.members)
    return "".join(lines)
