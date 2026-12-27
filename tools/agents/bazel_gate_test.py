# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of the Bazel wrapper: the disk check, the client, its signals."""

import contextlib
import getpass
import hashlib
import importlib
import io
import json
import os
import pathlib
import re
import signal
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

# Isolated host runs exclude adjacent modules, as in bash_guard.py.
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bash_guard  # noqa: E402
import test_shards  # noqa: E402


WRAPPER = "python3 -I tools/agents/bazel_gate.py "


def setUpModule():
    """No test sees which Bazel commands this host runs: main() says that on
    stderr, which many cases compare whole. OthersRunningTest alone calls the
    real function, with a /proc of its own."""
    gate = importlib.import_module("bazel_gate")
    OthersRunningTest.others_running = staticmethod(gate.others_running)
    unittest.enterModuleContext(mock.patch.object(
        gate, "others_running", return_value=None))


class GuardTest(unittest.TestCase):

    def decide(self, command):
        return bash_guard.decide(
            {"tool_name": "Bash", "tool_input": {"command": command},
             "cwd": "/repo/lanes/lane-1"},
            "/repo/lanes/lane-1", "/home/test", lambda path: False)

    def test_heavy_bazel_requires_the_named_wrapper(self):
        for verb in ("build", "test", "run", "coverage"):
            for executable in ("bazel", "/usr/bin/bazelisk"):
                with self.subTest(verb=verb, executable=executable):
                    got = self.decide(executable + " --output_base=/x " +
                                      verb + " //tools/...")
                    self.assertTrue(got)
                    self.assertIn("tools/agents/bazel_gate.py", got[0].message)

    def test_queries_and_wrapped_commands_pass(self):
        verbs = ("query", "cquery", "aquery", "info", "shutdown", "version")
        for verb in verbs:
            self.assertEqual(self.decide("bazel " + verb), [])
        self.assertEqual(self.decide(WRAPPER + "test //tools/..."), [])
        self.assertEqual(self.decide(WRAPPER + "bazel test //tools/..."), [])

    def test_a_mention_does_not_authorize_an_unwrapped_command(self):
        self.assertTrue(self.decide("echo '" + WRAPPER +
                                    "'; bazel test //tools/..."))

    def test_split_startup_option_cannot_hide_a_heavy_command(self):
        self.assertTrue(self.decide("bazel --output_base /x test //tools/..."))

    def test_jvm_profile_startup_value_cannot_hide_heavy_commands(self):
        self.assertTrue(self.decide(
            "bazel --host_jvm_profile /x test //dcfs:y"))
        self.assertTrue(self.decide(
            "bazel --host_jvm_profile /x query //dcfs:y"))
        self.assertEqual(self.decide(
            "bazel --host_jvm_profile=/x query //dcfs:y"), [])

    def test_unknown_commands_require_admission(self):
        self.assertTrue(self.decide("bazel future-command //dcfs:y"))

    def test_unknown_startup_value_cannot_impersonate_a_free_command(self):
        for value in ("query", "info", "version", "build"):
            with self.subTest(value=value):
                self.assertTrue(self.decide(
                    "bazel --unlisted_opt " + value + " test //dcfs:y"))

    def test_wrapping_does_not_bypass_existing_guards(self):
        self.assertTrue(self.decide(WRAPPER + "run --config=fast //tools:x"))
        self.assertTrue(self.decide(WRAPPER + "test //x | tail && git commit"))

    def test_ambiguous_startup_still_names_the_run_fast_rule(self):
        for startup in ("--output_base /x", "--unlisted_opt query"):
            for config in ("--config=fast", "--config fast"):
                with self.subTest(startup=startup, config=config):
                    command = "bazel %s run %s //x" % (startup, config)
                    rules = {r.rule for r in self.decide(command)}
                    self.assertIn("rule-parallelism-and-budget", rules)
                    self.assertIn("rule-no-bazel-run-fast", rules)
                    wrapped = {r.rule for r in self.decide(WRAPPER + command)}
                    self.assertIn("rule-no-bazel-run-fast", wrapped)

    def test_ambiguous_startup_ignores_run_fast_after_program_boundary(self):
        for suffix in ("run //x -- --config=fast",
                       "test //x -- run --config=fast"):
            with self.subTest(suffix=suffix):
                rules = {r.rule for r in self.decide(
                    "bazel --output_base /x " + suffix)}
                self.assertNotIn("rule-no-bazel-run-fast", rules)



class SpaceRefusalTest(unittest.TestCase):
    """F1109: a heavy command is refused while the output base's filesystem
    is short of space or inodes (russ, 2026-11-18: the disk of
    ~/.cache/bazel filled and every run failed with ENOSPC)."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")

    @staticmethod
    def stat(free_gib, inode_percent):
        total_inodes = 1000
        return mock.Mock(
            f_frsize=4096, f_bavail=free_gib * 2**30 // 4096,
            f_files=total_inodes, f_favail=total_inodes * inode_percent // 100)

    def refusal(self, free_gib, inode_percent):
        with mock.patch.object(
                self.gate.os, "statvfs",
                return_value=self.stat(free_gib, inode_percent)), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value=None):
            return self.gate.space_refusal("/out")

    def test_enough_space_and_inodes_pass(self):
        self.assertIsNone(self.refusal(40, 30))

    def test_the_bound_is_the_measured_cold_lane_cost_times_1_5(self):
        # A cold lane costs 9.1 GiB (external 2.8, bazel-out 6.3; F1109).
        self.assertEqual(self.gate.MIN_FREE_BYTES, 14 * 2**30)
        self.assertIsNone(self.refusal(14, 30))
        self.assertIn("free space", self.refusal(13, 30))
        # The refusal says what to do and names its rule.
        self.assertTrue(self.refusal(13, 30).endswith(self.gate.SPACE_FIX))
        self.assertIn("docs/rules/process/bazel-output-bases.md",
                      self.gate.SPACE_FIX)

    def test_short_inodes_are_refused_and_named(self):
        message = self.refusal(40, 4)
        self.assertIn("inodes", message)
        self.assertNotIn("free space", message)
        self.assertTrue(message.endswith(self.gate.SPACE_FIX))
        self.assertIsNone(self.refusal(40, 5))

    def test_backing_file_is_read_from_the_loop_device_of_the_path(self):
        with tempfile.TemporaryDirectory() as root:
            sysfs = pathlib.Path(root)
            loop = sysfs / "devices" / "virtual" / "block" / "loop7"
            (loop / "loop").mkdir(parents=True)
            (loop / "loop" / "backing_file").write_text("/img/x.img\n")
            (sysfs / "dev" / "block").mkdir(parents=True)
            os.symlink(loop, sysfs / "dev" / "block" / "7:0")
            (sysfs / "block").mkdir()
            os.symlink(loop, sysfs / "block" / "loop7")
            fake = mock.Mock(st_dev=os.makedev(7, 0))
            with mock.patch.object(self.gate.os, "stat", return_value=fake):
                self.assertEqual(
                    self.gate.backing_file("/out", sys_root=str(sysfs)),
                    "/img/x.img")
            plain = mock.Mock(st_dev=os.makedev(8, 1))
            with mock.patch.object(self.gate.os, "stat", return_value=plain):
                self.assertIsNone(
                    self.gate.backing_file("/out", sys_root=str(sysfs)))

    def test_the_filesystem_of_the_backing_file_is_checked_and_named(self):
        def statvfs(path):
            return self.stat(40 if path == "/out" else 3, 30)
        with mock.patch.object(self.gate.os, "statvfs", statvfs), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value="/home/x/disk.img"):
            message = self.gate.space_refusal("/out")
        self.assertIn("/home/x", message)
        self.assertIn("backing", message)
        self.assertIn("free space", message)

    def test_a_plain_disk_skips_the_second_check(self):
        with mock.patch.object(self.gate.os, "statvfs",
                               return_value=self.stat(40, 30)), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value=None):
            self.assertIsNone(self.gate.space_refusal("/out"))

    def test_the_loop_fs_alone_short_is_named_as_itself(self):
        def statvfs(path):
            return self.stat(3 if path == "/out" else 40, 30)
        with mock.patch.object(self.gate.os, "statvfs", statvfs), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value="/home/x/disk.img"):
            message = self.gate.space_refusal("/out")
        self.assertIn("/out", message)
        self.assertNotIn("backing", message)

    def test_a_heavy_command_is_refused_before_its_client_starts(self):
        out = io.StringIO()
        with mock.patch.object(
                self.gate, "space_refusal", return_value="short of space"), \
                mock.patch.object(self.gate.subprocess, "Popen") as popen, \
                contextlib.redirect_stderr(out):
            self.assertEqual(self.gate.main(["bazel", "test", "//..."]), 1)
        popen.assert_not_called()
        self.assertIn("short of space", out.getvalue())

    def test_the_check_runs_before_any_signal_handler_or_client(self):
        order = []
        real = self.gate.space_refusal

        def refusing(path):
            order.append("space")
            return real(path) or "short of space"

        with mock.patch.object(self.gate, "space_refusal", refusing), \
                mock.patch.object(self.gate.signal, "signal") as handler, \
                mock.patch.object(self.gate.subprocess, "Popen") as popen, \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(self.gate.main(["bazel", "build", "//x"]), 1)
        self.assertEqual(order, ["space"])
        handler.assert_not_called()
        popen.assert_not_called()



SIGNALS = (signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGQUIT)

def digest(path):
    """The sha256 of the file `path`, as the pin spells it."""
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def pinned(gate, launcher):
    """The pin of `gate` set to the hash of the fake launcher `launcher`:
    what a test needs to run its own launcher, as a copy of the wrapper
    beside its own pin would. The wrapper has no switch for it."""
    return mock.patch.object(gate, "PIN_SHA256", digest(launcher))


# The program a subprocess test runs the gate through; its pin is the hash
# of the launcher it is given (argv[2]).
GATE_MAIN = '''
import hashlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
bazel_gate.PIN_SHA256 = hashlib.sha256(
    open(sys.argv[2], "rb").read()).hexdigest()
sys.exit(bazel_gate.main(sys.argv[2:]))
'''



class OthersRunningTest(unittest.TestCase):
    """What a caller is told of the Bazel commands that run already."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.proc = pathlib.Path(directory.name)
        (self.proc / "loadavg").write_text("103.20 90.10 80.00 9/99 1\n")

    def process(self, pid, argv, cwd):
        entry = self.proc / str(pid)
        entry.mkdir()
        (entry / "cmdline").write_bytes(
            b"".join(word.encode() + b"\0" for word in argv))
        if cwd is not None:
            (entry / "cwd").symlink_to(cwd)

    def said(self, cpus=8):
        with mock.patch.object(self.gate.os, "cpu_count", return_value=cpus):
            return self.others_running("/lanes/mine", str(self.proc))

    def test_each_other_checkout_with_a_client_counts_once(self):
        self.process(10, ["/cache/bin/bazel", "test", "//a"], "/lanes/one")
        self.process(11, ["/cache/bin/bazel", "info"], "/lanes/one")
        self.process(12, ["/cache/bin/bazel", "test", "//a"], "/lanes/two")
        # The caller's own checkout, a server, an editor and a process that
        # is gone or another user's (no cwd to read) are none.
        self.process(13, ["/cache/bin/bazel", "test", "//a"], "/lanes/mine")
        self.process(14, ["bazel(three)", "-Xmx2g"], "/lanes/three")
        self.process(15, ["vi", "bazel"], "/lanes/four")
        self.process(16, ["/cache/bin/bazel", "test"], None)
        self.process(17, [], "/lanes/five")
        self.assertEqual(
            self.said(),
            "bazel_gate: Bazel runs in 2 other checkouts now "
            "(load 103 on 8 CPUs)")

    def test_as_many_as_cpus_or_more_says_to_wait_with_what_can(self):
        for n in range(3):
            self.process(20 + n, ["/b/bazel", "test"], "/lanes/%d" % n)
        self.assertEqual(
            self.said(cpus=3),
            "bazel_gate: Bazel runs in 3 other checkouts now "
            "(load 103 on 3 CPUs): that is as many as this machine carries; "
            "start only what cannot wait")

    def test_nobody_else_says_nothing(self):
        self.assertIsNone(self.said())

    def test_a_proc_that_cannot_be_read_says_nothing(self):
        self.assertIsNone(self.others_running(
            "/lanes/mine", str(self.proc / "missing")))

    def test_a_command_says_it_and_a_runner_or_a_look_does_not(self):
        for argv, environment, says in (
                (["bazel", "test", "//a"], {}, True),
                (["bazel", "shutdown"], {}, False),
                (["bazel", "test", "//a"], {"GITHUB_ACTIONS": "true"}, False)):
            with self.subTest(argv=argv, environment=environment), \
                    mock.patch.dict(os.environ, environment), \
                    mock.patch.object(self.gate, "space_refusal",
                                      return_value=None), \
                    mock.patch.object(self.gate, "others_running",
                                      return_value="three others"), \
                    mock.patch.object(self.gate, "resolve_launcher",
                                      side_effect=self.gate.Refusal("stop")), \
                    contextlib.redirect_stderr(io.StringIO()) as err:
                if not environment:
                    os.environ.pop("GITHUB_ACTIONS", None)
                self.gate.main(argv)
            self.assertEqual("three others" in err.getvalue(), says)


class NoQueueTest(unittest.TestCase):
    """Nothing queues: a command starts its client at once. russ, 2026-12-19,
    on the admission queue: "Delete the queue."."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)

    def client(self):
        path = self.root / "bazel"
        path.write_text("#!/usr/bin/python3\nimport sys\n"
                        "open(%r, 'w').write('started')\n"
                        % str(self.root / "started"), encoding="utf-8")
        path.chmod(0o755)
        return str(path)

    def test_a_heavy_command_starts_its_client_and_makes_no_lock_file(self):
        # What the queue opened: its lock directory and the files in it. The
        # recorder refuses them, so no file of the host is made.
        opened = []
        real_open = open
        real_mkdir = pathlib.Path.mkdir

        def recording_open(file, *args, **kwargs):
            if "dcfs-bazel-slots" in str(file) or "opencode" in str(file):
                opened.append(str(file))
                raise AssertionError("a lock file: %s" % file)
            return real_open(file, *args, **kwargs)

        def recording_mkdir(path, *args, **kwargs):
            if "dcfs-bazel-slots" in str(path) or "opencode" in str(path):
                opened.append(str(path))
                raise AssertionError("a lock directory: %s" % path)
            return real_mkdir(path, *args, **kwargs)

        for command in (["test", "//dcfs:all"], ["build", "//dcfs/..."],
                        ["coverage", "//dcfs/..."]):
            with self.subTest(command=command):
                (self.root / "started").unlink(missing_ok=True)
                client = self.client()
                with pinned(self.gate, client), \
                        mock.patch("builtins.open", recording_open), \
                        mock.patch.object(pathlib.Path, "mkdir",
                                          recording_mkdir), \
                        mock.patch.object(self.gate, "space_refusal",
                                          return_value=None):
                    self.assertEqual(self.gate.main([client] + command), 0)
                self.assertEqual(opened, [])
                self.assertTrue((self.root / "started").exists())

    def test_the_queue_and_trace_variables_of_an_older_gate_are_ignored(self):
        # The history gate of a checkout that still has the queue sets the
        # landing variable, and passes the trace variable on.
        trace = self.root / "trace.jsonl"
        done = subprocess.run(
            [sys.executable, "-I", "-c", GATE_MAIN,
             str(pathlib.Path(self.gate.__file__).parent), self.client(),
             "test", "//dcfs:all"],
            env={"PATH": os.environ["PATH"], "HOME": str(self.root),
                 # Says nothing of what else this host runs.
                 "GITHUB_ACTIONS": "true",
                 "DCFS_BAZEL_GATE_LANDING": "1",
                 "DCFS_BAZEL_GATE_TRACE": str(trace),
                 "DCFS_BAZEL_GATE_TRACE_PARENT": "1.1",
                 "DCFS_GATE_CLAIM": "1:1"},
            capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stderr, "")
        self.assertTrue((self.root / "started").exists())
        self.assertFalse(trace.exists())

    def test_bazelisk_does_not_start_the_checkouts_own_script(self):
        # Bazelisk runs an executable tools/bazel of the checkout in Bazel's
        # place. The gate does what that script does, and the history gate
        # judges a range with the gate of its base, not a script of the range.
        path = self.root / "bazel"
        path.write_text("#!/usr/bin/python3\nimport os\n"
                        "open(%r, 'w').write(os.environ.get(\n"
                        "    'BAZELISK_SKIP_WRAPPER', 'unset'))\n"
                        % str(self.root / "env"), encoding="utf-8")
        path.chmod(0o755)
        with pinned(self.gate, path), \
                mock.patch.object(self.gate, "space_refusal",
                                  return_value=None):
            self.assertEqual(
                self.gate.main([str(path), "test", "//dcfs:all"]), 0)
        self.assertEqual((self.root / "env").read_text(encoding="utf-8"),
                         "true")

    def test_the_client_runs_with_the_environment_of_the_gate(self):
        path = self.root / "bazel"
        path.write_text("#!/usr/bin/python3\nimport os\n"
                        "open(%r, 'w').write(os.environ.get('X', 'unset'))\n"
                        % str(self.root / "env"), encoding="utf-8")
        path.chmod(0o755)
        with mock.patch.dict(os.environ, {"X": "kept"}), \
                pinned(self.gate, path), \
                mock.patch.object(self.gate, "space_refusal",
                                  return_value=None):
            self.assertEqual(
                self.gate.main([str(path), "test", "//dcfs:all"]), 0)
        self.assertEqual((self.root / "env").read_text(encoding="utf-8"),
                         "kept")


class SupervisorTest(unittest.TestCase):
    """The client of the gate: its arguments, its status, its signals."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        self.enterContext(mock.patch.object(
            self.gate, "space_refusal", return_value=None))
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.children = []
        self.addCleanup(self.reap)

    def reap(self):
        for child in self.children:
            if child.poll() is None:
                child.kill()
            child.wait()
            child.stdin.close()
            child.stdout.close()

    def fake_client(self, body):
        executable = self.root / "bazel"
        executable.write_text("#!/usr/bin/python3\n" + body, encoding="utf-8")
        executable.chmod(0o755)
        return str(executable)

    def run_main(self, executable, *command):
        err = io.StringIO()
        with contextlib.redirect_stderr(err), pinned(self.gate, executable):
            status = self.gate.main([executable] + list(
                command or ("test", "//...")))
        self.assertEqual(err.getvalue(), "")
        return status

    def start(self, executable, *command):
        """The gate in a process of its own, over a fake client; the test
        space check is off there as here."""
        code = GATE_MAIN.replace(
            "import bazel_gate\n",
            "import bazel_gate\nbazel_gate.space_refusal = lambda p: None\n",
            1)
        child = subprocess.Popen(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent), executable,
             *command], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            text=True)
        self.children.append(child)
        return child

    def test_query_exec_preserves_exit_status(self):
        executable = self.fake_client(
            "import sys\nassert sys.argv[1:] == ['query', '//...']\n"
            "sys.exit(7)\n")
        self.assertEqual(self.run_main(executable, "query", "//..."), 7)

    def test_self_contained_startup_options_keep_boundaries(self):
        # command_parts and startup_end decide whether the disk check runs.
        for option in ("--host_jvm_profile", "--output_base", "--unlisted_opt"):
            for value in ("/x", "query", "test", "--nobatch"):
                startup = [option + "=" + value]
                with self.subTest(startup=startup):
                    self.assertEqual(self.gate.command_parts(
                        [*startup, "test", "//dcfs:y"]),
                                     ("test", ["//dcfs:y"]))
                    self.assertEqual(self.gate.command_parts(
                        [*startup, "query", "//dcfs:y"]),
                                     ("query", ["//dcfs:y"]))

    def test_a_split_startup_value_is_ambiguous_not_the_command(self):
        args = ["--host_jvm_profile", "/x", "test", "//dcfs:y"]
        self.assertEqual(self.gate.command_parts(args), (None, []))

    def test_bare_startup_options_are_ambiguous_even_without_a_value(self):
        for option in ("--client_debug", "--unlisted_opt", "--"):
            with self.subTest(option=option):
                self.assertIsNone(self.gate.startup_end([option, "query"]))
                self.assertEqual(self.gate.command_parts([option, "query"]),
                                 (None, []))

    def test_commands_that_run_no_action_pass_their_arguments_unchanged(self):
        # No caps, and the client sees the arguments as they were given,
        # startup options included.
        args_file = self.root / "args"
        executable = self.fake_client(
            "import json, sys\n"
            "with open(%r, 'w') as out:\n"
            "    json.dump(sys.argv[1:], out)\n" % str(args_file))
        for args in (["query", "//..."],
                     ["--output_base=/x", "info", "output_base"],
                     ["--nobatch", "shutdown"],
                     ["--batch", "query", "//..."],
                     ["clean"], ["clean", "--expunge"],
                     ["--output_base=/x", "clean", "--async"]):
            with self.subTest(args=args):
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(
                    json.loads(args_file.read_text(encoding="utf-8")), args)

    def logging_client(self):
        """A client that appends one line to a log for each time it runs."""
        log = self.root / "log"
        log.unlink(missing_ok=True)
        executable = self.fake_client(
            "import json, sys\n"
            "with open(%r, 'a') as out:\n"
            "    out.write(json.dumps(sys.argv[1:]) + '\\n')\n" % str(log))
        return executable, log

    def calls(self, log):
        return [json.loads(line) for line in
                log.read_text(encoding="utf-8").splitlines()]

    def test_every_command_reaches_bazel_with_its_arguments_unchanged(self):
        # Nothing is appended or lowered: no cap of jobs, test jobs or cpu,
        # whatever the command, its startup options or --config=remote says.
        executable, log = self.logging_client()
        for args in (["test", "//dcfs:all"],
                     ["test", "--jobs=9", "--local_test_jobs=9",
                      "--local_resources=cpu=99", "//dcfs/..."],
                     ["--output_base=/x", "build", "--config=remote", "//x",
                      "--", "--jobs=3"],
                     ["test", "--config=remote", "//dcfs/..."],
                     ["--unlisted_opt", "query", "test", "//x"],
                     ["future-command", "//x"]):
            with self.subTest(args=args):
                log.unlink(missing_ok=True)
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(self.calls(log), [args])

    def workspace(self, where="ws"):
        """A Bazel workspace, and the output base Bazel gives it."""
        top = self.root / where
        top.mkdir()
        (top / "MODULE.bazel").touch()
        digest = hashlib.md5(
            str(top).encode(), usedforsecurity=False).hexdigest()
        return top, "%s/_bazel_%s/%s" % (
            self.gate.OUTPUT_ROOT, getpass.getuser(), digest)

    def test_coverage_runs_in_an_output_base_of_its_own(self):
        # One server holds one configuration: a coverage run in the lane's own
        # base threw the analysis of every other command away, and the next
        # command threw coverage's away.
        executable, log = self.logging_client()
        top, base = self.workspace()
        (top / "tools").mkdir()
        startup = ["--output_base=%s-coverage" % base, "--max_idle_secs=5400"]
        links = "--symlink_prefix=bazel-coverage-"
        for where, args, seen in (
                (top, ["coverage", "--config=fast", "//..."],
                 [*startup, "coverage", links, "--config=fast",
                  "//..."]),
                (top / "tools", ["coverage", "--nobuild", "--", "//x"],
                 [*startup, "coverage", links, "--nobuild", "--", "//x"]),
                (top, ["--nobatch", "coverage", "//x"],
                 [*startup, "--nobatch", "coverage", links, "//x"])):
            with self.subTest(args=args), contextlib.chdir(where):
                log.unlink(missing_ok=True)
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(self.calls(log), [seen])

    def test_coverage_that_names_its_output_base_keeps_it(self):
        # CI's coverage job: its runner has one configuration, and the
        # toolchain restored into the default base.
        executable, log = self.logging_client()
        top, _ = self.workspace()
        for args in (["--output_base=/x", "coverage", "//x"],
                     ["--output_base", "/x", "coverage", "//x"]):
            with self.subTest(args=args), contextlib.chdir(top):
                log.unlink(missing_ok=True)
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(self.calls(log), [args])

    def described(self, top, environ, *args):
        """What the client gets for `args` in `top` under `environ` alone."""
        executable, log = self.logging_client()
        log.unlink(missing_ok=True)
        with contextlib.chdir(top), mock.patch.dict(
                os.environ, {"PATH": os.environ["PATH"], **environ},
                clear=True), \
                contextlib.redirect_stderr(io.StringIO()), \
                pinned(self.gate, executable):
            self.assertEqual(self.gate.main([executable, *args]), 0)
        return self.calls(log)[0]

    def repository(self):
        """A workspace that is a git checkout with one commit; its id."""
        top, _ = self.workspace()
        git = ["git", "-C", str(top), "-c", "user.name=a", "-c",
               "user.email=a@localhost"]
        subprocess.run([*git, "init", "-q", "-b", "topic"], check=True)
        subprocess.run([*git, "commit", "-q", "--allow-empty", "-m", "c"],
                       check=True)
        commit = subprocess.run([*git, "rev-parse", "HEAD"], check=True,
                                stdout=subprocess.PIPE, text=True)
        return top, commit.stdout.strip()

    def test_a_build_names_its_commit_its_branch_and_who_runs_it(self):
        top, commit = self.repository()
        flag = "--build_metadata="
        where = [flag + "COMMIT_SHA=" + commit, flag + "BRANCH_NAME=topic"]
        for environ, said in (
                ({}, [flag + "TAGS=lane", *where]),
                ({"CLAUDE_CODE_REMOTE": "true"}, [flag + "TAGS=cloud", *where]),
                ({"CLAUDE_CODE_REMOTE": "true", "HISTORY_GATE_JUDGE": "x"},
                 [flag + "TAGS=gate", *where]),
                # BuildBuddy reads GitHub's own variables for the rest.
                ({"GITHUB_ACTIONS": "true"}, [flag + "TAGS=github"])):
            with self.subTest(environ=environ):
                self.assertEqual(
                    self.described(top, environ, "--batch", "test", "//x"),
                    ["--batch", "test", *said, "//x"])

    def test_a_build_with_no_branch_checked_out_names_none(self):
        top, commit = self.repository()
        subprocess.run(["git", "-C", str(top), "checkout", "-q", "--detach"],
                       check=True)
        self.assertEqual(
            self.described(top, {}, "build", "//x"),
            ["build", "--build_metadata=TAGS=lane",
             "--build_metadata=COMMIT_SHA=" + commit, "//x"])

    def test_a_command_that_builds_nothing_is_not_described(self):
        top, _ = self.repository()
        self.assertEqual(self.described(top, {}, "query", "//x"),
                         ["query", "//x"])

    def run_apart(self, executable, *args):
        """Runs `args`; what the gate said."""
        err = io.StringIO()
        with contextlib.redirect_stderr(err), pinned(self.gate, executable), \
                mock.patch.dict(os.environ):
            os.environ.pop("GITHUB_ACTIONS", None)
            self.assertEqual(self.gate.main([executable, *args]), 0)
        return err.getvalue()

    def test_a_sanitizer_build_has_an_output_base_of_its_own(self):
        # 108 of the 189 analyses discarded in nine hours of 2026-12-24 were a
        # switch between the plain build and a sanitizer's in one server.
        executable, log = self.logging_client()
        top, base = self.workspace()
        startup = ["--output_base=%s-sanitizer" % base, "--max_idle_secs=900"]
        links = "--symlink_prefix=bazel-sanitizer-"
        for args, seen in (
                (["test", "--config=asan", "//..."],
                 [*startup, "test", links, "--config=asan", "//..."]),
                (["test", "--config=remote", "--config=ubsan", "--", "//x"],
                 [*startup, "test", links, "--config=remote",
                  "--config=ubsan", "--", "//x"]),
                (["build", "--config", "msan", "//x"],
                 [*startup, "build", links, "--config", "msan", "//x"]),
                (["test", "--config=tsan", "//x"],
                 [*startup, "test", links, "--config=tsan", "//x"]),
                (["cquery", "--config=asan", "//x"],
                 [*startup, "cquery", links, "--config=asan", "//x"])):
            with self.subTest(args=args), contextlib.chdir(top):
                log.unlink(missing_ok=True)
                said = self.run_apart(executable, *args)
                self.assertEqual(self.calls(log), [seen])
                # bazel-testlogs still leads to the plain build's logs.
                self.assertIn("bazel-sanitizer-testlogs", said)

    def test_what_names_no_sanitizer_stays_in_the_lanes_base(self):
        executable, log = self.logging_client()
        top, _ = self.workspace()
        for args in (["test", "--config=remote", "//x"],
                     ["run", "//x", "--", "--config=asan"],
                     ["test", "--config=asanlike", "//x"],
                     ["--output_base=/x", "test", "--config=asan", "//x"]):
            with self.subTest(args=args), contextlib.chdir(top):
                log.unlink(missing_ok=True)
                executable_args = args
                if args[0] == "run":
                    self.assertEqual(self.gate.apart(args, top), (args, ""))
                    continue
                self.assertEqual(self.run_apart(executable, *executable_args),
                                 "")
                self.assertEqual(self.calls(log), [args])

    def test_on_a_runner_a_sanitizer_build_keeps_the_default_base(self):
        # A job there has one configuration, and its toolchain is restored
        # into the default base.
        executable, log = self.logging_client()
        top, _ = self.workspace()
        args = ["test", "--config=asan", "//x"]
        with contextlib.chdir(top), mock.patch.dict(
                os.environ, {"GITHUB_ACTIONS": "true"}):
            self.assertEqual(self.run_main(executable, *args), 0)
        self.assertEqual(self.calls(log), [args])

    def test_coverage_outside_a_workspace_is_bazels_to_refuse(self):
        executable, log = self.logging_client()
        with contextlib.chdir(self.root):
            self.assertEqual(
                self.run_main(executable, "coverage", "//x"), 0)
        self.assertEqual(self.calls(log), [["coverage", "//x"]])

    def test_a_test_limit_on_the_command_line_is_refused(self):
        # A result made with another limit than the target's is another entry
        # of the shared cache: every other lane and the gate run it again.
        executable, log = self.logging_client()
        for args in (["test", "--test_timeout=900", "//x"],
                     ["test", "--test_timeout", "900", "//x"],
                     ["--output_base=/x", "test", "--config=fast",
                      "--test_timeout=60,300,900,3600", "//x"],
                     ["coverage", "//x", "--test_timeout=900"]):
            with self.subTest(args=args):
                err = io.StringIO()
                with contextlib.redirect_stderr(err), \
                        pinned(self.gate, executable):
                    self.assertEqual(self.gate.main([executable] + args), 1)
                self.assertFalse(log.exists())
                self.assertIn("--test_timeout", err.getvalue())
                self.assertIn("shared cache", err.getvalue())
                self.assertIn("leave the flag out", err.getvalue())
                self.assertIn("--nocache_test_results", err.getvalue())

    def test_a_test_limit_passes_where_no_result_is_shared(self):
        executable, log = self.logging_client()
        for args in (["test", "--test_timeout=9", "--nocache_test_results",
                      "//x"],
                     ["build", "--test_timeout=9", "//x"],
                     ["query", "//x", "--test_timeout=9"],
                     ["test", "--test_timeout_filters=short", "//x"],
                     ["test", "--config=remote", "//x"]):
            with self.subTest(args=args):
                log.unlink(missing_ok=True)
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(self.calls(log), [args])

    def test_no_command_runs_a_query_before_its_client(self):
        # The selection of a remote run was queried to weigh it: one more
        # Bazel invocation, and a wait for the server.
        executable, log = self.logging_client()
        for args in (["test", "--config=remote", "//dcfs/..."],
                     ["test", "--config=remote", "--test_tag_filters="
                      "-no-remote-exec", "//tools/..."],
                     ["test", "--config=fast", "//tools/..."],
                     ["build", "--config=remote", "//tools:x"]):
            with self.subTest(args=args):
                log.unlink(missing_ok=True)
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(len(self.calls(log)), 1)

    def test_supervisor_forwards_signals_and_returns_client_status(self):
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                executable = self.fake_client(
                    "import os, signal\n"
                    "signal.signal(%d, signal.SIG_DFL)\n" % signum +
                    "print('client', flush=True)\nos.read(0, 1)\n")
                child = self.start(executable, "test", "//...")
                self.assertEqual(child.stdout.readline().strip(), "client")
                child.send_signal(signum)
                self.assertEqual(child.wait(), 128 + signum)

    def test_a_client_that_handles_the_signal_decides_the_status(self):
        # The gate returns the client's own status, whatever it answered.
        for signum in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(signum=signum):
                executable = self.fake_client(
                    "import os, signal, sys\n"
                    "def handler(signum, frame):\n"
                    "    sys.exit(5)\n"
                    "signal.signal(%d, handler)\n" % signum +
                    "print('client', flush=True)\nos.read(0, 1)\n")
                child = self.start(executable, "test", "//...")
                self.assertEqual(child.stdout.readline().strip(), "client")
                child.send_signal(signum)
                self.assertEqual(child.wait(), 5)

    # `bazel run` with a fake client. The gate always gives it a
    # --script_path, and the client writes a script that execs the program
    # with the run's arguments and "$@", and runs nothing (the script's shape
    # was read from a real `bazel run --script_path`). `client_suffix` runs
    # in the client after the script is written.
    def fake_run(self, program_body, client_prefix="", client_suffix=""):
        program = self.root / "program.py"
        program.write_text("#!/usr/bin/python3\n" + program_body,
                           encoding="utf-8")
        program.chmod(0o755)
        return self.fake_client(
            client_prefix +
            "import os, sys\n"
            "args = sys.argv[1:]\n"
            "assert args[0] == 'run', args\n"
            "rest = args[args.index('--') + 1:] if '--' in args else []\n"
            "command = [%r] + rest\n"
            "paths = [a for a in args if a.startswith('--script_path=')]\n"
            "assert len(paths) == 1, args\n"
            "path = paths[0].split('=', 1)[1]\n"
            "with open(path, 'w') as out:\n"
            "    out.write('#!/usr/bin/python3\\nimport os, sys\\n'\n"
            "              'os.execv(%%r, %%r + sys.argv[1:])\\n' %% (\n"
            "                  command[0], command))\n"
            "os.chmod(path, 0o755)\n" % str(program) + client_suffix)

    def start_run(self, executable, *program_args):
        return self.start(executable, "run", "//x", "--", *program_args)

    def test_run_program_gets_its_arguments_stdin_and_status(self):
        child = self.start_run(self.fake_run(
            "import os, sys\nprint(sys.argv[1:], flush=True)\n"
            "print(os.read(0, 1).decode(), flush=True)\nsys.exit(3)\n"),
                               "a", "b c", "--config=fast")
        self.assertEqual(child.stdout.readline().strip(),
                         "['a', 'b c', '--config=fast']")
        child.stdin.write("x")
        child.stdin.flush()
        self.assertEqual(child.stdout.readline().strip(), "x")
        self.assertEqual(child.wait(), 3)

    def test_the_client_runs_at_nice_10_and_a_runs_program_does_not(self):
        # The server and its actions have the client's priority. What starts
        # the test may have lowered it already: from 10 on, it stays.
        own = os.getpriority(os.PRIO_PROCESS, 0)
        write = ("import os\nopen(%r, 'w').write(str("
                 "os.getpriority(os.PRIO_PROCESS, 0)))\n")
        client = self.root / "client"
        program = self.root / "program"
        executable = self.fake_run(write % str(program),
                                   client_prefix=write % str(client))
        self.assertEqual(self.run_main(executable, "run", "//x"), 0)
        self.assertEqual(int(client.read_text(encoding="utf-8")),
                         max(own, 10))
        self.assertEqual(int(program.read_text(encoding="utf-8")), own)
        self.assertEqual(os.getpriority(os.PRIO_PROCESS, 0), own)

    def lanes_slice(self, cgroup, runtime_file="systemd/private"):
        """The words before the client, for a caller in `cgroup`."""
        (self.root / "cgroup").write_text(cgroup, encoding="utf-8")
        private = self.root / runtime_file
        private.parent.mkdir(exist_ok=True)
        private.touch()
        return self.gate.lanes_slice(
            str(self.root), str(self.root), self.root / "cgroup")

    def fake_systemd_run(self):
        # As systemd-run --scope does, it becomes the command after `--`.
        program = self.root / "systemd-run"
        program.write_text(
            "#!/usr/bin/python3\nimport os, sys\n"
            "at = sys.argv.index('--')\n"
            "asked = [os.environ['XDG_RUNTIME_DIR']] + sys.argv[1:at]\n"
            "open(%r, 'w').write(' '.join(asked))\n"
            "os.execv(sys.argv[at + 1], sys.argv[at + 1:])\n"
            % str(self.root / "asked"), encoding="utf-8")
        program.chmod(0o755)
        return program

    def test_the_client_is_started_in_the_slice_of_the_lanes(self):
        # The server keeps the group its client is born in, so that the CPU
        # weight of a landing's group counts against it.
        self.fake_systemd_run()
        executable = self.fake_client(
            "import os, sys\n"
            "open(%r, 'w').write('%%d %%s' %% (os.getpid(), sys.argv[1:]))\n"
            "sys.exit(7)\n" % str(self.root / "client"))
        words = self.lanes_slice("0::/user.slice/session-1.scope\n")
        started = []
        real = subprocess.Popen

        def popen(*args, **kwargs):
            started.append(real(*args, **kwargs))
            return started[-1]

        with mock.patch.object(self.gate, "lanes_slice",
                               return_value=words), \
                mock.patch.object(self.gate.subprocess, "Popen", popen):
            self.assertEqual(self.run_main(executable, "test", "//x"), 7)
        self.assertEqual(
            (self.root / "asked").read_text(encoding="utf-8"),
            "%s --user --scope --quiet --collect "
            "--slice=app-dcfs_lanes.slice" % self.root)
        # The client is the process the wrapper started, which it signals.
        self.assertEqual((self.root / "client").read_text(encoding="utf-8"),
                         "%d ['test', '//x']" % started[0].pid)

    def test_a_client_of_a_landing_stays_in_the_landings_group(self):
        self.fake_systemd_run()
        self.assertEqual(self.lanes_slice(
            "0::/user.slice/app.slice/dcfs-landing-7.scope\n"), [])

    def test_without_a_user_manager_the_client_is_started_as_it_is(self):
        # A runner of CI, a container, a test in Bazel's sandbox.
        self.fake_systemd_run()
        self.assertEqual(
            self.lanes_slice("0::/\n", runtime_file="systemd/other"), [])

    def test_without_systemd_run_the_client_is_started_as_it_is(self):
        self.assertEqual(self.lanes_slice("0::/session-1.scope\n"), [])

    def test_a_signal_during_the_program_of_a_run_reaches_the_program(self):
        # tools/ci_test_driver relies on this: a step timeout signals the
        # top process, the gate, and the program must hear it.
        for signum in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(signum=signum):
                child = self.start_run(self.fake_run(
                    "import os, signal, sys\n"
                    "def handler(signum, frame):\n"
                    "    os.write(1, b'signal\\n')\n"
                    "    sys.exit(5)\n"
                    "signal.signal(%d, handler)\n" % signum +
                    "print('program', flush=True)\nos.read(0, 1)\n"))
                self.assertEqual(child.stdout.readline().strip(), "program")
                child.send_signal(signum)
                self.assertEqual(child.stdout.readline().strip(), "signal")
                self.assertEqual(child.wait(), 5)

    def test_a_run_builds_to_a_script_and_the_wrapper_runs_it(self):
        # The client gets one --script_path before `--`, and the program is the
        # wrapper's own child, started after the build.
        args_file = self.root / "args"
        executable = self.fake_run(
            "import sys\nopen(%r, 'w').write('ran')\n" % str(
                self.root / "ran"),
            client_prefix="import json, sys\n"
            "open(%r, 'w').write(json.dumps(sys.argv[1:]))\n"
            % str(args_file))
        self.assertEqual(
            self.run_main(executable, "run", "--config=remote", "//x", "--",
                          "a", "--jobs=3"), 0)
        got = json.loads(args_file.read_text(encoding="utf-8"))
        paths = [a for a in got if a.startswith("--script_path=")]
        self.assertEqual(len(paths), 1, got)
        self.assertEqual(got[:3], ["run", "--config=remote", "//x"])
        self.assertEqual(got[got.index("--") - 1], paths[0])
        self.assertEqual(got[-3:], ["--", "a", "--jobs=3"])
        self.assertEqual((self.root / "ran").read_text(encoding="utf-8"),
                         "ran")

    def test_a_run_with_its_own_script_path_is_a_build(self):
        # A caller's --script_path keeps its meaning: the client gets the
        # arguments as given and the wrapper runs no program.
        args_file = self.root / "args"
        ran = self.root / "ran"
        script = self.root / "script"
        executable = self.fake_client(
            "import json, os, sys\n"
            "open(%r, 'w').write(json.dumps(sys.argv[1:]))\n"
            "open(%r, 'w').write(%r)\n"
            "os.chmod(%r, 0o755)\n" % (
                str(args_file), str(script),
                "#!/usr/bin/python3\nopen(%r, 'w')\n" % str(ran),
                str(script)))
        args = ["run", "--script_path=" + str(script), "//x"]
        self.assertEqual(self.run_main(executable, *args), 0)
        self.assertEqual(json.loads(args_file.read_text(encoding="utf-8")),
                         args)
        self.assertFalse(ran.exists())

    def test_a_failed_build_runs_no_program(self):
        executable = self.fake_client("import sys\nsys.exit(3)\n")
        self.assertEqual(self.run_main(executable, "run", "//x", "--"), 3)

    # A signal that comes once a run's program may start and before the
    # program is bound waits in `pending` and is sent to the program
    # (db7042c84, 5d438d0e7: the CI cancel that reaches tools/ci_test_driver).
    # Bazel's own client would swallow it before its exec.
    PROGRAM_WAITS_FOR_SIGTERM = (
        "import os, signal, sys\n"
        "os.read(0, 1)\n"
        "got = signal.sigtimedwait([signal.SIGTERM], 0)\n"
        "sys.exit(5 if got else 8)\n")

    def script_popen(self, signalled=False):
        """subprocess.Popen, but the run's script starts with SIGTERM
        blocked (a mask survives exec) and a stdin that the wrapper's `wait`
        closes, which it does after it sent what it had queued for the
        program. The program reads the signal with sigtimedwait when its stdin
        ends, so that a signal that did not reach it fails the test (status 8)
        instead of hanging it, and no timer decides. With `signalled`, the
        handler runs inside the Popen of the script."""

        class ScriptPopen(subprocess.Popen):

            def __init__(self, command, *args, **kwargs):
                self.sent = None
                if command[0].endswith("run.sh"):
                    kwargs["preexec_fn"] = lambda: signal.pthread_sigmask(
                        signal.SIG_BLOCK, [signal.SIGTERM])
                    read, self.sent = os.pipe()
                    kwargs["stdin"] = read
                super().__init__(command, *args, **kwargs)
                if self.sent is not None:
                    os.close(read)
                    if signalled:
                        os.kill(os.getpid(), signal.SIGTERM)

            def wait(self, *args, **kwargs):
                if self.sent is not None:
                    os.close(self.sent)
                    self.sent = None
                return super().wait(*args, **kwargs)

        return ScriptPopen

    def test_signal_while_the_program_starts_is_queued_for_it(self):
        client = self.fake_run(self.PROGRAM_WAITS_FOR_SIGTERM)
        with mock.patch.object(subprocess, "Popen", self.script_popen(True)):
            self.assertEqual(self.run_main(client, "run", "//x", "--"), 5)

    def ran_program(self):
        """A fake run whose program, if it runs, leaves a file and exits 4;
        returns the client and that file."""
        ran = self.root / "ran"
        return self.fake_run(
            "import sys\nopen(%r, 'w')\nsys.exit(4)\n" % str(ran)), ran

    def test_a_signal_after_a_runs_build_ended_cancels_its_program(self):
        # From the build's child.wait() returning until the program may
        # start, `child` names a client that has exited, so forwarding does
        # nothing: the signal cancels the program instead (README, bazel_gate).
        client, ran = self.ran_program()
        real = subprocess.Popen
        signalled = []

        def once(popen):
            if not popen.args[0].endswith("run.sh") and not signalled:
                signalled.append(True)
                os.kill(os.getpid(), signal.SIGTERM)

        class AfterWait(real):

            def wait(self, *args, **kwargs):
                status = super().wait(*args, **kwargs)
                once(self)
                return status

        class AfterBody(real):

            def __exit__(self, *args):
                once(self)
                return super().__exit__(*args)

        for name, popen in (("the build's wait returned", AfterWait),
                            ("leaving the with of the build", AfterBody)):
            with self.subTest(name):
                del signalled[:]
                with mock.patch.object(subprocess, "Popen", popen):
                    self.assertEqual(self.run_main(client, "run", "//x", "--"),
                                     128 + signal.SIGTERM)
                self.assertEqual(signalled, [True])
                self.assertFalse(ran.exists())

    def test_a_signal_the_build_client_swallows_cancels_the_program(self):
        # Bazel 9's client handles SIGINT and SIGTERM by asking the server to
        # cancel; once the build is done it exits 0 and the signal is gone.
        # The fake client does the same: it blocks the signal, says when its
        # script is written, and takes the signal with sigtimedwait once its
        # stdin ends, exiting 0 (8 if the gate never forwarded it). The test's
        # wait sends the signal to the gate after the script is written and
        # then ends the client's stdin: no timer decides, and every wait ends.
        for signum in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(signum=signum):
                ran = self.root / "ran"
                client = self.fake_run(
                    "import sys\nopen(%r, 'w')\nsys.exit(4)\n" % str(ran),
                    client_prefix="import signal\n"
                    "signal.pthread_sigmask(signal.SIG_BLOCK, [%d])\n"
                    % signum,
                    client_suffix="print('written', flush=True)\n"
                    "sys.stdin.read()\n"
                    "got = signal.sigtimedwait([%d], 0)\n"
                    "sys.exit(0 if got else 8)\n" % signum)

                class SwallowingBuild(subprocess.Popen):

                    def __init__(self, command, *args, **kwargs):
                        self.build = not command[0].endswith("run.sh")
                        if self.build:
                            kwargs["stdin"] = subprocess.PIPE
                            kwargs["stdout"] = subprocess.PIPE
                        super().__init__(command, *args, **kwargs)

                    def wait(self, *args, **kwargs):
                        if self.build:
                            self.build = False
                            self.stdout.readline()
                            os.kill(os.getpid(), signum)
                            self.stdin.close()
                        return super().wait(*args, **kwargs)

                with mock.patch.object(subprocess, "Popen", SwallowingBuild):
                    self.assertEqual(self.run_main(client, "run", "//x", "--"),
                                     128 + signum)
                self.assertFalse(ran.exists())

    def test_a_signal_after_a_runs_program_exited_is_lost(self):
        # From the program's child.wait() returning until the handlers are
        # restored, forward finds the exited program and does nothing: the
        # program ran to its end, and the status is the program's.
        client, ran = self.ran_program()
        real = subprocess.Popen
        signalled = []

        class AfterWait(real):

            def wait(self, *args, **kwargs):
                status = super().wait(*args, **kwargs)
                if self.args[0].endswith("run.sh") and not signalled:
                    signalled.append(True)
                    os.kill(os.getpid(), signal.SIGTERM)
                return status

        with mock.patch.object(subprocess, "Popen", AfterWait):
            self.assertEqual(self.run_main(client, "run", "//x", "--"), 4)
        self.assertEqual(signalled, [True])
        self.assertTrue(ran.exists())

    def test_signal_while_the_client_starts_is_queued_for_it(self):
        # The handler runs inside Popen's constructor: `child` is not bound,
        # so the signal waits in `pending`. The client dies of it.
        client = self.fake_client("import signal\nsignal.pause()\n")

        class SignalledPopen(subprocess.Popen):

            def __init__(self, *args, **kwargs):
                super().__init__(*args, **kwargs)
                os.kill(os.getpid(), signal.SIGTERM)

        with mock.patch.object(subprocess, "Popen", SignalledPopen):
            self.assertEqual(self.run_main(client), 128 + signal.SIGTERM)

    def test_signal_after_wait_returns_is_lost_and_status_is_the_clients(self):
        # README, bazel_gate: from child.wait() returning until the handlers
        # are restored, forward calls send_signal on a client that has
        # exited, which does nothing.
        client = self.fake_client("")
        real = subprocess.Popen
        signalled = []

        def once():
            if not signalled:
                signalled.append(True)
                os.kill(os.getpid(), signal.SIGTERM)

        class AfterWait(real):

            def wait(self, *args, **kwargs):
                status = super().wait(*args, **kwargs)
                once()
                return status

        class AfterBody(real):

            def __exit__(self, *args):
                once()
                return super().__exit__(*args)

        for name, popen in (("while child.wait returns", AfterWait),
                            ("leaving the with of Popen", AfterBody)):
            with self.subTest(name):
                del signalled[:]
                with mock.patch.object(subprocess, "Popen", popen):
                    self.assertEqual(self.run_main(client), 0)
                self.assertEqual(signalled, [True])

    def test_unknown_previous_handlers_restore_default_on_spawn_error(self):
        client = self.fake_client("")
        real_signal = signal.signal
        calls = []

        def unknown_previous(signum, handler):
            calls.append((signum, handler))
            previous = real_signal(signum, handler)
            return None if callable(handler) else previous

        with contextlib.ExitStack() as cleanup:
            for signum in SIGNALS:
                cleanup.callback(real_signal, signum, signal.getsignal(signum))
            cleanup.callback(setattr, signal, "signal", real_signal)
            signal.signal = unknown_previous
            with contextlib.redirect_stderr(io.StringIO()), \
                    pinned(self.gate, client), \
                    mock.patch.object(self.gate.subprocess, "Popen",
                                      side_effect=OSError("no exec")):
                result = self.gate.main([client, "test", "//..."])
            self.assertEqual(result, 1)
            self.assertEqual([handler for _, handler in calls[-4:]],
                             [signal.SIG_DFL] * 4)

    def test_missing_command_is_an_argparse_error(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as error:
                self.gate.main([])
        self.assertEqual(error.exception.code, 2)

    def test_help_prints_the_gate_usage_and_starts_no_bazel(self):
        # The gate's --help must not exec `bazel --help`, which downloads
        # Bazel where none is installed (direct_invocation_test).
        for flag in ("--help", "-h"):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                with self.assertRaises(SystemExit) as error:
                    self.gate.main([flag])
            self.assertEqual(error.exception.code, 0)
            self.assertIn("usage:", out.getvalue())

    def test_a_launcher_that_cannot_be_read_is_refused_naming_it(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            code = self.gate.main(["/missing/bazel", "test", "//..."])
        self.assertEqual(code, 1)
        self.assertEqual(err.getvalue(), (
            "bazel_gate: refusing to run /missing/bazel: it cannot be read "
            "(FileNotFoundError); the wrapper runs only the Bazel launcher "
            "whose sha256 is %s (bazelisk %s). Fix: leave the launcher out "
            "of the command, and the wrapper uses its own verified copy "
            "(tools/agents/README.md, \"bazel_gate\").\n" % (
                self.gate.PIN_SHA256, self.gate.PIN_VERSION)))

    def test_a_launcher_that_cannot_exec_is_reported(self):
        client = self.fake_client("")
        err = io.StringIO()
        with contextlib.redirect_stderr(err), pinned(self.gate, client), \
                mock.patch.object(self.gate.subprocess, "Popen",
                                  side_effect=OSError("no exec")):
            self.assertEqual(self.gate.main([client, "test", "//..."]), 1)
        self.assertEqual(err.getvalue(),
                         "bazel_gate: %s: no exec\n" % client)

    def test_ambiguous_startup_is_passed_on_and_checked_as_heavy(self):
        # The wrapper does not read an option it has no table for: the
        # command is checked for room as if it ran an action, and Bazel
        # reads its own arguments.
        err = io.StringIO()
        with mock.patch.object(self.gate, "space_refusal",
                               return_value="short of space"), \
                contextlib.redirect_stderr(err):
            code = self.gate.main(
                ["/missing/bazel", "--unlisted_opt", "query", "test",
                 "//dcfs:y"])
        self.assertEqual(code, 1)
        self.assertIn("short of space", err.getvalue())


class NoSwitchTest(unittest.TestCase):
    """No environment variable turns the disk check off (russ, F214, "no
    escape hatch"): a command is refused for want of space whatever the
    environment says, and its client never starts."""

    # DCFS_BAZEL_GATE as the old switch read it, and names a switch might
    # plausibly have. None of them may change what the gate does.
    SWITCHES = (
        {},
        {"DCFS_BAZEL_GATE": "1"},
        {"DCFS_BAZEL_GATE": "0"},
        {"DCFS_BAZEL_GATE": ""},
        {"DCFS_BAZEL_GATE": "off"},
        {"DCFS_BAZEL_GATE": "false"},
        {"DCFS_BAZEL_GATE_DISABLED": "1"},
        {"DCFS_BAZEL_GATE_OFF": "1"},
        {"DCFS_BAZEL_GATE_DISABLE": "1"},
        {"DCFS_BAZEL_GATE_LANDING": "1"},
        {"DCFS_BAZEL_GATE_SPACE": "0"},
        {"DCFS_NO_BAZEL_GATE": "1"},
        {"DCFS_NO_GATE": "1"},
        {"DCFS_GATE": "0"},
        {"BAZEL_GATE": "0"},
        {"BAZEL_GATE_DISABLED": "1"},
        {"BAZEL_NO_GATE": "1"},
        {"NO_BAZEL_GATE": "1"},
        {"SKIP_BAZEL_GATE": "1"},
        {"CI": "1", "DCFS_CI": "1"},
    )

    # The gate over a filesystem with no room: the statvfs of the output
    # root says nothing is free, and no loop device sits behind it.
    GATE_MAIN = '''
import hashlib, os, sys
from unittest import mock
sys.path.insert(0, sys.argv[1])
import bazel_gate
bazel_gate.PIN_SHA256 = hashlib.sha256(
    open(sys.argv[2], "rb").read()).hexdigest()
short = mock.Mock(f_frsize=4096, f_bavail=0, f_files=1000, f_favail=1000)
bazel_gate.os.statvfs = lambda path: short
bazel_gate.backing_file = lambda path: None
sys.exit(bazel_gate.main(sys.argv[2:]))
'''

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.client = self.root / "bazel"
        self.client.write_text(
            "#!/usr/bin/python3\nopen(%r, 'w').write('started')\n"
            % str(self.root / "started"), encoding="utf-8")
        self.client.chmod(0o755)
        self.gate = importlib.import_module("bazel_gate")

    def run_gate(self, switch, *command):
        (self.root / "started").unlink(missing_ok=True)
        environ = {"PATH": os.environ["PATH"], "HOME": str(self.root),
                   **switch}
        return subprocess.run(
            [sys.executable, "-I", "-c", self.GATE_MAIN,
             str(pathlib.Path(self.gate.__file__).parent), str(self.client),
             *command], env=environ, capture_output=True, text=True,
            check=False)

    def test_a_command_is_refused_whatever_the_environment_says(self):
        for switch in self.SWITCHES:
            with self.subTest(switch=switch):
                done = self.run_gate(switch, "test", "//dcfs:all")
                self.assertEqual(done.returncode, 1, done.stderr)
                self.assertIn("refusing to start", done.stderr)
                self.assertIn("free space", done.stderr)
                self.assertFalse((self.root / "started").exists())

    def test_every_switch_at_once_does_not_turn_the_check_off(self):
        everything = {}
        for switch in self.SWITCHES:
            everything.update(switch)
        for value in ("0", "", "1"):
            with self.subTest(value=value):
                done = self.run_gate({name: value for name in everything},
                                     "build", "//dcfs/...")
                self.assertEqual(done.returncode, 1, done.stderr)
                self.assertFalse((self.root / "started").exists())

    def test_no_argument_of_the_command_turns_the_check_off(self):
        for command in (["--output_base=/x", "test", "//dcfs:all"],
                        ["test", "--config=remote", "//dcfs:all"],
                        ["run", "//tools:x", "--", "--help"],
                        ["run", "--script_path=/x/run.sh", "//tools:x"],
                        ["test", "--config=fast", "//tools/agents/..."],
                        ["--host_jvm_profile=query", "test", "//x"],
                        ["--host_jvm_profile=test", "build", "//x"],
                        ["--", "query"],
                        ["--client_debug", "query"],
                        ["coverage", "//..."],
                        ["--unlisted_opt", "query", "test", "//x"]):
            with self.subTest(command=command):
                done = self.run_gate({}, *command)
                self.assertEqual(done.returncode, 1, done.stderr)
                self.assertFalse((self.root / "started").exists())

    def test_a_command_that_runs_no_action_is_not_refused(self):
        for command in (["query", "//..."], ["info"], ["shutdown"]):
            with self.subTest(command=command):
                done = self.run_gate({}, *command)
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertTrue((self.root / "started").exists())


SOURCE = pathlib.Path(bash_guard.bazel_gate.__file__).resolve()

# The three lines of the pin, as the wrapper's text spells them.
PIN_LINE = r'^(PIN_%s = )"[^"]*"$'


def with_pin(text, sha256, url):
    """The wrapper's text with its pin's hash and URL replaced: a copy
    of the wrapper that pins the fake launcher of a test."""
    for name, value in (("SHA256", sha256), ("URL", url)):
        text, count = re.subn(PIN_LINE % name, r'\1"%s"' % value, text,
                              flags=re.M)
        assert count == 1, name
    return text


class LauncherPinTest(unittest.TestCase):
    """The wrapper runs only a launcher whose sha256 is the pin. Each test
    runs a copy of the wrapper whose pin is the hash of its own fake
    launcher and whose URL is a file the test made: no network, and no
    switch of the wrapper."""

    GOOD = ("#!/usr/bin/python3\nimport os, sys\n"
            "open(os.environ['ARGS'], 'w').write('\\n'.join(sys.argv[1:]))\n")

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.args_file = self.root / "args"
        self.release = self.root / "release"
        self.home = self.root / "home"
        self.home.mkdir()
        self.cache = self.home / ".cache" / "dcfs"
        self.good = self.GOOD
        self.url = "file://" + str(self.root / "no-release")

    def install(self, directory, name, text):
        path = directory / name
        path.write_text(text, encoding="utf-8")
        path.chmod(0o755)
        return path

    def gate_file(self):
        """The copy of the wrapper that pins the good launcher."""
        gate_dir = self.root / "gate"
        gate_dir.mkdir(exist_ok=True)
        copy = gate_dir / "bazel_gate.py"
        copy.write_text(with_pin(
            SOURCE.read_text(encoding="utf-8"),
            hashlib.sha256(self.good.encode()).hexdigest(), self.url),
                        encoding="utf-8")
        return copy

    def run_gate(self, args, path=None, extra=None):
        environ = {"PATH": str(self.bin) if path is None else path,
                   "HOME": str(self.home), "ARGS": str(self.args_file),
                   # Says nothing of what else this host runs.
                   "GITHUB_ACTIONS": "true", **(extra or {})}
        # No timeout: nothing here waits for a clock.
        return subprocess.run(
            [sys.executable, "-I", str(self.gate_file())] + args,
            cwd=self.root, env=environ, capture_output=True, text=True,
            check=False)

    def pin(self):
        return hashlib.sha256(self.good.encode()).hexdigest()

    def version(self):
        return re.search(r'^PIN_VERSION = "(.*)"$',
                         SOURCE.read_text(encoding="utf-8"), re.M).group(1)

    def cached(self):
        return self.cache / ("bazelisk-" + self.version())

    def test_a_launcher_on_path_with_the_pin_runs_and_downloads_nothing(self):
        self.install(self.bin, "bazel", self.good)

        done = self.run_gate(["bazel", "query", "//x"])

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.args_file.read_text().split(), ["query", "//x"])
        self.assertFalse(self.cache.exists())

    def test_a_launcher_named_bazelisk_on_path_runs_too(self):
        self.install(self.bin, "bazelisk", self.good)

        done = self.run_gate(["bazelisk", "version"])

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.args_file.read_text().split(), ["version"])

    def test_the_implicit_executable_is_resolved_too(self):
        self.install(self.bin, "bazel", self.good)

        done = self.run_gate(["query", "//x"])

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.args_file.read_text().split(), ["query", "//x"])

    def test_a_later_path_entry_with_the_pin_is_found_past_one_without(self):
        other = self.root / "other"
        other.mkdir()
        self.install(other, "bazel",
                     "#!/usr/bin/python3\nopen('%s/shim', 'w')\n" % self.root)
        self.install(self.bin, "bazel", self.good)

        done = self.run_gate(["bazel", "version"],
                             path="%s:%s" % (other, self.bin))

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertFalse((self.root / "shim").exists())

    def refusal_without_a_download(self, found):
        return (
            "bazel_gate: no Bazel launcher with sha256 %s (bazelisk %s) is "
            "on PATH or at %s%s; downloading %s failed: <urlopen error "
            "[Errno 2] No such file or directory: '%s'>. Fix: connect to "
            "the network and run again, or copy that release to %s "
            "yourself.\n" % (
                self.pin(), self.version(), self.cached(), found,
                self.url.replace("{version}", self.version()),
                self.root / "no-release", self.cached()))

    def test_a_shim_that_runs_the_gate_is_never_run(self):
        # The exec loop of F277c: a script named bazel that runs the gate.
        # Its hash is not the pin, so it is skipped, never exec'd.
        gate = self.gate_file()
        shim = self.install(self.bin, "bazel",
                            "#!/usr/bin/python3\nimport os, sys\n"
                            "open('%s/shim', 'w')\n"
                            "os.execv('%s', ['x', '-I', '%s'] + sys.argv[1:])\n"
                            % (self.root, sys.executable, gate))
        self.good = "#!/usr/bin/python3\n# another file\n"

        done = self.run_gate(["bazel", "test", "//x"])

        self.assertEqual(done.returncode, 1)
        self.assertEqual(done.stderr, self.refusal_without_a_download(
            " (found on PATH, not the pin: %s sha256 %s)" % (
                shim, hashlib.sha256(shim.read_bytes()).hexdigest())))
        self.assertFalse((self.root / "shim").exists())

    def test_a_copy_of_the_gate_named_bazel_is_never_run(self):
        copy = self.install(self.bin, "bazel", SOURCE.read_text())
        self.good = "#!/usr/bin/python3\n# another file\n"

        done = self.run_gate(["bazel", "test", "//x"])

        self.assertEqual(done.returncode, 1)
        self.assertIn("found on PATH, not the pin: %s sha256 " % copy,
                      done.stderr)
        self.assertFalse(self.args_file.exists())

    def test_a_cached_copy_with_the_pin_runs_with_no_download(self):
        self.cache.mkdir(parents=True)
        self.install(self.cache, self.cached().name, self.good)

        done = self.run_gate(["bazel", "query", "//x"], path="/nonexistent")

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.args_file.read_text().split(), ["query", "//x"])

    def test_a_cached_copy_without_the_pin_is_refused_and_never_run(self):
        self.cache.mkdir(parents=True)
        bad = ("#!/usr/bin/python3\nopen('%s/ran', 'w')\n" % self.root)
        self.install(self.cache, self.cached().name, bad)

        done = self.run_gate(["bazel", "query", "//x"], path="/nonexistent")

        self.assertEqual(done.returncode, 1)
        self.assertEqual(done.stderr, (
            "bazel_gate: refusing to run %s: its sha256 is %s, not %s (the "
            "pin of bazelisk %s, tools/agents/bazel_gate.py). Fix: delete "
            "the file and run again: the wrapper downloads the pinned "
            "release.\n" % (self.cached(),
                            hashlib.sha256(bad.encode()).hexdigest(),
                            self.pin(), self.version())))
        self.assertFalse((self.root / "ran").exists())

    def make_release(self, text):
        self.release.write_text(text, encoding="utf-8")
        self.url = "file://" + str(self.release)

    def test_a_missing_copy_is_downloaded_verified_and_run(self):
        self.make_release(self.good)

        done = self.run_gate(["bazel", "query", "//x"], path="/nonexistent")

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.args_file.read_text().split(), ["query", "//x"])
        self.assertEqual(os.listdir(self.cache), [self.cached().name])
        self.assertEqual(self.cached().read_text(), self.good)
        self.assertEqual(self.cached().stat().st_mode & 0o777, 0o755)
        # The second run needs no download.
        self.release.unlink()
        self.args_file.unlink()
        again = self.run_gate(["bazel", "version"], path="/nonexistent")
        self.assertEqual(again.returncode, 0, again.stderr)
        self.assertEqual(self.args_file.read_text().split(), ["version"])

    def test_a_download_without_the_pin_is_refused_and_leaves_nothing(self):
        bad = ("#!/usr/bin/python3\nopen('%s/ran', 'w')\n" % self.root)
        self.make_release(bad)

        done = self.run_gate(["bazel", "query", "//x"], path="/nonexistent")

        self.assertEqual(done.returncode, 1)
        self.assertEqual(done.stderr, (
            "bazel_gate: refusing the download of %s: its sha256 is %s, not "
            "%s (the pin of bazelisk %s, tools/agents/bazel_gate.py). "
            "Nothing was installed. Fix: run again, and if it repeats check "
            "that the pin is right and that no proxy answers for the "
            "release.\n" % (self.url, hashlib.sha256(bad.encode()).hexdigest(),
                            self.pin(), self.version())))
        self.assertEqual(os.listdir(self.cache), [])
        self.assertFalse((self.root / "ran").exists())

    def test_a_launcher_given_by_path_is_held_to_the_pin(self):
        (self.root / "mine").mkdir()
        (self.root / "theirs").mkdir()
        good = self.install(self.root / "mine", "bazel", self.good)
        bad = self.install(self.root / "theirs", "bazel",
                           "#!/usr/bin/python3\nopen('%s/ran', 'w')\n"
                           % self.root)

        ran = self.run_gate([str(good), "query", "//x"], path="/nonexistent")
        refused = self.run_gate([str(bad), "query", "//x"],
                                path="/nonexistent")

        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertEqual(refused.returncode, 1)
        self.assertEqual(refused.stderr, (
            "bazel_gate: refusing to run %s: its sha256 is %s, not %s (the "
            "pin of bazelisk %s, tools/agents/bazel_gate.py). Fix: leave the "
            "launcher out of the command, and the wrapper uses its own "
            "verified copy (tools/agents/README.md, \"bazel_gate\").\n" % (
                bad, hashlib.sha256(bad.read_bytes()).hexdigest(),
                self.pin(), self.version())))
        self.assertFalse((self.root / "ran").exists())

    def test_no_switch_runs_a_launcher_without_the_pin(self):
        shim = self.install(self.bin, "bazel",
                            "#!/usr/bin/python3\nopen('%s/ran', 'w')\n"
                            % self.root)
        self.good = "#!/usr/bin/python3\n# another file\n"
        for extra in ({}, {"BAZELISK_SKIP_WRAPPER": "1"},
                      {"DCFS_BAZEL_GATE": "0"},
                      {"DCFS_PIN_SHA256": hashlib.sha256(
                          shim.read_bytes()).hexdigest()},
                      {"PIN_SHA256": hashlib.sha256(
                          shim.read_bytes()).hexdigest()},
                      {"DCFS_BAZEL_UNPINNED": "1", "CI": "1"}):
            for command in (["query", "//x"], ["--nopin", "version"],
                            ["test", "--unpinned", "//x"],
                            [str(shim), "version"]):
                with self.subTest(extra=extra, command=command):
                    done = self.run_gate(command, extra=extra)
                    self.assertEqual(done.returncode, 1, done.stderr)
                    self.assertFalse((self.root / "ran").exists())

    def test_the_wrapper_reads_no_variable_but_path(self):
        text = SOURCE.read_text(encoding="utf-8")
        self.assertEqual(
            set(re.findall(r'environ(?:\.get)?[\[(]\s*"(\w+)"', text)),
            {"PATH"})
        self.assertNotIn("getenv", text)


class ImportTest(unittest.TestCase):
    """bash_guard imports bazel_gate on every hook call: importing it must
    not load the network modules that only a download uses (measured: about
    35 ms of every Bash call)."""

    def test_importing_the_wrapper_loads_no_network_module(self):
        done = subprocess.run(
            [sys.executable, "-I", "-c",
             "import sys\nsys.path.insert(0, sys.argv[1])\n"
             "import bazel_gate\n"
             "print(sorted(m for m in ('urllib.request', 'http.client')\n"
             "             if m in sys.modules))",
             str(SOURCE.parent)],
            capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stdout, "[]\n")


class ResolveBranchTest(unittest.TestCase):
    """Two refusals of resolve_launcher that a file system state makes. The
    unreadable file is made by the open failing, not by a file mode: root
    reads a mode-0111 file, and //tools:stage runs the remote tests as
    uid 1001, which does not, so a mode would test one and not the other."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)

    def test_an_unreadable_path_entry_is_skipped_not_fatal(self):
        bin_dir = self.root / "bin"
        bin_dir.mkdir()
        unreadable = bin_dir / "bazel"
        unreadable.write_text("x")
        unreadable.chmod(0o755)
        good = self.root / "good"
        good.mkdir()
        (good / "bazel").write_text("y")
        (good / "bazel").chmod(0o755)
        real = self.gate.sha256_of

        def failing(path):
            if path == str(unreadable):
                raise PermissionError(13, "Permission denied", path)
            return real(path)

        with mock.patch.object(self.gate, "sha256_of", failing), \
                pinned(self.gate, good / "bazel"):
            found = self.gate.resolve_launcher(
                "bazel", "%s:%s" % (bin_dir, good), str(self.root / "c"))
        self.assertEqual(found, str(good / "bazel"))

    def test_a_dangling_link_at_the_cache_path_is_refused_and_named(self):
        cache = self.root / "cache"
        cache.mkdir()
        link = cache / ("bazelisk-" + self.gate.PIN_VERSION)
        link.symlink_to(self.root / "nowhere")

        with self.assertRaises(self.gate.Refusal) as caught:
            self.gate.resolve_launcher("bazel", "", str(cache))

        self.assertEqual(str(caught.exception), (
            "refusing to run %s: it cannot be read (FileNotFoundError). Fix: "
            "delete the file and run again: the wrapper downloads the pinned "
            "release." % link))
        self.assertTrue(link.is_symlink())


class RaceTest(unittest.TestCase):
    """Two wrappers may download at once: both end with a verified file."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = pathlib.Path(tmp.name)
        self.text = b"#!/usr/bin/python3\n# a release\n"
        self.enterContext(mock.patch.object(
            self.gate, "PIN_SHA256",
            hashlib.sha256(self.text).hexdigest()))

    def test_a_second_download_during_the_first_ends_with_a_verified_file(
            self):
        fetched = []

        def fetch(url, out):
            fetched.append(url)
            if len(fetched) == 1:
                # The other wrapper runs its whole download here.
                self.assertIsNone(
                    self.gate.install_launcher(self.dir, fetch))
            out.write(self.text)

        self.assertIsNone(self.gate.install_launcher(self.dir, fetch))

        self.assertEqual(len(fetched), 2)
        files = os.listdir(self.dir)
        self.assertEqual(files, ["bazelisk-" + self.gate.PIN_VERSION])
        self.assertEqual((self.dir / files[0]).read_bytes(), self.text)

    def test_a_download_that_fails_leaves_no_partial_file(self):
        def fetch(url, out):
            out.write(self.text[:5])
            raise OSError("connection reset")

        with self.assertRaises(self.gate.DownloadFailed) as caught:
            self.gate.install_launcher(self.dir, fetch)

        self.assertIn("connection reset", str(caught.exception))
        self.assertEqual(os.listdir(self.dir), [])


class SwallowedSignalTest(unittest.TestCase):
    """A launcher that swallows the four signals and does not exec its
    client (bazelisk 1.25.0 was seen to). The wrapper can send only to the
    launcher it started: what it guarantees then is what the README says."""

    LAUNCHER_TEXT = r"""#!/usr/bin/python3
import os, signal, subprocess, sys
SIGNALS = [signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGQUIT]
def swallow(signum, frame):
    os.write(1, b"swallowed\n")
for signum in SIGNALS:
    signal.signal(signum, swallow)
# Its client, as a child that is not signalled: it blocks the signals and
# looks for one when its stdin ends.
client = subprocess.Popen([sys.executable, "-c", CLIENT], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE)
client.stdout.readline()
WRITE_SCRIPT
print("launcher", flush=True)
os.read(0, 1)
client.stdin.close()
sys.exit(client.wait())
""".replace("CLIENT", repr(r"""
import os, signal, sys
S = [signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGQUIT]
signal.pthread_sigmask(signal.SIG_BLOCK, S)
print("up", flush=True)
sys.stdin.read()
got = signal.sigtimedwait(S, 0)
sys.exit(0 if got is None else 9)
"""))
    LAUNCHER = LAUNCHER_TEXT.replace("WRITE_SCRIPT", "")

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        self.enterContext(mock.patch.object(
            self.gate, "space_refusal", return_value=None))
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.launcher = self.root / "bazel"
        self.launcher.write_text(self.LAUNCHER, encoding="utf-8")
        self.launcher.chmod(0o755)

    def start(self, *command):
        code = GATE_MAIN.replace(
            "import bazel_gate\n",
            "import bazel_gate\nbazel_gate.space_refusal = lambda p: None\n", 1)
        child = subprocess.Popen(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent),
             str(self.launcher), *command],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.addCleanup(child.stdout.close)
        self.addCleanup(child.stdin.close)
        self.addCleanup(child.wait)
        return child

    def test_a_command_runs_on_to_the_launchers_own_status(self):
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                child = self.start("test", "//x")
                self.assertEqual(child.stdout.readline().strip(), "launcher")
                child.send_signal(signum)
                self.assertEqual(child.stdout.readline().strip(), "swallowed")
                child.stdin.write("x")
                child.stdin.close()
                # The signal was delivered to the launcher only, and the
                # client behind it never saw it (it exits 0, not 9); the
                # wrapper returns the launcher's status, not 128+N.
                self.assertEqual(child.wait(), 0)

    def test_a_runs_program_never_starts_after_a_signal(self):
        ran = self.root / "ran"
        program = self.root / "program"
        program.write_text("#!/usr/bin/python3\nopen(%r, 'w')\n" % str(ran),
                           encoding="utf-8")
        program.chmod(0o755)
        script = self.LAUNCHER_TEXT.replace("WRITE_SCRIPT", (
            "path = [a for a in sys.argv if a.startswith('--script_path=')]\n"
            "path = path[0].split('=', 1)[1]\n"
            "program = %r\n"
            "open(path, 'w').write('#!/usr/bin/python3\\nimport os\\n'\n"
            "    'os.execv(%%r, [%%r])\\n' %% (program, program))\n"
            "os.chmod(path, 0o755)\n" % str(program)))
        for signum in SIGNALS:
            with self.subTest(signum=signum):
                self.launcher.write_text(script, encoding="utf-8")
                child = self.start("run", "//x", "--")
                self.assertEqual(child.stdout.readline().strip(), "launcher")
                child.send_signal(signum)
                self.assertEqual(child.stdout.readline().strip(), "swallowed")
                child.stdin.write("x")
                child.stdin.close()
                self.assertEqual(child.wait(), 128 + signum)
                self.assertFalse(ran.exists())


class PinInPrepareTest(unittest.TestCase):
    """One pin: tools/agents/bazel_gate.py holds the version, the hash and the
    URL, and .github/ci/prepare.sh reads them from there."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        repo = pathlib.Path(self.gate.__file__).resolve().parents[2]
        self.prepare = pathlib.Path(os.environ.get(
            "PREPARE_SH", repo / ".github/ci/prepare.sh"))
        self.text = self.prepare.read_text(encoding="utf-8")

    def test_the_pin_is_a_release_and_a_sha256(self):
        self.assertRegex(self.gate.PIN_VERSION, r"^v\d+\.\d+\.\d+$")
        self.assertRegex(self.gate.PIN_SHA256, r"^[0-9a-f]{64}$")
        self.assertIn("{version}", self.gate.PIN_URL)

    def test_prepare_holds_no_version_or_hash_of_its_own(self):
        self.assertNotIn(self.gate.PIN_SHA256, self.text)
        self.assertNotIn(self.gate.PIN_VERSION, self.text)
        # Only around the Bazelisk lines: another tool's pin may live here.
        for line in self.text.splitlines():
            if "BAZELISK" in line or "bazelisk" in line:
                self.assertNotRegex(line, r"[0-9a-f]{64}")
                self.assertNotRegex(line, r"v\d+\.\d+\.\d+")
        self.assertNotIn("releases/download", self.text)
        self.assertIn("sha256sum -c", self.text)

    def test_prepare_reads_what_the_wrapper_holds(self):
        # Runs prepare's own lines that read the pin, against the real file.
        lines = [line for line in self.text.splitlines()
                 if line.startswith(("pin()", "BAZELISK_"))]
        self.assertEqual(len(lines), 4, lines)
        with tempfile.TemporaryDirectory() as root:
            agents = pathlib.Path(root, "tools", "agents")
            agents.mkdir(parents=True)
            (agents / "bazel_gate.py").symlink_to(
                pathlib.Path(self.gate.__file__).resolve())
            done = subprocess.run(
                ["bash", "-c", "set -eu\n" + "\n".join(lines) + "\n"
                 'printf "%s\\n%s\\n%s\\n" "$BAZELISK_VERSION" '
                 '"$BAZELISK_SHA256" "$BAZELISK_URL"'],
                cwd=root, capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stdout.split(), [
            self.gate.PIN_VERSION, self.gate.PIN_SHA256,
            self.gate.PIN_URL])


load_tests = test_shards.load_tests


if __name__ == "__main__":
    unittest.main()
