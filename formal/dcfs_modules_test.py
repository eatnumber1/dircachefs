# SPDX-License-Identifier: MIT
"""Structural check of the ten-module dcfs.tla chain (step 12.26, section 4.3).

Checks that:
1. The chain is the ten modules in order, ending at `dcfs`, with unique file
   basenames.
2. Each module's header names the module, its single EXTENDS line names only
   its predecessor (`dcfs_base` names `Naturals, FiniteSets, Sequences, TLC`),
   and it closes with a `====` line.
3. Every Bazel source list (`formal/BUILD.bazel`, the evaluated `tlc_runs`
   query, and `formal/trace.bzl`) and `formal/trace_validate.sh` carry the
   whole ten-module chain rather than a single `dcfs.tla`.
"""

import ast
import os
import re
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


def check_query_xml(query_xml):
    """Check that every _tlc_test in tlc_runs_query that includes any dcfs*.tla
    in `srcs` includes the entire ten-module chain in order."""
    problems = []
    root = ET.fromstring(query_xml)
    chain_set = set(CHAIN_LABELS)
    for rule in root.findall("rule"):
        if rule.get("class") != "_tlc_test":
            continue
        name = rule.get("name")
        srcs = []
        for lst in rule.findall("list"):
            if lst.get("name") == "srcs":
                srcs = [el.get("value") for el in lst.findall("label")]
        used = [s for s in srcs if s in chain_set]
        if used and tuple(used) != CHAIN_LABELS:
            problems.append(
                f"{name}: srcs has dcfs modules {used}, want {list(CHAIN_LABELS)}"
            )
    return problems


def check_trace_bzl(trace_bzl_text):
    """Check that formal/trace.bzl defines DCFS_TLA_FILES with all ten labels
    and both trace rules use it as a label_list."""
    problems = []
    tree = ast.parse(trace_bzl_text, filename="formal/trace.bzl")
    found_const = False
    for stmt in tree.body:
        if isinstance(stmt, ast.Assign):
            for target in stmt.targets:
                if (
                    isinstance(target, ast.Name)
                    and target.id == "DCFS_TLA_FILES"
                ):
                    found_const = True
                    vals = _literal_string_list(stmt.value)
                    if vals != CHAIN_LABELS:
                        problems.append(
                            f"formal/trace.bzl: DCFS_TLA_FILES is {vals}, "
                            f"want {CHAIN_LABELS}"
                        )
    if not found_const:
        problems.append("formal/trace.bzl: missing DCFS_TLA_FILES list")
    if "ctx.file._dcfs_tla" in trace_bzl_text:
        problems.append(
            "formal/trace.bzl: still uses singular ctx.file._dcfs_tla"
        )
    if trace_bzl_text.count("ctx.files._dcfs_tla") < 4:
        problems.append(
            "formal/trace.bzl: both trace rules must stage and add "
            "ctx.files._dcfs_tla to runfiles"
        )
    return problems


def check_trace_sh(trace_sh_text):
    """Check that formal/trace_validate.sh stages all ten modules into the TLC
    working directory."""
    problems = []
    for fname in CHAIN_FILES:
        if not re.search(r"\b" + re.escape(fname) + r"\b", trace_sh_text):
            problems.append(
                f"formal/trace_validate.sh: does not stage {fname}"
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
        self.assertTrue(check_query_xml(bad_xml))
        self.assertTrue(check_trace_bzl("x = 1\n"))
        self.assertTrue(check_trace_sh("cp dcfs.tla work/\n"))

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
        self.assertTrue(check_query_xml(bad_xml))

    def test_trace_bzl_empty_default_fails(self):
        bad_trace_bzl = read_text(ARGS["trace_bzl"]).replace(
            "default = DCFS_TLA_FILES", "default = []", 1
        )
        self.assertTrue(check_trace_bzl(bad_trace_bzl))

    def test_trace_sh_comment_only_module_fails(self):
        bad_trace_sh = (
            read_text(ARGS["trace_sh"]).replace(
                '    "$spec_dir/dcfs_sync.tla" \\\n', ""
            )
            + "\n# dcfs_sync.tla\n"
        )
        self.assertTrue(check_trace_sh(bad_trace_sh))


if __name__ == "__main__":
    argv = [sys.argv[0]]
    for arg in sys.argv[1:]:
        k, sep, v = arg.partition("=")
        if sep and k in ("files", "build", "query", "trace_bzl", "trace_sh"):
            ARGS[k] = v
        else:
            argv.append(arg)
    unittest.main(argv=argv)
