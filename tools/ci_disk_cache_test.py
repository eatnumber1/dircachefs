# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Test of the disk-cache steps of the CI workflows (run 40418654162).

Every hosted job died with "No space left on device" while restoring
`bazel-fast-*`, a disk cache of 8.30 GB. That figure, like the 7.15 GB that
restored, is the compressed archive's size (the "Cache Size" line of
actions/cache, `size_in_bytes` in the API); the size of the extracted tree on
disk was not measured. actions/cache downloads the archive to the runner's
temp directory and extracts it beside it (toolkit
packages/cache/src/cache.ts: downloadCache, extractTar, then the `finally`
that unlinks the archive), so a restore needs the archive and the
tree at once; the standard runner has 14 GB of SSD
(docs.github.com, "Supported runners and hardware resources"). The cache had
grown past 4 GB because `--experimental_disk_cache_gc_max_size` only acts
while the Bazel server idles (bazel.build/remote/caching), which a job never
does between its tests and the save.

Two things keep it from happening again, and this checks both:

  * a job that saves a disk cache trims it first (.github/ci/trim-disk-cache.sh);
  * every disk-cache key lives under one versioned prefix, so that an entry
    that grew too big is abandoned by bumping the version, since this
    repository's entries cannot be deleted from a lane.
"""

import re
import sys
import unittest

WORKFLOWS = []  # set from the command line: workflow=<path>, repeated
PREPARE = []  # set from the command line: prepare=<path>

# Bumped when a disk cache has to be abandoned. The value is the old
# `bazel-<job>-` keys' successor; nothing else gives it meaning.
PREFIX = "bazel-disk-v2-"
# The script's two arguments: the directory and the limit that prepare.sh puts
# in the environment (DCFS_DISK_CACHE_MAX_BYTES).
TRIM_ARGS = (r'trim-disk-cache\.sh\s+"\$HOME/\.cache/bazel-disk-cache"\s+'
             r'"\$DCFS_DISK_CACHE_MAX_BYTES"')
TRIM_OUTCOME = " && steps.trim.outcome == 'success'"


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def steps(text):
    """The steps of a workflow as dicts, in file order.

    A step starts at a six-space `- ` line (a `name:`, `uses:` or whatever key
    comes first); a job at a two-space key under `jobs:`. The dict has the
    job, the step's `name`, `id`, `uses`, `if` and `run` (None when absent) and
    its whole `body`. The YAML is regular enough that no parser is needed (and
    the hermetic Python has none).
    """
    job = None
    in_jobs = False
    out = []
    for line in text.splitlines():
        if line.startswith("jobs:"):
            in_jobs = True
        elif in_jobs and re.match(r"^  [A-Za-z0-9_-]+:\s*$", line):
            job = line.strip().rstrip(":")
        elif job and line.startswith("      - "):
            out.append({"job": job, "body": "        " + line[8:] + "\n"})
        elif out:
            out[-1]["body"] += line + "\n"
    for step in out:
        for key in ("name", "id", "uses", "if", "run"):
            m = re.search(rf"^        {key}: (.*)$", step["body"], re.M)
            step[key] = m.group(1).strip() if m else None
    return out


def path_name(path):
    return path.rsplit("/", 1)[1]


def saves(text):
    """Every step that saves a disk cache, whatever its name: `uses`
    actions/cache/save with the disk cache among its paths, or the combined
    actions/cache, which saves in its post step. The repository cache's and
    the toolchain's saves are other steps, of other paths."""
    return [
        s
        for s in steps(text)
        if (s["uses"] or "").startswith(
            ("actions/cache/save@", "actions/cache@"))
        and "bazel-disk-cache" in s["body"]
    ]


def problems(text):
    """What is wrong with the trim before each disk-cache save, as strings."""
    out = []
    all_steps = steps(text)
    for save in saves(text):
        where = f"job {save['job']}, step {save['name'] or save['uses']!r}"
        if save["uses"].startswith("actions/cache@"):
            out.append(f"{where}: the combined actions/cache saves in its post "
                       "step, after no trim; use restore and save")
            continue
        before = [
            s
            for s in all_steps[: all_steps.index(save)]
            if s["job"] == save["job"] and "trim-disk-cache.sh" in s["body"]
        ]
        if not before:
            out.append(f"{where}: saves its disk cache untrimmed")
            continue
        trim = before[-1]
        run = trim["body"].split("run:", 1)[-1]
        if "./.github/ci/trim-disk-cache.sh" not in run:
            out.append(f"{where}: the trim step does not run the script")
        if not re.search(TRIM_ARGS, run):
            out.append(f"{where}: the trim step does not pass the cache "
                       "directory and $DCFS_DISK_CACHE_MAX_BYTES")
        if "bazel shutdown" not in run:
            out.append(f"{where}: the trim step does not shut Bazel down")
        if trim["id"] != "trim":
            out.append(f"{where}: the trim step has no `id: trim`")
        if not (save["if"] and trim["if"]):
            out.append(f"{where}: the trim or the save has no if:")
        elif TRIM_OUTCOME not in save["if"]:
            out.append(f"{where}: the save ignores the trim's outcome")
        elif save["if"].replace(TRIM_OUTCOME, "") != trim["if"]:
            out.append(f"{where}: the trim and the save run on different terms")
    return out


# The saving steps of each workflow: ci.yml's fast, presubmit, full, xfstests,
# asan and ubsan; mutation.yml's.
SAVES = {"ci.yml": 6, "mutation.yml": 0}

GOOD = """\
jobs:
  fast:
    steps:
      - name: Trim the Bazel disk cache
        id: trim
        if: ${{ !cancelled() }}
        run: |
          bazel shutdown
          ./.github/ci/trim-disk-cache.sh "$HOME/.cache/bazel-disk-cache" "$DCFS_DISK_CACHE_MAX_BYTES"
      - name: Save Bazel caches
        if: ${{ !cancelled() && steps.trim.outcome == 'success' }}
        uses: actions/cache/save@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-disk-cache
          key: bazel-disk-v2-x
"""

UNNAMED_SAVE_NO_TRIM = """\
jobs:
  fast:
    steps:
      - uses: actions/cache/save@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-disk-cache
          key: bazel-disk-v2-x
"""


def disk_cache_keys(text):
    """Every key and restore-key of a step that caches ~/.cache/bazel-disk-cache."""
    keys = []
    for step in steps(text):
        name, body = step["name"], step["body"]
        if "bazel-disk-cache" not in body or "actions/cache" not in body:
            continue
        # `key:` of a save step is the restore step's output, not a literal.
        for m in re.finditer(r"^\s+key: (\S.*)$", body, re.M):
            if "steps." not in m.group(1):
                keys.append((name, m.group(1)))
        m = re.search(r"restore-keys: \|\n((?:\s{12}\S.*\n)+)", body)
        if m:
            keys += [(name, k.strip()) for k in m.group(1).splitlines()]
    return keys


class CiDiskCacheTest(unittest.TestCase):
    def test_workflows_are_listed(self):
        # Guards the command line: with no workflow= argument every loop below
        # runs zero times and passes.
        self.assertTrue(WORKFLOWS)

    def test_every_workflow_has_disk_cache_keys(self):
        # Guards the parser: a step regex that matched nothing would pass the
        # checks below.
        for path in WORKFLOWS:
            self.assertTrue(disk_cache_keys(read(path)), path)

    def test_disk_cache_keys_are_under_the_versioned_prefix(self):
        for path in WORKFLOWS:
            for name, key in disk_cache_keys(read(path)):
                self.assertTrue(
                    key.startswith(PREFIX),
                    f"{path}: step {name!r}: key {key!r} does not start "
                    f"with {PREFIX!r}",
                )

    def test_every_saving_job_is_seen(self):
        # Guards the parser: a finder that matched no save would pass the
        # checks below.
        for path in WORKFLOWS:
            self.assertEqual(len(saves(read(path))), SAVES[path_name(path)])

    def test_a_saving_job_trims_before_it_saves_and_only_then(self):
        for path in WORKFLOWS:
            self.assertEqual(problems(read(path)), [], path)

    def assertRejected(self, text, message):
        # The message, not just a non-empty list: a fixture rejected for
        # another reason than the one it means to test would pass otherwise.
        found = problems(text)
        self.assertEqual(len(found), 1, found)
        self.assertIn(message, found[0])

    def test_a_save_with_no_name_and_no_trim_is_rejected(self):
        self.assertRejected(UNNAMED_SAVE_NO_TRIM,
                            "saves its disk cache untrimmed")

    def test_a_save_under_another_name_and_no_trim_is_rejected(self):
        self.assertRejected(UNNAMED_SAVE_NO_TRIM.replace(
            "      - uses: actions/cache/save",
            "      - name: Store it\n        uses: actions/cache/save"),
            "step 'Store it': saves its disk cache untrimmed")

    def test_a_combined_cache_action_and_no_trim_is_rejected(self):
        # actions/cache saves in its post step.
        self.assertRejected(UNNAMED_SAVE_NO_TRIM.replace(
            "actions/cache/save@", "actions/cache@"),
            "the combined actions/cache saves in its post step")

    def test_a_trim_step_that_does_not_run_the_script_is_rejected(self):
        self.assertRejected(GOOD.replace(
            "./.github/ci/trim-disk-cache.sh", "./trim-disk-cache.sh"),
            "the trim step does not run the script")

    def test_a_trim_step_that_does_not_shut_bazel_down_is_rejected(self):
        self.assertRejected(GOOD.replace("bazel shutdown", "true"),
                            "the trim step does not shut Bazel down")

    def test_a_trim_step_that_passes_no_limit_is_rejected(self):
        self.assertRejected(GOOD.replace(' "$DCFS_DISK_CACHE_MAX_BYTES"', ""),
                            "does not pass the cache directory")

    def test_a_trim_step_that_passes_another_limit_is_rejected(self):
        self.assertRejected(GOOD.replace('"$DCFS_DISK_CACHE_MAX_BYTES"', "1"),
                            "does not pass the cache directory")

    def test_a_trim_step_that_passes_another_directory_is_rejected(self):
        self.assertRejected(GOOD.replace(
            '"$HOME/.cache/bazel-disk-cache"', '"$HOME/.cache"'),
            "does not pass the cache directory")

    def test_a_trim_step_with_no_id_is_rejected(self):
        self.assertRejected(GOOD.replace("        id: trim\n", ""),
                            "the trim step has no `id: trim`")

    def test_a_trim_step_with_no_if_is_rejected(self):
        self.assertRejected(GOOD.replace(
            "        if: ${{ !cancelled() }}\n", ""),
            "the trim or the save has no if:")

    def test_a_trim_step_on_other_terms_than_the_save_is_rejected(self):
        self.assertRejected(GOOD.replace(
            "if: ${{ !cancelled() }}", "if: ${{ success() }}"),
            "run on different terms")

    def test_a_save_that_ignores_the_trim_outcome_is_rejected(self):
        self.assertRejected(GOOD.replace(TRIM_OUTCOME, ""),
                            "the save ignores the trim's outcome")

    def test_the_good_fixture_is_accepted(self):
        # Guards the fixtures: a check that rejected everything would pass
        # the tests above.
        self.assertEqual(problems(GOOD), [])


# Run 40426289656: a cold build alone filled the hosted runner (14 GB) and
# died with "No space left on device" before the trim and the save ran. The
# runner image ships toolchains the build never uses; prepare.sh deletes them
# (the Android SDK, .NET, GHC and CodeQL), and the `fast` job reports the disk
# so that one run measures where the space goes.
PREINSTALLED = (
    "/usr/local/lib/android",
    "/usr/share/dotnet",
    "/opt/ghc",
    "/usr/local/.ghcup",
    "/opt/hostedtoolcache/CodeQL",
)
REPORTS = (
    "Report disk use after the restores",
    "Report disk use after the test",
    "Report disk use before the trim",
)


def rm_is_github_only(text):
    """Whether an rm -rf sits between the github-hosted `if` and its `fi`."""
    return re.search(
        r'^if \[ "\$\{RUNNER_ENVIRONMENT:-\}" = "github-hosted" \]; then\n'
        r'(?:(?!fi$).*\n)*?[ \t]*\$SUDO rm -rf ',
        text, re.MULTILINE)


# prepare.sh's rm -rf without the github-hosted `if`: it still names
# RUNNER_ENVIRONMENT in a comment above, as the real file does.
UNGUARDED = """\
# GitHub sets RUNNER_ENVIRONMENT=github-hosted on its own runners only.
df -h / || true
$SUDO rm -rf /usr/local/lib/android
df -h / || true
"""


class RunnerSpaceTest(unittest.TestCase):
    def test_the_github_only_check_needs_the_if(self):
        self.assertTrue(rm_is_github_only(read(PREPARE[0])))
        self.assertFalse(rm_is_github_only(UNGUARDED))

    def test_prepare_frees_the_preinstalled_toolchains_on_github_only(self):
        self.assertTrue(PREPARE)
        text = read(PREPARE[0])
        for path in PREINSTALLED:
            self.assertIn(path, text)
        # `act` and developer machines are not the hosted runner.
        self.assertTrue(rm_is_github_only(text))

    def test_fast_reports_the_disk_at_each_stage(self):
        names = [s["name"] for s in steps(read(WORKFLOWS[0]))
                 if s["job"] == "fast"]
        for report in REPORTS:
            self.assertIn(report, names)
        self.assertLess(names.index(REPORTS[0]), names.index("Test"))
        self.assertGreater(names.index(REPORTS[1]), names.index("Test"))
        self.assertGreater(names.index(REPORTS[2]),
                           names.index("Test"))
        self.assertLess(names.index(REPORTS[2]),
                        names.index("Trim the Bazel disk cache"))

    def test_the_reports_run_even_when_the_test_fails(self):
        for s in steps(read(WORKFLOWS[0])):
            if s["name"] in REPORTS:
                self.assertIn("!cancelled()", s["if"] or "")
                self.assertIn("df -h /", s["body"])
                self.assertIn("du -sh", s["body"])


if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if a.startswith("workflow=")]
    WORKFLOWS[:] = [a.split("=", 1)[1] for a in args]
    PREPARE[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                  if a.startswith("prepare=")]
    sys.argv[1:] = [a for a in sys.argv[1:]
                    if not a.startswith(("workflow=", "prepare="))]
    unittest.main()
