# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The files of dcfs/ to mutate, from Bazel's build graph (the backfill).

scope.txt names files and the library that compiles each by hand. For a
one-off run over every branch of dcfs the list is not kept by hand: a new
file must be in without anybody thinking of it. It comes from the rules of
`bazel query 'kind("cc_.* rule", //bedrock/... + //dcfs/... + //fusewire/...)'`
(as streamed JSON) and from
the files git lists under bedrock/ and dcfs/:

- a file that a library or binary which is not testonly owns (`srcs` or
  `hdrs`) is shipped: it is in, with that rule as its target;
- a file owned only by tests (a `cc_test`, or a rule with `testonly`) is a
  test: it is out, and that is not a problem;
- a header is dumped with the compile command of a source that includes it
  (`includer_of` gives the fixed order);
- a file nobody owns, or a header no source includes, is a problem, named in
  the report.

The files that fail later (clang cannot parse them) are named by mutate.py
the same way.
"""

import json
import re

SHIPPED_KINDS = ("cc_library", "cc_binary")
SOURCE = re.compile(r"\.(cc|h)$")


def rules_from(text):
    """The rules of a `--output=streamed_jsonproto` query:
    [{name, kind, testonly, files}] with `files` the repository paths of the
    `srcs` and `hdrs` that are source files (a label of another repository
    or a generated one has no path here, and is not a file of dcfs/)."""
    rules = []
    for line in text.splitlines():
        if not line.strip():
            continue
        rule = json.loads(line).get("rule")
        if not rule:
            continue
        attrs = {a["name"]: a for a in rule.get("attribute", [])}
        files = []
        for name in ("srcs", "hdrs"):
            for label in attrs.get(name, {}).get("stringListValue", []):
                path = label_path(label)
                if path:
                    files.append(path)
        rules.append({
            "name": rule["name"], "kind": rule["ruleClass"],
            "testonly": bool(attrs.get("testonly", {}).get("booleanValue")),
            "files": files})
    return rules


def label_path(label):
    """`//dcfs/sub:x.cc` -> `dcfs/sub/x.cc`; None for another repository's."""
    m = re.fullmatch(r"//([^:]*):(.+)", label)
    if not m:
        return None
    package, name = m.groups()
    return package + "/" + name if package else name


def shipped(rule):
    return rule["kind"] in SHIPPED_KINDS and not rule["testonly"]


INCLUDE = re.compile(
    rb'^[ \t]*#[ \t]*include[ \t]*"((?:bedrock|dcfs|fusewire)/[^"]+)"', re.M)


def included_by(path, read, seen=None):
    """The files of dcfs/ that `path` includes, directly or through other
    headers (`read(path)` is its bytes, None for a file that is not there)."""
    seen = set() if seen is None else seen
    text = read(path)
    for name in INCLUDE.findall(text or b""):
        name = name.decode()
        if name not in seen:
            seen.add(name)
            included_by(name, read, seen)
    return seen


def includer_of(header, rules, read):
    """The source that compiles `header`, by a fixed order: the sources of
    the header's own library first, then those of every other shipped rule,
    each in rule-name order and its sources in path order; the first that
    includes the header, directly or through headers, is the one (clang
    does not compile a header alone). (rule, source) or None."""
    own = [r for r in rules if shipped(r) and header in r["files"]]
    others = [r for r in rules if shipped(r) and header not in r["files"]]
    order = sorted(own, key=lambda r: r["name"]) + sorted(
        others, key=lambda r: r["name"])
    for rule in order:
        for source in sorted(f for f in rule["files"] if f.endswith(".cc")):
            if source == header or header in included_by(source, read):
                return rule, source
    return None


def entries_for(rules, files, prefix="", read=None):
    """(entries, problems) for the files of `files` (repository paths) that
    start with `prefix`: entries `{file, target, compile_source}` in path
    order, problems `[(file, why)]`. `compile_source` is the file whose
    compile command dumps the AST: the file itself, or for a header the
    source that `includer_of` finds; `target` is the rule of that source (its
    own compile command, with its own include path) and `owner` the library
    the file belongs to."""
    owners = {}
    for rule in rules:
        for path in rule["files"]:
            owners.setdefault(path, []).append(rule)
    read = read or (lambda path: None)
    entries, problems = [], []
    for path in sorted(files):
        if not path.startswith(prefix) or not SOURCE.search(path):
            continue
        mine = owners.get(path, [])
        if not mine:
            problems.append((path, "no rule owns it (no srcs or hdrs of a "
                             "library, binary or test names it)"))
            continue
        libs = sorted((r for r in mine if shipped(r)),
                      key=lambda r: (r["kind"] != "cc_library", r["name"]))
        if not libs:
            continue  # only tests own it: a test is not mutated
        owner, compile_source = libs[0], path
        compiled_by = owner
        if path.endswith(".h"):
            found = includer_of(path, rules, read)
            if not found:
                problems.append((path, "a header of %s that no source of a "
                                 "library or binary includes" %
                                 owner["name"]))
                continue
            compiled_by, compile_source = found
        entries.append({"file": path, "target": compiled_by["name"],
                        "owner": owner["name"],
                        "compile_source": compile_source})
    return entries, problems
