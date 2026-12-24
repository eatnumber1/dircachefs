# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of the tlc_test runner (tlc_test_runner.sh.tpl, plan step 12.28):
the template is expanded with a fake `java` that stands in for TLC, so the
test controls what "TLC" prints and when it exits."""

import os
import select
import signal
import stat
import subprocess
import sys
import tempfile
import unittest

# The template's path, from the command line.
TEMPLATE = None

# A hang guard, not a verdict: the verdict is the line arriving. Absent
# output cannot signal, so the guard only bounds how long the test waits
# before it fails and kills its process group, which Bazel's own timeout
# kill would orphan.
HANG_GUARD_SECONDS = 30

PROGRESS = "Progress(7) at 2026-10-20: 1234 states generated"


class RunnerTest(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.proc = None

    def tearDown(self):
        if self.proc is not None and self.proc.poll() is None:
            os.killpg(self.proc.pid, signal.SIGKILL)
            self.proc.wait()

    def start(self, fake_java, expect="", workers="1", xmx="512m",
              deadlock="", output=None, distinct=""):
        """Starts the runner with `fake_java` (a bash body) as its java.

        `expect` is the template's @@EXPECT@@: the violation the run must
        report, empty for none. `deadlock` is its @@DEADLOCK@@: "1" when the
        run must end in a deadlock. `workers` and `xmx` are @@WORKERS@@ and
        @@XMX@@. `output`, if given, is the list of lines the run must print
        (tlc.bzl's expect_output), written to the file @@OUTPUT@@ names.
        `distinct` is @@DISTINCT@@ (tlc.bzl's expect_distinct_states).
        """
        root = self.tmp.name
        for name in ("tlc.jar", "m.tla", "m.cfg"):
            with open(os.path.join(root, name), "w", encoding="utf-8") as f:
                f.write("\n")
        output_file = ""
        if output is not None:
            output_file = "expected_output.txt"
            with open(os.path.join(root, output_file), "w",
                      encoding="utf-8") as f:
                f.write("".join(line + "\n" for line in output))
        java = os.path.join(root, "java")
        with open(java, "w", encoding="utf-8") as f:
            f.write("#!/bin/bash\n" + fake_java)
        os.chmod(java, os.stat(java).st_mode | stat.S_IXUSR)
        with open(TEMPLATE, encoding="utf-8") as f:
            text = f.read()
        for key, value in {
                "@@JAVA@@": "java", "@@JAR@@": "tlc.jar",
                "@@SPEC@@": "m.tla", "@@CONFIG@@": "m.cfg",
                "@@SRCS@@": "", "@@EXPECT@@": expect, "@@TLC_ARGS@@": "",
                "@@WORKERS@@": workers, "@@XMX@@": xmx,
                "@@COVERAGE@@": "", "@@DEADLOCK@@": deadlock,
                "@@OUTPUT@@": output_file, "@@DISTINCT@@": distinct}.items():
            text = text.replace(key, value)
        script = os.path.join(root, "runner.sh")
        with open(script, "w", encoding="utf-8") as f:
            f.write(text)
        env = dict(os.environ, TEST_TMPDIR=os.path.join(root, "t"))
        os.mkdir(env["TEST_TMPDIR"])
        self.proc = subprocess.Popen(
            ["/bin/bash", script], cwd=root, env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            start_new_session=True)
        # Cleanups run after tearDown, which has waited for the process.
        self.addCleanup(self.proc.stdout.close)
        self.addCleanup(self.proc.stdin.close)

    def read_until(self, marker):
        """Reads stdout until `marker` has arrived; returns all of it read.

        That includes what came after the marker. Fails the test at the
        hang guard or at EOF.
        """
        seen = b""
        while marker.encode() not in seen:
            ready, _, _ = select.select(
                [self.proc.stdout], [], [], HANG_GUARD_SECONDS)
            self.assertTrue(
                ready, "no output containing %r before the hang guard; "
                "got %r" % (marker, seen))
            chunk = os.read(self.proc.stdout.fileno(), 4096)
            self.assertTrue(chunk, "runner exited before %r; got %r" % (
                marker, seen))
            seen += chunk
        return seen.decode()

    def finish(self):
        out = self.proc.stdout.read().decode()
        return self.proc.wait(), out

    def test_output_reaches_stdout_while_tlc_runs(self):
        # TLC prints a line and keeps running (it blocks reading its
        # stdin, which the test never writes); the line must reach the
        # runner's stdout before TLC exits, as it does when Bazel kills a
        # timed-out test.
        self.start("echo '%s'\nread -r _\n" % PROGRESS)
        self.assertIn(PROGRESS, self.read_until(PROGRESS))

    def test_clean_run_passes_and_prints_output_once(self):
        self.start("echo 'Model checking completed. No error has been "
                   "found.'\n")
        status, out = self.finish()
        self.assertEqual(status, 0, out)
        self.assertEqual(out.count("Model checking completed."), 1, out)
        self.assertIn("tlc_test: TLC exited with status 0", out)
        self.assertIn("tlc_test: PASS: no error found", out)

    def test_expected_violation_keeps_tlc_exit_status(self):
        self.start("echo 'Invariant Inv is violated.'\nexit 12\n",
                   expect="Invariant Inv is violated")
        status, out = self.finish()
        self.assertEqual(status, 0, out)
        self.assertIn("tlc_test: TLC exited with status 12", out)
        self.assertIn("tlc_test: PASS: found the expected violation", out)

    def test_class_resources_reach_the_jvm_and_tlc(self):
        # The class's workers, the GC threads equal to them and the heap
        # limit are TLC's and the JVM's command-line arguments.
        self.start("echo \"ARGS: $*\"\n"
                   "echo 'Model checking completed. No error has been "
                   "found.'\n", workers="2", xmx="1g")
        status, out = self.finish()
        self.assertEqual(status, 0, out)
        args = next(line for line in out.splitlines()
                    if line.startswith("ARGS: ")).split()
        self.assertIn("-Xmx1g", args)
        self.assertIn("-XX:ParallelGCThreads=2", args)
        self.assertEqual(args[args.index("-workers") + 1], "2")

    def test_the_fingerprint_function_and_the_seed_are_fixed(self):
        # TLC picks both at random when it is told neither: which states
        # could be taken for one another would differ from run to run.
        self.start("echo \"ARGS: $*\"\n"
                   "echo 'Model checking completed. No error has been "
                   "found.'\n")
        status, out = self.finish()
        self.assertEqual(status, 0, out)
        args = next(line for line in out.splitlines()
                    if line.startswith("ARGS: ")).split()
        self.assertEqual(args[args.index("-fp") + 1], "0")
        self.assertEqual(args[args.index("-seed") + 1], "0")

    def test_no_more_workers_than_cpus(self):
        allowed = os.sched_getaffinity(0)
        self.addCleanup(os.sched_setaffinity, 0, allowed)
        os.sched_setaffinity(0, {min(allowed)})
        self.start('echo "args: $*"\n', workers="16")
        _, out = self.finish()
        self.assertIn("-workers 1 ", out)
        self.assertIn("-XX:ParallelGCThreads=1 ", out)

    def test_other_exit_status_fails(self):
        self.start("echo 'Invariant Inv is violated.'\nexit 75\n",
                   expect="Invariant Inv is violated")
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("tlc_test: TLC exited with status 75", out)
        self.assertIn("got 75", out)

    def test_expected_violation_does_not_accept_a_deadlock(self):
        # TLC's status 11 is a deadlock, not the violation the test names:
        # a model that deadlocks where an invariant should fail is a bug.
        self.start("echo 'Error: Deadlock reached.'\nexit 11\n",
                   expect="Deadlock reached")
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("tlc_test: TLC exited with status 11", out)
        self.assertIn("got 11", out)

    def test_expected_deadlock_passes(self):
        self.start("echo 'Error: Deadlock reached.'\nexit 11\n",
                   deadlock="1")
        status, out = self.finish()
        self.assertEqual(status, 0, out)
        self.assertIn("tlc_test: PASS: found the expected deadlock", out)

    def test_expected_deadlock_needs_status_11(self):
        # An invariant violation (12) that also prints the deadlock text,
        # as a model that prints it in a trace would, is not a deadlock.
        self.start("echo 'Error: Deadlock reached.'\nexit 12\n",
                   deadlock="1")
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("expected TLC to report a deadlock", out)

    def test_expected_deadlock_needs_its_message(self):
        self.start("echo 'Invariant Inv is violated.'\nexit 11\n",
                   deadlock="1")
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("not a deadlock", out)

    def test_expected_deadlock_fails_on_a_clean_run(self):
        self.start("echo 'Model checking completed. No error has been "
                   "found.'\n", deadlock="1")
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("expected TLC to report a deadlock", out)

    def test_expected_output_passes_when_every_line_is_printed(self):
        self.start("echo '<<\"max\", \"spins\", 2>>'\n"
                   "echo 'Model checking completed. No error has been "
                   "found.'\n", output=['<<"max", "spins", 2>>'])
        status, out = self.finish()
        self.assertEqual(status, 0, out)
        self.assertIn("tlc_test: PASS: no error found", out)

    def test_expected_output_fails_on_a_missing_line(self):
        # A line is matched whole: "2>>" does not stand for "12>>", nor a
        # line of TLC's trace that holds it for the line itself.
        self.start("echo '<<\"max\", \"spins\", 12>>'\n"
                   "echo 'Model checking completed. No error has been "
                   "found.'\n", output=['<<"max", "spins", 2>>'])
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn('did not print the expected line: <<"max", "spins", '
                      '2>>', out)

    def test_expected_output_is_checked_with_a_violation(self):
        self.start("echo 'Invariant Inv is violated.'\nexit 12\n",
                   expect="Invariant Inv is violated",
                   output=['<<"violated", "P">>'])
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("did not print the expected line", out)

    FINAL = ("echo '%s states generated, %s distinct states found, 0 "
             "states left on queue.'\n"
             "echo 'Model checking completed. No error has been "
             "found.'\n")

    def check_distinct_pass(self, generated):
        # A progress line with the same count but a queue left is not the
        # final one; the generated count does not matter.
        self.start("echo '1 states generated, 7 distinct states found, "
                   "3 states left on queue.'\n" +
                   self.FINAL % (generated, "42"), distinct="42")
        status, out = self.finish()
        self.assertEqual(status, 0, out)
        self.assertIn("tlc_test: PASS: no error found", out)

    def test_expected_distinct_states_pass(self):
        self.check_distinct_pass("9000")

    def test_expected_distinct_states_pass_with_other_generated(self):
        self.check_distinct_pass("12345")

    def test_other_distinct_states_fail_saying_both_numbers(self):
        self.start(self.FINAL % ("9000", "41"), distinct="42")
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("expected 42 distinct states", out)
        self.assertIn("TLC found 41", out)

    def test_expected_distinct_states_need_a_final_line(self):
        self.start("echo 'Model checking completed. No error has been "
                   "found.'\n", distinct="42")
        status, out = self.finish()
        self.assertNotEqual(status, 0, out)
        self.assertIn("TLC found none", out)


if __name__ == "__main__":
    TEMPLATE, = sys.argv[1:2]
    unittest.main(argv=sys.argv[:1])
