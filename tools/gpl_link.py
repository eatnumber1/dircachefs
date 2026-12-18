# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The GPL-no-linking resolver (docs/rules/licenses/gpl-no-linking.md).

The table (tools/licenses.json) maps a label prefix to the SPDX id of the
licence of the code the label carries, read exactly as docs/licenses.md reads
it; the longest matching prefix wins, so a repository that mixes licences is
declared per target or per file. A prefix that ends in a name character
names the target or file itself, not a longer name that begins with it
(_prefix_matches), so a permissive prefix cannot mask a GPL file. A label
that matches no prefix is undeclared and a failure. The allowed ids are our
own PolyForm-Noncommercial-1.0.0, the permissive licences, the LGPL ids of
ALLOWED (LGPL-2.0-only, LGPL-2.1-only and LGPL-2.1-or-later) and the kernel
UAPI id GPL-2.0 WITH Linux-syscall-note; every other GPL and AGPL id is
forbidden in a link input.
The ledger (tools/licenses_violations.txt) is the exception russ ruled on
2026-11-18: GPL and LGPL code linked statically into a shipped binary is a
violation that is listed, not failed; an unlisted one fails and a listed one
that no longer occurs fails (violations, parse_ledger, compare_ledger). The
shipped binaries are the cc_binary rules that are not testonly, found by a
walk of the BUILD files (find_shipped_binaries); //tools:gpl_link_test checks
them against the SHIPPED_BINARIES list of tools/BUILD.bazel. glibc
(LGPL-2.1-or-later), the LLVM runtime (Apache-2.0 WITH LLVM-exception) and the
Linux UAPI headers are sysroot and toolchain inputs with no Bazel label, so
they are outside the label walk; docs/licenses.md inventories them.
"""

import json
import os
import re

# The ids the walk accepts in a link input. GPL-2.0 WITH Linux-syscall-note
# is the kernel UAPI headers (docs/licenses.md): the only GPL id that
# needs no ledger row, because the syscall note is what makes including
# them fine.
# LGPL-2.0-only is libfuse's test/test_signals.c, whose header grants "GNU
# LGPLv2" (docs/licenses.md): linkable like the rest of the LGPL set.
ALLOWED = frozenset((
    "PolyForm-Noncommercial-1.0.0",
    "MIT",
    "Apache-2.0",
    "Apache-2.0 WITH LLVM-exception",
    "ISC",
    "zlib",
    # blessing is public domain, as docs/licenses.md reads SQLite.
    "blessing",
    "LGPL-2.0-only",
    "LGPL-2.1-only",
    "LGPL-2.1-or-later",
))


def canonical(label):
    """The genquery form of a label: a leading @@ (the canonical repo
    separator; @@// is not a prefix of @@repo+//... labels)."""
    return label if label.startswith("@@") else "@@" + label


def load_table(text):
    """(decl, exempt) of the table: label prefix to SPDX id and to reason."""
    table = json.loads(text)
    return table["decl"], table["exempt"]


def _prefix_matches(prefix, label):
    """Whether a table prefix names a label: the label equals the prefix or
    continues it past a separator (/ or :). A prefix that ends in a name
    character (a target or a file) does not name a longer name that begins
    with it (@@numactl+//:numa does not name @@numactl+//:numactl.c, so a
    permissive prefix cannot mask a GPL file); a prefix that ends in / names
    everything below it."""
    if not label.startswith(prefix):
        return False
    rest = label[len(prefix):]
    return not rest or prefix.endswith("/") or rest[0] in "/:"


def resolve(label, decl, exempt):
    """The licence of a label: ("exempt", reason), ("declared", spdx) or
    ("undeclared", None). The longest matching prefix of decl and exempt
    combined wins, so a per-target or per-file declaration beats the one of
    its directory or repository; a tie of equal length goes to decl, the
    safe direction (a label that is code is treated as code)."""
    label = canonical(label)
    best_prefix = None
    best_table = None
    best_value = None
    for table in (decl, exempt):
        for prefix, value in table.items():
            if _prefix_matches(prefix, label) and (
                    best_prefix is None
                    or len(prefix) > len(best_prefix)):
                best_prefix = prefix
                best_table = table
                best_value = value
    if best_prefix is None:
        return ("undeclared", None)
    if best_table is decl:
        return ("declared", best_value)
    return ("exempt", best_value)


def classify(spdx):
    """'allowed', 'forbidden' or 'unknown' for the id of a link input. The
    wildcard BSD-* is allowed (the licences docs/licenses.md inventories are
    all BSD-2-Clause or BSD-3-Clause); GPL and AGPL are forbidden except the
    kernel UAPI id; an id that is neither is unknown: a new table entry must
    be allowed or forbidden on purpose, not by default."""
    if spdx in ALLOWED or spdx.startswith("BSD-"):
        return "allowed"
    if spdx == "GPL-2.0 WITH Linux-syscall-note":
        return "allowed"
    if spdx.startswith("GPL") or spdx.startswith("AGPL"):
        return "forbidden"
    return "unknown"


def takes_ledger(spdx):
    """Whether static linking of an id is a ledger entry.

    russ, 2026-11-18: "GPL and LGPL static linking violations". The kernel
    UAPI id is allowed, and AGPL is not named by the ruling: it stays a
    failure.
    """
    return (spdx != "GPL-2.0 WITH Linux-syscall-note"
            and spdx.startswith(("GPL", "LGPL")))


def library_of(label):
    """The library a label belongs to.

    That is its repository (@@libfuse+), or @@ for a first-party label.
    """
    return canonical(label).split("//", 1)[0]


def violations(binary, labels, decl, exempt):
    """The (binary, library, spdx) set of one binary's GPL and LGPL inputs.

    The inputs are the link inputs of one shipped binary. With
    --dynamic_mode=off (.bazelrc) every cc_library of the walk is linked
    statically, so each is a violation.
    """
    found = set()
    for label in set(labels):
        status, value = resolve(label, decl, exempt)
        if status == "declared" and takes_ledger(value):
            found.add((canonical(binary), library_of(label), value))
    return found


def walk(labels, decl, exempt):
    """The problem lines of a set of link-input labels.

    An empty list when clean. An undeclared label is a failure (declare
    it); a forbidden id is a failure (the GPL-no-linking rule) unless it is
    one the ledger takes (GPL, not AGPL: violations finds those, and
    compare_ledger fails one the ledger does not list); an unknown id is a
    failure (allow it or forbid it on purpose).
    """
    problems = []
    for label in sorted(set(labels)):
        status, value = resolve(label, decl, exempt)
        if status == "undeclared":
            problems.append(
                "%s: no licence declared in tools/licenses.json "
                "(declare it)" % label)
        elif status == "declared":
            verdict = classify(value)
            if verdict == "forbidden" and takes_ledger(value):
                continue
            if verdict == "forbidden":
                problems.append(
                    "%s: %s is linked: AGPL, and GPL the ledger does not "
                    "list, is not linked "
                    "(docs/rules/licenses/gpl-no-linking.md)"
                    % (label, value))
            elif verdict == "unknown":
                problems.append(
                    "%s: %s is not in the allowed set of tools/gpl_link.py "
                    "(allow it or forbid it on purpose)" % (label, value))
    return problems


def _cc_binary_bodies(text):
    """The (name, testonly, static) triples of a BUILD file's cc_binary rules.

    A rule starts at a line of its own `cc_binary(` and
    ends at a line of its own `)` (buildifier's layout, which the buildozer
    gate keeps), so a name or a testonly in a comment or a string does not
    count; testonly is True when the body sets testonly to True or 1; static
    is True when a line of the body asks for the fully_static_link feature
    or the -static link option, which takes the sysroot's libc.a (the
    default is a dynamic libc).
    """
    rules = []
    static = False
    name = None
    testonly = False
    in_rule = False
    for line in text.splitlines():
        if in_rule:
            if line == ")":
                rules.append((name, testonly, static))
                in_rule = False
                continue
            if '"fully_static_link"' in line or '"-static"' in line:
                static = True
            match = re.match(r'\s+name = "([^"]+)",\s*$', line)
            if match:
                name = match.group(1)
            if re.match(r"\s+testonly = (?:1|True),\s*$", line):
                testonly = True
        elif line == "cc_binary(":
            in_rule = True
            name = None
            testonly = False
            static = False
    return rules


def _shipped(root, want_static):
    """The sorted labels of the non-testonly cc_binary rules under root.

    Only the static ones are listed when want_static is set. bazel-* and dot
    directories are skipped, as Bazel's own package discovery does (build
    outputs and non-packages, not source).
    """
    shipped = []
    for dirpath, dirnames, names in os.walk(root):
        dirnames[:] = [
            d for d in dirnames
            if not d.startswith("bazel-") and not d.startswith(".")
        ]
        for name in names:
            if name not in ("BUILD", "BUILD.bazel"):
                continue
            with open(os.path.join(dirpath, name), encoding="utf-8") as f:
                text = f.read()
            package = os.path.relpath(dirpath, root).replace(os.sep, "/")
            if package == ".":
                package = ""
            for rule_name, testonly, static in _cc_binary_bodies(text):
                if not testonly and (static or not want_static):
                    shipped.append(
                        canonical("//%s:%s" % (package, rule_name)))
    return sorted(shipped)


def find_static_binaries(root):
    """The shipped binaries that link fully statically.

    That is find_shipped_binaries narrowed to a rule that asks for
    fully_static_link or -static: each carries glibc's libc.a, a sysroot
    input no label names, so the ledger rows of glibc are kept current from
    this list.
    """
    return _shipped(root, True)


def find_shipped_binaries(root):
    """The labels of the cc_binary rules that are not testonly.

    They are found by walking the BUILD files of the tree (the shipped
    binaries, F419): //tools:gpl_link_test checks them against the
    SHIPPED_BINARIES list of tools/BUILD.bazel, so a new shipped binary is
    walked without an edit to the list going unnoticed (_shipped says which
    directories the walk skips).
    """
    return _shipped(root, False)


def compare_binaries(build_labels, walked_labels):
    """The lines that say the SHIPPED_BINARIES list of tools/BUILD.bazel has
    drifted from the cc_binary rules that are not testonly (the tree walk of
    find_shipped_binaries): an empty string when the two agree. The walk is
    the truth: a binary the list misses is not walked and a binary the list
    keeps that is no longer a cc_binary that is not testonly is stale."""
    build = set(build_labels)
    walked = set(walked_labels)
    problems = []
    for label in sorted(walked - build):
        problems.append(
            "%s: a shipped binary the SHIPPED_BINARIES list misses "
            "(add it)" % label)
    for label in sorted(build - walked):
        problems.append(
            "%s: in SHIPPED_BINARIES but no longer a cc_binary that is not "
            "testonly (remove it)" % label)
    return "\n".join(problems)


# The libraries the ledger lists although no label names them, each with
# its id: sysroot inputs of a static link. glibc is the only one kept
# current (compare_ledger), from the link mode of the binary's rule.
OUTSIDE_LIBRARIES = {"glibc": "LGPL-2.1-or-later"}

_LEDGER_WALKS = ("label", "outside")


def _ledger_key(fields):
    """The (binary, library, licence) a ledger row is unique by.

    compare_ledger reads two spellings of a binary as one.
    """
    return (canonical(fields[0]), fields[1], fields[2])


def parse_ledger(text):
    """(entries, problems) of the ledger file, tools/licenses_violations.txt.

    One row per line, `binary | library | licence | walk | closed by |
    reason`; blank lines and # comments are skipped. walk is `label` (found
    by the link-input walk) or `outside` (a sysroot input no label names).
    closed by is the F number of the row that removes the violation.
    """
    entries = []
    problems = []
    seen = set()
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = [f.strip() for f in line.split(" | ")]
        where = "ledger line %d" % number
        if len(fields) != 6 or not all(fields):
            problems.append(
                "%s: want `binary | library | licence | walk | closed by | "
                "reason`, got %r" % (where, line))
        elif fields[3] not in _LEDGER_WALKS:
            problems.append(
                "%s: walk is %r, want label or outside" % (where, fields[3]))
        elif not re.fullmatch(r"F[0-9]+", fields[4]):
            problems.append(
                "%s: closed by is %r, want the F number of the row that "
                "removes it" % (where, fields[4]))
        elif fields[3] == "outside" and fields[1] not in OUTSIDE_LIBRARIES:
            problems.append(
                "%s: %r is outside the label walk and no check keeps it "
                "current (only %s); fix: if a label names it, set its walk to "
                "label; if it is a sysroot library, add it to "
                "OUTSIDE_LIBRARIES in tools/gpl_link.py, which "
                "compare_ledger then keeps current for each static "
                "binary; see docs/rules/licenses/gpl-no-linking.md"
                % (where, fields[1], ", ".join(sorted(OUTSIDE_LIBRARIES))))
        elif fields[3] == "label" and fields[1] in OUTSIDE_LIBRARIES:
            problems.append(
                "%s: %s is a sysroot input no label names, so its walk is "
                "outside, not label" % (where, fields[1]))
        elif _ledger_key(fields) in seen:
            problems.append(
                "%s: (binary, library, licence) %s is listed twice; fix: "
                "delete "
                "one of the two rows in tools/licenses_violations.txt"
                % (where, " | ".join(fields[:3])))
        else:
            seen.add(_ledger_key(fields))
            entries.append(tuple(fields))
    return entries, problems


def compare_ledger(entries, found, static_binaries):
    """The lines that say the ledger and the build disagree.

    An empty string when they agree. found is the (binary, library, spdx)
    set of violations over the shipped binaries; static_binaries are the shipped
    binaries linked fully statically (find_static_binaries), each of which
    carries glibc. A violation without a row fails (add it to the ledger);
    a row without a violation fails (remove it): the rows must match the
    walk both ways.
    """
    expected = set(found)
    for binary in static_binaries:
        for library, spdx in OUTSIDE_LIBRARIES.items():
            expected.add((canonical(binary), library, spdx))
    listed = {(canonical(entry[0]),) + entry[1:3] for entry in entries}
    problems = []
    for key in sorted(expected - listed):
        problems.append(
            "%s: %s (%s) is linked statically and is not in the ledger "
            "tools/licenses_violations.txt (add it to the ledger)" % key)
    for key in sorted(listed - expected):
        problems.append(
            "%s: %s (%s) is in the ledger tools/licenses_violations.txt "
            "but no longer occurs (remove it)" % key)
    return "\n".join(problems)
