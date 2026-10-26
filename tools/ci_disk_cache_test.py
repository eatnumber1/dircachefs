# SPDX-License-Identifier: MIT
"""Test of the disk-cache steps of the CI workflows (run 40418654162).

Every hosted job died with "No space left on device" while restoring
`bazel-fast-*`, a disk cache of 8.30 GB compressed. actions/cache downloads
the archive to the runner's temp directory and extracts it beside it
(toolkit packages/cache/src/cache.ts: downloadCache, extractTar, then the
`finally` that unlinks the archive), so a restore needs the archive and the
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

# Bumped when a disk cache has to be abandoned. The value is the old
# `bazel-<job>-` keys' successor; nothing else gives it meaning.
PREFIX = "bazel-disk-v2-"
TRIM_STEP = "Trim the Bazel disk cache"
SAVE_STEP = "Save Bazel caches"
TRIM_OUTCOME = " && steps.trim.outcome == 'success'"


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def steps(text):
    """The steps of a workflow as (job, name, body) in file order.

    A step starts at a `- name:` line of six spaces' indent; a job at a
    two-space key under `jobs:`. The YAML is regular enough that no parser is
    needed (and the hermetic Python has none).
    """
    job = None
    in_jobs = False
    out = []
    for line in text.splitlines():
        if line.startswith("jobs:"):
            in_jobs = True
        elif in_jobs and re.match(r"^  [A-Za-z0-9_-]+:\s*$", line):
            job = line.strip().rstrip(":")
        elif job and re.match(r"^      - name: ", line):
            out.append([job, line.split("name:", 1)[1].strip(), ""])
        elif out:
            out[-1][2] += line + "\n"
    return [tuple(s) for s in out]


def disk_cache_keys(text):
    """Every key and restore-key of a step that caches ~/.cache/bazel-disk-cache."""
    keys = []
    for _, name, body in steps(text):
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

    def test_a_saving_job_trims_before_it_saves(self):
        saw_save = False
        for path in WORKFLOWS:
            jobs = {}
            for job, name, _ in steps(read(path)):
                jobs.setdefault(job, []).append(name)
            for job, names in jobs.items():
                if SAVE_STEP not in names:
                    continue
                saw_save = True
                before = names[: names.index(SAVE_STEP)]
                self.assertIn(
                    TRIM_STEP,
                    before,
                    f"{path}: job {job} saves its disk cache untrimmed",
                )
        self.assertTrue(saw_save)

    def test_the_trim_runs_only_when_the_save_does(self):
        for path in WORKFLOWS:
            by_job = {}
            for job, name, body in steps(read(path)):
                by_job.setdefault(job, {})[name] = body
            for job, named in by_job.items():
                if SAVE_STEP not in named:
                    continue
                cond = re.search(r"^\s+if: (.*)$", named[SAVE_STEP], re.M)
                trim = re.search(
                    r"^\s+if: (.*)$", named.get(TRIM_STEP, ""), re.M
                )
                self.assertTrue(cond and trim, f"{path}: job {job}")
                # The save also needs the trim to have succeeded: a failed
                # trim must not save the untrimmed cache that run
                # 40418654162 died on.
                self.assertIn(TRIM_OUTCOME, cond.group(1), f"{path}: {job}")
                self.assertEqual(
                    cond.group(1).replace(TRIM_OUTCOME, ""), trim.group(1), job
                )
                self.assertRegex(
                    named[TRIM_STEP], r"(?m)^\s+id: trim$", f"{path}: {job}"
                )


if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if a.startswith("workflow=")]
    WORKFLOWS[:] = [a.split("=", 1)[1] for a in args]
    sys.argv[1:] = [a for a in sys.argv[1:] if not a.startswith("workflow=")]
    unittest.main()
