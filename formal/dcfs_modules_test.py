# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Structural check of the ten-module dcfs.tla chain (step 12.26, section 4.3).

Checks that:
1. The chain is the ten modules in order, ending at `dcfs`, with unique file
   basenames.
2. Each module's header names the module, its single EXTENDS line names only
   its predecessor (`dcfs_base` names `Naturals, FiniteSets, Sequences, TLC`),
   and it closes with a `====` line.
3. Every Bazel source list (`formal/BUILD.bazel`, `tools/mutation/BUILD.bazel`,
   the evaluated `dcfs_consumers_query`, and `formal/trace.bzl`) carry the
   whole ten-module chain rather than a single `dcfs.tla` or a
   partial subset. The validator stages the files that trace.bzl names (the
   same chain), so it holds no list of its own.
4. Every _tlc_test lists, in `srcs`, each module its spec EXTENDS or
   INSTANCEs, through the whole closure, so that Bazel's rdeps of a changed
   module finds every test to rerun (the history gate's formal stage).
"""

import ast
import os
import re
import sys
import unittest
import xml.etree.ElementTree as ET

OURS = "PolyForm-Noncommercial-1.0.0"  # docs/licenses.md

CHAIN = (
    "dcfs_base",
    "dcfs_ns_reads",
    "dcfs_phase1",
    "dcfs_ns_mutations",
    "dcfs_sync",
    "dcfs_interrupt",
    "dcfs_atime",
    "dcfs_borndirty",
    "dcfs_steps",
    "dcfs",
)
CHAIN_FILES = tuple(f"{m}.tla" for m in CHAIN)
CHAIN_LABELS = tuple(f"//formal:{f}" for f in CHAIN_FILES)
BASE_EXTENDS = ("Naturals", "FiniteSets", "Sequences", "TLC")

HEADER_RE = re.compile(r"^-{4,}\s*MODULE\s+([A-Za-z0-9_]+)\s*-{4,}\s*$")
FOOTER_RE = re.compile(r"^={4,}\s*$")
EXTENDS_RE = re.compile(r"(?m)^\s*EXTENDS\s+([^\n]+)$")

ARGS = {}


def strip_tla(text):
    """Return `text` with TLA+ comments and string literals replaced by spaces,
    preserving newlines."""
    out = []
    i, n = 0, len(text)
    depth = 0
    while i < n:
        c = text[i]
        if depth > 0:
            if text.startswith("(*", i):
                depth += 1
                i += 2
            elif text.startswith("*)", i):
                depth -= 1
                i += 2
            else:
                out.append("\n" if c == "\n" else " ")
                i += 1
            continue
        if text.startswith("(*", i):
            depth = 1
            i += 2
            continue
        if text.startswith("\\*", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
            continue
        if c == '"':
            j = text.find('"', i + 1)
            i = n if j < 0 else j + 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def check_chain_modules(files_by_name):
    """Return a list of structural problems in the ten TLA+ modules."""
    problems = []
    if CHAIN[-1] != "dcfs":
        problems.append(f"last module in CHAIN is {CHAIN[-1]!r}, want 'dcfs'")
    if len(set(CHAIN_FILES)) != len(CHAIN_FILES):
        problems.append("module basenames in CHAIN are not unique")

    for idx, mod in enumerate(CHAIN):
        fname = f"{mod}.tla"
        if fname not in files_by_name:
            problems.append(f"missing module file formal/{fname}")
            continue
        raw = files_by_name[fname]
        lines = raw.splitlines()
        non_comment = [
            ln for ln in lines if ln.strip() and not ln.strip().startswith("\\*")
        ]
        if not non_comment:
            problems.append(f"formal/{fname}: empty module")
            continue
        m_head = HEADER_RE.match(non_comment[0])
        if not m_head:
            problems.append(
                f"formal/{fname}: first non-comment line is not a MODULE header"
            )
        elif m_head.group(1) != mod:
            problems.append(
                f"formal/{fname}: MODULE header names {m_head.group(1)!r}, "
                f"want {mod!r}"
            )
        if not FOOTER_RE.match(non_comment[-1]):
            problems.append(
                f"formal/{fname}: last line is not a closing '====' bar"
            )

        stripped = strip_tla(raw)
        ext_matches = EXTENDS_RE.findall(stripped)
        if len(ext_matches) != 1:
            problems.append(
                f"formal/{fname}: found {len(ext_matches)} EXTENDS lines, "
                "want 1"
            )
            continue
        got_ext = tuple(
            part.strip() for part in ext_matches[0].split(",") if part.strip()
        )
        want_ext = BASE_EXTENDS if idx == 0 else (CHAIN[idx - 1],)
        if got_ext != want_ext:
            problems.append(
                f"formal/{fname}: EXTENDS {got_ext}, want {want_ext}"
            )
    return problems


def _literal_string_list(node):
    if not isinstance(node, (ast.List, ast.Tuple)):
        return None
    items = []
    for elt in node.elts:
        if not isinstance(elt, ast.Constant) or not isinstance(elt.value, str):
            return None
        items.append(elt.value)
    return tuple(items)


def check_build_ast(build_text):
    """Check that formal/BUILD.bazel defines DCFS_MODULES as the ten modules
    and never names a bare dcfs*.tla string literal outside DCFS_MODULES."""
    problems = []
    tree = ast.parse(build_text, filename="formal/BUILD.bazel")
    dcfs_modules_node = None
    for stmt in tree.body:
        if isinstance(stmt, ast.Assign):
            for target in stmt.targets:
                if isinstance(target, ast.Name) and target.id == "DCFS_MODULES":
                    dcfs_modules_node = stmt.value
                    vals = _literal_string_list(stmt.value)
                    if vals != CHAIN_FILES:
                        problems.append(
                            f"formal/BUILD.bazel: DCFS_MODULES is {vals}, "
                            f"want {CHAIN_FILES}"
                        )
    if dcfs_modules_node is None:
        problems.append("formal/BUILD.bazel: missing DCFS_MODULES list")

    allowed_ids = (
        {id(elt) for elt in dcfs_modules_node.elts}
        if isinstance(dcfs_modules_node, (ast.List, ast.Tuple))
        else set()
    )
    chain_set = set(CHAIN_FILES)
    for node in ast.walk(tree):
        if isinstance(node, ast.Constant) and isinstance(node.value, str):
            if node.value in chain_set and id(node) not in allowed_ids:
                problems.append(
                    f"formal/BUILD.bazel:{node.lineno}: bare {node.value!r} "
                    "outside DCFS_MODULES; fix: use its DCFS_MODULES entry, "
                    "not the literal; see docs/rules/style/tla-conventions.md"
                )
    return problems


def check_mutation_build_ast(mutation_build_text):
    """Check that tools/mutation/BUILD.bazel defines DCFS_MODULES as the ten
    //formal:dcfs*.tla labels, never names a bare dcfs*.tla string literal
    outside DCFS_MODULES, and passes DCFS_MODULES to tla_operators_test's
    `args` and `data`."""
    problems = []
    tree = ast.parse(mutation_build_text, filename="tools/mutation/BUILD.bazel")
    dcfs_modules_node = None
    found_tla_ops_test = False
    for stmt in tree.body:
        if isinstance(stmt, ast.Assign):
            for target in stmt.targets:
                if isinstance(target, ast.Name) and target.id == "DCFS_MODULES":
                    dcfs_modules_node = stmt.value
                    vals = _literal_string_list(stmt.value)
                    if vals != CHAIN_LABELS:
                        problems.append(
                            "tools/mutation/BUILD.bazel: DCFS_MODULES is "
                            f"{vals}, want {CHAIN_LABELS}"
                        )
        elif isinstance(stmt, ast.Expr) and isinstance(stmt.value, ast.Call):
            call = stmt.value
            if isinstance(call.func, ast.Name) and call.func.id == "py_test":
                kw_by_name = {
                    kw.arg: kw.value for kw in call.keywords if kw.arg
                }
                name_node = kw_by_name.get("name")
                if (
                    isinstance(name_node, ast.Constant)
                    and name_node.value == "tla_operators_test"
                ):
                    found_tla_ops_test = True
                    for attr_name in ("args", "data"):
                        node = kw_by_name.get(attr_name)
                        refs = [
                            n.id
                            for n in ast.walk(node)
                            if isinstance(n, ast.Name)
                        ] if node is not None else []
                        if "DCFS_MODULES" not in refs:
                            problems.append(
                                "tools/mutation/BUILD.bazel: "
                                f"tla_operators_test.{attr_name} does not "
                                "reference DCFS_MODULES; fix: list "
                                "DCFS_MODULES in that attribute "
                                "(tools/mutation/BUILD.bazel); see "
                                "docs/rules/style/tla-conventions.md"
                            )
    if dcfs_modules_node is None:
        problems.append("tools/mutation/BUILD.bazel: missing DCFS_MODULES list")
    if not found_tla_ops_test:
        problems.append(
            "tools/mutation/BUILD.bazel: missing tla_operators_test rule"
        )

    allowed_ids = (
        {id(elt) for elt in dcfs_modules_node.elts}
        if isinstance(dcfs_modules_node, (ast.List, ast.Tuple))
        else set()
    )
    chain_set = set(CHAIN_FILES) | set(CHAIN_LABELS)
    for node in ast.walk(tree):
        if isinstance(node, ast.Constant) and isinstance(node.value, str):
            if node.value in chain_set and id(node) not in allowed_ids:
                problems.append(
                    f"tools/mutation/BUILD.bazel:{node.lineno}: bare "
                    f"{node.value!r} outside DCFS_MODULES; fix: use its "
                    "DCFS_MODULES entry, not the literal; see "
                    "docs/rules/style/tla-conventions.md"
                )
    return problems


def check_query_xml(query_xml):
    """Check that every _tlc_test in the query that includes any dcfs*.tla in
    `srcs` includes the entire ten-module chain in order, and that
    //tools/mutation:tla_operators_test carries the entire ten-module chain in
    both `data` and `args`."""
    problems = []
    root = ET.fromstring(query_xml)
    chain_set = set(CHAIN_LABELS)
    saw_mutation_test = False
    for rule in root.findall("rule"):
        rclass = rule.get("class")
        name = rule.get("name")
        if rclass == "_tlc_test":
            srcs = []
            for lst in rule.findall("list"):
                if lst.get("name") == "srcs":
                    srcs = [el.get("value") for el in lst.findall("label")]
            used = [s for s in srcs if s in chain_set]
            if used and tuple(used) != CHAIN_LABELS:
                problems.append(
                    f"{name}: srcs has dcfs modules {used}, "
                    f"want {list(CHAIN_LABELS)}"
                )
        elif name == "//tools/mutation:tla_operators_test":
            saw_mutation_test = True
            data = []
            args = []
            for lst in rule.findall("list"):
                if lst.get("name") == "data":
                    data = [el.get("value") for el in lst.findall("label")]
                elif lst.get("name") == "args":
                    args = [el.get("value") for el in lst.findall("string")]
            used_data = [s for s in data if s in chain_set]
            if tuple(used_data) != CHAIN_LABELS:
                problems.append(
                    f"{name}: data has dcfs modules {used_data}, "
                    f"want {list(CHAIN_LABELS)}"
                )
            arg_text = " ".join(args)
            used_args = [
                m
                for m in re.findall(r"//formal:[A-Za-z0-9_]+\.tla", arg_text)
                if m in chain_set
            ]
            if tuple(used_args) != CHAIN_LABELS:
                problems.append(
                    f"{name}: args has dcfs modules {used_args}, "
                    f"want {list(CHAIN_LABELS)}"
                )
    if not saw_mutation_test:
        problems.append(
            "dcfs_consumers_query: missing //tools/mutation:tla_operators_test"
        )
    return problems


def _is_attr_access(node, chain):
    """Return True if `node` is an AST attribute access matching `chain`
    (e.g. ('ctx', 'files', '_dcfs_tla'))."""
    for attr in reversed(chain[1:]):
        if not isinstance(node, ast.Attribute) or node.attr != attr:
            return False
        node = node.value
    return isinstance(node, ast.Name) and node.id == chain[0]


def _expr_has_dcfs_files(node, tainted_files):
    """Return True if `node` evaluates to a file list containing
    `ctx.files._dcfs_tla`."""
    if node is None:
        return False
    if _is_attr_access(node, ("ctx", "files", "_dcfs_tla")):
        return True
    if isinstance(node, ast.Name):
        return node.id in tainted_files
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        return _expr_has_dcfs_files(
            node.left, tainted_files
        ) or _expr_has_dcfs_files(node.right, tainted_files)
    return False


def _expr_has_dcfs_runfiles(node, tainted_files, tainted_runfiles):
    """Return True if `node` evaluates to a runfiles object containing
    `ctx.files._dcfs_tla`."""
    if node is None:
        return False
    if isinstance(node, ast.Name):
        return node.id in tainted_runfiles
    if isinstance(node, ast.Call):
        if _is_attr_access(node.func, ("ctx", "runfiles")):
            for kw in node.keywords:
                if kw.arg in ("files", "transitive_files") and (
                    _expr_has_dcfs_files(kw.value, tainted_files)
                ):
                    return True
        if isinstance(node.func, ast.Attribute) and node.func.attr == "merge":
            if _expr_has_dcfs_runfiles(
                node.func.value, tainted_files, tainted_runfiles
            ):
                return True
            if any(
                _expr_has_dcfs_runfiles(arg, tainted_files, tainted_runfiles)
                for arg in node.args
            ):
                return True
    return False


def _impl_passes_dcfs_tla(fn):
    """Return True if rule implementation `fn` passes `ctx.files._dcfs_tla`
    into returned `DefaultInfo(runfiles=...)` through top-level statements."""
    tainted_files = set()
    tainted_runfiles = set()
    passed = False
    for stmt in fn.body:
        if isinstance(stmt, ast.Assign) and len(stmt.targets) == 1:
            target = stmt.targets[0]
            if isinstance(target, ast.Name):
                if _expr_has_dcfs_files(stmt.value, tainted_files):
                    tainted_files.add(target.id)
                else:
                    tainted_files.discard(target.id)
                if _expr_has_dcfs_runfiles(
                    stmt.value, tainted_files, tainted_runfiles
                ):
                    tainted_runfiles.add(target.id)
                else:
                    tainted_runfiles.discard(target.id)
        elif (
            isinstance(stmt, ast.AugAssign)
            and isinstance(stmt.op, ast.Add)
            and isinstance(stmt.target, ast.Name)
        ):
            if _expr_has_dcfs_files(stmt.value, tainted_files):
                tainted_files.add(stmt.target.id)
        elif isinstance(stmt, ast.Return) and stmt.value is not None:
            ret_elts = (
                stmt.value.elts
                if isinstance(stmt.value, (ast.List, ast.Tuple))
                else [stmt.value]
            )
            for elt in ret_elts:
                if (
                    isinstance(elt, ast.Call)
                    and isinstance(elt.func, ast.Name)
                    and elt.func.id == "DefaultInfo"
                ):
                    for kw in elt.keywords:
                        if kw.arg == "runfiles" and (
                            _expr_has_dcfs_runfiles(
                                kw.value, tainted_files, tainted_runfiles
                            )
                        ):
                            passed = True
            break
    return passed


def check_trace_bzl(trace_bzl_text):
    """Check that formal/trace.bzl defines DCFS_TLA_FILES with all ten labels,
    that both _tla_trace_test and _tla_trace_log_test set _dcfs_tla's default
    to the ten-module list, and that both rule implementations pass
    ctx.files._dcfs_tla to DefaultInfo runfiles."""
    problems = []
    tree = ast.parse(trace_bzl_text, filename="formal/trace.bzl")
    constants = {}
    rule_calls = {}
    impl_defs = {}
    for stmt in tree.body:
        if isinstance(stmt, ast.Assign):
            for target in stmt.targets:
                if isinstance(target, ast.Name):
                    vals = _literal_string_list(stmt.value)
                    if vals is not None:
                        constants[target.id] = vals
                    if (
                        isinstance(stmt.value, ast.Call)
                        and isinstance(stmt.value.func, ast.Name)
                        and stmt.value.func.id == "rule"
                    ):
                        rule_calls[target.id] = stmt.value
        elif isinstance(stmt, ast.FunctionDef):
            impl_defs[stmt.name] = stmt

    if "DCFS_TLA_FILES" not in constants:
        problems.append("formal/trace.bzl: missing DCFS_TLA_FILES list")
    elif constants["DCFS_TLA_FILES"] != CHAIN_LABELS:
        problems.append(
            f"formal/trace.bzl: DCFS_TLA_FILES is "
            f"{constants['DCFS_TLA_FILES']}, want {CHAIN_LABELS}"
        )

    for rule_name in ("_tla_trace_test", "_tla_trace_log_test"):
        if rule_name not in rule_calls:
            problems.append(f"formal/trace.bzl: missing {rule_name} rule")
            continue
        call = rule_calls[rule_name]
        attrs_node = None
        for kw in call.keywords:
            if kw.arg == "attrs" and isinstance(kw.value, ast.Dict):
                attrs_node = kw.value
        if attrs_node is None:
            problems.append(f"formal/trace.bzl: {rule_name} missing attrs dict")
            continue
        dcfs_attr = None
        for k, v in zip(attrs_node.keys, attrs_node.values):
            if isinstance(k, ast.Constant) and k.value == "_dcfs_tla":
                dcfs_attr = v
        if dcfs_attr is None or not isinstance(dcfs_attr, ast.Call):
            problems.append(
                f"formal/trace.bzl: {rule_name} missing _dcfs_tla attribute"
            )
            continue
        if not _is_attr_access(dcfs_attr.func, ("attr", "label_list")):
            problems.append(
                f"formal/trace.bzl: {rule_name}._dcfs_tla is not "
                "attr.label_list"
            )
            continue
        default_node = None
        for kw in dcfs_attr.keywords:
            if kw.arg == "default":
                default_node = kw.value
        if default_node is None:
            problems.append(
                f"formal/trace.bzl: {rule_name}._dcfs_tla missing default"
            )
            continue
        if isinstance(default_node, ast.Name):
            resolved = constants.get(default_node.id)
        else:
            resolved = _literal_string_list(default_node)
        if resolved != CHAIN_LABELS:
            problems.append(
                f"formal/trace.bzl: {rule_name}._dcfs_tla default resolves "
                f"to {resolved}, want {CHAIN_LABELS}"
            )

    for impl_name in ("_tla_trace_test_impl", "_tla_trace_log_test_impl"):
        if impl_name not in impl_defs:
            problems.append(f"formal/trace.bzl: missing {impl_name}")
            continue
        fn = impl_defs[impl_name]
        if not _impl_passes_dcfs_tla(fn):
            problems.append(
                f"formal/trace.bzl: {impl_name} does not pass "
                "ctx.files._dcfs_tla to DefaultInfo runfiles"
            )
    for node in ast.walk(tree):
        if _is_attr_access(node, ("ctx", "file", "_dcfs_tla")):
            problems.append(
                "formal/trace.bzl: still uses singular ctx.file._dcfs_tla"
            )
    return problems


INSTANCE_RE = re.compile(r"\bINSTANCE\s+([A-Za-z0-9_]+)")


EXTENDS_LIST_RE = re.compile(
    r"\bEXTENDS\s+([A-Za-z0-9_]+(?:\s*,\s*[A-Za-z0-9_]+)*)"
)


def module_dependencies(text):
    """The modules `text` EXTENDS or INSTANCEs, in order, outside comments. An
    EXTENDS list may go on across lines: after a comma, before one, or from
    a line of its own."""
    stripped = strip_tla(text)
    names = []
    for match in EXTENDS_LIST_RE.finditer(stripped):
        names += [n.strip() for n in match.group(1).split(",")]
    names += INSTANCE_RE.findall(stripped)
    return [n for n in names if n]


def module_of(label):
    """The module a label of a .tla file names: //formal:known_bugs/x.tla is
    `x`."""
    return os.path.basename(label.rpartition(":")[2])[: -len(".tla")]


def check_tlc_closure(query_xml, modules):
    """Every _tlc_test lists, as `spec` or in `srcs`, every module of the tree
    that its spec reaches through EXTENDS and INSTANCE (the standard modules
    are not in `modules`). The history gate reruns the tests Bazel's rdeps of
    a changed module finds, so a module left out is a test that would not
    rerun. `modules` maps a module name to its text."""
    problems = []
    for rule in ET.fromstring(query_xml).findall("rule"):
        if rule.get("class") != "_tlc_test":
            continue
        listed = set()
        for el in rule.findall("label"):
            listed.add(el.get("value"))
        for lst in rule.findall("list"):
            if lst.get("name") == "srcs":
                listed.update(el.get("value") for el in lst.findall("label"))
        have = {
            module_of(v)
            for v in listed
            if v.endswith(".tla")
        }
        spec = next(
            (
                module_of(el.get("value"))
                for el in rule.findall("label")
                if el.get("name") == "spec"
            ),
            None,
        )
        if spec is None or spec not in modules:
            problems.append(
                f"{rule.get('name')}: its spec {spec!r} is not a module of "
                "the tree, so its modules cannot be checked; fix: name a "
                ".tla file of formal/ as the spec"
            )
            continue
        seen = set()
        todo = [spec] if spec else []
        while todo:
            name = todo.pop()
            for dep in module_dependencies(modules.get(name, "")):
                if dep in modules and dep not in seen:
                    seen.add(dep)
                    todo.append(dep)
        missing = sorted(seen - have)
        if missing:
            problems.append(
                f"{rule.get('name')}: srcs lacks {missing}, which its spec "
                "EXTENDS or INSTANCEs; fix: list them in srcs, so that a "
                "change to one reruns this test"
            )
    return problems


CFG_KEYWORDS = {
    "CONSTANTS": "CONSTANTS",
    "CONSTANT": "CONSTANTS",
    "INVARIANTS": "INVARIANTS",
    "INVARIANT": "INVARIANTS",
    "PROPERTIES": "PROPERTIES",
    "PROPERTY": "PROPERTIES",
    "VIEW": "VIEW",
    "SYMMETRY": "SYMMETRY",
    "CONSTRAINTS": "CONSTRAINT",
    "CONSTRAINT": "CONSTRAINT",
    "ACTION_CONSTRAINTS": "ACTION_CONSTRAINT",
    "ACTION_CONSTRAINT": "ACTION_CONSTRAINT",
    "SPECIFICATION": "SPECIFICATION",
    "INIT": "INIT",
    "NEXT": "NEXT",
    "CHECK_DEADLOCK": "CHECK_DEADLOCK",
    "ALIAS": "ALIAS",
    "POSTCONDITION": "POSTCONDITION",
}
CFG_TOKEN_RE = re.compile(r'"[^"]*"|<-|=|[^\s="<]+|<')
CFG_ENTRY_RE = re.compile(r"^\w+$")
CFG_UNKNOWN_KEYWORD_RE = re.compile(r"^[A-Z][A-Z_]{3,}$")
# What a run is expected to print besides its configuration's checks: a run
# with another expectation checks something else.
OUTCOME_ATTRS = ("expect_violation", "expect_deadlock", "tlc_args",
                 "expect_output")
SUBSUMED_KNOWN = "tools/subsumed_tlc_known.txt"
UNNAMED_KNOWN = "tools/model_code_ops_unnamed.txt"


def parse_cfg(text):
    """A TLC configuration as a dict: `constants` (name to operator and
    value), `invariants` and `properties` (sets of names), `view` (a tuple,
    empty with no VIEW) and `other` (every other keyword to its sorted
    names). Tokens are as TLC reads them: whitespace and the comments of TLA+
    separate them, a keyword starts a section wherever it stands, and a
    string is one token. Raises ValueError on an unknown keyword at the start
    of a line."""
    text = re.sub(r"\(\*.*?\*\)", "", text, flags=re.S)
    cfg = {"constants": {}, "invariants": set(), "properties": set(),
           "view": (), "other": {}}
    tokens = []
    for raw in text.splitlines():
        line = re.sub(r"\\\*.*", "", raw)
        for number, token in enumerate(CFG_TOKEN_RE.findall(line)):
            tokens.append((token, number == 0))
    sections = {}
    section = None
    for token, first in tokens:
        if token in CFG_KEYWORDS:
            section = CFG_KEYWORDS[token]
            sections.setdefault(section, [])
        elif first and CFG_UNKNOWN_KEYWORD_RE.match(token):
            raise ValueError(f"unknown configuration keyword {token}")
        elif section:
            sections[section].append(token)
    for section, words in sections.items():
        if section == "CONSTANTS":
            i = 0
            while i < len(words):
                if (i + 1 >= len(words) or words[i + 1] not in ("=", "<-")
                        or not CFG_ENTRY_RE.match(words[i])):
                    raise ValueError(f"unreadable CONSTANTS near {words[i]}")
                j = i + 2
                while j < len(words) and not (
                    j + 1 < len(words) and words[j + 1] in ("=", "<-")
                    and CFG_ENTRY_RE.match(words[j])
                ):
                    j += 1
                cfg["constants"][words[i]] = (words[i + 1],
                                              " ".join(words[i + 2:j]))
                i = j
        elif section == "INVARIANTS":
            cfg["invariants"].update(words)
        elif section == "PROPERTIES":
            cfg["properties"].update(words)
        elif section == "VIEW":
            cfg["view"] = tuple(sorted(set(words)))
        else:
            cfg["other"][section] = tuple(sorted(set(words)))
    return cfg


def cfg_subsumes(big, small, exact=False):
    """Whether a run of `big` checks every state and transition, and every
    invariant and property, that a run of `small` does: the same constants,
    constraints and symmetry, no fewer invariants and properties, and no VIEW
    (which merges states) or the same one. Different VIEWs and SYMMETRYs are
    not compared. With `exact`, the invariants, properties and VIEW must be
    equal: a run that expects a failure passes on any one check that
    fails."""
    if exact:
        same = (big["invariants"] == small["invariants"]
                and big["properties"] == small["properties"]
                and big["view"] == small["view"])
    else:
        same = (small["invariants"] <= big["invariants"]
                and small["properties"] <= big["properties"]
                and (not big["view"] or big["view"] == small["view"]))
    return (same and big["constants"] == small["constants"]
            and big["other"] == small["other"])


def _outcome(rule):
    """What a _tlc_test expects of TLC, as its query XML says: the
    attributes of OUTCOME_ATTRS, and the committed coverage report."""
    out = {}
    for el in rule:
        name = el.get("name")
        if name in OUTCOME_ATTRS or name == "coverage":
            out[name] = (
                el.get("value"),
                tuple(c.get("value") for c in el),
            )
    return out


def _expects_failure(rule):
    out = _outcome(rule)
    return bool(
        out.get("expect_violation", ("",))[0]
        or out.get("expect_deadlock", ("",))[0] == "true"
    )


def _workers(rule):
    """The workers of a run: its own, else its resource class's."""
    attrs = {el.get("name"): el.get("value") for el in rule}
    return attrs.get("workers") or attrs.get("resources")


def subsumed_pairs(query_xml, cfgs):
    """The pairs (A, B) of _tlc_test targets where B's run checks all that
    A's does (cfg_subsumes), as (pairs, problems). Both run the same spec
    over the same .tla files and expect the same outcome and coverage
    report. Without a VIEW on B the number of workers does not matter (TLC
    explores the same states); with one it must be equal, since a VIEW keeps
    the first state it meets of those it merges, and which that is depends
    on the workers. A run that expects a failure is subsumed only by one with
    the same checks and VIEW. `cfgs` maps a config label to its text, and a
    generated configuration (a genrule's label) is read through the genrule's
    output. Two runs that subsume each other make one pair, the lesser name
    first."""
    problems = []
    runs = {}
    root = ET.fromstring(query_xml)
    outputs = {
        r.get("name"): r.find("list[@name='outs']")[0].get("value")
        for r in root.findall("rule")
        if r.get("class") == "genrule"
    }
    for rule in root.findall("rule"):
        if rule.get("class") != "_tlc_test":
            continue
        name = rule.get("name")
        labels = {
            el.get("name"): el.get("value") for el in rule.findall("label")
        }
        srcs = {
            el.get("value")
            for lst in rule.findall("list")
            if lst.get("name") == "srcs"
            for el in lst.findall("label")
            if el.get("value").endswith(".tla")
        }
        config = outputs.get(labels.get("config"), labels.get("config"))
        text = cfgs.get(config)
        if text is None:
            problems.append(f"{name}: its config {config} was not found "
                            "among the model files")
            continue
        try:
            cfg = parse_cfg(text)
        except ValueError as e:
            problems.append(f"{name}: {e}; fix: teach parse_cfg of "
                            "formal/dcfs_modules_test.py the keyword")
            continue
        key = (labels.get("spec"), frozenset(srcs),
               tuple(sorted(_outcome(rule).items())))
        runs[name] = (key, cfg, _workers(rule), _expects_failure(rule))
    pairs = []

    def subsumes(big, small):
        (key_b, cfg_b, workers_b, fails), (key_s, cfg_s, workers_s, _) = (
            runs[big], runs[small])
        if key_b != key_s or not cfg_subsumes(cfg_b, cfg_s, fails):
            return False
        return not cfg_b["view"] or workers_b == workers_s

    for a in sorted(runs):
        for b in sorted(runs):
            if a == b or not subsumes(b, a):
                continue
            if subsumes(a, b) and a > b:
                continue
            pairs.append((a, b))
    return pairs, problems


def check_subsumed_known(pairs, known_text):
    """A pair not in the list `known_text` is a problem, and so is a row of
    the list that is not a pair now, one that is not two labels, and a row
    that stands twice: the list only shrinks, and a row for a run no longer
    subsumed would hide a new one."""
    problems = []
    known = set()
    for line in known_text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        row = tuple(line.split())
        if len(row) != 2:
            problems.append(f"{SUBSUMED_KNOWN}: the row `{line}` is not "
                            "two test labels; fix: write `TEST SUBSUMER`")
        elif row in known:
            problems.append(f"{SUBSUMED_KNOWN}: the row `{line}` stands "
                            "twice; fix: delete one")
        else:
            known.add(row)
    for a, b in pairs:
        if (a, b) not in known:
            problems.append(
                f"{a} is subsumed by {b}: same spec, constants and "
                f"constraints; {b}'s invariants and properties include "
                f"{a}'s; {b} has no VIEW or the same one. Fix: delete {a} "
                f"(a Weakens line names {b}), or list the pair as a row "
                f"`{a} {b}` of {SUBSUMED_KNOWN} with a Grows line"
            )
    for row in sorted(known - set(pairs)):
        problems.append(
            f"{SUBSUMED_KNOWN}: the row `{' '.join(row)}` is no longer "
            "subsumed; fix: delete the row"
        )
    return problems


def read_text(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


EPOCH_PROPERTY = "EpochSnapshotCurrent"


def missing_epoch_property(cfgs):
    """A problem for each configuration (`cfgs`, label to text) with a VIEW
    that does not check EPOCH_PROPERTY: every view of the dcfs.tla model
    forgets D's epoch and the slots' snapshots of it (formal/MC.tla,
    EpochView), and that property is what makes it sound. Not a known bug's:
    its model is not the code's, and its test fails if the view hides the
    bug."""
    problems = []
    for label in sorted(cfgs):
        if "known_bugs/" in label:
            continue
        cfg = parse_cfg(cfgs[label])
        if cfg["view"] and EPOCH_PROPERTY not in cfg["properties"]:
            problems.append(
                f"{label} has a VIEW and does not check {EPOCH_PROPERTY}; "
                f"fix: add {EPOCH_PROPERTY} to its PROPERTIES; see "
                "formal/MC.tla, EpochView"
            )
    return problems


class RealChainTest(unittest.TestCase):
    """The repository's formal/ directory satisfies section 4.3 and 4.5."""

    def test_ten_module_chain_and_source_lists(self):
        files_by_name = {}
        for path in ARGS["files"].split():
            base = os.path.basename(path)
            if os.path.dirname(path).endswith("formal") and base.endswith(
                ".tla"
            ):
                files_by_name[base] = read_text(path)
        problems = (
            check_chain_modules(files_by_name)
            + check_build_ast(read_text(ARGS["build"]))
            + check_mutation_build_ast(read_text(ARGS["mutation_build"]))
            + check_query_xml(read_text(ARGS["query"]))
            + check_trace_bzl(read_text(ARGS["trace_bzl"]))
        )
        self.assertEqual(problems, [])


class TlcClosureTest(unittest.TestCase):
    """A model's targets list every module it needs, so that Bazel's rdeps of
    a module is exactly the tests to rerun (tools/history_gate_main.cc, the
    formal stage)."""

    MODULES = {
        "Top": "---- MODULE Top ----\nEXTENDS Mid, TLC\n====\n",
        "Mid": "---- MODULE Mid ----\nEXTENDS Base\n====\n",
        "Base": "---- MODULE Base ----\nEXTENDS Naturals\n====\n",
        "Side": "---- MODULE Side ----\nI == INSTANCE Base\n====\n",
        "Uses": "---- MODULE Uses ----\nEXTENDS Side\n====\n",
        "Wide": "---- MODULE Wide ----\nEXTENDS Mid,\n    Base2, TLC\n====\n",
        "Base2": "---- MODULE Base2 ----\nEXTENDS Naturals\n====\n",
        "Alone": "---- MODULE Alone ----\nEXTENDS\n    Mid, Base2\n====\n",
        "Lead": "---- MODULE Lead ----\nEXTENDS Mid\n  , Base2\n====\n",
    }

    @staticmethod
    def xml(spec, srcs, name="//formal:x_test"):
        labels = "".join(f'<label value="//formal:{s}.tla"/>' for s in srcs)
        return (
            f'<query><rule class="_tlc_test" name="{name}">'
            f'<label name="spec" value="//formal:{spec}.tla"/>'
            f'<list name="srcs">{labels}</list></rule></query>'
        )

    def test_a_target_with_its_whole_closure_passes(self):
        xml = self.xml("Top", ["Mid", "Base"])
        self.assertEqual(check_tlc_closure(xml, self.MODULES), [])

    def test_a_module_missing_from_srcs_fails_naming_it(self):
        problems = check_tlc_closure(self.xml("Top", ["Mid"]), self.MODULES)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("//formal:x_test", problems[0])
        self.assertIn("Base", problems[0])
        self.assertIn("srcs", problems[0])

    def test_an_instanced_module_is_part_of_the_closure(self):
        problems = check_tlc_closure(self.xml("Uses", ["Side"]), self.MODULES)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("Base", problems[0])

    def test_an_extends_list_that_goes_on_a_line_is_read_whole(self):
        problems = check_tlc_closure(
            self.xml("Wide", ["Mid", "Base"]), self.MODULES
        )
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("Base2", problems[0])

    def test_extends_alone_on_its_line_and_a_leading_comma_are_read(self):
        for spec in ("Alone", "Lead"):
            problems = check_tlc_closure(
                self.xml(spec, ["Mid", "Base"]), self.MODULES
            )
            self.assertEqual(len(problems), 1, (spec, problems))
            self.assertIn("Base2", problems[0])

    def test_a_target_with_no_spec_or_an_unknown_one_fails(self):
        no_spec = (
            '<query><rule class="_tlc_test" name="//formal:x_test">'
            "</rule></query>"
        )
        self.assertEqual(len(check_tlc_closure(no_spec, self.MODULES)), 1)
        unknown = self.xml("Nowhere", [])
        problems = check_tlc_closure(unknown, self.MODULES)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("Nowhere", problems[0])

    def test_the_real_targets_pass(self):
        modules = {}
        for path in ARGS["files"].split():
            if path.endswith(".tla"):
                name = os.path.basename(path)[: -len(".tla")]
                self.assertNotIn(name, modules, path)
                modules[name] = read_text(path)
        query = read_text(ARGS["query"])
        self.assertGreater(
            query.count('class="_tlc_test"'), 0, "no target was checked"
        )
        self.assertEqual(check_tlc_closure(query, modules), [])


CFG_BASE = """\\* a comment
SPECIFICATION Spec
CONSTANTS
    Names = {"a"}
    Mode = "seq"
INVARIANTS
    TypeOK
    Safe
PROPERTIES
    Live
"""


class SubsumedTlcTest(unittest.TestCase):
    """A target whose run checks nothing another target's does not is
    flagged (F4016): a test may be deleted when its Weakens line shows what
    subsumes it, and this finds the candidates."""

    PAIR = [("//formal:a_test", "//formal:b_test")]

    @staticmethod
    def xml(targets):
        """`targets` maps a name to (config label, extra attributes)."""
        out = []
        for name, (config, extra) in targets.items():
            out.append(
                f'<rule class="_tlc_test" name="//formal:{name}">'
                '<label name="spec" value="//formal:MC.tla"/>'
                f'<label name="config" value="//formal:{config}"/>'
                '<list name="srcs"><label value="//formal:MC.tla"/>'
                '<label value="//formal:dcfs.tla"/></list>'
                f"{extra}</rule>"
            )
        return "<query>" + "".join(out) + "</query>"

    def found(self, a_cfg, b_cfg, a_extra="", b_extra=""):
        xml = self.xml(
            {
                "a_test": ("a.cfg", a_extra),
                "b_test": ("b.cfg", b_extra),
            }
        )
        cfgs = {"//formal:a.cfg": a_cfg, "//formal:b.cfg": b_cfg}
        return subsumed_pairs(xml, cfgs)

    def test_the_larger_run_with_no_view_subsumes_the_viewed_one(self):
        small = CFG_BASE + "VIEW V\n"
        self.assertEqual(self.found(small, CFG_BASE), (self.PAIR, []))

    def test_more_invariants_and_properties_still_subsume(self):
        big = CFG_BASE.replace("Safe", "Safe\n    Extra").replace(
            "Live", "Live\n    Extra2"
        )
        small = CFG_BASE + "VIEW V\n"
        self.assertEqual(self.found(small, big), (self.PAIR, []))

    def test_the_same_view_is_subsumed_but_not_a_different_one(self):
        big = CFG_BASE.replace("Safe", "Safe\n    Extra")
        self.assertEqual(
            self.found(CFG_BASE + "VIEW V\n", big + "VIEW V\n"),
            (self.PAIR, []),
        )
        self.assertEqual(
            self.found(CFG_BASE + "VIEW V\n", big + "VIEW W\n"), ([], [])
        )

    def test_a_view_on_the_larger_run_only_is_not_flagged(self):
        pairs, _ = self.found(CFG_BASE, CFG_BASE + "VIEW V\n")
        self.assertEqual(pairs, [("//formal:b_test", "//formal:a_test")])

    def test_different_constants_are_not_flagged(self):
        other = CFG_BASE.replace('"seq"', '"par"')
        self.assertEqual(self.found(CFG_BASE + "VIEW V\n", other), ([], []))
        extra = CFG_BASE.replace("Mode =", "More = 1\n    Mode =")
        self.assertEqual(self.found(CFG_BASE + "VIEW V\n", extra), ([], []))

    def test_a_missing_invariant_or_property_is_not_flagged(self):
        no_safe = CFG_BASE.replace("    Safe\n", "")
        no_live = CFG_BASE.replace("PROPERTIES\n    Live\n", "")
        small = CFG_BASE + "VIEW V\n"
        self.assertEqual(self.found(small, no_safe), ([], []))
        self.assertEqual(self.found(small, no_live), ([], []))

    def test_a_different_constraint_or_symmetry_is_not_flagged(self):
        small = CFG_BASE + "VIEW V\n"
        for line in ("CONSTRAINT C\n", "ACTION_CONSTRAINT C\n",
                     "SYMMETRY S\n"):
            self.assertEqual(self.found(small, CFG_BASE + line), ([], []))
            self.assertEqual(
                self.found(small + line, CFG_BASE + line.replace(" ", " Z")),
                ([], []),
            )

    def test_a_different_expected_outcome_is_not_flagged(self):
        small = CFG_BASE + "VIEW V\n"
        bug = '<string name="expect_violation" value="Invariant X"/>'
        self.assertEqual(self.found(small, CFG_BASE, b_extra=bug), ([], []))

    def test_a_different_spec_or_module_list_is_not_flagged(self):
        xml = self.xml(
            {"a_test": ("a.cfg", ""), "b_test": ("b.cfg", "")}
        ).replace(
            '<label name="spec" value="//formal:MC.tla"/>'
            '<label name="config" value="//formal:b.cfg"/>',
            '<label name="spec" value="//formal:MC2.tla"/>'
            '<label name="config" value="//formal:b.cfg"/>',
        )
        cfgs = {"//formal:a.cfg": CFG_BASE + "VIEW V\n",
                "//formal:b.cfg": CFG_BASE}
        self.assertEqual(subsumed_pairs(xml, cfgs), ([], []))
        xml = self.xml(
            {"a_test": ("a.cfg", ""), "b_test": ("b.cfg", "")}
        ).replace('<label value="//formal:dcfs.tla"/></list>'
                  '</rule></query>', "</list></rule></query>")
        self.assertEqual(subsumed_pairs(xml, cfgs), ([], []))

    def test_identical_runs_are_one_pair_and_workers_do_not_matter(self):
        xml = self.xml({"a_test": ("a.cfg", ""), "b_test": ("b.cfg", "")})
        cfgs = {"//formal:a.cfg": CFG_BASE, "//formal:b.cfg": CFG_BASE}
        self.assertEqual(subsumed_pairs(xml, cfgs), (self.PAIR, []))
        w1 = '<int name="workers" value="1"/>'
        w4 = '<int name="workers" value="4"/>'
        self.assertEqual(
            self.found(CFG_BASE, CFG_BASE, w1, w4), (self.PAIR, [])
        )

    def test_a_missing_or_unreadable_cfg_is_a_problem(self):
        xml = self.xml({"a_test": ("a.cfg", "")})
        pairs, problems = subsumed_pairs(xml, {})
        self.assertEqual(pairs, [])
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("//formal:a_test", problems[0])
        odd = CFG_BASE + "NOVELKEYWORD x\n"
        _, problems = self.found(odd, CFG_BASE)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("NOVELKEYWORD", problems[0])

    def test_workers_must_be_equal_under_a_view(self):
        viewed = CFG_BASE + "VIEW V\n"
        w1 = '<int name="workers" value="1"/>'
        w4 = '<int name="workers" value="4"/>'
        self.assertEqual(self.found(viewed, viewed, w1, w4), ([], []))
        self.assertEqual(self.found(viewed, viewed, w1, w1), (self.PAIR, []))
        # No VIEW on B: B explores every state, whatever its workers.
        self.assertEqual(self.found(viewed, CFG_BASE, w1, w4), (self.PAIR, []))

    def test_workers_default_to_the_class_under_a_view(self):
        viewed = CFG_BASE + "VIEW V\n"
        small = '<string name="resources" value="small"/>'
        default = '<string name="resources" value="default"/>'
        self.assertEqual(
            self.found(viewed, viewed, small, default), ([], [])
        )

    def test_an_expected_failure_needs_the_same_checks_and_view(self):
        bug = '<string name="expect_violation" value="Invariant X"/>'
        generic = (
            '<string name="expect_violation" '
            'value="Temporal properties were violated"/>'
        )
        deadlock = '<boolean name="expect_deadlock" value="true"/>'
        big = CFG_BASE.replace("Live", "Live\n    Other")
        for extra in (bug, generic, deadlock):
            # A under a VIEW, B with none.
            self.assertEqual(
                self.found(CFG_BASE + "VIEW V\n", CFG_BASE, extra, extra),
                ([], []),
            )
            # B checks more than A.
            self.assertEqual(self.found(CFG_BASE, big, extra, extra), ([], []))
            # The same checks and view: a pair.
            self.assertEqual(
                self.found(CFG_BASE, CFG_BASE, extra, extra), (self.PAIR, [])
            )

    def test_other_outcome_attributes_must_be_equal(self):
        for a, b in (
            ('<list name="tlc_args"><string value="-x"/></list>', ""),
            ('<boolean name="expect_deadlock" value="true"/>', ""),
            ('<list name="expect_output"><string value="o"/></list>', ""),
            ('<list name="tlc_args"><string value="-x"/></list>',
             '<list name="tlc_args"><string value="-y"/></list>'),
        ):
            self.assertEqual(
                self.found(CFG_BASE, CFG_BASE, a, b), ([], []), (a, b)
            )

    def test_different_coverage_reports_are_not_a_pair(self):
        cov1 = '<label name="coverage" value="//formal:one.txt"/>'
        cov2 = '<label name="coverage" value="//formal:two.txt"/>'
        self.assertEqual(self.found(CFG_BASE, CFG_BASE, cov1, cov2), ([], []))
        self.assertEqual(self.found(CFG_BASE, CFG_BASE, cov1, ""), ([], []))
        self.assertEqual(
            self.found(CFG_BASE, CFG_BASE, cov1, cov1), (self.PAIR, [])
        )

    def test_a_generated_config_is_read_through_its_genrule(self):
        xml = self.xml({"a_test": ("gen_a", ""), "b_test": ("gen_b", "")})
        genrules = "".join(
            f'<rule class="genrule" name="//formal:gen_{x}">'
            f'<list name="outs"><label value="//formal:gen_{x}.cfg"/></list>'
            "</rule>"
            for x in "ab"
        )
        xml = xml.replace("</query>", genrules + "</query>")
        cfgs = {"//formal:gen_a.cfg": CFG_BASE + "VIEW V\n",
                "//formal:gen_b.cfg": CFG_BASE}
        self.assertEqual(subsumed_pairs(xml, cfgs), (self.PAIR, []))

    def test_a_space_inside_a_string_constant_matters(self):
        spaced = CFG_BASE.replace('{"a"}', '{"a b"}')
        joined = CFG_BASE.replace('{"a"}', '{"ab"}')
        self.assertNotEqual(
            parse_cfg(spaced)["constants"], parse_cfg(joined)["constants"]
        )
        self.assertEqual(
            self.found(spaced + "VIEW V\n", joined), ([], [])
        )

    def test_the_parser_tokenizes_as_tlc_does(self):
        want = parse_cfg("INVARIANTS TypeOK\nPROPERTIES Live\n")
        self.assertEqual(want["invariants"], {"TypeOK"})
        # A tab after a keyword.
        self.assertEqual(parse_cfg("INVARIANT\tTypeOK\nPROPERTY\tLive\n"), want)
        # Two keywords on one line.
        self.assertEqual(parse_cfg("INVARIANT TypeOK PROPERTY Live\n"), want)
        # An indented keyword ends the CONSTANTS section.
        got = parse_cfg("CONSTANTS\n    N = 1\n    INVARIANT TypeOK\n")
        self.assertEqual(got["invariants"], {"TypeOK"})
        self.assertEqual(got["constants"], {"N": ("=", "1")})

    def test_the_parser_reads_comments_continuations_and_arrows(self):
        got = parse_cfg(
            "(* INVARIANT Hidden\n   PROPERTY Hidden *)\n"
            "INVARIANT TypeOK \\* PROPERTY Hidden\n"
            "CONSTANT N =\n  {1,\n   2}\n  M <- Impl\n"
        )
        self.assertEqual(got["invariants"], {"TypeOK"})
        self.assertEqual(got["properties"], set())
        self.assertEqual(
            got["constants"],
            parse_cfg("CONSTANTS N = {1, 2} M <- Impl")["constants"],
        )
        self.assertEqual(got["constants"]["M"], ("<-", "Impl"))

    def test_singular_and_plural_keywords_are_one_section(self):
        for one, many in (("CONSTRAINT", "CONSTRAINTS"),
                          ("ACTION_CONSTRAINT", "ACTION_CONSTRAINTS")):
            self.assertEqual(
                parse_cfg(f"{one} C\n"), parse_cfg(f"{many} C\n")
            )
            self.assertEqual(parse_cfg(f"{one} C\n")["other"], {one: ("C",)})

    def test_a_duplicate_or_malformed_row_in_the_list_is_refused(self):
        row = "//formal:a_test //formal:b_test\n"
        problems = check_subsumed_known(self.PAIR, "# x\n" + row + row)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("twice", problems[0])
        problems = check_subsumed_known(self.PAIR, "# x\n//formal:a_test\n")
        self.assertTrue(any("two" in p for p in problems), problems)

    def test_a_pair_that_is_listed_passes(self):
        known = (
            "# known\n# shrink-only: lines\n"
            "//formal:a_test //formal:b_test\n"
        )
        self.assertEqual(check_subsumed_known(self.PAIR, known), [])

    def test_a_new_pair_is_refused_naming_both_tests(self):
        problems = check_subsumed_known(self.PAIR, "# shrink-only: lines\n")
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("//formal:a_test is subsumed by //formal:b_test",
                      problems[0])
        self.assertIn("tools/subsumed_tlc_known.txt", problems[0])

    def test_a_stale_row_is_refused(self):
        known = "# shrink-only: lines\n//formal:a_test //formal:b_test\n"
        problems = check_subsumed_known([], known)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("no longer subsumed", problems[0])
        self.assertIn("//formal:a_test //formal:b_test", problems[0])

    def test_the_real_targets_have_no_new_subsumed_run(self):
        cfgs = {}
        for path in ARGS["files"].split():
            if path.endswith(".cfg"):
                cfgs["//formal:" + path.partition("formal/")[2]] = read_text(
                    path
                )
        pairs, problems = subsumed_pairs(read_text(ARGS["runs"]), cfgs)
        for a, b in pairs:
            print(
                f"{a} is subsumed by {b}: same spec, constants and "
                "constraints; the invariants and properties of "
                f"{b} include {a}'s; {b} has no VIEW or the same one"
            )
        problems += check_subsumed_known(pairs, read_text(ARGS["subsumed"]))
        self.assertEqual(problems, [])


class EpochFoldTest(unittest.TestCase):
    """Every configuration with a VIEW checks the epoch fold's premise."""

    def test_a_view_without_the_property_is_refused(self):
        self.assertEqual(
            missing_epoch_property({
                "//formal:a.cfg": CFG_BASE + "VIEW V\n",
                "//formal:b.cfg": CFG_BASE + "    EpochSnapshotCurrent\nVIEW V\n",
                "//formal:c.cfg": CFG_BASE,
                "//formal:known_bugs/d.cfg": CFG_BASE + "VIEW V\n",
            }),
            ["//formal:a.cfg has a VIEW and does not check EpochSnapshotCurrent; "
             "fix: add EpochSnapshotCurrent to its PROPERTIES; see "
             "formal/MC.tla, EpochView"],
        )

    def test_the_real_configurations_check_it(self):
        cfgs = {}
        for path in ARGS["files"].split():
            if path.endswith(".cfg"):
                cfgs["//formal:" + path.partition("formal/")[2]] = read_text(
                    path
                )
        self.assertTrue(any(parse_cfg(t)["view"] for t in cfgs.values()))
        self.assertEqual(missing_epoch_property(cfgs), [])


CODE_OP_RE = re.compile(r"^([A-Za-z0-9_]*Code)\b[^\n=]*==", re.M)
MODELS_RE = re.compile(r"^\\\*\s*Models:\s*(\S+)\s+(\S+)\s*$")


def code_operators(tla_text):
    """The `...Code` operators defined at the start of a line of
    `tla_text`, each with the (file, function) pairs of the `\\* Models:`
    lines in the comment block directly above it, as a list of
    (operator, [(file, function), ...])."""
    lines = tla_text.splitlines()
    found = []
    for i, line in enumerate(lines):
        m = CODE_OP_RE.match(line)
        if not m:
            continue
        models = []
        j = i - 1
        while j >= 0 and lines[j].startswith("\\*"):
            mm = MODELS_RE.match(lines[j])
            if mm:
                models.append((mm.group(1), mm.group(2)))
            j -= 1
        found.append((m.group(1), models))
    return found


def defines_function(source, name):
    """True when `source` has a definition of `name`: a line that starts at
    column 0 (the repo's style puts a definition's name there or after its
    return type) with `Class::Method(` (a qualified `name`) or `Name(`,
    not a `return`, a statement or an assignment. A call site, indented
    or after `=`, is not one; not a C++ parser."""
    pattern = (r"^(?!return\b)(?:[A-Za-z_][^\n;=(]*[\s*&])?"
               + re.escape(name) + r"\s*\(")
    return re.search(pattern, source, re.M) is not None


def check_code_models(tlas, sources, unnamed_text):
    """Problems with the `...Code` operators of the models `tlas` (path to
    text): one that names no dcfs function and is not a row of
    `unnamed_text` (tools/model_code_ops_unnamed.txt), one whose named file
    or function is not in `sources` (path to text), and a row of the list
    that is stale, malformed or repeated."""
    problems = []
    unnamed = set()
    for line in unnamed_text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        if not re.fullmatch(r"\S+\.tla:\w+", line):
            problems.append(f"{UNNAMED_KNOWN}: the row `{line}` is not "
                            "FILE:OPERATOR; fix: write "
                            "`formal/FILE.tla:OPERATOR`")
        elif line in unnamed:
            problems.append(f"{UNNAMED_KNOWN}: the row `{line}` stands "
                            "twice; fix: delete one")
        else:
            unnamed.add(line)
    seen = set()
    for path in sorted(tlas):
        for op, models in code_operators(tlas[path]):
            key = f"{path}:{op}"
            seen.add(key)
            if not models:
                if key not in unnamed:
                    problems.append(
                        f"{key} names no function: it models a step of "
                        "dcfs; fix: add a comment line directly above it, "
                        "`\\* Models: dcfs/FILE.cc Class::Method`, or list "
                        f"`{key}` in {UNNAMED_KNOWN} with a Grows line"
                    )
                continue
            if key in unnamed:
                problems.append(
                    f"{UNNAMED_KNOWN}: the row `{key}` names a function "
                    "now; fix: delete the row"
                )
            for file, func in models:
                if file not in sources:
                    problems.append(
                        f"{key} models {func} in {file}, which is not a "
                        "dcfs source file; fix: correct the path in its "
                        "`\\* Models:` line"
                    )
                elif not defines_function(sources[file], func):
                    problems.append(
                        f"{key} models {func}, which {file} does not "
                        "define (renamed?); fix: correct the name in its "
                        "`\\* Models:` line"
                    )
    for key in sorted(unnamed - seen):
        problems.append(
            f"{UNNAMED_KNOWN}: the row `{key}` is no longer an operator "
            "of the models; fix: delete the row"
        )
    return problems


class UnitChecksTest(unittest.TestCase):
    """Self-checks for each structural predicate on synthetic inputs."""

    def _valid_files(self):
        out = {}
        for idx, mod in enumerate(CHAIN):
            ext = (
                ", ".join(BASE_EXTENDS)
                if idx == 0
                else CHAIN[idx - 1]
            )
            out[f"{mod}.tla"] = (
                f"\\* SPDX-License-Identifier: {OURS}\n"
                f"---- MODULE {mod} ----\n"
                f"EXTENDS {ext}\n"
                f"Op_{mod} == TRUE\n"
                f"====\n"
            )
        return out

    def test_valid_synthetic_chain_passes(self):
        self.assertEqual(check_chain_modules(self._valid_files()), [])

    def test_missing_module_fails(self):
        files = self._valid_files()
        del files["dcfs_sync.tla"]
        self.assertIn(
            "missing module file formal/dcfs_sync.tla",
            check_chain_modules(files),
        )

    def test_wrong_header_name_fails(self):
        files = self._valid_files()
        files["dcfs_sync.tla"] = files["dcfs_sync.tla"].replace(
            "MODULE dcfs_sync", "MODULE wrong"
        )
        problems = check_chain_modules(files)
        self.assertTrue(
            any("MODULE header names 'wrong'" in p for p in problems),
            problems,
        )

    def test_wrong_extends_or_extra_extends_fails(self):
        files = self._valid_files()
        files["dcfs_sync.tla"] = files["dcfs_sync.tla"].replace(
            "EXTENDS dcfs_ns_mutations", "EXTENDS dcfs_base"
        )
        problems = check_chain_modules(files)
        self.assertTrue(any("EXTENDS" in p for p in problems), problems)

        files2 = self._valid_files()
        files2["dcfs_sync.tla"] = files2["dcfs_sync.tla"].replace(
            "EXTENDS dcfs_ns_mutations",
            "EXTENDS dcfs_ns_mutations\nEXTENDS TLC",
        )
        problems2 = check_chain_modules(files2)
        self.assertTrue(
            any("found 2 EXTENDS lines" in p for p in problems2), problems2
        )

    def test_build_and_trace_checks_catch_regressions(self):
        good_build = (
            f"DCFS_MODULES = {list(CHAIN_FILES)!r}\n"
            "MODEL = ['MC.tla', 'MClitmus.tla'] + DCFS_MODULES\n"
        )
        self.assertEqual(check_build_ast(good_build), [])
        bad_build = good_build + "srcs = ['dcfs.tla']\n"
        self.assertIn(
            "formal/BUILD.bazel:3: bare 'dcfs.tla' outside DCFS_MODULES; fix: "
            "use its DCFS_MODULES entry, not the literal; see "
            "docs/rules/style/tla-conventions.md",
            check_build_ast(bad_build),
        )

        bad_xml = (
            '<query><rule class="_tlc_test" name="//formal:small_test">'
            '<list name="srcs"><label value="//formal:dcfs.tla"/></list>'
            "</rule></query>"
        )
        self.assertTrue(
            any(
                "//formal:small_test: srcs has dcfs modules "
                "['//formal:dcfs.tla']" in p
                for p in check_query_xml(bad_xml)
            )
        )
        self.assertIn(
            "formal/trace.bzl: missing DCFS_TLA_FILES list",
            check_trace_bzl("x = 1\n"),
        )

    def test_mutation_attribute_without_the_modules_says_the_whole_fix(self):
        text = (
            f"DCFS_MODULES = {list(CHAIN_LABELS)!r}\n"
            "py_test(\n    name = \"tla_operators_test\",\n"
            "    args = [],\n    data = DCFS_MODULES,\n)\n"
        )
        self.assertEqual(check_mutation_build_ast(text), [
            "tools/mutation/BUILD.bazel: tla_operators_test.args does not "
            "reference DCFS_MODULES; fix: list DCFS_MODULES in that attribute "
            "(tools/mutation/BUILD.bazel); see "
            "docs/rules/style/tla-conventions.md"])

    def test_mutation_bare_module_literal_says_the_whole_fix(self):
        text = (
            f"DCFS_MODULES = {list(CHAIN_LABELS)!r}\n"
            "py_test(\n    name = \"tla_operators_test\",\n"
            "    args = DCFS_MODULES,\n    data = DCFS_MODULES,\n)\n"
            "extra = \"//formal:dcfs.tla\"\n"
        )
        self.assertEqual(check_mutation_build_ast(text), [
            "tools/mutation/BUILD.bazel:7: bare '//formal:dcfs.tla' outside "
            "DCFS_MODULES; fix: use its DCFS_MODULES entry, not the literal; "
            "see docs/rules/style/tla-conventions.md"])

    def test_mutation_list_missing_module_fails(self):
        dropped = [m for m in CHAIN_LABELS if m != "//formal:dcfs_sync.tla"]
        labels = "".join(f'<label value="{m}"/>' for m in dropped)
        args = "".join(f'<string value="$(location {m})"/>' for m in dropped)
        bad_xml = (
            '<query><rule class="py_test" '
            'name="//tools/mutation:tla_operators_test">'
            f'<list name="data">{labels}</list>'
            f'<list name="args">{args}</list>'
            "</rule></query>"
        )
        xml_problems = check_query_xml(bad_xml)
        self.assertTrue(
            any(
                "//tools/mutation:tla_operators_test: data has dcfs modules"
                in p
                for p in xml_problems
            ),
            xml_problems,
        )
        self.assertTrue(
            any(
                "//tools/mutation:tla_operators_test: args has dcfs modules"
                in p
                for p in xml_problems
            ),
            xml_problems,
        )
        bad_mutation_build = read_text(ARGS["mutation_build"]).replace(
            '    "//formal:dcfs_sync.tla",\n', ""
        )
        build_problems = check_mutation_build_ast(bad_mutation_build)
        self.assertTrue(
            any(
                "tools/mutation/BUILD.bazel: DCFS_MODULES is" in p
                for p in build_problems
            ),
            build_problems,
        )

    def test_query_missing_mutation_target_without_small_test_fails(self):
        labels = "".join(f'<label value="{m}"/>' for m in CHAIN_LABELS)
        xml_no_small = (
            "<query>"
            '<rule class="_tlc_test" name="//formal:recovery_test">'
            f'<list name="srcs">{labels}</list></rule>'
            '<rule class="_tlc_test" name="//formal:liveness_test">'
            f'<list name="srcs">{labels}</list></rule>'
            "</query>"
        )
        self.assertIn(
            "dcfs_consumers_query: missing "
            "//tools/mutation:tla_operators_test",
            check_query_xml(xml_no_small),
        )

    def test_trace_bzl_empty_default_fails(self):
        bad_trace_bzl = read_text(ARGS["trace_bzl"]).replace(
            "default = DCFS_TLA_FILES", "default = []", 1
        )
        problems_1 = check_trace_bzl(bad_trace_bzl)
        self.assertTrue(
            any(
                "_tla_trace_test._dcfs_tla default resolves to ()" in p
                for p in problems_1
            ),
            problems_1,
        )
        bad_trace_bzl_2 = (
            read_text(ARGS["trace_bzl"])
            .replace("default = DCFS_TLA_FILES", "default = []")
            .replace("default = []", "default = DCFS_TLA_FILES", 1)
        )
        problems_2 = check_trace_bzl(bad_trace_bzl_2)
        self.assertTrue(
            any(
                "_tla_trace_log_test._dcfs_tla default resolves to ()" in p
                for p in problems_2
            ),
            problems_2,
        )

    def test_trace_bzl_dead_files_ref_fails(self):
        orig = read_text(ARGS["trace_bzl"])
        dead_1 = orig.replace(
            "def _tla_trace_test_impl(ctx):\n",
            "def _tla_trace_test_impl(ctx):\n    _ = ctx.files._dcfs_tla\n",
            1,
        ).replace(" + ctx.files._dcfs_tla", "", 1)
        self.assertIn(
            "formal/trace.bzl: _tla_trace_test_impl does not pass "
            "ctx.files._dcfs_tla to DefaultInfo runfiles",
            check_trace_bzl(dead_1),
        )

        dead_2 = (
            orig.replace(
                "def _tla_trace_log_test_impl(ctx):\n",
                "def _tla_trace_log_test_impl(ctx):\n"
                "    _ = ctx.files._dcfs_tla\n",
                1,
            )
            .replace(" + ctx.files._dcfs_tla", "")
            .replace(
                "] + ctx.files._lane_trace\n",
                "] + ctx.files._dcfs_tla + ctx.files._lane_trace\n",
                1,
            )
        )
        self.assertIn(
            "formal/trace.bzl: _tla_trace_log_test_impl does not pass "
            "ctx.files._dcfs_tla to DefaultInfo runfiles",
            check_trace_bzl(dead_2),
        )

    def test_trace_bzl_for_body_not_reached_fails(self):
        orig = read_text(ARGS["trace_bzl"])
        ret_line = (
            "    return [\n"
            "        DefaultInfo(executable = executable, "
            "runfiles = runfiles),\n"
        )
        dead_for = orig.replace(" + ctx.files._dcfs_tla", "", 1).replace(
            ret_line,
            "    for _ in []:\n"
            "        files = ctx.files._dcfs_tla\n"
            "        runfiles = ctx.runfiles(files = files)\n" + ret_line,
            1,
        )
        self.assertIn(
            "formal/trace.bzl: _tla_trace_test_impl does not pass "
            "ctx.files._dcfs_tla to DefaultInfo runfiles",
            check_trace_bzl(dead_for),
        )

    def test_trace_bzl_action_inputs_not_runfiles_fails(self):
        orig = read_text(ARGS["trace_bzl"])
        dead_action = orig.replace(" + ctx.files._dcfs_tla", "", 1).replace(
            "def _tla_trace_test_impl(ctx):\n",
            "def _tla_trace_test_impl(ctx):\n"
            "    ctx.actions.run(inputs = ctx.files._dcfs_tla)\n",
            1,
        )
        self.assertIn(
            "formal/trace.bzl: _tla_trace_test_impl does not pass "
            "ctx.files._dcfs_tla to DefaultInfo runfiles",
            check_trace_bzl(dead_action),
        )


# Bazel's timeouts, in seconds (test encyclopedia, Bazel 9.2, the pinned
# version: https://bazel.build/versions/9.2.0/reference/test-encyclopedia).
TIMEOUT_SECONDS = {"short": 60, "moderate": 300, "long": 900, "eternal": 3600}

# A listed target's timeout is at least "moderate" (300 s)
# (docs/rules/style/load-agnostic-tests.md: time is only a hang guard; the row
# docs/plan/followups/F1143.tsv), because a TLC test's verdict is its state
# count and its result. closeIdle's 300 s rests on its recorded 44.5 s
# (formal/tlc_measured.tsv), not on a multiple of it.
MINIMUM_TIMEOUT = "moderate"


def tlc_budget_problems(build_text, measured):
    """What is wrong with the timeouts and workers of the `tlc_test` targets
    in `measured`, in the text of a BUILD file.

    Args:
        build_text: the text of a BUILD file that declares `tlc_test`
            targets.
        measured: target name -> (distinct states, seconds, workers), as
            `tlc_measured.tsv` records them.

    Returns:
        A list of problems, one string each; empty when every measured
        target is a `tlc_test` with a timeout of at least MINIMUM_TIMEOUT
        and above its seconds, and names the recorded `workers`.
    """
    blocks = {}
    for m in re.finditer(r"^tlc_test\(\n(.*?)^\)\n", build_text, re.S | re.M):
        n = re.search(r'name = "([^"]+)"', m.group(1))
        if n:
            blocks[n.group(1)] = m.group(1)
    problems = []
    for name, (states, seconds, workers) in sorted(measured.items()):
        if name not in blocks:
            problems.append("%s is not a tlc_test" % name)
            continue
        t = re.search(r'timeout = "([a-z]+)"', blocks[name])
        if not t:
            problems.append("%s declares no timeout" % name)
            continue
        limit = TIMEOUT_SECONDS[t.group(1)]
        if limit < TIMEOUT_SECONDS[MINIMUM_TIMEOUT]:
            problems.append(
                "%s: timeout %s (%d s) is under %s (%d s) (recorded %.1f s, "
                "%d distinct states)"
                % (name, t.group(1), limit, MINIMUM_TIMEOUT,
                   TIMEOUT_SECONDS[MINIMUM_TIMEOUT], seconds, states)
            )
        if limit <= seconds:
            problems.append(
                "%s: timeout %s (%d s) is not above its recorded %.1f s"
                % (name, t.group(1), limit, seconds)
            )
        w = re.search(r"workers = (\d+)", blocks[name])
        if not w:
            problems.append("%s names no `workers`" % name)
        elif int(w.group(1)) != workers:
            problems.append(
                "%s: workers = %s, the table says %d"
                % (name, w.group(1), workers)
            )
    return problems


class TlcTimeoutBudgetTest(unittest.TestCase):
    """`docs/rules/style/load-agnostic-tests.md`: time is only a hang guard.
    A `tlc_test` listed in `tlc_measured.tsv` has a recorded cost, so its
    `timeout` is at least MINIMUM_TIMEOUT and above that cost, and it names
    its TLC `workers` instead of taking the class's. The distinct-state count
    in the table is the verdict's own measure; the seconds only size the
    guard."""

    @staticmethod
    def block(timeout, workers=1):
        return (
            'tlc_test(\n    name = "t",\n    workers = %d,\n'
            '    timeout = "%s",\n)\n' % (workers, timeout)
        )

    def test_a_timeout_equal_to_the_seconds_is_refused(self):
        row = {"t": (1, 900.0, 1)}
        problems = tlc_budget_problems(self.block("long"), row)
        self.assertEqual(1, len(problems))
        self.assertIn("is not above its recorded 900.0 s", problems[0])
        self.assertEqual([], tlc_budget_problems(self.block("eternal"), row))

    def test_a_short_timeout_and_missing_workers_are_refused(self):
        row = {"t": (1, 10.0, 1)}
        problems = tlc_budget_problems(self.block("short"), row)
        self.assertEqual(1, len(problems))
        self.assertIn("timeout short (60 s) is under moderate", problems[0])
        self.assertEqual([], tlc_budget_problems(self.block("moderate"), row))
        problems = tlc_budget_problems(
            'tlc_test(\n    name = "t",\n    timeout = "long",\n)\n', row
        )
        self.assertEqual(1, len(problems))
        self.assertIn("names no `workers`", problems[0])

    @staticmethod
    def measured():
        """Reads tlc_measured.tsv, the file the `measured` argument names.

        Returns:
            Target name -> (distinct states, seconds, workers), one entry per
            row; comment lines and blank lines are skipped.
        """
        rows = {}
        for line in read_text(ARGS["measured"]).splitlines():
            if line.strip() and not line.startswith("#"):
                name, states, seconds, workers, _ = line.split("\t", 4)
                rows[name] = (int(states), float(seconds), int(workers))
        return rows

    def test_each_measured_target_has_room_and_workers(self):
        measured = self.measured()
        problems = tlc_budget_problems(read_text(ARGS["build"]), measured)
        self.assertEqual([], problems)


class CodeOperatorsTest(unittest.TestCase):
    """Each model operator named `...Code` models a step of dcfs's C++ and
    says which: a comment line `\\* Models: dcfs/FILE.cc Class::Method`
    directly above it. The named file must exist and define the name; an
    operator that names none is a row of tools/model_code_ops_unnamed.txt,
    which only shrinks."""

    SOURCES = {"dcfs/a.cc": "int A::Run(int x) {\n  return x;\n}\n"}
    NAMED = "\\* Models: dcfs/a.cc A::Run\nFooCode(x) == x\n"
    UNNAMED = "\\* A comment.\nFooCode(x) == x\n"
    HEADER = "# shrink-only: lines\n"

    def check(self, tla, known=""):
        return check_code_models(
            {"formal/m.tla": tla}, self.SOURCES, self.HEADER + known
        )

    def test_an_operator_naming_an_existing_function_passes(self):
        self.assertEqual(self.check(self.NAMED), [])

    def test_a_bare_function_name_is_found_by_its_call_form(self):
        sources = {"dcfs/b.cc": "static int Helper(int x) { return x; }\n"}
        tla = "\\* Models: dcfs/b.cc Helper\nBarCode == TRUE\n"
        self.assertEqual(
            check_code_models({"formal/m.tla": tla}, sources, ""), []
        )

    def test_an_operator_naming_none_fails_with_the_fix(self):
        problems = self.check(self.UNNAMED)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("formal/m.tla:FooCode names no function", problems[0])
        self.assertIn("Models:", problems[0])
        self.assertIn(UNNAMED_KNOWN, problems[0])

    def test_a_listed_unnamed_operator_passes(self):
        self.assertEqual(
            self.check(self.UNNAMED, "formal/m.tla:FooCode\n"), []
        )

    def test_a_missing_function_fails_naming_it(self):
        tla = "\\* Models: dcfs/a.cc A::Gone\nFooCode == TRUE\n"
        problems = self.check(tla)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("formal/m.tla:FooCode", problems[0])
        self.assertIn("A::Gone", problems[0])
        self.assertIn("dcfs/a.cc", problems[0])

    def test_a_missing_file_fails_naming_it(self):
        tla = "\\* Models: dcfs/zz.cc A::Run\nFooCode == TRUE\n"
        problems = self.check(tla)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("dcfs/zz.cc", problems[0])

    def test_a_named_operator_that_is_also_listed_is_stale(self):
        problems = self.check(self.NAMED, "formal/m.tla:FooCode\n")
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("names a function now", problems[0])

    def test_a_stale_list_line_fails(self):
        problems = self.check(self.NAMED, "formal/m.tla:GoneCode\n")
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("formal/m.tla:GoneCode", problems[0])
        self.assertIn("no longer", problems[0])

    def test_a_malformed_or_repeated_list_line_fails(self):
        row = "formal/m.tla:FooCode\n"
        problems = self.check(self.UNNAMED, row + row)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("twice", problems[0])
        problems = self.check(self.UNNAMED, "FooCode\n")
        self.assertTrue(any("FILE:OPERATOR" in p for p in problems))

    def test_a_models_line_must_be_in_the_block_above(self):
        tla = "\\* Models: dcfs/a.cc A::Run\n\nFooCode == TRUE\n"
        self.assertEqual(len(self.check(tla)), 1)

    def test_several_models_lines_are_each_checked(self):
        two = ("\\* Models: dcfs/a.cc A::Run\n"
               "\\* Models: dcfs/a.cc A::%s\nFooCode == TRUE\n")
        self.assertEqual(self.check(two % "Run"), [])
        problems = self.check(two % "Gone")
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("A::Gone", problems[0])

    def test_a_call_site_is_not_a_definition(self):
        sources = {"dcfs/c.cc": "int B::Other() {\n  return Helper(1);\n}\n"
                                "void D() {\n  Helper(2);\n"
                                "  x = Q::Go(1);\n}\n"}
        for name in ("Helper", "Q::Go"):
            tla = f"\\* Models: dcfs/c.cc {name}\nBarCode == TRUE\n"
            problems = check_code_models({"formal/m.tla": tla}, sources, "")
            self.assertEqual(len(problems), 1, (name, problems))
            self.assertIn("does not define", problems[0])

    def test_a_definition_after_its_return_type_is_found(self):
        sources = {"dcfs/c.cc": "absl::Status\nQ::Go(int x) {\n}\n"
                                "static int Helper(int x) {\n}\n"}
        for name in ("Helper", "Q::Go"):
            tla = f"\\* Models: dcfs/c.cc {name}\nBarCode == TRUE\n"
            self.assertEqual(
                check_code_models({"formal/m.tla": tla}, sources, ""), []
            )

    def test_a_new_code_operator_beside_a_listed_one_is_refused(self):
        tla = self.UNNAMED + "\\* Other.\nNewCode == TRUE\n"
        problems = self.check(tla, "formal/m.tla:FooCode\n")
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("formal/m.tla:NewCode names no function", problems[0])

    def test_the_real_operators_name_functions_or_are_listed(self):
        tlas = {}
        for path in ARGS["files"].split():
            if path.endswith(".tla"):
                tlas[path] = read_text(path)
        sources = {}
        for path in ARGS["sources"].split():
            sources[path] = read_text(path)
        problems = check_code_models(
            tlas, sources, read_text(ARGS["unnamed"])
        )
        self.assertEqual(problems, [])


if __name__ == "__main__":
    argv = [sys.argv[0]]
    for arg in sys.argv[1:]:
        k, sep, v = arg.partition("=")
        if sep and k in (
            "files",
            "build",
            "mutation_build",
            "query",
            "trace_bzl",
            "measured",
            "subsumed",
            "runs",
            "sources",
            "unnamed",
        ):
            ARGS[k] = v
        else:
            argv.append(arg)
    unittest.main(argv=argv)
