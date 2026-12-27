# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of the mutation tester (mutate.py): sampling, equivalents, reports,
the per-push mode, `run` end to end with a fake bazel. The operators are
tested on a real AST in operators_test.py."""

import collections
import io
import json
import os
import re
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
from contextlib import redirect_stderr, redirect_stdout

import mutate
import operators

ARGS = {}  # arid, equivalent, gate: filled from the command line


def read_text(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def read_json(path):
    return json.loads(read_text(path))


# A stand-in for the gate (tools/agents/bazel_gate.py): it writes the Bazel
# arguments it was given to a log and execs the Bazel it names with no claim
# (the real gate takes units of the host). The real gate is tested in
# tools/agents.
STANDIN_GATE = """import os
import sys
with open(%r, "a") as log:
    log.write(" ".join(sys.argv[2:]) + "\\n")
os.execvp(sys.argv[1], sys.argv[1:])
"""


def write_standin_gate(directory):
    """(path of the stand-in gate, path of the log of the calls it admitted)."""
    gate = os.path.join(directory, "gate.py")
    log = os.path.join(directory, "gate.log")
    with open(gate, "w") as f:
        f.write(STANDIN_GATE % log)
    return gate, log


def read_lines(path):
    return read_text(path).splitlines() if os.path.exists(path) else []


def mutant(function="f", line=1, operator="relational", before="<",
           after="<=", nth=1, file="dcfs/a.cc", op=None, **kw):
    m = {"file": file, "function": function, "line": line,
         "operator": operator, "op": op or operator, "start": line * 10,
         "end": line * 10 + len(before), "replacement": after,
         "before": before, "nth": nth}
    m["key"] = mutate.stable_key(m)
    m.update(kw)
    return m


class WhoNoticesTest(unittest.TestCase):
    """The kind of a test, from the build graph; the three lists."""

    GRAPH = """digraph mygraph {
  "//t:unit" -> "//t:unit_bin"
  "//t:unit_bin" -> "//d:lib"
  "//t:guest" -> "//t:guest_image"
  "//t:guest_image" -> "//d:daemon_copy"
  "//d:daemon_copy" -> "//d:main"
  "//d:main" -> "//d:lib"
  "//t:both" -> "//t:unit_bin"
  "//t:both" -> "//d:main"
  "//t:none" -> "//t:other"
}
"""

    def kind(self, test):
        edges = mutate.parse_graph(self.GRAPH)
        return mutate.kind_of(edges, test, "//d:lib", {"//d:main"})

    def test_a_binary_that_links_the_library_is_inside(self):
        self.assertEqual(self.kind("//t:unit"), "inside")

    def test_a_test_that_only_runs_the_daemon_is_outside(self):
        self.assertEqual(self.kind("//t:guest"), "outside")

    def test_a_test_that_does_both_is_inside(self):
        self.assertEqual(self.kind("//t:both"), "inside")

    def test_a_test_that_does_not_reach_the_library_has_no_kind(self):
        self.assertIsNone(self.kind("//t:none"))

    def test_the_failing_tests_are_read_from_bazels_lines(self):
        tail = "FAIL: //a:x (see log)\nPASSED //a:y\nTIMEOUT: //a:z (log)\n"
        self.assertEqual(mutate.failing_tests(tail), ["//a:x", "//a:z"])

    def test_the_three_lists(self):
        def r(status, line, kind=None, killers=(), killer="//t:x"):
            return {"operator": "drop-branch", "status": status,
                    "file": "f.cc", "line": line, "function": "F",
                    "op": "drop-branch never if", "before": "a < b",
                    "killer": killer, "killer_kind": kind,
                    "killers": list(killers), "outside_ran": True}
        lines = mutate.format_who_noticed([
            r("survived", 1), r("killed", 2, "inside", ["//t:a", "//t:b"]),
            r("killed", 3, "outside", killer="//t:guest"),
            {"operator": "negate", "status": "survived", "file": "f.cc",
             "line": 9, "function": "F", "op": "negate-if", "before": "x"}])
        text = "\n".join(lines)
        self.assertIn("== nobody notices (1) (which tests ran is not recorded)"
                      "\n  f.cc:1", text)
        self.assertIn("only tests that link the library notice (1)", text)
        self.assertIn("f.cc:2 in F: drop-branch never if: `a < b`: 2 tests",
                      text)
        self.assertIn("tests of the finished daemon notice (1)\n  f.cc:3",
                      text)
        self.assertIn("//t:guest", text)
        self.assertNotIn("f.cc:9", text)

    GRAPH_RUN = {"kinds": {"//t:unit": "inside", "//t:flags": "outside",
                           "//t:guest": "outside"},
                 "outside": ["//t:guest"],
                 "not_run": {"medium": 91, "large": 2, "enormous": 45}}
    MUTANT = {"file": "f.cc"}

    def judged(self, tail, rc=3, outside_tests=False, outside_rc=0):
        args = mock.Mock(outside_tests=outside_tests)
        runs = [(outside_rc, "FAIL: //t:guest (log)\n")] if (
            outside_tests) else []
        runs.append((rc, tail))
        with mock.patch.object(mutate, "run_phases", side_effect=runs):
            return mutate.judge_by_kind(
                args, "src", [], [["x"]], self.GRAPH_RUN, self.MUTANT, 1)

    def test_the_kind_is_that_of_the_test_that_failed(self):
        # //t:flags reaches the library only through a daemon: a usual
        # killer, and outside all the same.
        self.assertEqual(self.judged("FAIL: //t:unit (log)\n")[2], "inside")
        self.assertEqual(self.judged("FAIL: //t:flags (log)\n")[2],
                         "outside")

    def test_a_kill_that_names_no_test_has_an_unknown_kind(self):
        self.assertEqual(self.judged("no test is named")[2], "unknown")
        self.assertEqual(self.judged("FAIL: //t:other (log)\n")[2],
                         "unknown")

    def test_a_pass_has_no_kind(self):
        self.assertIsNone(self.judged("", rc=0)[2])

    def test_an_outside_test_that_kills_comes_first(self):
        rc, tail, kind, ran = self.judged(
            "", outside_tests=True, outside_rc=3)
        self.assertEqual((kind, ran), ("outside", True))

    def test_a_count_that_ended_in_a_build_failure_is_not_a_count(self):
        def counted(rc, out):
            done = mock.Mock(returncode=rc, stdout=out, stderr=b"")
            with mock.patch.object(subprocess, "run", return_value=done):
                return mutate.count_inside_killers(
                    mock.Mock(bazelrc=""), "src", [], ["//t:unit"], 1)
        self.assertEqual(counted(3, b"FAIL: //t:unit (l)\n"), ["//t:unit"])
        self.assertEqual(counted(0, b""), [])
        self.assertIsNone(counted(1, b"ERROR: build failed\n"))

    def test_the_first_list_says_which_tests_ran(self):
        row = {"operator": "drop-branch", "status": "survived",
               "file": "f.cc", "line": 1, "function": "F",
               "op": "drop-branch never if", "before": "a",
               "tests_run": {"inside": 30, "outside": 0,
                             "outside_small": 207,
                             "not_run": {"medium": 91, "large": 2,
                                         "enormous": 45}}}
        heading = mutate.format_who_noticed([row])[0]
        for part in ("30 of them linking", "207 small ones",
                     "--outside-tests", "91 medium, 2 large and 45 enormous"):
            self.assertIn(part, heading)
        row["tests_run"].update(outside=207)
        self.assertIn("the 207 small tests of //test that run a daemon",
                      mutate.format_who_noticed([row])[0])

    def test_mutants_that_other_tests_ran_for_have_their_own_heading(self):
        def row(line, inside, outside):
            return {"operator": "drop-branch", "status": "survived",
                    "file": "f.cc", "line": line, "function": "F",
                    "op": "drop-branch never if", "before": "a",
                    "tests_run": {"inside": inside, "outside": outside,
                                  "outside_small": outside,
                                  "not_run": {"medium": 91, "large": 2,
                                              "enormous": 45}}}
        lines = mutate.format_who_noticed(
            [row(1, 30, 207), row(2, 4, 0), row(3, 30, 207)])
        self.assertIn("nobody notices (2)", lines[0])
        self.assertIn("30 of them linking the library), and the 207",
                      lines[0])
        self.assertIn("f.cc:1", lines[1])
        self.assertIn("f.cc:3", lines[2])
        self.assertIn("nobody notices (1)", lines[3])
        self.assertIn("4 of them linking the library), and no test",
                      lines[3])
        self.assertIn("f.cc:2", lines[4])

    def test_no_stale_entry_warning_for_a_subset_of_operators(self):
        entries = [{"file": "f.cc", "function": "F", "op": "relational >",
                    "before": ">", "after": ">=", "reason": "r"}]
        self.assertTrue(mutate.entry_warnings(
            mock.Mock(operator=[]), entries, []))
        self.assertEqual(mutate.entry_warnings(
            mock.Mock(operator=["drop-branch"]), entries, []), [])

    def test_an_uncounted_kill_says_so(self):
        text = "\n".join(mutate.format_who_noticed([{
            "operator": "drop-branch", "status": "killed", "file": "f.cc",
            "line": 3, "function": "F", "op": "drop-branch never if",
            "before": "a", "killer": "//t:x", "killer_kind": "inside",
            "killers": None}]))
        self.assertIn("killed by //t:x; not counted", text)


class BackfillTest(unittest.TestCase):
    """The one-off run over every branch (--from-graph, report --shards-dir)."""

    QUERY = "\n".join(json.dumps({"rule": {
        "name": name, "ruleClass": kind, "attribute": [
            {"name": "srcs", "stringListValue": srcs},
            {"name": "hdrs", "stringListValue": hdrs},
            {"name": "testonly", "booleanValue": False}]}})
        for name, kind, srcs, hdrs in (
            ("//dcfs:a", "cc_library", ["//dcfs:a.cc"], ["//dcfs:a.h"]),
            ("//dcfs:b", "cc_library", ["//dcfs:b.cc"], [])))

    def workspace(self, directory):
        subprocess.run(["git", "init", "-q"], cwd=directory, check=True)
        os.makedirs(os.path.join(directory, "dcfs"))
        for name in ("a.cc", "a.h", "b.cc", "stray.cc"):
            with open(os.path.join(directory, "dcfs", name), "w") as f:
                f.write('#include "dcfs/a.h"\n' if name == "a.cc"
                        else "// x\n")
        subprocess.run(["git", "add", "-A"], cwd=directory, check=True)

    def args(self, directory, **kw):
        return mutate.argparse.Namespace(**dict(
            dict(workspace=directory, from_graph=True, files="",
                 problems_out="", changed=None, arid="",
                 operator=["drop-branch"]), **kw))

    def test_the_files_come_from_the_graph_not_from_a_list(self):
        with tempfile.TemporaryDirectory() as d:
            self.workspace(d)
            query = mock.Mock(stdout=self.QUERY.encode())
            with mock.patch.object(mutate, "bazel", return_value=query):
                entries, problems = mutate.graph_entries(self.args(d), d)
        self.assertEqual([e["file"] for e in entries],
                         ["dcfs/a.cc", "dcfs/a.h", "dcfs/b.cc"])
        self.assertEqual([e["rules"] for e in entries], [[("all", [])]] * 3)
        self.assertEqual([p for p, _ in problems], ["dcfs/stray.cc"])

    def test_a_file_that_cannot_be_parsed_is_named_not_dropped(self):
        def of_entry(args, workspace, execroot, entry, *rest):
            if entry["file"] == "dcfs/b.cc":
                raise mutate.ParseFailure("could not be parsed (above)")
            return [mutant(file=entry["file"])]
        with tempfile.TemporaryDirectory() as d:
            self.workspace(d)
            out = os.path.join(d, "problems.txt")
            query = mock.Mock(stdout=self.QUERY.encode())
            with mock.patch.object(mutate, "bazel", return_value=query), \
                    mock.patch.object(mutate, "mutants_of_entry",
                                      side_effect=of_entry), \
                    redirect_stderr(io.StringIO()):
                found = mutate.candidates(self.args(d, problems_out=out))
            lines = read_lines(out)
        self.assertEqual({m["file"] for m in found},
                         {"dcfs/a.cc", "dcfs/a.h"})
        self.assertEqual(sorted(l.split(":")[0] for l in lines),
                         ["dcfs/b.cc", "dcfs/stray.cc"])

    def test_a_target_is_prepared_again_when_another_came_between(self):
        # Bazel keeps the generated and external headers of the target built
        # last: after //dcfs:b, a header of //dcfs:a had no sqlite3.h.
        prepared = []
        with tempfile.TemporaryDirectory() as d:
            self.workspace(d)
            commands = {}
            run = mock.Mock(return_value=mock.Mock(returncode=0, stdout=b""))
            with mock.patch.object(mutate, "compile_command",
                                   return_value=["clang"]), \
                    mock.patch.object(
                        mutate, "build_prerequisites",
                        side_effect=lambda a, w, t: prepared.append(t)), \
                    mock.patch.object(mutate, "parse_stream",
                                      return_value=[]), \
                    mock.patch.object(mutate.subprocess, "run", run), \
                    redirect_stderr(io.StringIO()):
                for name, target in (("a.cc", "//dcfs:a"),
                                     ("a.h", "//dcfs:a"),
                                     ("b.cc", "//dcfs:b"),
                                     ("a.cc", "//dcfs:a")):
                    mutate.mutants_of_entry(
                        self.args(d, changed=None), d, d,
                        {"file": "dcfs/" + name, "target": target,
                         "rules": [("all", [])]},
                        None, (), collections.Counter(), commands)
        self.assertEqual(prepared, ["//dcfs:a", "//dcfs:b", "//dcfs:a"])

    def candidates_with(self, d, build=None, clang=0, stdout=b"", text=None,
                        **kw):
        """`candidates` over a.cc, a.h and b.cc with the build and clang
        faked: `build` is what build_prerequisites does, `clang` the status
        of the AST dump."""
        self.workspace(d)
        for name, content in (text or {}).items():
            with open(os.path.join(d, "dcfs", name), "w") as f:
                f.write(content)
        query = mock.Mock(stdout=self.QUERY.encode())
        real_run = subprocess.run
        dump = mock.Mock(returncode=clang, stdout=stdout, stderr=b"")
        run = lambda cmd, **kw2: (real_run(cmd, **kw2) if cmd[0] == "git"
                                  else dump)
        with mock.patch.object(mutate, "bazel", return_value=query), \
                mock.patch.object(mutate, "compile_command",
                                  return_value=["clang"]), \
                mock.patch.object(mutate, "build_prerequisites",
                                  side_effect=build), \
                mock.patch.object(mutate, "parse_stream", return_value=[]), \
                mock.patch.object(mutate.subprocess, "run", run), \
                redirect_stderr(io.StringIO()):
            return mutate.candidates(self.args(d, **kw))

    def test_a_failed_build_ends_generate_not_a_named_problem(self):
        def build(args, workspace, target):
            mutate.fail("bazel could not build the compile prerequisites")
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(SystemExit) as stop:
                self.candidates_with(d, build=build)
        self.assertEqual(stop.exception.code, 2)

    def test_a_missing_compile_action_ends_generate_too(self):
        with tempfile.TemporaryDirectory() as d:
            self.workspace(d)
            query = mock.Mock(stdout=self.QUERY.encode())
            with mock.patch.object(mutate, "bazel", return_value=query), \
                    mock.patch.object(mutate, "compile_command",
                                      side_effect=lambda *a: mutate.fail(
                                          "no compile action")), \
                    redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    mutate.candidates(self.args(d))

    def test_a_clang_failure_is_still_a_named_problem(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "problems.txt")
            self.candidates_with(d, clang=1, problems_out=out)
            lines = read_lines(out)
        self.assertEqual(sorted(l.split(":")[0] for l in lines),
                         ["dcfs/a.cc", "dcfs/a.h", "dcfs/b.cc",
                          "dcfs/stray.cc"])
        self.assertIn("could not be parsed", [
            l for l in lines if l.startswith("dcfs/a.cc")][0])

    def test_a_header_with_an_if_and_no_function_in_the_dump_is_named(self):
        # An #include inside an inactive #if: the text of the header has
        # branches and the dump holds none of them.
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "problems.txt")
            self.candidates_with(
                d, problems_out=out,
                text={"a.h": "inline int f(int x) { if (x) return 1; }\n"})
            lines = read_lines(out)
        named = {l.split(":")[0]: l for l in lines}
        self.assertIn("no function", named["dcfs/a.h"])
        self.assertNotIn("dcfs/a.cc", named)

    def test_a_header_with_no_if_and_no_function_is_not_a_problem(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "problems.txt")
            self.candidates_with(d, problems_out=out)
            lines = read_lines(out)
        self.assertEqual([l.split(":")[0] for l in lines], ["dcfs/stray.cc"])

    def test_every_kind_of_omission_is_counted_by_reason(self):
        class Arid:
            def function_reason(self, name):
                return "a string function" if name == "ToString" else None

            def spans(self, fn, source):
                return [(10, 20, "a log stream")]
        site = lambda start: operators.Site(
            "drop-branch", "if", start, start + 3, "x", "y")
        fns = [{"kind": "FunctionDecl", "name": "ToString"},
               {"kind": "FunctionDecl", "name": "f"}]
        skipped = collections.Counter()
        with mock.patch.object(operators, "sites_in",
                               return_value=[site(12), site(30)]):
            found = mutate.collect_mutants(
                fns, "x" * 100, "dcfs/a.cc", [("all", [])], Arid(),
                None, operators.ALL, skipped)
        self.assertEqual(len(found), 1)
        self.assertEqual(skipped["arid function: a string function"], 2)
        self.assertEqual(skipped["arid span: a log stream"], 1)

    def test_the_counts_reach_the_plan_file_and_the_report(self):
        with tempfile.TemporaryDirectory() as d:
            counts = os.path.join(d, "skipped.json")
            self.candidates_with(d, skipped_out=counts)
            self.assertEqual(read_json(counts), {})
            with open(counts, "w") as f:
                json.dump({"arid function: a": 3, "if constexpr": 2}, f)
            self.shards(d)
            out = io.StringIO()
            with redirect_stdout(out):
                mutate.report(mutate.argparse.Namespace(
                    results=[], shards_dir=d, plan_skipped=counts))
        text = out.getvalue()
        self.assertIn("5 branches not mutated", text)
        self.assertIn("3: arid function: a", text)
        self.assertIn("2: if constexpr", text)

    def test_a_file_with_no_branches_is_not_a_problem(self):
        with tempfile.TemporaryDirectory() as d:
            self.workspace(d)
            out = os.path.join(d, "problems.txt")
            query = mock.Mock(stdout=self.QUERY.encode())
            with mock.patch.object(mutate, "bazel", return_value=query), \
                    mock.patch.object(mutate, "mutants_of_entry",
                                      return_value=[]), \
                    redirect_stderr(io.StringIO()):
                found = mutate.candidates(self.args(d, problems_out=out))
            lines = read_lines(out)
        self.assertEqual(found, [])
        self.assertEqual([l.split(":")[0] for l in lines], ["dcfs/stray.cc"])

    def test_the_compile_action_is_the_one_of_the_built_configuration(self):
        # An aquery lists the actions of every configuration; the other
        # one's command looks for kernel headers that were never built.
        def action(config):
            return {"arguments": [
                "clang", "-isystem", "bazel-out/%s/bin/k/include" % config,
                "fusewire/fuse_wire.cc", "-o",
                "bazel-out/%s/bin/o.o" % config]}
        actions = [action("k8-opt"), action("k8-fastbuild")]
        found = mutate.pick_action(actions, "bazel-out/k8-fastbuild/bin",
                                   "fusewire/fuse_wire.cc")
        self.assertIn("bazel-out/k8-fastbuild/bin/k/include", found)
        self.assertIsNone(mutate.pick_action(
            actions, "bazel-out/k8-dbg/bin", "fusewire/fuse_wire.cc"))
        self.assertIsNone(mutate.pick_action(
            actions, "bazel-out/k8-fastbuild/bin", "dcfs/other.cc"))

    def shards(self, directory, cut=False, missing=False):
        """Two shards of four mutants; the second cut (a result short of its
        manifest) or never started."""
        mutants = [mutant(line=i, function="f%d" % i) for i in range(1, 5)]
        for m in mutants:
            m["status"], m["seconds"], m["killer"] = "killed", 5, ""
        whole = [dict(m) for m in mutants]
        for k, part in ((1, mutants[:2]), (2, mutants[2:])):
            if missing and k == 2:
                continue
            mutate.write_manifest(os.path.join(
                directory, "rotation-cpp-%dof2.manifest.json" % k), part, [],
                whole)
            with open(os.path.join(
                    directory, "rotation-cpp-%dof2.json" % k), "w") as f:
                json.dump(part[:1] if cut and k == 2 else part, f)

    def reported(self, **kw):
        with tempfile.TemporaryDirectory() as d:
            self.shards(d, **kw)
            plan = os.path.join(d, "plan.txt")
            with open(plan, "w") as f:
                f.write("dcfs/stray.cc: no rule owns it\n")
            merged = os.path.join(d, "merged.json")
            out = io.StringIO()
            with redirect_stdout(out):
                rc = mutate.report(mutate.argparse.Namespace(
                    results=[], shards_dir=d, merged_out=merged,
                    plan_problems=plan))
            return rc, out.getvalue(), len(read_json(merged))

    def test_a_complete_run_is_green_and_names_the_files_left_out(self):
        rc, text, merged = self.reported()
        self.assertEqual((rc, merged), (0, 4))
        self.assertIn("dcfs/stray.cc: no rule owns it", text)
        self.assertNotIn("incomplete", text)

    def test_a_cut_shard_is_red(self):
        rc, text, _ = self.reported(cut=True)
        self.assertEqual(rc, 1)
        self.assertIn("shard 2 of 2 is missing 1 of its 2 mutants", text)

    def test_a_shard_that_never_started_is_red(self):
        rc, text, _ = self.reported(missing=True)
        self.assertEqual(rc, 1)
        self.assertIn("shard 2 of 2 never started", text)


class ScopeTest(unittest.TestCase):

    def test_scope_rules(self):
        fn = {"kind": "FunctionDecl", "name": "f"}
        self.assertTrue(mutate.selected(fn, [("all", [])]))
        self.assertTrue(mutate.selected(fn, [("names", ["f", "g"])]))
        self.assertFalse(mutate.selected(fn, [("names", ["g"])]))
        self.assertFalse(mutate.selected(fn, [("calls", ["^Mark"])]))

    def test_the_real_scope_reads_and_covers_the_swept_files(self):
        here = os.path.dirname(ARGS["arid"])
        files = [e["file"] for e in mutate.read_scope(
            os.path.join(here, "scope.txt"))]
        self.assertIn("dcfs/dir_cache_fs.cc", files)
        self.assertIn("dcfs/backing.cc", files)

    def test_one_token_diff(self):
        self.assertEqual(operators.token_diff("a < b", "a <= b"),
                         ("<", "<="))
        self.assertEqual(operators.token_diff("x", "!(x)"), ("x", "!(x)"))
        self.assertEqual(operators.token_diff("m.End()", "(void)0"),
                         ("m.End()", "(void)0"))


class GroupTest(unittest.TestCase):
    """The seven groups of the rotation (russ, 2026-12-24)."""

    def mutants(self, functions="abcdefgh"):
        return [mutant(function=fn, line=line, before="x%d" % line,
                       after="y%d" % op, file="dcfs/%s.cc" % fn)
                for fn in functions for line in range(1, 40)
                for op in range(3)]

    def groups(self, ms, n=7):
        return {k: [m for m in ms if mutate.group_of(m, n) == k]
                for k in range(1, n + 1)}

    def test_two_mutants_of_one_identity_are_refused(self):
        # The rotation's report tells mutants apart by it: the group would be
        # "in two slices" every week.
        ms = self.mutants("a")
        k = mutate.group_of(ms[0], 7)
        self.assertTrue(mutate.generate_group(ms, [], k, 7))
        with self.assertRaises(SystemExit) as refused:
            mutate.generate_group(ms + [dict(ms[0], start=99, end=100)], [],
                                  k, 7)
        self.assertEqual(2, refused.exception.code)

    def test_the_groups_tile_the_mutants_disjointly(self):
        ms = self.mutants()
        parts = self.groups(ms)
        self.assertEqual(sum(len(v) for v in parts.values()), len(ms))
        keys = [m["key"] for v in parts.values() for m in v]
        self.assertEqual(sorted(keys), sorted(m["key"] for m in ms))

    def test_a_group_depends_on_the_key_alone(self):
        m = mutant()
        moved = dict(m, line=500, start=5000, end=5001, id=9)
        self.assertEqual(mutate.group_of(m, 7), mutate.group_of(moved, 7))
        self.assertEqual(mutate.group_of(m, 7),
                         mutate.group_of(dict(m, nth=2), 7))

    def test_an_added_function_moves_no_other_mutant(self):
        before = self.groups(self.mutants("abcd"))
        after = self.groups(self.mutants("abcde"))
        for k in before:
            self.assertEqual([m["key"] for m in before[k]],
                             [m["key"] for m in after[k]
                              if m["function"] != "e"])

    def test_the_sizes_are_roughly_even(self):
        sizes = [len(v) for v in self.groups(self.mutants()).values()]
        mean = sum(sizes) / 7
        self.assertGreater(min(sizes), 0.7 * mean)
        self.assertLess(max(sizes), 1.3 * mean)

    def test_a_group_wants_k_of_n(self):
        for bad in ("0/7", "8/7", "x", "1/", "1/2/3"):
            with self.assertRaises(SystemExit), redirect_stderr(
                    io.StringIO()):
                mutate.parse_group(bad)
        self.assertEqual(mutate.parse_group("3/7"), (3, 7))

    def test_a_group_refuses_a_sample_a_seed_or_a_budget(self):
        for kw in ({"seed": 1}, {"per_function": 2}, {"max_mutants": 5},
                   {"all": True}, {"changed": "a..b"}):
            args = mutate.argparse.Namespace(**dict(
                {"group": "1/7", "seed": None, "per_function": None}, **kw))
            with self.assertRaises(SystemExit), redirect_stderr(
                    io.StringIO()):
                mutate.check_group_args(args)

    def test_equivalent_mutants_go_along_in_their_group_as_suppressed(self):
        ms = self.mutants("ab")
        entries = [{"file": "dcfs/a.cc", "function": "a", "op": "relational",
                    "before": "x1", "after": "y0", "reason": "r"}]
        found = []
        for k in range(1, 8):
            found.extend(mutate.generate_group(ms, entries, k, 7))
        self.assertEqual(len(found), len(ms))


class RotationTest(unittest.TestCase):
    """`rotation`: the shards of a group, compared with the last run of it."""

    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=os.environ.get("TEST_TMPDIR"))
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.shards = os.path.join(self.dir, "shards")
        self.groups = os.path.join(self.dir, "groups")
        os.makedirs(self.shards)
        os.makedirs(self.groups)

    def result(self, status, line, lang="cpp", **kw):
        kw.setdefault("before", "x%d" % line)
        m = mutant(line=line, **kw)
        m.update(status=status, seconds=1, id=line)
        if lang == "tla":
            m["lang"] = "tla"
        return m

    def put_shard(self, lang, k, n, results, manifest=None, whole=None):
        """A shard's result and manifest. `manifest` is the slice it was to
        cover (default: what it did), `whole` the group's list before
        slicing (default: the slice, right for a single shard)."""
        stem = os.path.join(self.shards, "rotation-%s-%dof%d" % (lang, k, n))
        slice_ = results if manifest is None else manifest
        with open(stem + ".json", "w") as f:
            json.dump(results, f)
        mutate.write_manifest(stem + ".manifest.json", slice_, [],
                              slice_ if whole is None else whole)

    def put_group(self, g, results):
        os.makedirs(os.path.join(self.groups, str(g)))
        with open(os.path.join(self.groups, str(g), "group.json"), "w") as f:
            json.dump(results, f)

    def rotate(self, label="run 7"):
        args = mutate.argparse.Namespace(
            group="2/7", shards_dir=self.shards, groups_dir=self.groups,
            previous_label=label,
            merged_out=os.path.join(self.dir, "merged.json"),
            survivors_out=os.path.join(self.dir, "survivors.txt"),
            badge_out=os.path.join(self.dir, "badge.md"))
        out = io.StringIO()
        with redirect_stdout(out):
            code = mutate.rotation(args)
        return code, out.getvalue()

    def complete(self, cpp, tla=()):
        self.put_shard("cpp", 1, 1, cpp)
        self.put_shard("tla", 1, 1, list(tla))

    def test_new_gone_and_standing_survivors_by_stable_key(self):
        self.put_group(2, [self.result("survived", 1),
                           self.result("survived", 2),
                           self.result("killed", 3)])
        # line 1 stands (and moved: the key has no line), 2 is killed, 3
        # survives now, 4 is a new mutant that survives.
        self.complete([self.result("survived", 11, before="x1"),
                       self.result("killed", 2),
                       self.result("survived", 3),
                       self.result("survived", 4)])
        code, text = self.rotate()
        self.assertEqual(code, 0)  # a survivor is not a failure
        self.assertIn("#### New survivors (2)", text)
        self.assertIn("#### Survivors gone (1)", text)
        self.assertIn("#### Standing survivors: 1", text)
        self.assertIn("run 7", text)
        self.assertLess(text.index("New survivors"),
                        text.index("Survivors gone"))
        self.assertLess(text.index("Survivors gone"),
                        text.index("Standing survivors"))

    def test_no_earlier_run_is_said_and_every_survivor_is_new(self):
        self.complete([self.result("survived", 1)])
        code, text = self.rotate()
        self.assertEqual(code, 0)
        self.assertIn("No earlier completed run of group 2", text)
        self.assertIn("#### New survivors (1)", text)

    def test_a_missing_shard_makes_the_run_red_and_says_so(self):
        self.put_shard("cpp", 1, 2, [self.result("killed", 1)])
        self.put_shard("tla", 1, 1, [])
        code, text = self.rotate()
        self.assertEqual(code, 2)
        self.assertIn("cpp shard 2 of 2 never started", text)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "merged.json")))

    def test_a_cut_shard_lacks_mutants_the_manifest_names(self):
        a, b = self.result("killed", 1), self.result("killed", 2)
        self.put_shard("cpp", 1, 1, [a], manifest=[a, b])
        self.put_shard("tla", 1, 1, [])
        code, text = self.rotate()
        self.assertEqual(code, 2)
        self.assertIn("missing 1 of its 2 mutants", text)

    def two_shards(self, a, b, whole_a, whole_b):
        self.put_shard("cpp", 1, 2, [a], whole=whole_a)
        self.put_shard("cpp", 2, 2, [b], whole=whole_b)
        self.put_shard("tla", 1, 1, [])

    def test_shards_that_generated_different_lists_are_not_compared(self):
        # Same size, one mutant differs: each slice looks complete, but the
        # slices do not tile one list.
        a, b = self.result("killed", 1), self.result("killed", 2)
        c = self.result("killed", 3)
        self.two_shards(a, b, [a, b], [a, c])
        code, text = self.rotate()
        self.assertEqual(code, 2)
        self.assertIn("disagree on the group's list", text)
        self.assertIn("Not compared", text)

    def test_a_shard_with_a_shorter_list_is_not_compared(self):
        a, b = self.result("killed", 1), self.result("killed", 2)
        self.two_shards(a, b, [a, b], [b])
        code, text = self.rotate()
        self.assertEqual(code, 2)
        self.assertIn("disagree on the group's list", text)

    def test_a_mutant_in_two_slices_is_not_compared(self):
        a, b = self.result("killed", 1), self.result("killed", 2)
        # Both shards agree on the list [a, b] but both cover a.
        self.put_shard("cpp", 1, 2, [a], whole=[a, b])
        self.put_shard("cpp", 2, 2, [a], whole=[a, b])
        self.put_shard("tla", 1, 1, [])
        code, text = self.rotate()
        self.assertEqual(code, 2)
        self.assertIn("in two slices", text)
        self.assertIn("Not compared", text)

    def test_slices_that_tile_the_list_are_compared(self):
        a, b = self.result("killed", 1), self.result("survived", 2)
        self.two_shards(a, b, [a, b], [a, b])
        code, text = self.rotate()
        self.assertEqual(code, 0)
        self.assertNotIn("Not compared", text)

    def test_a_language_with_no_shard_is_missing(self):
        self.put_shard("cpp", 1, 1, [self.result("killed", 1)])
        code, text = self.rotate()
        self.assertEqual(code, 2)
        self.assertIn("no shard of tla", text)

    def test_a_tooling_error_makes_the_run_red(self):
        self.complete([self.result("error", 1)])
        self.assertEqual(self.rotate()[0], 2)

    def test_the_badge_rests_on_the_latest_result_of_each_group(self):
        self.put_group(1, [self.result("killed", 1),
                           self.result("survived", 2)])
        self.put_group(2, [self.result("survived", 9)])  # replaced below
        self.complete([self.result("killed", 1)],
                      [self.result("survived", 5, lang="tla")])
        code, _ = self.rotate()
        self.assertEqual(code, 0)
        badge = read_text(os.path.join(self.dir, "badge.md"))
        self.assertIn("| **all** | 2 | 1 | 0 | 0 | 0 | 0 | 3 |", badge)
        self.assertIn("Rests on 2 of 7 groups: 1, 2.", badge)

    def test_an_incomplete_run_keeps_the_groups_last_result_for_the_badge(self):
        self.put_group(2, [self.result("killed", 1), self.result("killed", 2)])
        self.put_shard("cpp", 1, 1, [self.result("killed", 1)],
                       manifest=[self.result("killed", 1),
                                 self.result("killed", 2)])
        self.put_shard("tla", 1, 1, [])
        code, text = self.rotate()
        self.assertEqual(code, 2)
        self.assertIn("Not compared", text)
        badge = read_text(os.path.join(self.dir, "badge.md"))
        self.assertIn("| **all** | 2 | 0 | 0 | 0 | 0 | 0 | 2 |", badge)

    def test_the_tla_note_says_candidates_not_gaps(self):
        self.complete([self.result("killed", 1)])
        self.assertIn("candidates, not gaps", self.rotate()[1])

    def test_the_run_writes_the_manifest_it_was_asked_for(self):
        # `run --manifest-out`: the slice it is to run (and the suppressed)
        # and the size and digest of the whole group's list.
        ms = [self.result("x", 1), self.result("x", 2)]
        path = os.path.join(self.dir, "m.json")
        mutate.write_manifest(path, ms[:1], ms[1:], ms)
        self.assertEqual(read_json(path), {
            "mutants": [mutate.ident(m) for m in ms],
            "group_size": 2, "group_digest": mutate.group_digest(ms)})

    def test_the_digest_follows_identity_order_and_position(self):
        ms = [self.result("x", 1), self.result("x", 2)]
        self.assertEqual(mutate.group_digest(ms), mutate.group_digest(ms))
        self.assertNotEqual(mutate.group_digest(ms),
                            mutate.group_digest(ms[::-1]))
        moved = [dict(ms[0], start=ms[0]["start"] + 1), ms[1]]
        self.assertNotEqual(mutate.group_digest(ms),
                            mutate.group_digest(moved))


class MacroSpellingTest(unittest.TestCase):
    """A node whose tokens spell in a header (a macro defined there) has
    header offsets: it must have no span in the .cc."""

    def doc(self, spelling_file):
        def loc(off, spelling_file):
            return {"spellingLoc": {"offset": off, "file": spelling_file,
                                    "tokLen": 3},
                    "expansionLoc": {"offset": 40, "file": "dcfs/a.cc",
                                     "tokLen": 6}}
        return {"kind": "FunctionDecl", "name": "f",
                "loc": {"offset": 0, "file": "dcfs/a.cc", "tokLen": 1},
                "range": {"begin": {"offset": 0, "tokLen": 1},
                          "end": {"offset": 90, "tokLen": 1}},
                "inner": [{"kind": "CompoundStmt", "inner": [
                    {"kind": "ReturnStmt", "range": {
                        "begin": loc(5, spelling_file),
                        "end": loc(9, spelling_file)}}]}]}

    def span_of_return(self, spelling_file):
        out = []
        doc = self.doc(spelling_file)
        mutate.Walker("dcfs/a.cc").visit(doc, out)
        ret = doc["inner"][0]["inner"][0]
        return operators.span(ret)

    def test_a_node_spelled_in_a_header_has_no_span(self):
        self.assertIsNone(self.span_of_return("dcfs/h.h"))

    def test_a_macro_argument_spelled_in_the_file_keeps_its_span(self):
        self.assertIsNotNone(self.span_of_return("dcfs/a.cc"))


class SamplingTest(unittest.TestCase):

    def mutants(self):
        out = []
        for fn in "ab":
            for line in range(1, 9):
                for operator in ("relational", "constant", "negate"):
                    out.append(mutant(function=fn, line=line,
                                      operator=operator,
                                      before="x%d" % line,
                                      after=operator, file="dcfs/%s.cc" % fn))
        return out

    def test_at_most_one_mutant_per_source_line(self):
        picked = mutate.sample(self.mutants(), seed=1)
        lines = [(m["file"], m["line"]) for m in picked]
        self.assertEqual(len(lines), len(set(lines)))
        self.assertEqual(len(picked), 16)

    def test_the_per_function_sample_is_bounded_and_covers_operators(self):
        picked = mutate.sample(self.mutants(), seed=1, per_function=3)
        for fn in "ab":
            mine = [m for m in picked if m["function"] == fn]
            self.assertEqual(len(mine), 3)
        # The operators take turns: with the lines each holding one pick,
        # a cut of three takes one of each when each is available.
        by_operator = {m["operator"] for m in picked if m["function"] == "a"}
        self.assertGreaterEqual(len(by_operator), 2)

    def test_different_seeds_pick_different_operators_per_function(self):
        # One function with every operator: a cut of one must not always
        # be the alphabetically first operator.
        ms = [mutant(function="f", line=i, operator=op, before="b%d" % i,
                     after=op)
              for i, op in enumerate(
                  ("constant", "enum-swap", "logical", "negate",
                   "relational", "status-return", "swap-args"), 1)]
        picked = {mutate.sample(ms, seed=s, per_function=1)[0]["operator"]
                  for s in range(1, 30)}
        self.assertGreaterEqual(len(picked), 4)
        self.assertIn("status-return", picked)

    def test_the_same_seed_gives_the_same_sample_and_another_differs(self):
        a = mutate.sample(self.mutants(), seed=1, per_function=3)
        b = mutate.sample(self.mutants(), seed=1, per_function=3)
        c = mutate.sample(self.mutants(), seed=2, per_function=3)
        self.assertEqual([m["key"] for m in a], [m["key"] for m in b])
        self.assertNotEqual([m["key"] for m in a], [m["key"] for m in c])

    def test_a_mutant_keeps_its_rank_when_code_elsewhere_moves(self):
        m = mutant()
        moved = dict(m, line=99, start=990, end=991)
        self.assertEqual(mutate.rank(1, m), mutate.rank(1, moved))
        self.assertNotEqual(mutate.rank(1, m), mutate.rank(2, m))

    def test_the_budget_picks_deterministically_and_reports_the_surplus(self):
        ms = mutate.sample(self.mutants(), seed=1)
        chosen, not_run = mutate.pick_budget(ms, 5, seed=1)
        again, _ = mutate.pick_budget(ms, 5, seed=1)
        self.assertEqual(len(chosen), 5)
        self.assertEqual(not_run, len(ms) - 5)
        self.assertEqual(chosen, again)
        self.assertGreaterEqual(len({m["operator"] for m in chosen}), 3)

    def test_a_budget_larger_than_the_mutants_runs_them_all(self):
        ms = mutate.sample(self.mutants(), seed=1)
        chosen, not_run = mutate.pick_budget(ms, 1000, seed=1)
        self.assertEqual((len(chosen), not_run), (len(ms), 0))


class EquivalentTest(unittest.TestCase):

    def entry(self, **kw):
        e = {"file": "dcfs/a.cc", "function": "f", "op": "delete-call End",
             "before": "m.End()", "after": "(void)0", "reason": "why"}
        e.update(kw)
        return json.dumps(e)

    def test_an_entry_without_a_reason_is_rejected(self):
        for bad in (self.entry(reason=""), self.entry(reason="  "),
                    '{"file": "a", "function": "f", "op": "o", '
                    '"before": "b", "after": "c"}'):
            with self.assertRaises(mutate.EquivalentError):
                mutate.parse_equivalent(bad)

    def test_a_malformed_line_is_rejected(self):
        with self.assertRaises(mutate.EquivalentError):
            mutate.parse_equivalent("not json")

    def test_comments_and_blank_lines_are_skipped(self):
        self.assertEqual(
            len(mutate.parse_equivalent("# c\n\n" + self.entry() + "\n")), 1)

    def test_the_real_file_parses_and_every_entry_has_a_reason(self):
        with open(ARGS["equivalent"], encoding="utf-8") as f:
            entries = mutate.parse_equivalent(f.read())
        for e in entries:
            self.assertTrue(e["reason"].strip())

    def test_a_mutant_is_matched_by_text_not_by_line(self):
        entries = mutate.parse_equivalent(self.entry())
        m = mutant(op="delete-call End", before="m.End()", after="(void)0",
                   line=5)
        self.assertEqual(mutate.suppression(m, entries), "why")
        self.assertEqual(
            mutate.suppression(dict(m, line=500), entries), "why")
        self.assertIsNone(mutate.suppression(dict(m, function="g"), entries))
        self.assertIsNone(mutate.suppression(dict(m, op="negate-if"),
                                             entries))
        self.assertIsNone(
            mutate.suppression(dict(m, replacement="x"), entries))

    def test_a_deletion_is_matched_by_its_empty_after(self):
        # A TLA drop-step deletes its text: its replacement is "", and an
        # entry must be able to name it (P6-S7's CoverPartD and CoverPartE).
        entries = mutate.parse_equivalent(
            self.entry(op="drop-step", before=", b.fn", after=""))
        m = mutant(op="drop-step", before=", b.fn", after="")
        self.assertEqual(mutate.suppression(m, entries), "why")
        self.assertIsNone(
            mutate.suppression(dict(m, replacement="x"), entries))

    def test_an_entry_without_an_after_or_a_before_is_rejected(self):
        for bad in ('{"file": "a", "function": "f", "op": "o", '
                    '"before": "b", "reason": "r"}',
                    self.entry(after=None), self.entry(before="")):
            with self.assertRaises(mutate.EquivalentError):
                mutate.parse_equivalent(bad)

    def test_nth_names_one_of_several_identical_mutants(self):
        entries = mutate.parse_equivalent(self.entry(nth=2))
        m = mutant(op="delete-call End", before="m.End()", after="(void)0")
        self.assertIsNone(mutate.suppression(dict(m, nth=1), entries))
        self.assertEqual(mutate.suppression(dict(m, nth=2), entries), "why")

    def test_split_suppressed(self):
        entries = mutate.parse_equivalent(self.entry())
        eq = mutant(op="delete-call End", before="m.End()", after="(void)0")
        other = mutant()
        live, suppressed = mutate.split_suppressed([eq, other], entries)
        self.assertEqual(live, [other])
        self.assertEqual([m["reason"] for m in suppressed], ["why"])


class PlanTest(unittest.TestCase):

    def entries(self, **kw):
        e = {"file": "dcfs/a.cc", "function": "f", "op": "relational",
             "before": "<", "after": "<=", "reason": "r"}
        e.update(kw)
        return [e]

    def test_equivalents_do_not_win_lines_or_slots(self):
        eq = mutant(line=1)                       # the equivalent one
        other = mutant(line=1, before=">", after=">=", op="relational")
        entries = self.entries()
        for seed in range(1, 40):                 # whichever ranks first
            live, suppressed = mutate.plan([eq, other], entries, seed, 0)
            self.assertEqual([m["before"] for m in live], [">"], seed)
            self.assertEqual(len(suppressed), 1)

    def test_an_entry_that_matches_nothing_or_several_is_warned_about(self):
        a = mutant(line=1, nth=1)
        b = mutant(line=2, nth=2)
        b["key"] = a["key"]
        ents = mutate.parse_equivalent("\n".join(
            json.dumps(e) for e in
            self.entries() + self.entries(function="gone")
            + self.entries(nth=2)))
        warnings = mutate.equivalent_warnings(ents, [a, b])
        self.assertEqual(len(warnings), 2)
        self.assertIn("matches 2 mutants", warnings[0])
        self.assertIn("matches no mutant", warnings[1])


class ReportTest(unittest.TestCase):

    def results(self):
        def r(status, operator, line=1, fn="f", seconds=60, before="a < b",
              after="a <= b"):
            return dict(mutant(function=fn, line=line, operator=operator,
                               before=before, after=after, id=line),
                        status=status, seconds=seconds, killer="")
        return [r("killed", "relational", 1), r("survived", "relational", 2),
                r("survived", "relational", 3, fn="g"),
                r("invalid", "constant", 4), r("killed", "constant", 5),
                r("suppressed", "constant", 6, seconds=0)]

    def test_the_summary_counts_per_operator_and_per_hour(self):
        s = mutate.summarize(self.results())
        self.assertEqual(s["operators"]["relational"],
                         {"killed": 1, "survived": 2})
        self.assertEqual(s["operators"]["constant"],
                         {"invalid": 1, "killed": 1, "suppressed": 1})
        self.assertEqual(s["total"]["suppressed"], 1)
        self.assertEqual(s["run"], 5)       # suppressed ones did not run
        self.assertEqual(s["per_hour"], 60.0)  # 5 mutants in 300 s

    def test_a_wall_time_replaces_the_sum_of_mutant_times(self):
        s = mutate.summarize(self.results(), wall=600)
        self.assertEqual(s["per_hour"], 30.0)

    def test_the_table_has_a_row_per_operator_and_the_rate(self):
        text = mutate.format_summary(mutate.summarize(self.results()),
                                     not_run=4)
        self.assertIn("| relational | 1 | 2 | 0 | 0 | 0 | 0 | 3 |", text)
        self.assertIn("| constant | 1 | 0 | 1 | 1 | 0 | 0 | 3 |", text)
        self.assertIn("| **all** | 2 | 2 | 1 | 1 | 0 | 0 | 6 |", text)
        self.assertIn("60.0 mutants per hour", text)
        self.assertIn("4 not run", text)

    def test_survivors_are_grouped_by_function_with_a_one_token_diff(self):
        lines = mutate.format_survivors(self.results())
        self.assertEqual(lines, [
            "== dcfs/a.cc f: 1 survivor",
            "SURVIVOR dcfs/a.cc:2 in f: relational: `<` -> `<=`",
            "== dcfs/a.cc g: 1 survivor",
            "SURVIVOR dcfs/a.cc:3 in g: relational: `<` -> `<=`"])

    def test_a_result_of_an_older_run_has_no_operator_field(self):
        r = dict(self.results()[0])
        del r["operator"]
        r["op"] = "negate-if"
        self.assertEqual(list(mutate.summarize([r])["operators"]),
                         ["negate-if"])

    def test_report_merges_result_files(self):
        with tempfile.TemporaryDirectory() as d:
            paths = []
            for i, rs in enumerate((self.results()[:3], self.results()[3:])):
                paths.append(os.path.join(d, "r%d.json" % i))
                with open(paths[-1], "w") as f:
                    json.dump(rs, f)
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(
                    mutate.report(mutate.argparse.Namespace(results=paths)),
                    0)
        self.assertIn("| **all** | 2 | 2 | 1 | 1 | 0 | 0 | 6 |", out.getvalue())
        self.assertIn("Survivors by function (2)", out.getvalue())


DIFF = """diff --git a/dcfs/x.cc b/dcfs/x.cc
--- a/dcfs/x.cc
+++ b/dcfs/x.cc
@@ -10,2 +10,3 @@ void F() {
@@ -40 +41 @@
@@ -60,3 +60,0 @@
"""


class ChangedTest(unittest.TestCase):
    """The per-push mode's mapping from git hunks to functions (26.5b)."""

    def setUp(self):
        # No background maintenance or gc in the repos: they could outlive
        # the test and race its cleanup.
        patcher = mock.patch.dict(os.environ, {
            "GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "maintenance.auto",
            "GIT_CONFIG_VALUE_0": "false", "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0"})
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_the_scratch_repo_runs_no_background_git_work(self):
        repo = tempfile.mkdtemp(dir=os.environ.get("TEST_TMPDIR"))
        subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
        for key, value in (("maintenance.auto", "false"), ("gc.auto", "0")):
            done = subprocess.run(["git", "config", "--get", key],
                                  cwd=repo, capture_output=True, text=True,
                                  check=True)
            self.assertEqual(value, done.stdout.strip())

    def test_hunks_are_new_file_line_ranges(self):
        # A pure deletion sits between its line and the next.
        self.assertEqual(mutate.parse_hunks(DIFF),
                         [(10, 12), (41, 41), (60, 61)])

    def test_a_function_is_touched_when_a_hunk_overlaps_its_lines(self):
        hunks = mutate.parse_hunks(DIFF)
        # the first line of a hunk
        self.assertTrue(mutate.touches((1, 10), hunks))
        self.assertTrue(mutate.touches((12, 30), hunks))   # the last
        self.assertTrue(mutate.touches((41, 41), hunks))
        # a deletion after line 60
        self.assertTrue(mutate.touches((55, 60), hunks))
        self.assertFalse(mutate.touches((13, 40), hunks))  # between hunks
        self.assertFalse(mutate.touches((62, 90), hunks))
        self.assertFalse(mutate.touches((1, 9), hunks))

    def test_function_lines_come_from_the_node_range(self):
        source = "a\nbb\nccc\n"
        fn = {"range": {"begin": {"offset": 2, "tokLen": 2},
                        "end": {"offset": 5, "tokLen": 3}}}
        self.assertEqual(mutate.function_lines(fn, source), (2, 3))

    def test_a_base_the_checkout_lacks_is_the_tip_against_its_parent(self):
        """A new branch's all-zero (or empty) base, and the old tip of a
        force-push (26.35: CI run 39000396656, whose `before` was rewritten
        away), are not commits of the checkout: the tip is diffed against its
        parent."""
        repo = tempfile.mkdtemp(dir=os.environ.get("TEST_TMPDIR"))
        os.makedirs(os.path.join(repo, "dcfs"))
        for text in ("a\nb\nc\n", "a\nb\nc\nd\n", "a\nB\nc\nd\n"):
            with open(os.path.join(repo, "dcfs/x.cc"), "w") as f:
                f.write(text)
            for cmd in (["init", "-q"], ["add", "."],
                        ["-c", "user.name=t", "-c", "user.email=t@t",
                         "commit", "-qm", "x"]):
                subprocess.run(["git", *cmd], cwd=repo, check=True,
                               capture_output=True)
        first = subprocess.run(["git", "rev-parse", "HEAD~2"], cwd=repo,
                               check=True, capture_output=True,
                               text=True).stdout.strip()
        # A base the checkout has: that range, both later commits' hunks.
        self.assertEqual(
            mutate.changed_hunks(repo, "%s..HEAD" % first, "dcfs/x.cc"),
            [(2, 2), (4, 4)])
        for base in ("0" * 40, "", "d215c098d5c208eda672d0d6535605351bed9f68"):
            err = io.StringIO()
            with redirect_stderr(err):
                hunks = mutate.changed_hunks(repo, "%s..HEAD" % base,
                                             "dcfs/x.cc")
            self.assertEqual(hunks, [(2, 2)], base)
            # a narrowed run is never silent
            self.assertEqual(
                err.getvalue(),
                "mutate: base %s is not in this checkout; mutating the tip "
                "against its parent\n" % base)
        err = io.StringIO()
        with redirect_stderr(err):
            mutate.changed_hunks(repo, "%s..HEAD" % first, "dcfs/x.cc")
        self.assertEqual(err.getvalue(), "")

    def test_a_range_with_no_hunks_selects_nothing(self):
        self.assertEqual(mutate.parse_hunks(""), [])
        self.assertFalse(mutate.touches((1, 100), []))


class NamespaceTest(unittest.TestCase):

    def test_bedrocks_functions_are_in_a_namespace_of_their_own(self):
        self.assertEqual("bedrock::", mutate.namespace_of("bedrock/fd.cc"))
        self.assertEqual("dcfs::", mutate.namespace_of("dcfs/bedrock.cc"))


class PrerequisitesTest(unittest.TestCase):
    """The AST dump needs the generated headers (libfuse_config.h) first."""

    def test_the_build_asks_for_the_compile_prerequisites_of_the_target(self):
        self.assertEqual(mutate.prerequisites_args("//dcfs:dcfs_lib"),
                         ["build",
                          "--output_groups=compilation_prerequisites_INTERNAL_",
                          "--remote_download_toplevel", "//dcfs:dcfs_lib"])

    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=os.environ.get("TEST_TMPDIR"))
        self.addCleanup(shutil.rmtree, self.dir, ignore_errors=True)
        self.gate, self.gate_log = write_standin_gate(self.dir)
        self.fake = os.path.join(self.dir, "bazel")
        with open(self.fake, "w") as f:
            f.write("#!/bin/sh\necho boom >&2\nexit 1\n")
        os.chmod(self.fake, 0o755)
        self.args = mutate.argparse.Namespace(bazel=self.fake, gate=self.gate)

    def test_a_failed_prerequisite_build_is_a_tooling_error(self):
        with redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as raised:
                mutate.build_prerequisites(self.args, self.dir, "//x:y")
        self.assertEqual(raised.exception.code, 2)

    def test_the_bazel_runs_of_the_generator_go_through_the_gate(self):
        with redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                mutate.build_prerequisites(self.args, self.dir, "//x:y")
        mutate.bazel(self.args, self.dir, "info", "execution_root",
                     check=False)
        self.assertEqual(
            read_lines(self.gate_log),
            [" ".join(mutate.prerequisites_args("//x:y")),
             "info execution_root"])

    def test_the_gate_is_the_real_workspaces_by_default(self):
        with tempfile.TemporaryDirectory() as workspace, \
                mock.patch.dict(os.environ,
                                {"BUILD_WORKSPACE_DIRECTORY": workspace}), \
                mock.patch.object(mutate, "run", return_value=0) as run:
            mutate.main(["run", "--mutants", "m.json", "--result", "r.json"])
        self.assertEqual(
            run.call_args.args[0].gate,
            os.path.join(workspace, "tools/agents/bazel_gate.py"))


class SelectChangedTest(unittest.TestCase):
    """`changed` with no budget runs every live mutant,
    in shards that tile them."""

    def mutants(self):
        # Three operators on each of 40 lines: a sample would keep one per
        # line.
        return [mutant(function="f", line=i, operator=op, before="x%d" % i,
                       after=op)
                for i in range(1, 41)
                for op in ("relational", "negate", "constant")]

    def test_a_budget_of_zero_leaves_no_mutant_out(self):
        chosen, suppressed, not_run = mutate.select_changed(
            self.mutants(), [], 1, 0)
        self.assertEqual((len(chosen), len(suppressed), not_run),
                         (120, 0, 0))

    def test_no_budget_means_no_seed(self):
        one = mutate.select_changed(self.mutants(), [], 1, 0)
        two = mutate.select_changed(self.mutants(), [], 2, 0)
        self.assertEqual(one, two)

    def test_a_budget_still_leaves_the_surplus_not_run(self):
        chosen, _, not_run = mutate.select_changed(self.mutants(), [], 1, 30)
        self.assertEqual((len(chosen), not_run), (30, 10))

    def test_the_shards_of_the_nightly_selection_tile_it(self):
        chosen, suppressed, _ = mutate.select_changed(
            self.mutants(), [], 1, 0)
        every = mutate.number(chosen + suppressed)
        shards = [mutate.shard_of(every, k, 7) for k in range(1, 8)]
        self.assertEqual([m["id"] for sh in shards for m in sh],
                         [m["id"] for m in every])

    def test_tla_shards_share_out_each_module(self):
        # A survivor of a module costs a run of every killer, a killed mutant
        # a few seconds: the survivors of one module must not fall to one shard.
        every = mutate.number(
            [mutant(file=name, line=i, lang="tla")
             for name in ("formal/a.tla", "formal/b.tla")
             for i in range(1, 8)])
        shards = [mutate.shard_of(every, k, 3) for k in range(1, 4)]
        self.assertCountEqual([m["id"] for sh in shards for m in sh],
                              [m["id"] for m in every])
        for shard in shards:
            of_a = sum(m["file"] == "formal/a.tla" for m in shard)
            self.assertIn((of_a, len(shard) - of_a), {(2, 2), (2, 3), (3, 2)})

    def test_changed_hands_its_shard_and_no_budget_to_run(self):
        argv = ["changed", "--range", "a..b", "--result", "r.json",
                "--max-mutants", "0", "--time-budget", "0",
                "--shard", "3/9"]
        with tempfile.TemporaryDirectory() as tmp:
            argv[argv.index("r.json")] = os.path.join(tmp, "r.json")
            with mock.patch.object(mutate, "candidates",
                                   return_value=self.mutants()), \
                    mock.patch.object(mutate, "run",
                                      return_value=0) as run, \
                    redirect_stderr(io.StringIO()):
                mutate.main(argv)
            args = run.call_args[0][0]
            self.assertEqual((args.shard, args.max_mutants, args.not_run),
                             ("3/9", 0, 0))
            self.assertEqual(
                120, len(read_json(os.path.join(tmp, "r.json.mutants.json"))))


class ShardAndExitTest(unittest.TestCase):

    def test_shards_are_contiguous_disjoint_and_cover_everything(self):
        mutants = [{"id": i} for i in range(1, 278)]
        shards = [mutate.shard_of(mutants, k, 6) for k in range(1, 7)]
        ids = [m["id"] for sh in shards for m in sh]
        self.assertEqual(ids, list(range(1, 278)))
        self.assertTrue(all(len(sh) in (46, 47) for sh in shards))
        for sh in shards:
            self.assertEqual([m["id"] for m in sh],
                             list(range(sh[0]["id"], sh[0]["id"] + len(sh))))

    def test_exit_codes(self):
        killed, survived, error = ({"status": s} for s in (
            "killed", "survived", "error"))
        self.assertEqual(mutate.exit_code([killed], False), 0)
        # a finding
        self.assertEqual(mutate.exit_code([killed, survived], False), 0)
        # per push
        self.assertEqual(mutate.exit_code([killed, survived], True), 1)
        # tooling
        self.assertEqual(mutate.exit_code([survived, error], False), 2)
        self.assertEqual(mutate.exit_code([survived, error], True), 2)
        self.assertEqual(mutate.exit_code([], True), 0)


class ReachRunTest(unittest.TestCase):
    """`run --reach` over canned drop-branch mutants of one file, with a
    fake bazel (python) that fails a test label when the tree holds
    `KILL:LABEL` and no `HIDES`, fails to build when it holds BUILDFAIL, and
    logs each `test` with its labels."""

    SOURCE = "".join("int v%d = V%d;\n" % (i, i) for i in range(8))
    FAKE = """#!/usr/bin/env python3
import sys
a = sys.argv[1:]
log = open(%r, "a")
if "test" not in a:
    sys.exit(0)
text = open("dcfs/a.cc").read()
labels = [x for x in a if x.startswith("//")]
log.write(" ".join(labels) + ("  keep_going" if "--keep_going" in a
                               else "") + "\\n")
if "BUILDFAIL" in text:
    print("dcfs/a.cc:1:1: error: boom")
    sys.exit(1)
if "OTHERFAIL" in text and "--keep_going" in a:
    print("other/b.cc:3:1: error: boom")
    sys.exit(1)
bad = [l for l in labels if "KILL:" + l in text and "HIDES" not in text]
for l in bad:
    print("FAIL: " + l)
sys.exit(3 if bad else 0)
"""
    KNOWN = {"kinds": {"//dcfs:unit_test": "inside",
                       "//dcfs:other_test": "inside",
                       "//test:g1": "outside", "//test:g2": "outside"},
             "outside": ["//test:g1", "//test:g2"],
             "usual": ["//dcfs:other_test", "//dcfs:unit_test"],
             "not_run": {"medium": 0, "large": 0, "enormous": 0}}

    def setUp(self):
        patcher = mock.patch.dict(os.environ, {
            "GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "maintenance.auto",
            "GIT_CONFIG_VALUE_0": "false", "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0"})
        patcher.start()
        self.addCleanup(patcher.stop)
        self.dir = tempfile.mkdtemp(dir=os.environ.get("TEST_TMPDIR"))
        self.repo = os.path.join(self.dir, "repo")
        os.makedirs(os.path.join(self.repo, "dcfs"))
        with open(os.path.join(self.repo, "dcfs/a.cc"), "w") as f:
            f.write(self.SOURCE)
        for cmd in (["init", "-q"], ["add", "."],
                    ["-c", "user.name=t", "-c", "user.email=t@t", "commit",
                     "-qm", "x"]):
            subprocess.run(["git", *cmd], cwd=self.repo, check=True)
        self.calls = os.path.join(self.dir, "calls.log")
        self.bazel = os.path.join(self.dir, "fakebazel")
        with open(self.bazel, "w") as f:
            f.write(self.FAKE % self.calls)
        os.chmod(self.bazel, os.stat(self.bazel).st_mode | stat.S_IXUSR)
        self.gate, _ = write_standin_gate(self.dir)
        self.mutants = os.path.join(self.dir, "mutants.json")
        self.reach = os.path.join(self.dir, "reach.json")

    def write(self, specs, reach):
        """specs: (line, word, replacement) of the condition `Vn` of line
        n (from 0): `never` needs the true side. reach: {line: {side:
        [tests]}}."""
        tests = sorted({t for sides in reach.values()
                        for ts in sides.values() for t in ts})
        lines = {"dcfs/a.cc:%d" % n: {
            side: [tests.index(t) for t in ts]
            for side, ts in sides.items()} for n, sides in reach.items()}
        with open(self.reach, "w") as f:
            json.dump({"tests": tests, "unknown": [], "lines": lines}, f)
        ms = []
        for i, (n, word, replacement) in enumerate(specs, 1):
            start = self.SOURCE.index("V%d" % n)
            ms.append({
                "id": i, "file": "dcfs/a.cc", "function": "f", "line": n,
                "operator": "drop-branch", "target": "//dcfs:a",
                "op": "drop-branch %s if" % word, "start": start,
                "end": start + 2, "replacement": replacement,
                "before": "V%d" % n})
        with open(self.mutants, "w") as f:
            json.dump(ms, f)

    def run_reach(self, batch=20, tweak=None):
        args = mutate.argparse.Namespace(
            workspace=self.repo, mutants=self.mutants,
            result=os.path.join(self.dir, "res.json"), sample=0, seed=1,
            only="", shard="", timeout=60,
            killers="//dcfs:other_test //dcfs:unit_test",
            fail_on_survivor=False, show_output=False, survivors_out="",
            bazel=self.bazel, gate=self.gate, equivalent="", baseline=True,
            baseline_timeout=60, summary_out="", reach=self.reach,
            batch=batch, free_disk=lambda path: mutate.DISK_FLOOR_BYTES)
        if tweak:
            tweak(args)
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(mutate, "kinds_of_tests",
                               return_value=self.KNOWN), redirect_stdout(
                                   out), redirect_stderr(err):
            rc = mutate.run(args)
        self.err = err.getvalue()
        return rc, {r["id"]: r for r in read_json(args.result)}, out.getvalue()

    def calls_after_baseline(self):
        return read_lines(self.calls)[2:]

    def test_the_tests_that_saw_the_side_run_first_and_a_kill_is_a_kill(self):
        self.write([(0, "never", "KILL://test:g2")],
                   {0: {"true": ["//test:g2", "//dcfs:unit_test"],
                        "false": ["//test:g1"]}})
        rc, got, _ = self.run_reach()
        r = got[1]
        self.assertEqual((r["status"], r["killer"], r["killer_kind"]),
                         ("killed", "//test:g2", "outside"))
        # Only the test that saw the true side ran: not g1, not the usual.
        self.assertEqual(self.calls_after_baseline()[0], "//test:g2")

    def test_the_other_side_is_the_one_an_always_true_mutant_needs(self):
        self.write([(0, "always", "KILL://test:g1")],
                   {0: {"true": ["//test:g2"], "false": ["//test:g1"]}})
        self.assertEqual(self.run_reach()[1][1]["killer"], "//test:g1")
        self.assertEqual(self.calls_after_baseline()[0], "//test:g1")

    def test_a_kill_by_a_test_linking_the_library_takes_the_outside_part(
            self):
        # A runs the outside test that saw the side (g1), which passes, then
        # the unit test, which kills; g2, which did not see it, has not run.
        self.write([(0, "never", "KILL://dcfs:unit_test"),
                    (1, "never", "KILL://dcfs:unit_test KILL://test:g2")],
                   {0: {"true": ["//test:g1", "//dcfs:unit_test"]},
                    1: {"true": ["//test:g1", "//dcfs:unit_test"]}})
        rc, got, _ = self.run_reach()
        self.assertEqual((got[1]["killer"], got[1]["killer_kind"]),
                         ("//dcfs:unit_test", "inside"))
        # g2 fails with the second mutant: the outside part of B finds it.
        self.assertEqual((got[2]["killer"], got[2]["killer_kind"]),
                         ("//test:g2", "outside"))
        self.assertTrue(got[1]["outside_ran"])
        self.assertEqual(got[1]["outside_confirmed_in"], 1)

    def test_a_mutant_no_test_reaches_is_judged_by_every_test(self):
        self.write([(0, "never", "KILL://dcfs:other_test")],
                   {0: {"true": [], "false": ["//test:g1"]}})
        rc, got, _ = self.run_reach()
        self.assertEqual((got[1]["status"], got[1]["killer"]),
                         ("killed", "//dcfs:other_test"))
        # Until then its line of the progress does not call it a survivor.
        self.assertIn("never if: unconfirmed (", self.err)
        self.assertNotIn("survived (", self.err)

    def test_a_mutant_that_another_hides_is_no_survivor(self):
        for killer in ("//dcfs:other_test", "//test:g1"):
            with self.subTest(killer=killer):
                self.write([(0, "never", "HIDES"),
                            (1, "never", "KILL:" + killer)], {})
                _, got, _ = self.run_reach()
                self.assertEqual(got[1]["status"], "survived")
                self.assertEqual((got[2]["status"], got[2]["killer"]),
                                 ("killed", killer))

    def test_a_red_batch_is_split_until_the_red_has_its_mutant(self):
        specs = [(n, "never", "ok") for n in range(3)]
        specs.append((3, "never", "KILL://dcfs:other_test"))
        self.write(specs, {})
        rc, got, out = self.run_reach(batch=4)
        self.assertEqual([got[i]["status"] for i in sorted(got)],
                         ["survived"] * 3 + ["killed"])
        self.assertEqual(got[4]["killer"], "//dcfs:other_test")
        self.assertEqual(got[4]["killer_kind"], "inside")

    def test_a_batch_that_does_not_build_is_split(self):
        specs = [(0, "never", "ok"), (1, "never", "BUILDFAIL"),
                 (2, "never", "ok")]
        self.write(specs, {})
        rc, got, _ = self.run_reach()
        self.assertEqual([got[i]["status"] for i in (1, 2, 3)],
                         ["survived", "invalid", "survived"])

    def test_after_a_batch_that_passes_each_mutant_runs_alone(self):
        self.write([(n, "always", "ok") for n in range(4)], {})
        rc, got, _ = self.run_reach()
        self.assertEqual([r["status"] for r in got.values()],
                         ["survived"] * 4)
        runs = [c for c in self.calls_after_baseline() if "keep_going" in c]
        # The outside tests and the usual set: once for all, once for each.
        self.assertEqual(len(runs), 2 + 4 * 2)
        self.assertIn("//test:g1 //test:g2", runs[0])
        self.assertIn("//dcfs:unit_test", runs[1])

    def test_mutants_of_one_condition_or_overlapping_text_never_share_a_tree(
            self):
        def m(start, end):
            return {"file": "f.cc", "start": start, "end": end}
        a, b, c, d = m(0, 10), m(0, 10), m(5, 8), m(10, 12)
        got = mutate.batches([a, b, c, d], 20)
        self.assertEqual([len(x) for x in got], [2, 1, 1])
        self.assertEqual(got[0], [a, d])
        for batch in got:
            for x in batch:
                for y in batch:
                    self.assertTrue(x is y or not mutate.overlap(x, y))
        self.assertEqual(
            [len(x) for x in mutate.batches([m(i, i + 1) for i in range(5)],
                                            2)], [2, 2, 1])

    def test_the_two_mutants_of_a_condition_are_judged_in_other_batches(self):
        self.write([(0, "never", "ok"), (0, "always", "ok")], {})
        rc, got, _ = self.run_reach()
        self.assertEqual([r["outside_confirmed_in"] for r in got.values()],
                         [1, 1])

    def test_the_tree_is_whole_again_after_a_batch(self):
        self.write([(0, "never", "ok"), (2, "never", "ok")], {})
        self.run_reach()
        with open(os.path.join(self.repo, "dcfs/a.cc")) as f:
            self.assertEqual(f.read(), self.SOURCE)

    def test_an_outside_part_that_ends_in_an_error_leaves_the_kill_of_a(
            self):
        self.write([(0, "never", "KILL://dcfs:unit_test OTHERFAIL")],
                   {0: {"true": ["//test:g1", "//dcfs:unit_test"]}})
        rc, got, out = self.run_reach()
        r = got[1]
        self.assertEqual((r["status"], r["killer"], r["killer_kind"]),
                         ("killed", "//dcfs:unit_test", "inside"))
        self.assertTrue(r["outside_unknown"])
        self.assertIn("outside tests not known", out)

    def test_what_a_batch_settled_is_written_before_the_next_batch(self):
        self.write([(0, "never", "ok"), (1, "never", "ok")], {})
        real, calls = mutate.run_phases, []

        def run_phases(*a, **kw):
            if kw.get("keep_going"):
                calls.append(1)
                if len(calls) == 2:
                    raise RuntimeError("stopped in B")
            return real(*a, **kw)
        with mock.patch.object(mutate, "run_phases", run_phases):
            with self.assertRaises(RuntimeError):
                self.run_reach(batch=1)
        got = {r["id"]: r for r in read_json(os.path.join(
            self.dir, "res.json"))}
        self.assertEqual(got[1].get("outside_confirmed_in"), 1)
        self.assertNotIn("outside_confirmed_in", got[2])

    def test_the_time_budget_also_ends_phase_b(self):
        self.write([(0, "never", "ok"), (1, "never", "ok")], {})
        times = iter([0, 0, 0])  # phase A twice, B's first batch
        rc, got, out = self.run_reach(batch=1, tweak=lambda a: (
            setattr(a, "deadline", 1000),
            setattr(a, "clock", lambda: next(times, 2000))))
        self.assertEqual(got[1]["outside_confirmed_in"], 1)
        # Both are unconfirmed: the first has had only the outside part.
        self.assertEqual(got[1]["status"], "unconfirmed")
        self.assertEqual(got[2]["status"], "unconfirmed")
        self.assertNotIn("outside_confirmed_in", got[2])
        self.assertIn("2 not run (time budget)", self.err)

    def test_the_disk_floor_ends_phase_b_and_counts_the_unconfirmed(self):
        self.write([(0, "never", "ok"), (1, "never", "ok")], {})
        floors = iter([mutate.DISK_FLOOR_BYTES] * 3)
        rc, got, out = self.run_reach(batch=1, tweak=lambda a: setattr(
            a, "free_disk", lambda path: next(floors, 0)))
        self.assertEqual(got[2]["status"], "unconfirmed")
        self.assertIn("2 not run (disk nearly full)", self.err)
        self.assertEqual(rc, 2)

    def test_a_disk_that_is_free_again_does_not_go_on(self):
        # Going on would run the usual killers of a mutant whose outside
        # tests were left out, and call it a survivor.
        self.write([(0, "never", "ok")], {})
        floors = iter([mutate.DISK_FLOOR_BYTES, 0])  # phase A, phase B
        rc, got, out = self.run_reach(tweak=lambda a: setattr(
            a, "free_disk",
            lambda path: next(floors, mutate.DISK_FLOOR_BYTES)))
        self.assertEqual(got[1]["status"], "unconfirmed")
        self.assertFalse(got[1]["outside_ran"])
        self.assertEqual(rc, 2)

    def test_a_batch_holds_every_mutant_and_the_pragma_once(self):
        self.write([(0, "never", "AA"), (2, "never", "BB")], {})
        ms = read_json(self.mutants)
        with mutate.applied(self.repo, ms):
            text = read_text(os.path.join(self.repo, "dcfs/a.cc"))
        self.assertEqual(text.count("#pragma"), 1)
        self.assertIn("int v0 = AA;", text)
        self.assertIn("int v2 = BB;", text)
        self.assertIn("int v1 = V1;", text)

    def test_the_line_with_no_branch_records_is_judged_by_those_that_ran(
            self):
        known = {"outside": ["//test:g1"], "usual": ["//dcfs:unit_test"]}
        reach = {"tests": ["//test:g1", "//dcfs:unit_test"],
                 "lines": {"dcfs/a.cc:3": {"ran": [1]},
                           "dcfs/a.cc:4": {"true": [0], "false": [1],
                                           "ran": [0, 1]}}}
        never = {"file": "dcfs/a.cc", "line": 3, "op": "drop-branch never if"}
        self.assertEqual(mutate.reached(reach, known, never),
                         ([], ["//dcfs:unit_test"]))
        never["line"] = 4
        self.assertEqual(mutate.reached(reach, known, never),
                         (["//test:g1"], []))
        never["op"] = "drop-branch always if"
        self.assertEqual(mutate.reached(reach, known, never),
                         ([], ["//dcfs:unit_test"]))
        never["line"] = 99
        self.assertEqual(mutate.reached(reach, known, never), ([], []))


class RunEndToEndTest(unittest.TestCase):
    """`run` over a canned mutants file in a throwaway git repository, with a
    fake bazel whose verdict is in the mutated file: KILL fails a test (exit 3),
    BAD is a tooling error (exit 2), anything else passes (survives)."""

    def setUp(self):
        # No background maintenance or gc in the repo: it could outlive the
        # test and race its cleanup.
        patcher = mock.patch.dict(os.environ, {
            "GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "maintenance.auto",
            "GIT_CONFIG_VALUE_0": "false", "GIT_CONFIG_KEY_1": "gc.auto",
            "GIT_CONFIG_VALUE_1": "0"})
        patcher.start()
        self.addCleanup(patcher.stop)
        self.dir = tempfile.mkdtemp(dir=os.environ.get("TEST_TMPDIR"))
        self.repo = os.path.join(self.dir, "repo")
        os.makedirs(os.path.join(self.repo, "dcfs"))
        with open(os.path.join(self.repo, "dcfs/a.cc"), "w") as f:
            f.write("int f() { return XXXX; }\n")
        for cmd in (["init", "-q"], ["add", "."],
                    ["-c", "user.name=t", "-c", "user.email=t@t", "commit",
                     "-qm", "x"]):
            subprocess.run(["git", *cmd], cwd=self.repo, check=True)
        self.bazel = os.path.join(self.dir, "fakebazel")
        self.gate, self.gate_log = write_standin_gate(self.dir)
        self.log = os.path.join(self.dir, "bazel.log")
        with open(self.bazel, "w") as f:
            f.write(
                "#!/bin/sh\n"
                "echo \"$@\" >> %s\n"
                "while case \"$1\" in --*) true;; *) false;; esac; do "
                "shift; done\n"
                "case \"$1\" in shutdown|clean) exit 0;; esac\n"
                "case \"$*\" in *//test:guest*) "
                "if grep -q REDOUTSIDE dcfs/a.cc; then "
                "echo 'FAIL: //test:guest'; exit 3; fi;; esac\n"
                "if grep -q KILL dcfs/a.cc; then "
                "echo 'FAIL: //dcfs:x_test'; exit 3; fi\n"
                "if grep -q FLAKY dcfs/a.cc; then "
                "case \"$*\" in *--nocache_test_results*) exit 0;; esac; "
                "echo 'FAIL: //dcfs:x_test'; exit 3; fi\n"
                "if grep -q SLOW dcfs/a.cc; then sleep 5; fi\n"
                "if grep -q INVALID dcfs/a.cc; then "
                "echo 'dcfs/a.cc:1:20: error: expected expression'; "
                "exit 1; fi\n"
                "if grep -q BUILDFAIL dcfs/a.cc; then "
                "echo 'other/b.cc:3:1: error: boom'; exit 1; fi\n"
                "if grep -q BAD dcfs/a.cc; then exit 2; fi\n"
                "exit 0\n" % self.log)
        os.chmod(self.bazel, os.stat(self.bazel).st_mode | stat.S_IXUSR)
        self.mutants = os.path.join(self.dir, "mutants.json")
        self.equivalent = ""
        self.timeout = 60

    def write_mutants(self, replacements):
        ms = [{"id": i, "file": "dcfs/a.cc", "function": "f", "line": 1,
               "op": "negate-if", "start": 17, "end": 21, "replacement": r,
               "before": "XXXX"}
              for i, r in enumerate(replacements, 1)]
        with open(self.mutants, "w") as f:
            json.dump(ms, f)

    def run_tool(self, *extra):
        args = self.args(*extra)
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            return mutate.run(args)

    def args(self, *extra):
        return mutate.argparse.Namespace(
            workspace=self.repo, mutants=self.mutants,
            result=os.path.join(self.dir, "res.json"),
            sample=0, seed=1, only="", shard="", timeout=self.timeout,
            killers="//dcfs:x_test",
            fail_on_survivor="--fail-on-survivor" in extra, show_output=False,
            survivors_out=os.path.join(self.dir, "survivors.txt"),
            bazel=self.bazel, gate=self.gate, equivalent=self.equivalent,
            baseline=True, baseline_timeout=60,
            free_disk=lambda path: mutate.DISK_FLOOR_BYTES,
            summary_out=os.path.join(self.dir, "summary.md"))

    def test_a_survivor_is_a_finding_on_the_schedule_a_failure_per_push(self):
        self.write_mutants(["KILL", "ok", "KILL"])
        self.assertEqual(self.run_tool(), 0)
        survivors = read_text(os.path.join(self.dir, "survivors.txt"))
        self.assertIn("SURVIVOR dcfs/a.cc:1 in f", survivors)
        self.assertEqual(survivors.count("SURVIVOR"), 1)
        results = read_json(os.path.join(self.dir, "res.json"))
        self.assertEqual([r["status"] for r in results],
                         ["killed", "survived", "killed"])
        self.assertEqual(self.run_tool("--fail-on-survivor"), 1)

    def test_every_bazel_run_goes_through_the_gate(self):
        self.write_mutants(["KILL", "ok"])
        self.assertEqual(self.run_tool(), 0)
        ran = read_lines(self.log)
        self.assertTrue(ran)
        # What the gate admitted is what Bazel ran, command for command: the
        # baseline, the mutants and the expunge of the scratch tree.
        self.assertEqual(read_lines(self.gate_log), ran)

    def test_the_baseline_and_every_mutant_use_the_jobs_asked_for(self):
        self.write_mutants(["KILL", "ok", "FLAKY"])
        args = self.args()
        args.jobs = 4
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            mutate.run(args)
        tests = [line.split() for line in read_lines(self.log)
                 if " test " in " " + line + " "]
        self.assertGreater(len(tests), 3)  # the baseline, mutants, reruns
        for line in tests:
            self.assertIn("--jobs=4", line)
            self.assertIn("--local_test_jobs=4", line)

    def test_the_baseline_and_every_mutant_run_with_the_same_disk_cache(
            self):
        # Bazel runs every action again when --disk_cache changes between
        # builds (measured in a two-genrule workspace), so the baseline's
        # warm results served no mutant: the first mutant of a shard took
        # 1,069 to 1,800 s (run 51371972206). No call names a disk cache of
        # its own: all use the one `.bazelrc` sets.
        self.write_mutants(["KILL", "ok", "FLAKY"])
        self.run_tool()
        tests = [line for line in read_lines(self.log)
                 if " test " in " " + line + " "]
        self.assertGreater(len(tests), 3)  # the baseline, mutants, reruns
        for line in read_lines(self.log):
            self.assertNotIn("disk_cache", line)

    def test_no_survivor_passes_per_push(self):
        self.write_mutants(["KILL", "KILL"])
        self.assertEqual(self.run_tool("--fail-on-survivor"), 0)
        self.assertEqual(read_text(os.path.join(self.dir, "survivors.txt")), "")

    def test_a_tooling_error_fails_both_modes(self):
        self.write_mutants(["KILL", "BAD"])
        self.assertEqual(self.run_tool(), 2)
        self.assertEqual(self.run_tool("--fail-on-survivor"), 2)

    def test_a_suppressed_mutant_is_not_run_and_counted_apart(self):
        self.write_mutants(["KILL", "ok", "BAD"])
        path = os.path.join(self.dir, "equivalent.txt")
        with open(path, "w") as f:
            f.write(json.dumps({
                "file": "dcfs/a.cc", "function": "f", "op": "negate-if",
                "before": "XXXX", "after": "BAD", "reason": "never runs"}))
        self.equivalent = path
        self.assertEqual(self.run_tool("--fail-on-survivor"), 1)  # not 2
        results = read_json(os.path.join(self.dir, "res.json"))
        self.assertEqual(sorted(r["status"] for r in results),
                         ["killed", "suppressed", "survived"])
        suppressed = [r for r in results if r["status"] == "suppressed"][0]
        self.assertEqual(suppressed["reason"], "never runs")
        summary = read_text(os.path.join(self.dir, "summary.md"))
        self.assertIn("| negate-if | 1 | 1 | 0 | 1 | 0 | 0 | 3 |", summary)

    def test_the_time_budget_leaves_the_remaining_mutants_not_run(self):
        self.write_mutants(["KILL", "KILL", "KILL", "KILL"])
        ticks = iter(range(0, 1000, 10))  # a fake clock: 10 s per look
        extra = {"deadline": 25, "clock": lambda: next(ticks)}
        args = self.args()
        for k, v in extra.items():
            setattr(args, k, v)
        with redirect_stdout(io.StringIO()), redirect_stderr(
                io.StringIO()) as err:
            code = mutate.run(args)
        self.assertEqual(code, 0)  # not an error
        results = read_json(os.path.join(self.dir, "res.json"))
        self.assertEqual(len(results), 3)  # looks at 0, 10, 20; 30 > 25
        self.assertIn("1 not run (time budget)", err.getvalue())

    def test_a_disk_below_the_floor_ends_the_run_as_a_tooling_error(self):
        # A test that meets a full disk fails, and fails again when it is
        # confirmed: a false kill. So no mutant starts below the floor, and
        # the run is an error, or the nightly would mark its range as done.
        self.write_mutants(["KILL", "KILL", "KILL"])
        free = iter([mutate.DISK_FLOOR_BYTES, mutate.DISK_FLOOR_BYTES - 1])
        args = self.args()
        args.free_disk = lambda path: next(free)
        with redirect_stdout(io.StringIO()), redirect_stderr(
                io.StringIO()) as err:
            code = mutate.run(args)
        self.assertEqual(code, 2)
        self.assertEqual(self.statuses(), ["killed"])
        self.assertIn("2 not run (disk nearly full)", err.getvalue())

    def test_what_a_mutant_adds_to_the_disk_cache_goes_with_it(self):
        # Every mutant's objects, programs and images, about 1 GB, are of no
        # use after it: seven of the night's shards ran out of disk after 57
        # to 75 mutants (run 51616498612).
        cache = os.path.join(self.dir, "cache")

        def put(*paths):
            for path in paths:
                full = os.path.join(cache, path)
                os.makedirs(os.path.dirname(full), exist_ok=True)
                with open(full, "w") as f:
                    f.write("x")

        put("cas/aa/restored", "ac/bb/restored", "gc/lock")
        real, seen = mutate.run_phases, []

        def run_phases(args, src, *rest):
            who = "baseline" if "XXXX" in read_text(
                os.path.join(src, "dcfs/a.cc")) else "mutant"
            seen.append((who, os.path.exists(
                os.path.join(cache, "cas/cc/mutant"))))
            put(*(d + "/" + who for d in ("cas/aa", "ac/bb", "cas/cc")))
            return real(args, src, *rest)

        self.write_mutants(["ok", "ok"])
        args = self.args()
        args.trim_disk_cache = cache
        with mock.patch.object(mutate, "run_phases", run_phases), \
                redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            self.assertEqual(mutate.run(args), 0)
        self.assertEqual(seen, [("baseline", False), ("mutant", False),
                                ("mutant", False)])
        left = sorted(os.path.relpath(os.path.join(top, name), cache)
                      for top, _, names in os.walk(cache) for name in names)
        self.assertEqual(left, [
            "ac/bb/baseline", "ac/bb/restored", "cas/aa/baseline",
            "cas/aa/restored", "cas/cc/baseline", "gc/lock"])

    def test_a_disk_cache_that_is_not_there_is_refused(self):
        # A baseline leaves entries, so none is another directory than
        # Bazel's: nothing would be taken out, and nothing said.
        self.write_mutants(["ok"])
        args = self.args()
        args.trim_disk_cache = os.path.join(self.dir, "elsewhere")
        with redirect_stdout(io.StringIO()), redirect_stderr(
                io.StringIO()) as err, self.assertRaises(SystemExit) as end:
            mutate.run(args)
        self.assertEqual(end.exception.code, 2)
        self.assertIn("elsewhere", err.getvalue())

    def test_the_disk_floor_is_above_the_gates_own_bound(self):
        # Below that bound the gate refuses each Bazel run, and every mutant
        # left is an error of its own (run 51616498612: 381 of them).
        bound = re.search(r"^MIN_FREE_BYTES = (\d+) \* 2\*\*30$",
                          read_text(ARGS["gate"]), re.M)
        self.assertGreater(mutate.DISK_FLOOR_BYTES,
                           int(bound.group(1)) * 2**30)

    def statuses(self):
        results = read_json(os.path.join(self.dir, "res.json"))
        return [r["status"] for r in results]

    def test_a_kill_that_passes_when_rerun_is_flaky(self):
        self.write_mutants(["KILL", "FLAKY"])
        self.assertEqual(self.run_tool("--fail-on-survivor"), 0)
        self.assertEqual(self.statuses(), ["killed", "flaky"])
        self.assertIn("--nocache_test_results", read_text(self.log))

    def test_a_build_error_in_the_mutated_file_is_invalid(self):
        self.write_mutants(["INVALID"])
        self.assertEqual(self.run_tool(), 0)
        self.assertEqual(self.statuses(), ["invalid"])

    def test_a_build_error_elsewhere_is_a_tooling_error(self):
        self.write_mutants(["BUILDFAIL"])
        self.assertEqual(self.run_tool(), 2)
        self.assertEqual(self.statuses(), ["error"])

    def test_a_run_out_of_time_is_not_judged(self):
        # The invocation's limit, not a test's (Bazel names a test that hangs):
        # slow tests that all pass would else look like a kill.
        self.timeout = 1
        self.write_mutants(["SLOW"])
        self.assertEqual(self.run_tool(), 2)
        r = read_json(os.path.join(self.dir, "res.json"))[0]
        self.assertEqual((r["status"], r["killer"]), ("error", ""))
        self.assertIn("out of time", r["tail"])

    def test_the_output_base_and_scratch_tree_are_removed(self):
        self.write_mutants(["KILL"])
        self.run_tool()
        log = read_text(self.log)
        base = re.search(r"--output_base=(\S+)", log).group(1)
        self.assertIn("clean --expunge", log)
        self.assertFalse(os.path.exists(os.path.dirname(base)))

    def test_a_failure_while_copying_still_removes_the_scratch_tree(self):
        made = []
        real = tempfile.mkdtemp

        def mkdtemp(*a, **kw):
            made.append(real(*a, **kw))
            return made[-1]

        def broken(workspace, dest):
            raise OSError("disk full")
        self.write_mutants(["KILL"])
        with mock.patch.object(tempfile, "mkdtemp", mkdtemp), \
                mock.patch.object(mutate, "copy_tree", broken):
            with self.assertRaises(OSError):
                self.run_tool()
        self.assertTrue(made)
        self.assertFalse(os.path.exists(made[0]))

    def test_sigterm_becomes_an_exit_so_that_cleanup_runs(self):
        old = signal.getsignal(signal.SIGTERM)
        try:
            mutate.install_sigterm()
            with self.assertRaises(SystemExit):
                signal.raise_signal(signal.SIGTERM)
        finally:
            signal.signal(signal.SIGTERM, old)

    def test_a_failing_baseline_is_a_tooling_error_and_runs_no_mutant(self):
        # The unmutated tree fails the killers: no verdict would mean
        # anything (every mutant would look killed).
        with open(os.path.join(self.repo, "dcfs/a.cc"), "w") as f:
            f.write("int f() { return KILL; }\n")
        self.write_mutants(["ok", "ok"])
        self.assertEqual(self.run_tool(), 2)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "res.json")))

    def run_outside(self, source, replacement):
        """(exit status, results or None) of a run with --outside-tests of
        one drop-branch mutant of `source`."""
        with open(os.path.join(self.repo, "dcfs/a.cc"), "w") as f:
            f.write(source)
        self.write_mutants([replacement])
        with open(self.mutants) as f:
            mutants = json.load(f)
        mutants[0].update(operator="drop-branch", target="//dcfs:a")
        with open(self.mutants, "w") as f:
            json.dump(mutants, f)
        args = self.args()
        args.outside_tests = True
        kinds = {"kinds": {"//test:guest": "outside"},
                 "outside": ["//test:guest"],
                 "not_run": {"medium": 0, "large": 0, "enormous": 0}}
        with mock.patch.object(mutate, "kinds_of_tests",
                               return_value=kinds), redirect_stdout(
                                   io.StringIO()), redirect_stderr(
                                       io.StringIO()):
            rc = mutate.run(args)
        path = os.path.join(self.dir, "res.json")
        return rc, read_json(path) if os.path.exists(path) else None

    def test_an_outside_test_that_fails_unmutated_is_no_kill(self):
        # The usual killers pass on this tree, and the outside test does not:
        # it would have killed every mutant.
        self.assertEqual(
            self.run_outside("int f() { return XXXX; } // REDOUTSIDE\n",
                             "ok"), (2, None))

    def test_the_outside_tests_run_on_the_unmutated_tree_too(self):
        rc, results = self.run_outside("int f() { return XXXX; }\n", "ok")
        self.assertEqual(rc, 0)
        self.assertEqual([r["status"] for r in results], ["survived"])
        runs = [line for line in read_lines(self.log)
                if "//test:guest" in line]
        self.assertEqual(len(runs), 2)  # the baseline and the mutant

    def test_a_target_this_platform_cannot_run_is_skipped(self):
        # Named by its label, such a target ends the whole invocation: every
        # mutant of run 51801083608 was an error for two of 211.
        self.run_outside("int f() { return XXXX; }\n", "KILL")
        tests = [line.split() for line in read_lines(self.log)]
        tests = [words for words in tests if "test" in words]
        self.assertGreater(len(tests), 3)  # two phases, the mutant, a rerun
        for words in tests:
            self.assertIn("--skip_incompatible_explicit_targets", words)

    def test_a_shard_runs_only_its_range(self):
        self.write_mutants(["ok", "ok", "ok", "ok"])
        args_ids = [m["id"] for m in mutate.shard_of(
            read_json(self.mutants), 2, 2)]
        self.assertEqual(args_ids, [3, 4])


if __name__ == "__main__":
    rest = []
    for arg in sys.argv[1:]:
        key, eq, value = arg.partition("=")
        if eq and key in ("arid", "equivalent", "gate"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)
