# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The GPL-no-linking resolver (docs/rules/licenses/gpl-no-linking.md).

The table (tools/licenses.json) maps a label prefix to the SPDX id of the
licence of the code the label carries, read exactly as docs/licenses.md reads
it; the longest matching prefix wins, so a repository that mixes licences is
declared per target or per file. A prefix that ends in a name character
names the target or file itself, not a longer name that begins with it
(_prefix_matches), so a permissive prefix cannot mask a GPL file. A label
that matches no prefix is undeclared and a failure. The allowed ids are our
own PolyForm-Noncommercial-1.0.0, the permissive licences and the kernel UAPI
id GPL-2.0 WITH Linux-syscall-note; every GPL, LGPL and AGPL id is forbidden
in a link input, with no ledger and no exemption (russ, 2026-12-22: the
ledger of tools/licenses_violations.txt was empty once libfuse and numactl
left the link, and went). The shipped binaries are the cc_binary rules that
are not testonly, found by a walk of the BUILD files (find_shipped_binaries);
//tools:gpl_link_test checks them against the SHIPPED_BINARIES list of
tools/BUILD.bazel. glibc is linked dynamically in what ships (F1627): a
shipped binary that takes its libc.a fails (static_glibc_problems). glibc
(LGPL-2.1-or-later), the LLVM runtime (Apache-2.0 WITH LLVM-exception) and the
Linux UAPI headers are sysroot and toolchain inputs with no Bazel label, so
they are outside the label walk; docs/licenses.md inventories them.
"""

import json
import os
import re

# The ids the walk accepts in a link input. GPL-2.0 WITH Linux-syscall-note
# is the kernel UAPI headers (docs/licenses.md): the only GPL id that is
# allowed, because the syscall note is what makes including them fine.
ALLOWED = frozenset((
    "PolyForm-Noncommercial-1.0.0",
    "MIT",
    "Apache-2.0",
    "Apache-2.0 WITH LLVM-exception",
    "ISC",
    "zlib",
    # blessing is public domain, as docs/licenses.md reads SQLite.
    "blessing",
    # SipHash: public domain, or a licence with no conditions where a work
    # cannot be given to it.
    "CC0-1.0",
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
    with it (@@r+//:lib does not name @@r+//:libtool.c, so a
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
    all BSD-2-Clause or BSD-3-Clause); GPL, LGPL and AGPL are forbidden
    except the kernel UAPI id; an id that is neither is unknown: a new table
    entry must be allowed or forbidden on purpose, not by default."""
    if spdx in ALLOWED or spdx.startswith("BSD-"):
        return "allowed"
    if spdx == "GPL-2.0 WITH Linux-syscall-note":
        return "allowed"
    if spdx.startswith(("GPL", "LGPL", "AGPL")):
        return "forbidden"
    return "unknown"


def walk(labels, decl, exempt):
    """The problem lines of a set of link-input labels.

    An empty list when clean. An undeclared label is a failure (declare
    it); a forbidden id is a failure (the GPL-no-linking rule); an unknown
    id is a failure (allow it or forbid it on purpose).
    """
    problems = []
    for label in sorted(set(labels)):
        status, value = resolve(label, decl, exempt)
        if status == "undeclared":
            problems.append(
                "%s: no licence declared in tools/licenses.json (declare "
                "it: add its prefix and SPDX id to `decl`, or to `exempt` "
                "with the reason if it carries no linked code); see "
                "docs/rules/licenses/gpl-no-linking.md" % label)
        elif status == "declared":
            verdict = classify(value)
            if verdict == "forbidden":
                problems.append(
                    "%s: %s is linked: AGPL, GPL and LGPL are not linked; "
                    "fix: drop the dependency (nothing admits one); see "
                    "docs/rules/licenses/gpl-no-linking.md"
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
    input no label names; static_glibc_problems fails each one.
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


def static_glibc_problems(static_binaries):
    """The lines that say a shipped binary links glibc statically.

    F1627 (russ, 2026-12-19): glibc ships dynamically, so a shipped
    binary whose rule asks for a fully static link (find_static_binaries)
    fails, and nothing admits it. An empty string when none does.
    """
    return "\n".join(
        "%s: links glibc statically (fully_static_link or -static takes the "
        "sysroot's libc.a, LGPL); fix: make the rule testonly, or link it "
        "dynamically" % canonical(binary) for binary in static_binaries)
