# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Cold boot from checked-in HEAD, without the caller's configuration.

The contract and slice numbers are in
docs/plan/notes/cold-boot-state-2026-11-04.md, sections 4 and 5. The workspace
anchor follows dashboard_docs_test.py; runfiles have no git object database.
"""

import ast
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


# Add a slice in the same commit that supplies its checked-in state.
# The manual target also exposes the not-yet-moved files.
LANDED_SLICES = frozenset({3, 4, 5})
ALL_SLICES = (3, 4, 5)
ROOT = None
EXPECT_ALL = os.environ.get("COLD_BOOT_EXPECT_ALL") == "1"


def old_home_reads(trace, old_home, allowed):
    """Filters openat paths, including failed opens and decoded dirfds.

    strace --help documents -y (dirfd paths), -f (children), -s (string
    limit), and -e trace=openat. Text parsing is necessary: strace emits no
    structured format. Both attempted paths and resolved result paths count.
    """
    found = []
    for line in trace.splitlines():
        match = re.search(r'openat\(([^,]+),\s*("(?:[^"\\]|\\.)*")', line)
        if not match:
            if "openat(" in line:
                raise ValueError(f"openat path not decoded: {line}")
            continue
        path = Path(ast.literal_eval(match[2]))
        if not path.is_absolute():
            directory = re.search(r"<(/[^>]+)>", match[1])
            if directory is None:
                raise ValueError(f"openat directory not decoded: {line}")
            path = Path(directory[1]) / path
        paths = [path]
        result = re.search(r"= \d+<(/[^>]+)>", line)
        if result:
            paths.append(Path(result[1]))
        for candidate in paths:
            candidate = Path(os.path.normpath(candidate))
            if (candidate.is_relative_to(old_home)
                    and not any(candidate.is_relative_to(p) for p in allowed)):
                found.append(str(candidate))
    return found


class ColdBootTest(unittest.TestCase):

    def test_checked_in_state_with_empty_home(self):
        self.assertLessEqual(LANDED_SLICES, set(ALL_SLICES))
        scratch = ROOT / ".review"
        scratch.mkdir(exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=scratch, prefix="cold-boot-")
        self.addCleanup(tmp.cleanup)
        base = Path(tmp.name)
        home = base / "home"
        home.mkdir()
        clone = base / "clone"
        clone.mkdir()
        # Do not inherit XDG, DCFS, PYTHON or git configuration overrides.
        env = {"HOME": str(home), "PATH": "/usr/bin:/bin", "LC_ALL": "C",
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": "/dev/null",
               "TMPDIR": str(base)}
        self.assertEqual(list(home.iterdir()), [])
        self.assertEqual(list(clone.iterdir()), [])
        # git clone -h documents --no-hardlinks: the copy owns its objects.
        run = subprocess.run(
            ["git", "clone", "--quiet", "--no-hardlinks", str(ROOT),
             str(clone)], env=env, capture_output=True, text=True, check=False)
        self.assertEqual(run.returncode, 0, run.stderr)
        heads = []
        for repo in (ROOT, clone):
            run = subprocess.run(
                ["git", "-C", str(repo), "rev-parse", "HEAD"], env=env,
                capture_output=True, text=True, check=True)
            heads.append(run.stdout.strip())
        self.assertEqual(*heads)
        self.assertFalse((clone / ".git/objects/info/alternates").exists())
        self.assertEqual(list(home.iterdir()), [])

        def traced(name, args):
            log = base / (name + ".strace")
            run = subprocess.run(
                ["strace", "-f", "-y", "-s",
                 str(os.pathconf(clone, "PC_PATH_MAX")), "-e", "trace=openat",
                 "-o", str(log), "python3", "-I", *args],
                cwd=clone, env=env, capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0,
                             f"{name}: {run.stdout}{run.stderr}")
            trace = log.read_text(encoding="utf-8")
            self.assertIn("openat(", trace, "strace captured no opens")
            return run.stdout, trace

        old_home = Path(os.environ["HOME"])
        allowed = (clone, home)
        _, trace = traced("empty-home", ["-c", (
            "import os; from pathlib import Path; "
            "assert not list(Path(os.environ['HOME']).iterdir()); "
            "open('/dev/null').close()")])
        self.assertEqual(old_home_reads(trace, old_home, allowed), [])

        # model_chain.main's foreman-args path needs neither chains nor state.
        output, trace = traced("foreman-args", [
            "tools/agents/model_chain.py", "foreman-args",
            "max/claude-opus-5-5"])
        self.assertEqual(output,
                         "--backend claude\n--model claude-opus-5-5\n")
        self.assertEqual(old_home_reads(trace, old_home, allowed), [])

        # A real forbidden read proves that the trace/filter is not vacuous,
        # without opening anything from the user's actual configuration.
        sentinel = base / "old-home-sentinel"
        sentinel.write_text("not configuration\n", encoding="utf-8")
        _, trace = traced("forbidden-read", ["-c", (
            f"open({str(sentinel)!r}).close()")])
        self.assertIn(str(sentinel), old_home_reads(trace, base, allowed))

        slices = ALL_SLICES if EXPECT_ALL else LANDED_SLICES
        if 3 in slices:
            efforts = clone / "docs/plan/efforts"
            names = sorted(p for p in efforts.iterdir() if p.is_dir())
            self.assertTrue(names, "no checked-in efforts found")
            for effort in names:
                if (effort / "brief.md").is_file():
                    continue  # the effort keeps its own brief in the repo
                briefs = effort / "briefs"
                self.require(clone, briefs, 3, directory=True)
                self.assertTrue(any(p.is_file() for p in briefs.rglob("*")),
                                f"{briefs.relative_to(clone)}/: no brief; "
                                "created by slice 3")
                self.assertFalse((effort / "handoff.md").exists(),
                                 f"{effort.relative_to(clone)}/handoff.md: "
                                 "handoffs stay private (russ, 2026-11-04)")
        if 4 in slices:
            for name in ("model_chains.toml", "pools.toml"):
                self.require(clone, clone / "tools/agents/config" / name, 4)
            shown = ""
            for command in (["show"], ["pick", "dcfs-mechanical"]):
                output, trace = traced(command[0], [
                    "tools/agents/model_chain.py", *command])
                self.assertTrue(output.strip(), f"{command}: no answer")
                self.assertEqual(old_home_reads(trace, old_home, allowed), [])
                self.assertIn(
                    str(clone / "tools/agents/config/model_chains.toml"),
                    trace, "checked-in chains were not opened")
                if command[0] == "pick":
                    picked = output.splitlines()[0]
                    self.assertRegex(picked, r"^\S+/\S+$")
                    self.assertIn(picked, shown)
                else:
                    shown = output
        if 5 in slices:
            self.require(clone, clone / "tools/agents/cron.tsv", 5)

    def require(self, clone, path, slice_number, directory=False):
        self.assertTrue(path.is_dir() if directory else path.is_file(),
                        f"missing {path.relative_to(clone)}; "
                        f"created by slice {slice_number}")


class TraceFilterTest(unittest.TestCase):

    def test_undecoded_opens_give_no_answer(self):
        for trace in ('openat(AT_FDCWD, "relative", O_RDONLY) = 3',
                      'openat(AT_FDCWD, 0x1234, O_RDONLY) = -1 EFAULT'):
            with self.subTest(trace=trace):
                with self.assertRaisesRegex(ValueError, "not decoded"):
                    old_home_reads(trace, Path("/old"), ())

    def test_absolute_relative_failed_and_resolved_paths(self):
        trace = '''12 openat(AT_FDCWD</clone>, "/old/config", O_RDONLY) = 3
12 openat(3</old>, "missing", O_RDONLY) = -1 ENOENT
12 openat(AT_FDCWD</clone>, "link", O_RDONLY) = 4</old/secret>
12 openat(AT_FDCWD</clone>, "/oldish/config", O_RDONLY) = 3
12 openat(AT_FDCWD</clone>, "/old/new-home/config", O_RDONLY) = 3
12 openat(AT_FDCWD</clone>, "/old/clone/tool", O_RDONLY) = 3
12 openat(AT_FDCWD</clone>, "/old/new-home/../hidden", O_RDONLY) = 3
12 +++ exited with 0 +++
'''
        self.assertEqual(old_home_reads(
            trace, Path("/old"), (Path("/old/new-home"), Path("/old/clone"))),
                         ["/old/config", "/old/missing", "/old/secret",
                          "/old/hidden"])


if __name__ == "__main__":
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            ROOT = Path(arg[len("anchor="):]).resolve().parent
            sys.argv.remove(arg)
    if ROOT is None:
        sys.exit("missing anchor= workspace file argument")
    unittest.main()
