# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The listing of .github/ci/test.sh: the targets a `--shard` run tests.

A listing that is empty because something failed, or because it ran on nothing,
is no answer (docs/rules/process/fail-no-answer.md): from 2026-10-23 CI's `full`
job listed 0 targets on every shard and passed (`bazel cquery` of
`tests(//...)` analyses a target that fails analysis by design, and test.sh
did not look at its status). test.sh runs here against a stand-in `bazel`
that answers `query` and `cquery` from a table, the way Bazel does:

  `bazel query`   a loading-phase query; it never analyses a target.
  `bazel cquery`  analyses the universe of its expression, so an expression
                  that reaches `tests(//...)` reaches the fixture
                  //third_party/tlaplus:tlc_classes_test_unknown_fixture,
                  which fails analysis by design (tlc.bzl: a resource class
                  it does not know), and exits 1. A query of explicit labels
                  analyses only those.

The path of test.sh and of shard.sh come as test=<path> shard=<path>, and those
of the gate (tools/agents/bazel_gate.py) and the module it imports as
gate=<path> premerge=<path> queue=<path> graph=<path>. test.sh runs the
gate, as in CI, and the gate runs the stand-in: it is the `bazel` first on
PATH, which the gate execs.
"""

import json
import os
import subprocess
import sys
import tempfile
import unittest

import python_script

TEST_SH = ""  # set from the command line: test=<//:.github/ci/test.sh>
SHARD_SH = ""  # set from the command line: shard=<//:.github/ci/shard.sh>
GATE_PY = ""  # set from the command line: gate=<tools/agents/bazel_gate.py>
PREMERGE_PY = ""  # set from the command line: premerge=<.../premerge.py>
QUEUE_PY = ""  # set from the command line: queue=<.../gate_queue.py>
GRAPH_PY = ""  # set from the command line: graph=<.../test_graph.py>

FIXTURE = "//third_party/tlaplus:tlc_classes_test_unknown_fixture"
SIZES = {
    "small": ["//a:small_1", "//a:small_2"],
    "medium": ["//m:medium_1"],
    "large": ["//t:large_a", "//t:large_b", "//t:large_c"],
    "enormous": ["//e:enormous_a"],
}
# Two of the weekly deferred tests of test.sh (`sanitizer_weekly_tests`).
WEEKLY = ["//test/qemu:idle_long_test_uml",
          "//test/qemu:pjdfstest_chown_test_ext4"]

# The stand-in. Its table is the JSON in $STUB_TABLE; it appends every call
# to $STUB_CALLS, one JSON array per line.
STUB = r'''import json, os, re, sys

args = sys.argv[1:]
with open(os.environ["STUB_CALLS"], "a") as f:
    f.write(json.dumps(args) + "\n")
table = json.load(open(os.environ["STUB_TABLE"]))
command = args[0]
if command == "query":
    size = re.search(r"attr\(size, '\^(\w+)\$'", args[1]).group(1)
    if table.get("query_status") or size in table.get("query_fails_for", ()):
        sys.stderr.write("ERROR: query failed (stand-in)\n")
        sys.exit(table.get("query_status") or 1)
    labels = list(table["sizes"][size])
    # A `manual` test is in the loading-phase set of the size unless the
    # expression drops it with `except attr(tags, 'manual...`, like test.sh's.
    if "except attr(tags, 'manual" not in args[1]:
        labels += table.get("manual", {}).get(size, [])
    for label in labels:
        print(label)
elif command == "cquery":
    expression = " ".join(a for a in args[1:] if not a.startswith("--"))
    for arg in args[1:]:
        if arg.startswith("--query_file="):
            expression += open(arg.split("=", 1)[1]).read()
    if table.get("cquery_status") or any(
            label in expression for label in table.get("cquery_fails_on", ())):
        sys.stderr.write("ERROR: cquery failed (stand-in)\n")
        sys.exit(table.get("cquery_status") or 1)
    if "tests(//...)" in expression or %(fixture)r in expression:
        sys.stderr.write("ERROR: %(fixture)s: analysis failed "
                         "(stand-in: unknown resource class)\n")
        sys.exit(1)
    for label in re.findall(r"//[\w/.@-]*:[\w.@-]+", expression):
        print("" if label in table["incompatible"] else label)
else:
    sys.stderr.write("stand-in bazel: unexpected %%r\n" %% (args,))
    sys.exit(2)
'''


class Listing:
    """One run of test.sh against the stand-in."""

    def __init__(self, status, out, err, calls):
        self.status, self.out, self.err, self.calls = status, out, err, calls

    @property
    def labels(self):
        return self.out.split()


class TestShListingTest(unittest.TestCase):

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        root = self.directory.name
        self.work = os.path.join(root, "work")
        os.makedirs(os.path.join(self.work, ".github", "ci"))
        # test.sh runs ./.github/ci/shard.sh from its working directory.
        os.symlink(os.path.abspath(SHARD_SH),
                   os.path.join(self.work, ".github", "ci", "shard.sh"))
        # test.sh runs tools/agents/bazel_gate.py from its working directory
        # too; the gate imports premerge, gate_queue and test_graph from the
        # directory it is run from.
        agents = os.path.join(self.work, "tools", "agents")
        os.makedirs(agents)
        for path in (GATE_PY, PREMERGE_PY, QUEUE_PY, GRAPH_PY):
            os.symlink(os.path.abspath(path),
                       os.path.join(agents, os.path.basename(path)))
        self.bin = os.path.join(root, "bin")
        os.makedirs(self.bin)
        # The interpreter of the stand-in: a path no `#!` line holds, as the
        # path of sys.executable is under Bazel on CI (python_script.py).
        self.python = python_script.long_interpreter(
            os.path.join(root, "python"))
        python_script.write_python_script(
            os.path.join(self.bin, "bazel"), STUB % {"fixture": FIXTURE},
            python=self.python)
        # What a stand-in that is not run lets through: execvp goes on to the
        # next directory of PATH, where the real bazelisk would start a Bazel
        # server and hang the test instead of failing it.
        self.later = os.path.join(root, "later")
        os.makedirs(self.later)
        short = os.path.join(root, "py")
        os.symlink(sys.executable, short)
        python_script.write_python_script(
            os.path.join(self.later, "bazel"),
            "import sys\nsys.stderr.write('the later bazel ran\\n')\n"
            "sys.exit(99)\n", python=short)
        # The fixture is a `manual` test of the size large: `bazel query` has
        # it, test.sh must drop it before it analyses anything.
        self.table = {"sizes": dict(SIZES), "incompatible": [],
                      "manual": {"large": [FIXTURE]}}
        self.calls = os.path.join(root, "calls")

    def run_test_sh(self, *args, environment=None):
        table = os.path.join(self.directory.name, "table.json")
        with open(table, "w", encoding="utf-8") as f:
            json.dump(self.table, f)
        environ = dict(os.environ, STUB_TABLE=table, STUB_CALLS=self.calls,
                       PATH=os.pathsep.join(
                           [self.bin, self.later, os.environ["PATH"]]))
        environ.pop("DCFS_CI_KVM", None)
        # The host's trace is not the test's.
        environ.pop("DCFS_BAZEL_GATE_TRACE", None)
        environ.update(environment or {})
        done = subprocess.run(
            ["bash", os.path.abspath(TEST_SH), *args], cwd=self.work,
            env=environ, capture_output=True, text=True, check=False)
        calls = []
        if os.path.exists(self.calls):
            with open(self.calls, encoding="utf-8") as f:
                calls = [json.loads(line) for line in f]
        return Listing(done.returncode, done.stdout, done.stderr, calls)

    def test_every_call_of_bazel_goes_through_the_gate(self):
        # The gate writes a `begin` line to its trace for each client it
        # starts (bazel_gate.trace). query and cquery take no units
        # (bazel_gate.UNMETERED), so the run claims nothing in the host's
        # lock directory.
        trace = os.path.join(self.directory.name, "trace")

        listing = self.run_test_sh(
            "--sizes=large,enormous", "--shard=0/1", "--list",
            environment={"DCFS_BAZEL_GATE_TRACE": trace})

        self.assertEqual(listing.status, 0, listing.err)
        begun = []
        if os.path.exists(trace):
            with open(trace, encoding="utf-8") as f:
                begun = [json.loads(line) for line in f
                         if json.loads(line)["ev"] == "begin"]
        self.assertTrue(listing.calls)
        self.assertEqual(len(begun), len(listing.calls), listing.calls)
        self.assertEqual({line["w"] for line in begun}, {0})

    def test_a_gate_that_cannot_run_bazel_gives_no_listing(self):
        # A `bazel` on PATH that is a script naming the gate is one the gate
        # refuses to exec (bazel_gate.looping_wrapper): the gate exits 1 and
        # the stand-in never runs. That is no answer, not an empty listing.
        shim = os.path.join(self.bin, "bazel")
        os.unlink(shim)  # a link to the launcher: not for writing through
        with open(shim, "w", encoding="utf-8") as f:
            f.write("#!/bin/sh\nexec python3 -I tools/agents/bazel_gate.py "
                    'bazel "$@"\n')
        os.chmod(shim, 0o755)

        listing = self.run_test_sh("--sizes=large", "--shard=0/1", "--list")

        self.assertNotEqual(listing.status, 0, listing.out)
        self.assertEqual(listing.labels, [])
        self.assertIn("bazel_gate: refusing to run", listing.err)
        self.assertEqual(listing.calls, [])

    def test_a_fixture_that_fails_analysis_is_not_in_the_listing(self):
        # Today the cquery of `tests(//...)` reaches the fixture, fails, and
        # the shard lists 0 targets and exits 0 (run 40782487068).
        listing = self.run_test_sh("--sizes=large,enormous", "--shard=0/1",
                                   "--list")

        self.assertEqual(
            (listing.status, sorted(listing.labels)),
            (0, sorted(SIZES["large"] + SIZES["enormous"])), listing.err)
        self.assertNotIn(FIXTURE, listing.out + listing.err)

    def test_the_fixture_is_in_the_query_of_the_stand_in_unless_dropped(self):
        # The stand-in is faithful to the case this is about: the set the
        # query lists has the fixture when the expression does not drop it.
        stub = os.path.join(self.bin, "bazel")
        table = os.path.join(self.directory.name, "table.json")
        with open(table, "w", encoding="utf-8") as f:
            json.dump(self.table, f)
        environ = dict(os.environ, STUB_TABLE=table, STUB_CALLS=self.calls)
        kept = subprocess.run(
            [stub, "query", "attr(size, '^large$', tests(//...))"],
            env=environ, capture_output=True, text=True, check=True)
        dropped = subprocess.run(
            [stub, "query", "attr(size, '^large$', tests(//...)) except "
             "attr(tags, 'manual|xfstests', tests(//...))"],
            env=environ, capture_output=True, text=True, check=True)

        self.assertIn(FIXTURE, kept.stdout.split())
        self.assertNotIn(FIXTURE, dropped.stdout.split())

    def test_an_incompatible_target_is_not_in_the_listing(self):
        self.table["incompatible"] = ["//t:large_b"]

        listing = self.run_test_sh("--sizes=large", "--shard=0/1", "--list")

        self.assertEqual(
            (listing.status, sorted(listing.labels)),
            (0, ["//t:large_a", "//t:large_c"]), listing.err)

    def test_the_set_is_listed_with_query_and_only_it_is_analysed(self):
        # cquery gets the labels `bazel query` listed (the platform
        # compatibility filter), never the expression `tests(//...)`.
        listing = self.run_test_sh("--sizes=large", "--shard=0/1", "--list")

        queries = [c for c in listing.calls if c[0] == "query"]
        cqueries = [c for c in listing.calls if c[0] == "cquery"]
        self.assertEqual(len(queries), 1, listing.calls)
        self.assertIn("tests(//...)", queries[0][1])
        self.assertTrue(cqueries, listing.calls)
        for call in cqueries:
            self.assertFalse(
                any("tests(//...)" in arg for arg in call), call)

    def test_a_failing_query_fails_the_listing(self):
        self.table["query_status"] = 1

        listing = self.run_test_sh("--sizes=large", "--shard=0/1", "--list")

        self.assertNotEqual(listing.status, 0, listing.out)
        self.assertEqual(listing.labels, [])
        self.assertIn("query", listing.err)

    def test_a_failing_cquery_fails_the_listing(self):
        # A real test whose analysis breaks must not be dropped: no
        # --keep_going, which would list the rest and look like a pass.
        self.table["cquery_status"] = 1

        listing = self.run_test_sh("--sizes=large", "--shard=0/1", "--list")

        self.assertNotEqual(listing.status, 0, listing.out)
        self.assertEqual(listing.labels, [])

    def test_a_query_that_fails_for_one_size_fails_the_listing(self):
        # The sizes are listed one after the other: the listing of the
        # others must not look like the whole.
        self.table["query_fails_for"] = ["large"]

        listing = self.run_test_sh("--sizes=large,enormous", "--shard=0/1",
                                   "--list")

        self.assertNotEqual(listing.status, 0, listing.out)
        self.assertEqual(listing.labels, [])

    def test_a_cquery_that_fails_for_one_size_fails_the_listing(self):
        self.table["cquery_fails_on"] = ["//e:enormous_a"]

        listing = self.run_test_sh("--sizes=large,enormous", "--shard=0/1",
                                   "--list")

        self.assertNotEqual(listing.status, 0, listing.out)
        self.assertEqual(listing.labels, [])

    def test_a_failing_listing_does_not_run_bazel_test(self):
        self.table["query_status"] = 1

        listing = self.run_test_sh("--sizes=large", "--shard=0/1")

        self.assertNotEqual(listing.status, 0)
        self.assertEqual(
            [c for c in listing.calls if c[0] == "test"], [])

    def test_an_empty_listing_fails(self):
        self.table["sizes"] = {size: [] for size in SIZES}

        for args in (["--shard=0/1"], ["--shard=0/1", "--list"],
                     ["--tag=nfs"]):
            listing = self.run_test_sh("--sizes=large,enormous", *args)

            self.assertNotEqual(listing.status, 0, args)
            self.assertIn("empty", listing.err, args)
            self.assertEqual(
                [c for c in listing.calls if c[0] == "test"], [], args)

    def test_weekly_lists_only_the_weekly_tests(self):
        self.table["sizes"]["large"] = SIZES["large"] + WEEKLY

        listing = self.run_test_sh("--config=asan", "--weekly", "--list")

        self.assertEqual(
            (listing.status, sorted(listing.labels)), (0, sorted(WEEKLY)),
            listing.err)

    def test_weekly_whose_tests_are_not_in_the_listing_fails(self):
        # This used to print "nothing to test" and exit 0: the weekly run
        # that tested none of the weekly tests looked like a pass. It is a run
        # that tests nothing, and no answer.
        for args in (["--weekly"], ["--weekly", "--list"]):
            listing = self.run_test_sh("--config=asan", *args)

            self.assertNotEqual(listing.status, 0, args)
            self.assertIn("empty", listing.err, args)
            self.assertEqual(
                [c for c in listing.calls if c[0] == "test"], [], args)
            self.assertNotIn("nothing to test", listing.err, args)

    def test_a_listing_whose_every_target_is_incompatible_is_empty(self):
        self.table["incompatible"] = SIZES["large"]

        listing = self.run_test_sh("--sizes=large", "--shard=0/1", "--list")

        self.assertNotEqual(listing.status, 0)

    def test_the_log_names_each_listed_target_with_its_size(self):
        # The log says which targets the run was to test, and of which size.
        listing = self.run_test_sh("--sizes=large,enormous", "--shard=0/1",
                                   "--list")

        lines = [line for line in listing.err.splitlines()
                 if line.startswith("test.sh: listed ")]
        self.assertEqual(
            sorted(lines),
            sorted(["test.sh: listed large " + t for t in SIZES["large"]]
                   + ["test.sh: listed enormous //e:enormous_a"]))

    def test_the_log_names_only_the_targets_of_the_shard(self):
        listing = self.run_test_sh("--sizes=large,enormous", "--shard=1/2",
                                   "--list")

        listed = [line.split()[-1] for line in listing.err.splitlines()
                  if line.startswith("test.sh: listed ")]
        self.assertTrue(listed)
        self.assertEqual(sorted(listed), sorted(listing.labels))

    def test_a_shard_that_is_dealt_no_target_of_a_listed_suite_is_fine(self):
        # 4 targets, 8 shards: shard 7 gets none, and that is not an empty
        # listing.
        listing = self.run_test_sh("--sizes=large,enormous", "--shard=7/8",
                                   "--list")

        self.assertEqual((listing.status, listing.labels), (0, []),
                         listing.err)


if __name__ == "__main__":
    for argument in sys.argv[1:]:
        name, _, value = argument.partition("=")
        if name == "test":
            TEST_SH = value
        elif name == "shard":
            SHARD_SH = value
        elif name == "gate":
            GATE_PY = value
        elif name == "premerge":
            PREMERGE_PY = value
        elif name == "queue":
            QUEUE_PY = value
        elif name == "graph":
            GRAPH_PY = value
    unittest.main(argv=sys.argv[:1])
