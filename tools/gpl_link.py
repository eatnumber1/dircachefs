# SPDX-License-Identifier: MIT
"""The GPL-no-linking resolver (docs/rules/licenses/gpl-no-linking.md).

The table (tools/licenses.json) maps a label prefix to the SPDX id of the
licence of the code the label carries, read exactly as docs/licenses.md reads
it; the longest matching prefix wins, so a repository that mixes licences is
declared per target or per file. A prefix that ends in a name character
names the target or file itself, not a longer name that begins with it
(_prefix_matches), so a permissive prefix cannot mask a GPL file. A label
that matches no prefix is undeclared and a failure. The allowed ids are the
permissive licences plus LGPL-2.1 and the kernel UAPI id GPL-2.0 WITH
Linux-syscall-note; every other GPL and AGPL id is forbidden in a link input.
The shipped binaries are the
cc_binary rules that are not testonly, found by a walk of the BUILD files
(find_shipped_binaries); //tools:gpl_link_test checks them against the
SHIPPED_BINARIES list of tools/BUILD.bazel. glibc (LGPL-2.1-or-later), the
LLVM runtime (Apache-2.0 WITH LLVM-exception) and the Linux UAPI headers are
sysroot and toolchain inputs with no Bazel label, so they are outside the
label walk; docs/licenses.md inventories them.
"""

import json
import os
import re

# The ids the walk accepts in a link input. GPL-2.0 WITH Linux-syscall-note
# is the kernel UAPI headers (docs/licenses.md): the only GPL id that is
# allowed, because the syscall note is what makes including them fine.
# blessing is public domain, as docs/licenses.md reads SQLite.
# LGPL-2.0-only is libfuse's test/test_signals.c, whose header grants "GNU
# LGPLv2" (docs/licenses.md): linkable like the rest of the LGPL set.
ALLOWED = frozenset((
    "PolyForm-Noncommercial-1.0.0",
    "MIT",
    "Apache-2.0",
    "Apache-2.0 WITH LLVM-exception",
    "ISC",
    "zlib",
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


def walk(labels, decl, exempt):
    """The problem lines of a set of link-input labels: an empty list when
    clean. An undeclared label is a failure (declare it); a forbidden id is
    a failure (the GPL-no-linking rule); an unknown id is a failure (allow
    it or forbid it on purpose)."""
    problems = []
    for label in sorted(set(labels)):
        status, value = resolve(label, decl, exempt)
        if status == "undeclared":
            problems.append(
                "%s: no licence declared in tools/licenses.json "
                "(declare it)" % label)
        elif status == "declared":
            verdict = classify(value)
            if verdict == "forbidden":
                problems.append(
                    "%s: %s is linked: GPL and AGPL code is never linked "
                    "(docs/rules/licenses/gpl-no-linking.md)"
                    % (label, value))
            elif verdict == "unknown":
                problems.append(
                    "%s: %s is not in the allowed set of tools/gpl_link.py "
                    "(allow it or forbid it on purpose)" % (label, value))
    return problems


def _cc_binary_rules(text):
    """The (name, testonly) pairs of the cc_binary rules of a BUILD file's
    text: a rule starts at a line of its own `cc_binary(` and ends at a line
    of its own `)` (buildifier's layout, which the buildozer gate keeps), so
    a name or a testonly in a comment or a string does not count; testonly
    is True when the body sets testonly to True or 1."""
    rules = []
    name = None
    testonly = False
    in_rule = False
    for line in text.splitlines():
        if in_rule:
            if line == ")":
                rules.append((name, testonly))
                in_rule = False
                continue
            match = re.match(r'\s+name = "([^"]+)",\s*$', line)
            if match:
                name = match.group(1)
            if re.match(r"\s+testonly = (?:1|True),\s*$", line):
                testonly = True
        elif line == "cc_binary(":
            in_rule = True
            name = None
            testonly = False
    return rules


def find_shipped_binaries(root):
    """The labels of the cc_binary rules that are not testonly, walking the
    BUILD files of the tree (the shipped binaries, F419): //tools:gpl_link_test
    checks them against the SHIPPED_BINARIES list of tools/BUILD.bazel, so a
    new shipped binary is walked without an edit to the list going unnoticed.
    bazel-* and dot directories are skipped, as Bazel's own package discovery
    does (build outputs and non-packages, not source)."""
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
            for rule_name, testonly in _cc_binary_rules(text):
                if not testonly:
                    shipped.append(
                        canonical("//%s:%s" % (package, rule_name)))
    return sorted(shipped)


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
