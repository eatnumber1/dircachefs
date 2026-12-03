# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for install_lane_sandbox.py: the launcher and its bubblewrap are
copied where foreman.py looks for them by default, and foreman trusts what it
finds there."""

import contextlib
import io
import os
import stat
import tempfile
import unittest

import foreman
import install_lane_sandbox


class InstallLaneSandboxTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = temp.name
        self.home = os.path.join(self.root, "home")
        os.makedirs(self.home)
        # What the BUILD rule passes: two programs in Bazel's output.
        self.built = os.path.join(self.root, "bazel-out")
        os.makedirs(self.built)
        self.launcher = self._write("launcher.static", b"launcher v1")
        self.bwrap = self._write("bwrap.static", b"bwrap")

    def _write(self, name, data):
        path = os.path.join(self.built, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def _main(self, *extra, **environ):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            code = install_lane_sandbox.main(
                [self.launcher, self.bwrap, *extra],
                dict({"HOME": self.home}, **environ))
        return code, out.getvalue()

    def test_installs_copies_where_foreman_looks_and_foreman_trusts_them(self):
        code, out = self._main()
        self.assertEqual(code, 0)
        dest = os.path.join(self.home, foreman.LANE_SANDBOX_INSTALL_DIR)
        launcher = os.path.join(dest, foreman.LANE_SANDBOX_LAUNCHER_NAME)
        bwrap = os.path.join(dest, foreman.LANE_SANDBOX_BWRAP_NAME)
        self.assertEqual(out, f"installed {launcher}\ninstalled {bwrap}\n")
        for path, data in ((launcher, b"launcher v1"), (bwrap, b"bwrap")):
            # A copy: a link would lead back into the output base.
            self.assertFalse(os.path.islink(path))
            self.assertEqual(stat.S_IMODE(os.stat(path).st_mode), 0o755)
            with open(path, "rb") as f:
                self.assertEqual(f.read(), data)
        lane = os.path.join(self.root, "main", "lanes", "lane-1")
        os.makedirs(lane)
        environ = {"HOME": self.home,
                   "DCFS_MAIN_REPO": os.path.join(self.root, "main"),
                   "DCFS_DASHBOARD_DIR": os.path.join(self.root, "dash"),
                   "DCFS_FOREMAN_DIR": os.path.join(self.root, "runs")}
        self.assertEqual(
            foreman.resolve_lane_sandbox_launcher(
                None, environ, lane, os.path.join(self.root, "runs", "S")),
            (launcher, bwrap, None))

    def test_installing_again_replaces_the_launcher_and_leaves_no_temporary(
            self):
        self._main()
        with open(self.launcher, "wb") as f:
            f.write(b"launcher v2")
        self._main()
        dest = os.path.join(self.home, foreman.LANE_SANDBOX_INSTALL_DIR)
        with open(os.path.join(dest, foreman.LANE_SANDBOX_LAUNCHER_NAME),
                  "rb") as f:
            self.assertEqual(f.read(), b"launcher v2")
        self.assertEqual(sorted(os.listdir(dest)),
                         sorted([foreman.LANE_SANDBOX_LAUNCHER_NAME,
                                 foreman.LANE_SANDBOX_BWRAP_NAME]))

    def test_a_relative_dest_is_the_callers_directory(self):
        # `bazel run` starts the program in its runfiles tree.
        caller = os.path.join(self.root, "caller")
        os.makedirs(caller)
        self._main("--dest", "bin", BUILD_WORKING_DIRECTORY=caller)
        self.assertTrue(os.path.isfile(os.path.join(
            caller, "bin", foreman.LANE_SANDBOX_LAUNCHER_NAME)))

    def test_a_source_that_cannot_be_read_leaves_no_temporary_file(self):
        # The launcher is copied first; the failed copy of bwrap removes its
        # temporary file, and nothing is named bwrap.
        os.unlink(self.bwrap)
        with self.assertRaises(FileNotFoundError):
            self._main()
        dest = os.path.join(self.home, foreman.LANE_SANDBOX_INSTALL_DIR)
        self.assertEqual(os.listdir(dest),
                         [foreman.LANE_SANDBOX_LAUNCHER_NAME])


if __name__ == "__main__":
    unittest.main()
