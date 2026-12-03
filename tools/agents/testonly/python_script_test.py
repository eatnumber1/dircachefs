# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for python_script.py and for the launcher it installs (py_fake.cc): a
fake program written in Python runs whatever the length of the interpreter's
path, which on CI's runner is over the limit of a `#!` line (python_script.py's
docstring).
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

import bazel_gate
import python_script

CODE = """import sys
print("ran", *sys.argv[1:])
sys.exit(3)
"""

# Prints what the launcher passed on: argv after the script, and the variables
# the tests set.
SHOW_CODE = """import json, os, sys
print(json.dumps({"argv": sys.argv[1:], "script": sys.argv[0],
                  "env": {k: v for k, v in os.environ.items()
                          if k.startswith("PY_FAKE_")}}))
"""


class LauncherTest(unittest.TestCase):
    """The launcher alone: the files beside it are written by hand."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.python = python_script.long_interpreter(self.root)
        self.fake = os.path.join(self.root, "fake")
        shutil.copy(python_script.LAUNCHER, self.fake)

    def beside(self, interp=None, code=None):
        if interp is not None:
            with open(self.fake + ".interp", "w", encoding="utf-8") as f:
                f.write(interp)
        if code is not None:
            with open(self.fake + ".py", "w", encoding="utf-8") as f:
                f.write(code)

    def run_fake(self, *args, **kwargs):
        return subprocess.run([self.fake, *args], capture_output=True,
                              text=True, check=False, **kwargs)

    def test_it_runs_the_script_with_the_arguments(self):
        self.beside(self.python + "\n", SHOW_CODE)

        done = self.run_fake("a b", "", "$HOME", "--flag=x")

        self.assertEqual((done.returncode, done.stderr), (0, ""))
        self.assertEqual(json.loads(done.stdout)["argv"],
                         ["a b", "", "$HOME", "--flag=x"])
        self.assertEqual(json.loads(done.stdout)["script"], self.fake + ".py")

    def test_it_runs_the_script_when_started_with_an_empty_argv(self):
        # Linux before 5.18 passes an empty argv on as argc 0, which the
        # launcher must not index; since 5.18 the kernel makes it {""}, so on
        # such a host this is the same run as one with no arguments.
        self.beside(self.python + "\n", SHOW_CODE)

        done = subprocess.run([], executable=self.fake, capture_output=True,
                              text=True, check=False)

        self.assertEqual((done.returncode, done.stderr), (0, ""))
        self.assertEqual(json.loads(done.stdout)["argv"], [])

    def test_it_ends_with_the_status_of_the_script(self):
        self.beside(self.python + "\n", CODE)

        done = self.run_fake("x")

        self.assertEqual((done.returncode, done.stdout), (3, "ran x\n"))

    def test_it_passes_the_environment_on_unchanged(self):
        self.beside(self.python + "\n", SHOW_CODE)
        environ = dict(os.environ, PY_FAKE_A="1", PY_FAKE_B="x y=z",
                       PY_FAKE_EMPTY="")

        done = self.run_fake(env=environ)

        self.assertEqual(json.loads(done.stdout)["env"],
                         {"PY_FAKE_A": "1", "PY_FAKE_B": "x y=z",
                          "PY_FAKE_EMPTY": ""})

    def test_the_interpreter_line_needs_no_final_newline(self):
        self.beside(self.python, CODE)

        self.assertEqual(self.run_fake().returncode, 3)

    def test_an_interpreter_path_with_spaces_and_quotes_runs(self):
        python = python_script.long_interpreter(
            os.path.join(self.root, "it's a \"dir\" $HOME"))
        self.beside(python + "\n", CODE)

        self.assertEqual(self.run_fake("x").stdout, "ran x\n")

    def test_a_link_to_the_launcher_runs_the_files_beside_the_link(self):
        link_dir = os.path.join(self.root, "links")
        os.makedirs(link_dir)
        link = os.path.join(link_dir, "bazel")
        os.symlink(self.fake, link)
        with open(link + ".interp", "w", encoding="utf-8") as f:
            f.write(self.python + "\n")
        with open(link + ".py", "w", encoding="utf-8") as f:
            f.write(CODE)

        done = subprocess.run([link, "y"], capture_output=True, text=True,
                              check=False)

        self.assertEqual((done.returncode, done.stdout), (3, "ran y\n"))

    def test_a_bare_name_resolves_against_the_directory_it_was_started_in(self):
        # The launcher finds its files from the path the kernel was given to
        # execute (AT_EXECFN), not from argv[0], which execvp leaves as the
        # bare name it searched PATH for. A name with no directory is then a
        # file of the current directory, as execve resolved it, so it needs no
        # refusal: the files are beside it.
        self.beside(self.python + "\n", CODE)

        done = subprocess.run(
            [sys.executable, "-c",
             "import os; os.execv('fake', ['fake', 'z'])"],
            cwd=self.root, capture_output=True, text=True, check=False)

        self.assertEqual((done.returncode, done.stdout, done.stderr),
                         (3, "ran z\n", ""))

    def test_it_runs_when_found_by_the_path_search_of_execvp(self):
        # execvp keeps the argv[0] its caller gave, `bazel` with no directory:
        # the launcher cannot find its files from that. Python's os.execvp
        # also takes ENOEXEC of a candidate for "try the next directory of
        # PATH", so a later stub named the same is what ran on CI.
        bin_dir = os.path.join(self.root, "bin")
        os.makedirs(bin_dir)
        installed = os.path.join(bin_dir, "bazel")
        shutil.copy(python_script.LAUNCHER, installed)
        with open(installed + ".interp", "w", encoding="utf-8") as f:
            f.write(self.python + "\n")
        with open(installed + ".py", "w", encoding="utf-8") as f:
            f.write(CODE)
        later = os.path.join(self.root, "later")
        os.makedirs(later)
        stub = os.path.join(later, "bazel")
        with open(stub, "w", encoding="utf-8") as f:
            f.write("#!/bin/sh\necho the later stub ran\nexit 42\n")
        os.chmod(stub, 0o755)
        environ = dict(os.environ, PATH=os.pathsep.join(
            [bin_dir, later, os.environ["PATH"]]))

        done = subprocess.run(
            [sys.executable, "-c",
             "import os; os.execvp('bazel', ['bazel', 'x'])"],
            env=environ, capture_output=True, text=True, check=False)

        self.assertEqual((done.returncode, done.stdout, done.stderr),
                         (3, "ran x\n", ""))

    def test_a_missing_script_is_refused_naming_it(self):
        self.beside(self.python + "\n")

        done = self.run_fake("x")

        self.assertEqual((done.returncode, done.stdout), (127, ""))
        self.assertIn("py_fake", done.stderr)
        self.assertIn(self.fake + ".py", done.stderr)

    def test_a_missing_interpreter_line_is_refused_naming_the_file(self):
        self.beside(code=CODE)

        done = self.run_fake("x")

        self.assertEqual((done.returncode, done.stdout), (127, ""))
        self.assertIn("py_fake", done.stderr)
        self.assertIn(self.fake + ".interp", done.stderr)

    def test_an_interpreter_that_cannot_be_run_is_refused_naming_it(self):
        missing = os.path.join(self.root, "no", "python")
        self.beside(missing + "\n", CODE)

        done = self.run_fake("x")

        self.assertEqual((done.returncode, done.stdout), (127, ""))
        self.assertIn("py_fake", done.stderr)
        self.assertIn(missing, done.stderr)

    def test_it_is_a_binary_the_gate_does_not_take_for_its_own_wrapper(self):
        self.beside(self.python + "\n", CODE)

        self.assertIsNone(bazel_gate.looping_wrapper(self.fake))


class PythonScriptTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.python = python_script.long_interpreter(self.root)
        self.bin = os.path.join(self.root, "bin")
        os.makedirs(self.bin)

    def fake(self, name="bazel", python=None):
        return python_script.write_python_script(
            os.path.join(self.bin, name), CODE, python=python or self.python)

    def test_the_interpreter_is_longer_than_a_shebang_line_holds(self):
        # BINPRM_BUF_SIZE is 256 bytes, the `#!` included.
        self.assertGreater(len("#!" + self.python), 256)
        done = subprocess.run([self.python, "-c", "print(1)"],
                              capture_output=True, text=True, check=False)
        self.assertEqual((done.returncode, done.stdout), (0, "1\n"))

    def test_the_fake_runs_through_subprocess(self):
        fake = self.fake()

        done = subprocess.run([fake, "a b", "$HOME"], capture_output=True,
                              text=True, check=False)

        self.assertEqual((done.returncode, done.stdout, done.stderr),
                         (3, "ran a b $HOME\n", ""))

    def test_the_fake_runs_through_execvp_ahead_of_a_later_stub(self):
        self.fake()
        later = os.path.join(self.root, "later")
        os.makedirs(later)
        stub = os.path.join(later, "bazel")
        with open(stub, "w", encoding="utf-8") as f:
            f.write("#!/bin/sh\necho the later stub ran\nexit 42\n")
        os.chmod(stub, 0o755)
        environ = dict(os.environ,
                       PATH=self.bin + os.pathsep + later + os.pathsep +
                       os.environ["PATH"])

        done = subprocess.run(
            [sys.executable, "-c",
             "import os; os.execvp('bazel', ['bazel', 'x'])"],
            env=environ, capture_output=True, text=True, check=False)

        self.assertEqual((done.returncode, done.stdout, done.stderr),
                         (3, "ran x\n", ""))

    def test_the_fake_is_not_a_script_and_the_gate_does_not_refuse_it(self):
        fake = self.fake()

        with open(fake, "rb") as f:
            self.assertFalse(f.read(2).startswith(b"#!"))
        self.assertIsNone(bazel_gate.looping_wrapper(fake))


if __name__ == "__main__":
    unittest.main()
