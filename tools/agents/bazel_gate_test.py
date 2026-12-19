# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of the Bazel wrapper: the disk check, the client, its signals."""

import contextlib
import importlib
import io
import json
import os
import pathlib
import shutil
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

# The program a subprocess test runs the gate through.
GATE_MAIN = '''
import sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main(sys.argv[2:]))
'''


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
                with mock.patch("builtins.open", recording_open), \
                        mock.patch.object(pathlib.Path, "mkdir",
                                          recording_mkdir), \
                        mock.patch.object(self.gate, "space_refusal",
                                          return_value=None):
                    self.assertEqual(
                        self.gate.main([self.client()] + command), 0)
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
                 "DCFS_BAZEL_GATE_LANDING": "1",
                 "DCFS_BAZEL_GATE_TRACE": str(trace),
                 "DCFS_BAZEL_GATE_TRACE_PARENT": "1.1",
                 "DCFS_GATE_CLAIM": "1:1"},
            capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stderr, "")
        self.assertTrue((self.root / "started").exists())
        self.assertFalse(trace.exists())

    def test_the_client_runs_with_the_environment_of_the_gate(self):
        path = self.root / "bazel"
        path.write_text("#!/usr/bin/python3\nimport os\n"
                        "open(%r, 'w').write(os.environ.get('X', 'unset'))\n"
                        % str(self.root / "env"), encoding="utf-8")
        path.chmod(0o755)
        with mock.patch.dict(os.environ, {"X": "kept"}), \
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
        with contextlib.redirect_stderr(err):
            status = self.gate.main([executable] + list(
                command or ("test", "//...")))
        self.assertEqual(err.getvalue(), "")
        return status

    def start(self, executable, *command):
        """The gate in a process of its own, over a fake client; the test
        space check is off there as here."""
        code = GATE_MAIN.replace(
            "import bazel_gate\n",
            "import bazel_gate\nbazel_gate.space_refusal = lambda p: None\n")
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
                     ["coverage", "--config=presubmit", "//..."],
                     ["--unlisted_opt", "query", "test", "//x"],
                     ["future-command", "//x"]):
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
            with contextlib.redirect_stderr(io.StringIO()):
                result = self.gate.main(["/missing/bazel", "test", "//..."])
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

    def test_exec_error_is_reported(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            code = self.gate.main(["/missing/bazel", "test", "//..."])
        self.assertNotEqual(code, 0)
        self.assertIn("/missing/bazel", err.getvalue())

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
import os, sys
from unittest import mock
sys.path.insert(0, sys.argv[1])
import bazel_gate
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


class ExecLoopTest(unittest.TestCase):
    """The `bazel` the gate would run must not be a wrapper of the gate: a
    shim named `bazel` first on PATH, whose script runs the gate, made two
    processes exec each other with no Bazel ever started (the cost note,
    "Mistake of mine")."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        # The gate and its module, as copies that are executable (the file in
        # the repository is not, and a symlink to it could not run at all).
        source = pathlib.Path(bash_guard.bazel_gate.__file__).resolve().parent
        self.gate_dir = self.root / "gate"
        self.gate_dir.mkdir()
        for name in ("bazel_gate.py", "premerge.py", "test_graph.py"):
            copy = self.gate_dir / name
            shutil.copy(source / name, copy)
            copy.chmod(0o755)
        self.gate_file = self.gate_dir / "bazel_gate.py"
        self.args_file = self.root / "args"

    def install(self, name, text, executable=True):
        path = self.bin / name
        path.write_text(text, encoding="utf-8")
        path.chmod(0o755 if executable else 0o644)
        return path

    def run_gate(self, args, path=None):
        environ = {"PATH": str(self.bin) if path is None else path,
                   "HOME": str(self.root), "ARGS": str(self.args_file)}
        # A loop never ends: the timeout turns it into a failure, not a hang.
        # A refusal or a fake bazel takes well under a second.
        try:
            return subprocess.run(
                [sys.executable, "-I", str(self.gate_file)] + args,
                cwd=self.root, env=environ, capture_output=True, text=True,
                check=False, timeout=5)
        except subprocess.TimeoutExpired:
            self.fail("the gate did not end in 5 s: it loops through %s" %
                      args[0])

    def shim_text(self):
        return '#!/bin/sh\nexec %s -I %s bazel "$@"\n' % (
            sys.executable, self.gate_file)

    def test_a_shim_named_bazel_that_runs_the_gate_is_refused(self):
        shim = self.install("bazel", self.shim_text())

        done = self.run_gate(["bazel", "test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(shim), done.stderr)
        self.assertIn("bazel_gate", done.stderr)

    def test_the_implicit_executable_is_checked_too(self):
        shim = self.install("bazel", self.shim_text())

        done = self.run_gate(["test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(shim), done.stderr)

    def test_a_link_to_the_gate_itself_is_refused(self):
        link = self.bin / "bazel"
        link.symlink_to(self.gate_file)
        done = self.run_gate(["bazel", "test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(link), done.stderr)

    def test_a_copy_of_the_gate_named_bazel_is_refused(self):
        copy = self.install(
            "bazel", self.gate_file.read_text(encoding="utf-8"))

        done = self.run_gate(["bazel", "test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(copy), done.stderr)

    def test_a_shim_given_by_path_is_refused(self):
        shim = self.install("bazel", self.shim_text())

        done = self.run_gate([str(shim), "test", "//x"], path="/nonexistent")

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(shim), done.stderr)

    def test_an_ordinary_bazel_on_path_still_runs(self):
        self.install("bazel", '#!/bin/sh\nprintf "%s\\n" "$@" >| "$ARGS"\n')

        done = self.run_gate(["bazel", "query", "//x"])

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(
            self.args_file.read_text(encoding="utf-8").split(),
            ["query", "//x"])

    def test_a_script_that_does_not_name_the_gate_runs(self):
        # Another wrapper is none of the gate's business: only a loop is.
        self.install("bazel", '#!/bin/sh\n# a bazelisk shim\n'
                     'printf "%s\\n" "$@" >| "$ARGS"\n')

        done = self.run_gate(["bazel", "version"])

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(
            self.args_file.read_text(encoding="utf-8").split(), ["version"])


load_tests = test_shards.load_tests


if __name__ == "__main__":
    unittest.main()
