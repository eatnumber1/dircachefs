# SPDX-License-Identifier: MIT
"""Structural check of the ten-module dcfs.tla chain (step 12.26, section 4.3).

Checks that:
1. The chain is the ten modules in order, ending at `dcfs`, with unique file
   basenames.
2. Each module's header names the module, its single EXTENDS line names only
   its predecessor (`dcfs_base` names `Naturals, FiniteSets, Sequences, TLC`),
   and it closes with a `====` line.
3. Every Bazel source list (`formal/BUILD.bazel`, `tools/mutation/BUILD.bazel`,
   the evaluated `dcfs_consumers_query`, and `formal/trace.bzl`) and
   `formal/trace_validate.sh` carry the whole ten-module chain rather than a
   single `dcfs.tla` or a partial subset.
"""

import ast
import os
import re
import shlex
import sys
import unittest
import xml.etree.ElementTree as ET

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
                    "outside DCFS_MODULES"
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
                                "reference DCFS_MODULES"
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
                    f"{node.value!r} outside DCFS_MODULES"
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


def _logical_sh_lines(text):
    """Yield comment-stripped, backslash- and quote-joined logical commands."""
    buf = []
    in_single = False
    in_double = False
    for raw in text.splitlines():
        escaped = False
        cut = len(raw)
        for i, ch in enumerate(raw):
            if escaped:
                escaped = False
                continue
            if ch == "\\" and not in_single:
                escaped = True
                continue
            if ch == "'" and not in_double:
                in_single = not in_single
            elif ch == '"' and not in_single:
                in_double = not in_double
            elif ch == "#" and not in_single and not in_double:
                if i == 0 or raw[i - 1].isspace():
                    cut = i
                    break
        clean = raw[:cut].rstrip()
        if not in_single and not in_double and clean.endswith("\\"):
            buf.append(clean[:-1] + " ")
            continue
        if in_single or in_double:
            buf.append(clean + "\n")
            continue
        buf.append(clean)
        joined = "".join(buf).strip()
        buf = []
        if joined:
            yield joined
    joined = "".join(buf).strip()
    if joined:
        yield joined


def check_trace_sh(trace_sh_text):
    """Check that formal/trace_validate.sh copies all ten modules into
    $work/tlc/ via an actual reachable top-level `cp` command."""
    problems = []
    want = tuple(f"$spec_dir/{fname}" for fname in CHAIN_FILES)
    want_set = set(want)
    cp_dcfs_runs = []
    func_depth = 0
    control_depth = 0
    for line in _logical_sh_lines(trace_sh_text):
        if func_depth > 0:
            if (
                re.match(
                    r"^(?:function\s+)?[A-Za-z_][A-Za-z0-9_]*\s*\(\s*\)\s*\{",
                    line,
                )
                or re.match(r"^function\s+[A-Za-z_][A-Za-z0-9_]*\s*\{", line)
                or line == "{"
            ):
                func_depth += 1
            if line == "}" or line.endswith("; }"):
                func_depth -= 1
            continue
        if re.match(
            r"^(?:function\s+)?[A-Za-z_][A-Za-z0-9_]*\s*\(\s*\)\s*\{", line
        ) or re.match(r"^function\s+[A-Za-z_][A-Za-z0-9_]*\s*\{", line):
            if not (line.endswith("}") and "{" in line):
                func_depth = 1
            continue
        if re.match(r"^(?:if|while|for|until|case)\b", line):
            control_depth += 1
        elif re.match(r"^(?:fi|done|esac)\b", line):
            control_depth = max(0, control_depth - 1)
        if control_depth > 0:
            continue
        if re.match(r"^(?:exit|exec|return)\b", line):
            break
        if not (line == "cp" or line.startswith("cp ")):
            continue
        try:
            tokens = shlex.split(line)
        except ValueError:
            continue
        if (
            len(tokens) >= 3
            and tokens[0] == "cp"
            and tokens[-1] == "$work/tlc/"
        ):
            srcs = tokens[1:-1]
            dcfs_srcs = tuple(
                s
                for s in srcs
                if s in want_set or (s.endswith(".tla") and "/dcfs" in s)
            )
            if dcfs_srcs:
                cp_dcfs_runs.append(dcfs_srcs)
    if not cp_dcfs_runs:
        problems.append(
            "formal/trace_validate.sh: no `cp ... \"$work/tlc/\"` staging "
            "dcfs modules"
        )
    else:
        for cp_dcfs_args in cp_dcfs_runs:
            if cp_dcfs_args != want:
                problems.append(
                    f"formal/trace_validate.sh: `cp ... \"$work/tlc/\"` "
                    f"stages {list(cp_dcfs_args)}, want {list(want)}"
                )
    return problems


def read_text(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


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
            + check_trace_sh(read_text(ARGS["trace_sh"]))
        )
        self.assertEqual(problems, [])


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
                f"\\* SPDX-License-Identifier: MIT\n"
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
        self.assertTrue(
            any("bare 'dcfs.tla'" in p for p in check_build_ast(bad_build))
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
        self.assertIn(
            'formal/trace_validate.sh: no `cp ... "$work/tlc/"` staging '
            "dcfs modules",
            check_trace_sh("cp dcfs.tla work/\n"),
        )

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

    def test_trace_sh_comment_only_module_fails(self):
        bad_trace_sh = (
            read_text(ARGS["trace_sh"]).replace(
                '"$spec_dir/dcfs_sync.tla" ', ""
            )
            + "\n# dcfs_sync.tla\n"
        )
        problems = check_trace_sh(bad_trace_sh)
        self.assertTrue(
            any(
                'formal/trace_validate.sh: `cp ... "$work/tlc/"` stages' in p
                for p in problems
            ),
            problems,
        )

    def test_trace_sh_unreachable_function_cp_fails(self):
        orig = read_text(ARGS["trace_sh"])
        all_ten = " ".join(f'"$spec_dir/{f}"' for f in CHAIN_FILES)
        dead_fn_sh = (
            f'unused_copy() {{\n  cp {all_ten} "$work/tlc/"\n}}\n'
            + orig.replace('"$spec_dir/dcfs_sync.tla" ', "")
        )
        fn_problems = check_trace_sh(dead_fn_sh)
        self.assertTrue(
            any(
                'formal/trace_validate.sh: `cp ... "$work/tlc/"` stages' in p
                for p in fn_problems
            ),
            fn_problems,
        )

    def test_trace_sh_cp_after_exit_fails(self):
        orig = read_text(ARGS["trace_sh"])
        all_ten = " ".join(f'"$spec_dir/{f}"' for f in CHAIN_FILES)
        no_dcfs_sh = orig
        for fname in CHAIN_FILES:
            no_dcfs_sh = no_dcfs_sh.replace(f'"$spec_dir/{fname}"', "")
        after_exit_sh = (
            no_dcfs_sh + f'\nexit 0\ncp {all_ten} "$work/tlc/"\n'
        )
        self.assertIn(
            'formal/trace_validate.sh: no `cp ... "$work/tlc/"` staging '
            "dcfs modules",
            check_trace_sh(after_exit_sh),
        )

    def test_trace_bzl_for_body_not_reached_fails(self):
        orig = read_text(ARGS["trace_bzl"])
        ret_line = (
            "    return [DefaultInfo(executable = script, "
            "runfiles = runfiles)]\n"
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
        self.assertTrue(measured)
        problems = tlc_budget_problems(read_text(ARGS["build"]), measured)
        self.assertEqual([], problems)

    def test_the_merge_queue_two_bad_cell_is_measured(self):
        """The merge queue's two-bad cell is in tlc_measured.tsv with its run.

        Its hang guard is sized from its captured run of 344.2 s
        (docs/plan/notes/f1205-two-bad/captures/), so the table lists it
        and the budget check holds the timeout above it. It was declared
        in a loop with a 60 s timeout and timed out on main (F1205).
        """
        self.assertEqual(
            (501570, 344.2, 1),
            self.measured().get("merge_queue_two_bad_test"),
        )

    def test_the_slow_short_waiting_set_cells_are_measured(self):
        """Six waiting-set cells are in tlc_measured.tsv with their runs.

        Each was declared with a 60 s timeout, which
        admission_waiting_set_turns_exempt_test hit in presubmit, and took
        10 s or more in one uncached run, one test at a time
        (--local_test_jobs=1) with --test_timeout=900
        (docs/plan/notes/f1229-waiting-set-timeouts/captures/), so the
        table lists them and the budget check holds each timeout at the
        minimum or above (F1229).
        """
        expected = {
            "admission_waiting_set_exempt2_test": (3260, 30.4, 1),
            "known_bug_admission_waiting_set_queued_re_rank_test": (
                3158,
                21.3,
                1,
            ),
            "admission_waiting_set_turns_exempt_test": (7688, 19.7, 1),
            "admission_waiting_set_tokens_test": (1152, 15.8, 1),
            "known_bug_admission_waiting_set_token_no_rejudge_test": (
                1076,
                14.0,
                1,
            ),
            "admission_waiting_set_order_test": (674, 10.0, 1),
        }
        measured = self.measured()
        self.assertEqual(
            expected, {name: measured.get(name) for name in expected}
        )

    def test_the_waiting_set_design_cell_is_measured(self):
        """The waiting set's design cell is in tlc_measured.tsv with its run.

        Its hang guard is sized from its captured run of 713 s with
        arrivals and served items in the model
        (docs/plan/notes/f1100-waiting-set.md, "The known bugs"), so the
        table lists it and the budget check holds the timeout above it.
        """
        self.assertEqual(
            (78723, 713.0, 1), self.measured().get("admission_waiting_set_test")
        )

    def test_the_waiting_set_turns_cell_is_measured(self):
        """The held turn's cell is in tlc_measured.tsv with its run.

        Its captured run of 90 s is above `short`'s 60 s, so the table
        lists it and the budget check holds its timeout above it.
        """
        self.assertEqual(
            (28032, 90.0, 1),
            self.measured().get("admission_waiting_set_turns_test"),
        )

    def test_the_waiting_set_turns_rerank_cell_is_measured(self):
        """The re-rank cell is in tlc_measured.tsv with its run.

        Its captured run of 157 s is above `short`'s 60 s, so the table
        lists it and the budget check holds its timeout above it.
        """
        self.assertEqual(
            (71088, 157.0, 1),
            self.measured().get("admission_waiting_set_turns_rerank_test"),
        )

    def test_the_waiting_set_unexempt_cell_is_measured(self):
        """The cell with nothing exempt checks liveness too, so is measured.

        With EventuallyServed and HopelessUntilReset its captured run takes
        403 s (docs/plan/notes/f1100-waiting-set.md, "The known bugs"), so
        the table lists it and the budget check holds its timeout above it.
        """
        self.assertEqual(
            (42613, 403.0, 1),
            self.measured().get("admission_waiting_set_unexempt_test"),
        )

    def test_the_waiting_set_hopeless_blocks_cell_is_measured(self):
        """hopelessBlocks is in tlc_measured.tsv with its run.

        Its guard is sized from its captured run of 293 s
        (docs/plan/notes/f1100-waiting-set.md, "The known bugs"), so the
        table lists it and the budget check holds its timeout above its
        run and requires its `workers`.
        """
        self.assertEqual(
            (78439, 293.0, 1),
            self.measured().get(
                "known_bug_admission_waiting_set_hopeless_blocks_test"),
        )

    def test_the_waiting_set_drop_hopeless_cell_is_measured(self):
        """dropHopeless is in tlc_measured.tsv with its run.

        Its guard is sized from its captured run of 67 s, as
        hopelessBlocks' is, in its own test so that its pin fails on its
        own.
        """
        self.assertEqual(
            (31106, 67.0, 1),
            self.measured().get(
                "known_bug_admission_waiting_set_drop_hopeless_test"),
        )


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
            "trace_sh",
            "measured",
        ):
            ARGS[k] = v
        else:
            argv.append(arg)
    unittest.main(argv=argv)
