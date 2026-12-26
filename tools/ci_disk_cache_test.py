# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Test of the disk-cache steps of the CI workflows (run 40418654162).

Every hosted job died with "No space left on device" while restoring
`bazel-fast-*`, a disk cache of 8.30 GB. That figure, like the 7.15 GB that
restored, is the compressed archive's size (the "Cache Size" line of
actions/cache, `size_in_bytes` in the API); the size of the extracted tree on
disk was not measured. actions/cache downloaded the archive to the runner's
temp directory and extracted it beside it (toolkit
packages/cache/src/cache.ts: downloadCache, extractTar, then the `finally`
that unlinks the archive), so a restore needed the archive and the
tree at once; the standard runner has 14 GB of SSD
(docs.github.com, "Supported runners and hardware resources"). The cache had
grown past 4 GB because `--experimental_disk_cache_gc_max_size` only acts
while the Bazel server idles (bazel.build/remote/caching), which a job never
does between its tests and the save.

Since 2026-12-25 the disk caches are workflow artifacts, not actions/cache
entries (GitHub keeps 10 GB of caches per repository, and a push saved 5 GB of
them, so the kernel caches were evicted within 90 minutes). Two composite
actions hold the one implementation of the restore and of the save
(.github/actions/disk-cache-restore, disk-cache-save); this checks:

  * a job that saves a disk cache trims it first (//tools:trim_disk_cache),
    in the save action, whose upload runs only after a trim that succeeded;
  * a cancelled or timed-out job still saves, and nothing in the save asks
    whether the run passed;
  * every disk-cache artifact name lives under one versioned prefix, so that
    a cache that grew too big is abandoned by bumping the version;
  * the only permission beyond `contents: read` is `actions: read`, the
    artifact is chosen by //tools:disk_cache_artifact alone, and no disk
    cache is an actions/cache entry any more.
"""

import os
import re
import subprocess
import sys
import tempfile
import unittest

WORKFLOWS = []  # set from the command line: workflow=<path>, repeated
PREPARE = []  # set from the command line: prepare=<path>
SAVE_ACTION_FILE = []  # set from the command line: save_action=<path>
RESTORE_ACTION_FILE = []  # set from the command line: restore_action=<path>

# Bumped when a disk cache has to be abandoned. The value is the old
# `bazel-<job>-` keys' successor; nothing else gives it meaning.
PREFIX = "bazel-disk-v2-"
SAVE_USES = "./.github/actions/disk-cache-save"
RESTORE_USES = "./.github/actions/disk-cache-restore"
# The trim program's call in the save action: the epoch the restore action
# recorded, the directory and the limit that prepare.sh puts in the
# environment (DCFS_DISK_CACHE_MAX_BYTES).
TRIM_ARGS = (r'"\$RUNNER_TEMP/trim_disk_cache"[\s\\]+'
             r'--used-since="\$EPOCH"[\s\\]+'
             r'"\$HOME/\.cache/bazel-disk-cache"[\s\\]+'
             r'"\$DCFS_DISK_CACHE_MAX_BYTES"')
RECORD_EPOCH = 'echo "epoch=$(date +%s)" >>"$GITHUB_OUTPUT"'
BUILD_TRIM = "bazel build //tools:trim_disk_cache"
COPY_TRIM = 'cp bazel-bin/tools/trim_disk_cache "$RUNNER_TEMP/trim_disk_cache"'
# What a cancelled or timed-out job may still do: GitHub runs the steps whose
# `if` is true "even when canceled" (always()), for 5 minutes after the cancel
# (docs.github.com, "Workflow cancellation" and "Expressions", status check
# functions). `!cancelled()` skips them. A job whose tests never began has
# nothing worth saving: the Test step is skipped when a step before it fails
# or the job is cancelled first, and `steps.<id>.outcome` is then `skipped`.
NOT_SKIPPED = "steps.test.outcome != 'skipped'"
TESTS_BEGAN = "steps.test.outcome != '' && " + NOT_SKIPPED
SAVE_IF = ("${{ always() && inputs.cold != true && "
           "github.event_name == 'push' && " + TESTS_BEGAN + " }}")
# The artifacts' retention, in days: the only bound on what they add up to,
# since GitHub documents no storage quota for a public repository's artifacts.
MAX_RETENTION_DAYS = 3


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


def action_steps(text):
    """The steps of a composite action, as `steps` gives a workflow's: they
    start at a four-space `- ` line."""
    out = []
    for line in text.split("\n  steps:\n", 1)[1].splitlines():
        if line.startswith("    - "):
            out.append({"body": "      " + line[6:] + "\n"})
        elif out:
            out[-1]["body"] += line + "\n"
    for step in out:
        for key in ("name", "id", "uses", "if", "run"):
            m = re.search(rf"^      {key}: (.*)$", step["body"], re.M)
            step[key] = m.group(1).strip() if m else None
    return out


def path_name(path):
    return path.rsplit("/", 1)[1]


def saves(text):
    """Every step that saves a disk cache: a call of the save action."""
    return [s for s in steps(text) if s["uses"] == SAVE_USES]


def restores(text):
    return [s for s in steps(text) if s["uses"] == RESTORE_USES]


def cache_saves(text):
    """Every step that saves a disk cache as an actions/cache entry, which
    none may: whatever its name, `uses` actions/cache/save with the disk
    cache among its paths, or the combined actions/cache."""
    return [
        s
        for s in steps(text)
        if (s["uses"] or "").startswith(
            ("actions/cache/save@", "actions/cache@"))
        and "bazel-disk-cache" in s["body"]
    ]


def conjuncts(expression):
    """The `&&` terms of a `${{ }}` expression (none for no expression)."""
    m = re.search(r"\$\{\{ (.*) \}\}", expression or "")
    return set(m.group(1).split(" && ")) if m else set()


def direct_uploads(text, step_list):
    """Steps other than the save action's upload that upload a disk cache
    directly: nothing trims it."""
    return [s for s in step_list
            if (s["uses"] or "").startswith("actions/upload-artifact@")
            and "bazel-disk-cache" in s["body"]]


def job_problems(text):
    """What is wrong with the jobs that save a disk cache: the restore that
    builds the trim program first, and the save that survives a cancel."""
    out = []
    all_steps = steps(text)
    for save in saves(text):
        where = f"job {save['job']}, step {save['name'] or save['uses']!r}"
        job = [s for s in all_steps if s["job"] == save["job"]]
        cond = save["if"] or ""
        if not cond:
            out.append(f"{where}: the save has no if:")
        if "always()" not in cond or "cancelled()" in cond:
            out.append(f"{where}: the save does not run in a cancelled job: "
                       "use always(), not !cancelled()")
        if NOT_SKIPPED not in cond or "steps.test.outcome != ''" not in cond:
            out.append(f"{where}: the save runs though the tests never began")
        if "inputs.cold != true" not in cond:
            out.append(f"{where}: the save runs on `cold`")
        if ("github.event_name == 'push'" not in cond
                and "github.ref == 'refs/heads/main'" not in cond):
            out.append(f"{where}: the save may run in a pull request")
        tests = [i for i, s in enumerate(job)
                 if re.search(r"ci_test_driver|bazel test", s["body"])]
        if not tests or job[tests[0]]["id"] != "test":
            out.append(f"{where}: the test step has no `id: test`")
        m = re.search(r"epoch: \$\{\{ steps\.(\w+)\.outputs\.epoch \}\}",
                      save["body"])
        before = [s for s in job[: job.index(save)]
                  if m and s["id"] == m.group(1) and s["uses"] == RESTORE_USES
                  and re.search(r"^          save: (?!false)\S",
                                s["body"], re.M)]
        if not before:
            out.append(f"{where}: the save's epoch is not the output of a "
                       "restore that builds the trim program (`save:`)")
        elif tests and job.index(before[0]) > tests[0]:
            out.append(f"{where}: the trim program is built after the tests")
        else:
            # The restore builds the trim program on its `save:` and `if`;
            # the save must not run unless both held, or its trim has no
            # program and fails the job at its end.
            need = conjuncts(before[0]["if"]) | conjuncts(
                (re.search(r"^          save: (.*)$", before[0]["body"],
                           re.M) or [0, ""])[1])
            if not need <= conjuncts(cond):
                out.append(f"{where}: the save may run where the restore "
                           f"built no trim program (missing "
                           f"{sorted(need - conjuncts(cond))})")
        name = re.search(r"^          name: (\S.*)$", save["body"], re.M)
        if not name or not name.group(1).startswith(PREFIX):
            out.append(f"{where}: the artifact's name does not start with "
                       f"{PREFIX!r}")
    for s in cache_saves(text):
        out.append(f"job {s['job']}, step {s['name']!r}: a disk cache saved "
                   "as a cache: it is an artifact (disk-cache-save)")
    for s in direct_uploads(text, all_steps):
        out.append(f"job {s['job']}, step {s['name']!r}: uploads the disk "
                   "cache untrimmed: only disk-cache-save may")
    return out


def action_problems(save_text, restore_text):
    """What is wrong with the two actions: the trim before the upload, the
    one choice of artifact, the pins and the retention."""
    out = []
    save = action_steps(save_text)
    trims = [s for s in save if s["id"] == "trim"]
    uploads = [s for s in save
               if (s["uses"] or "").startswith("actions/upload-artifact@")]
    if len(trims) != 1 or len(uploads) != 1:
        return ["the save action has not one trim step and one upload"]
    trim, upload = trims[0], uploads[0]
    run = trim["body"].split("run:", 1)[-1]
    if save.index(trim) > save.index(upload):
        out.append("the save uploads before it trims")
    if "bazel build" in run:
        out.append("the trim step builds: at the end of a job the runner is "
                   "too full for the gate to run an action")
    if not re.search(TRIM_ARGS, run):
        out.append("the trim step does not pass when the run began, the "
                   "cache directory and $DCFS_DISK_CACHE_MAX_BYTES")
    if "bazel shutdown" not in run:
        out.append("the trim step does not shut Bazel down")
    if "bazel shutdown" in run and not re.search(
            r"bazel shutdown[^\n]*\|\| true", run):
        out.append("the trim step stops on a Bazel that was killed: "
                   "shutdown must be allowed to fail")
    for step in (trim, upload):
        cond = step["if"] or ""
        if "always()" not in cond or "cancelled()" in cond:
            out.append("the trim or the upload does not run in a cancelled "
                       "job: use always(), not !cancelled()")
    if "steps.trim.outcome == 'success'" not in (upload["if"] or ""):
        out.append("the upload ignores the trim's outcome")
    if "name: ${{ inputs.name }}" not in upload["body"]:
        out.append("the upload does not take the caller's name")
    if "overwrite: true" not in upload["body"]:
        out.append("the upload cannot replace a re-run's artifact")
    if "compression-level: " not in upload["body"]:
        out.append("the upload has no compression-level")
    days = re.search(r"retention-days: (\d+)\n", upload["body"])
    if not days or not 1 <= int(days.group(1)) <= MAX_RETENTION_DAYS:
        out.append(f"the retention is not 1 to {MAX_RETENTION_DAYS} days")
    code = "\n".join(line for line in save_text.splitlines()
                     if not line.lstrip().startswith("#"))
    for what in ("success()", "steps.test", "conclusion", "job.status"):
        if what in code:
            out.append(f"the save asks how the run went ({what}): a "
                       "cancelled run's artifact must serve")
    restore = action_steps(restore_text)
    built = [s for s in restore if s["id"] == "trimtool"]
    if len(built) != 1:
        out.append("the restore action has not one `trimtool` step")
    else:
        body = built[0]["body"]
        if RECORD_EPOCH not in body or BUILD_TRIM not in body or \
                body.index(RECORD_EPOCH) > body.index(BUILD_TRIM):
            out.append("the trim program's step does not record first when "
                       "the run began")
        if COPY_TRIM not in body:
            out.append("the trim program is not copied out of bazel-bin")
        if "inputs.save == 'true'" not in (built[0]["if"] or ""):
            out.append("the trim program is built by a run that saves nothing")
    chose = [s for s in restore if s["id"] == "choose"]
    if len(chose) != 1 or "disk_cache_artifact" not in chose[0]["body"] or \
            "GH_TOKEN: ${{ github.token }}" not in chose[0]["body"]:
        out.append("the restore does not choose its artifact with the tool")
    for s in direct_uploads(restore_text, restore):
        out.append("the restore action uploads the disk cache untrimmed")
    choose_run = chose[0]["body"].split("run:", 1)[-1] if chose else ""
    if not re.search(
            r"grep -E '\^\(artifact-id\|run-id\|name\)=\[A-Za-z0-9_-\]\+\$'",
            choose_run):
        out.append("the tool's output is not filtered to its three lines")
    if not re.search(r"\|\| true\s*$", choose_run.strip()):
        out.append("a failed lookup can fail the job (no `|| true`)")
    for text in (save_text, restore_text):
        for s in action_steps(text):
            body = s["body"]
            if "\n      run:" in body and "${{" in body.split(
                    "\n      run:", 1)[1]:
                out.append("a `run:` holds a ${{ }}: pass the value through "
                           "`env:` and quote it")
    if "continue-on-error: true" not in upload["body"]:
        out.append("a failed upload can fail the job")
    for what in ("artifacts?name", "actions/runs", "gh api"):
        if what in restore_text:
            out.append(f"the restore decides what to take itself ({what})")
    down = [s for s in restore if s["id"] == "download"]
    if len(down) != 1:
        out.append("the restore action has not one `download` step")
    else:
        body = down[0]["body"]
        if "continue-on-error: true" not in body:
            out.append("a failed download can fail the job")
        if "artifact-ids: ${{ steps.choose.outputs.artifact-id }}" not in body:
            out.append("the download takes something but the tool's id")
        if "run-id: ${{ steps.choose.outputs.run-id }}" not in body:
            out.append("the download takes the run of something but the "
                       "tool's id")
    inst = [s for s in restore if s["id"] == "install"]
    if len(inst) != 1 or "continue-on-error: true" not in inst[0]["body"] \
            or "steps.download.outcome == 'success'" not in (
                inst[0]["if"] or ""):
        out.append("the install can fail the job, or runs after a failed "
                   "download")
    for text in (save_text, restore_text):
        for s in action_steps(text):
            u = s["uses"] or ""
            if u and not u.startswith("./") and not re.search(
                    r"@[0-9a-f]{40}( |$)", u + " "):
                out.append(f"{u} is not pinned to a commit")
    return out


def problems(text):
    """What is wrong with the disk-cache saves of a workflow."""
    return job_problems(text)


# The saving steps of each workflow: ci.yml's presubmit and full (a push) and
# manual-nightly (a night); mutation.yml's and the backfill's save none.
SAVES = {"ci.yml": 4, "mutation.yml": 0,
         "mutation-drop-branch-backfill.yml": 0}

GOOD = """\
jobs:
  presubmit:
    permissions:
      contents: read
      actions: read
    steps:
      - name: Restore the Bazel disk cache
        id: cache
        if: ${{ inputs.cold != true }}
        uses: ./.github/actions/disk-cache-restore
        with:
          artifacts: bazel-disk-v2-presubmit-0
          save: ${{ github.event_name == 'push' }}
      - name: Test
        id: test
        run: exec bazel run //tools:ci_test_driver -- --config=fast
      - name: Save the Bazel disk cache
        if: ${{ always() && inputs.cold != true && \
github.event_name == 'push' && steps.test.outcome != '' && \
steps.test.outcome != 'skipped' }}
        uses: ./.github/actions/disk-cache-save
        with:
          name: bazel-disk-v2-presubmit-0
          epoch: ${{ steps.cache.outputs.epoch }}
"""

CACHE_SAVE = """\
      - name: Store it
        uses: actions/cache/save@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-disk-cache
          key: bazel-disk-v2-x
"""


def disk_cache_names(text):
    """Every artifact name a workflow restores or saves a disk cache by, with
    the expressions of the names blanked."""
    names = []
    for step in restores(text) + saves(text):
        for m in re.finditer(r"^          (?:artifacts|name): (\S.*)$",
                             step["body"], re.M):
            blanked = re.sub(r"\$\{\{.*?\}\}", "X", m.group(1))
            names += [(step["name"], n) for n in blanked.split()]
    return names


class CiDiskCacheTest(unittest.TestCase):
    def test_workflows_are_listed(self):
        # Guards the command line: with no workflow= argument every loop below
        # runs zero times and passes.
        self.assertTrue(WORKFLOWS)
        self.assertTrue(SAVE_ACTION_FILE and RESTORE_ACTION_FILE)

    def test_every_workflow_has_disk_cache_names(self):
        # Guards the parser: a step regex that matched nothing would pass the
        # checks below.
        for path in WORKFLOWS:
            self.assertTrue(disk_cache_names(read(path)), path)

    def test_disk_cache_names_are_under_the_versioned_prefix(self):
        for path in WORKFLOWS:
            for name, artifact in disk_cache_names(read(path)):
                self.assertTrue(
                    artifact.startswith(PREFIX),
                    f"{path}: step {name!r}: name {artifact!r} does not "
                    f"start with {PREFIX!r}",
                )

    def test_every_saving_job_is_seen(self):
        # Guards the parser: a finder that matched no save would pass the
        # checks below.
        for path in WORKFLOWS:
            self.assertEqual(len(saves(read(path))), SAVES[path_name(path)])

    def test_a_saving_job_is_right_and_only_then(self):
        for path in WORKFLOWS:
            self.assertEqual(problems(read(path)), [], path)

    def test_the_actions_are_right(self):
        self.assertEqual(action_problems(read(SAVE_ACTION_FILE[0]),
                                         read(RESTORE_ACTION_FILE[0])), [])

    def assertRejected(self, text, message):
        # The message, not just a non-empty list: a fixture rejected for
        # another reason than the one it means to test would pass otherwise.
        found = problems(text)
        self.assertEqual(len(found), 1, found)
        self.assertIn(message, found[0])

    def assertActionRejected(self, save_old, save_new, message,
                             restore_old=None, restore_new=""):
        save, restore = read(SAVE_ACTION_FILE[0]), read(RESTORE_ACTION_FILE[0])
        if restore_old is None:
            self.assertIn(save_old, save)
            save = save.replace(save_old, save_new, 1)
        else:
            self.assertIn(restore_old, restore)
            restore = restore.replace(restore_old, restore_new, 1)
        self.assertIn(message, "\n".join(action_problems(save, restore)))

    def test_a_disk_cache_saved_as_a_cache_is_rejected(self):
        # With no trim at all, as an unnamed step or a named one, and the
        # combined actions/cache, which saves in its post step.
        self.assertRejected(GOOD + CACHE_SAVE, "a disk cache saved as a cache")
        self.assertRejected(GOOD + CACHE_SAVE.replace(
            "actions/cache/save@", "actions/cache@"),
            "a disk cache saved as a cache")
        self.assertRejected(GOOD + CACHE_SAVE.replace(
            "      - name: Store it\n        uses:", "      - uses:"),
            "a disk cache saved as a cache")

    def test_a_job_that_never_builds_the_program_is_rejected(self):
        self.assertRejected(GOOD.replace(
            "save: ${{ github.event_name == 'push' }}", "save: false"),
            "a restore that builds the trim")

    def test_a_save_after_a_restore_that_builds_nothing_is_rejected(self):
        self.assertRejected(GOOD.replace(
            "epoch: ${{ steps.cache.outputs.epoch }}",
            "epoch: ${{ steps.other.outputs.epoch }}"),
            "not the output of a restore that builds the trim program")

    def test_a_program_built_after_the_tests_is_rejected(self):
        restore, rest = GOOD.split("      - name: Test\n")
        test, save = rest.split("      - name: Save the Bazel disk cache\n")
        head, restore = restore.split(
            "      - name: Restore the Bazel disk cache\n")
        swapped = (head + "      - name: Test\n" + test +
                   "      - name: Restore the Bazel disk cache\n" + restore +
                   "      - name: Save the Bazel disk cache\n" + save)
        self.assertRejected(swapped, "built after the tests")

    def test_a_program_not_built_and_copied_is_rejected(self):
        self.assertActionRejected(
            "", "", "not copied out of bazel-bin",
            restore_old=COPY_TRIM, restore_new="true")
        self.assertActionRejected(
            "", "", "does not record first",
            restore_old=RECORD_EPOCH, restore_new="true")
        self.assertActionRejected(
            "", "", "has not one `trimtool` step",
            restore_old="id: trimtool", restore_new="id: other")
        self.assertActionRejected(
            "", "", "by a run that saves nothing",
            restore_old="inputs.save == 'true'", restore_new="true")

    def test_a_trim_step_that_builds_is_rejected(self):
        self.assertActionRejected(
            "        python3 -I tools/agents/bazel_gate.py bazel shutdown",
            "        bazel build //tools:trim_disk_cache\n"
            "        python3 -I tools/agents/bazel_gate.py bazel shutdown",
            "the trim step builds")

    def test_a_trim_that_is_not_told_the_run_began_is_rejected(self):
        self.assertActionRejected('--used-since="$EPOCH"', "",
                                  "does not pass when the run began")
        self.assertActionRejected('--used-since="$EPOCH"',
                                  '--used-since="$OTHER"',
                                  "does not pass when the run began")

    def test_a_trim_that_passes_no_or_another_limit_is_rejected(self):
        self.assertActionRejected(' "$DCFS_DISK_CACHE_MAX_BYTES"', "",
                                  "does not pass when the run began")
        self.assertActionRejected('"$DCFS_DISK_CACHE_MAX_BYTES"', "1",
                                  "does not pass when the run began")

    def test_a_trim_that_passes_another_directory_is_rejected(self):
        self.assertActionRejected('"$HOME/.cache/bazel-disk-cache" "$DCFS',
                                  '"$HOME/.cache" "$DCFS',
                                  "does not pass when the run began")

    def test_a_trim_that_does_not_shut_bazel_down_is_rejected(self):
        self.assertActionRejected(
            "python3 -I tools/agents/bazel_gate.py bazel shutdown || true",
            "true", "does not shut Bazel down")

    def test_a_shutdown_that_may_not_fail_is_rejected(self):
        self.assertActionRejected("bazel shutdown || true", "bazel shutdown",
                                  "shutdown must be allowed to fail")

    def test_an_upload_before_the_trim_is_rejected(self):
        save = read(SAVE_ACTION_FILE[0])
        a = save.index("    - name: Trim the Bazel disk cache\n")
        b = save.index("    - name: Upload the disk cache\n")
        c = save.index("    - name: Say what was saved\n")
        swapped = save[:a] + save[b:c] + save[a:b] + save[c:]
        self.assertIn("uploads before it trims", "\n".join(
            action_problems(swapped, read(RESTORE_ACTION_FILE[0]))))

    def test_an_upload_that_ignores_the_trim_outcome_is_rejected(self):
        self.assertActionRejected(" && steps.trim.outcome == 'success'", "",
                                  "ignores the trim's outcome")

    def test_a_trim_or_upload_skipped_by_a_cancel_is_rejected(self):
        # `!cancelled()` is false after a cancel or a timeout.
        for old in ("if: ${{ always() }}",
                    "if: ${{ always() && steps.trim"):
            self.assertActionRejected(
                old, old.replace("always()", "!cancelled()"),
                "does not run in a cancelled job")

    def test_a_save_that_asks_how_the_run_went_is_rejected(self):
        # A cancelled run's artifact serves the next run: the save names no
        # conclusion, and the choice (disk_cache_artifact_test.cc) asks none.
        self.assertActionRejected(
            "if: ${{ always() && steps.trim",
            "if: ${{ success() && steps.trim",
            "asks how the run went")

    def test_an_upload_that_cannot_replace_or_keeps_long_is_rejected(self):
        self.assertActionRejected("overwrite: true", "", "cannot replace")
        self.assertActionRejected("retention-days: 2", "retention-days: 90",
                                  "retention is not")
        self.assertActionRejected("retention-days: 2\n", "", "retention is not")

    def test_an_action_that_is_not_pinned_is_rejected(self):
        self.assertActionRejected(
            "actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02",
            "actions/upload-artifact@v4", "is not pinned to a commit")
        self.assertActionRejected(
            "", "", "is not pinned to a commit",
            restore_old="actions/download-artifact@d3f86a106a0bac45b974a628"
                        "896c90dbdf5c8093",
            restore_new="actions/download-artifact@v4")

    def test_a_download_or_install_that_can_fail_the_job_is_rejected(self):
        self.assertActionRejected(
            "", "", "a failed download can fail the job",
            restore_old="      id: download\n      if: ${{ steps.choose."
                        "outputs.artifact-id != '' }}\n      "
                        "continue-on-error: true\n",
            restore_new="      id: download\n      if: ${{ steps.choose."
                        "outputs.artifact-id != '' }}\n")
        self.assertActionRejected(
            "", "", "the install can fail the job",
            restore_old="      id: install\n      if: ${{ steps.download."
                        "outcome == 'success' }}\n      "
                        "continue-on-error: true\n",
            restore_new="      id: install\n      if: ${{ steps.download."
                        "outcome == 'success' }}\n")

    def test_a_download_of_anything_but_the_tools_choice_is_rejected(self):
        self.assertActionRejected(
            "", "", "takes something but the tool's id",
            restore_old="artifact-ids: ${{ steps.choose.outputs."
                        "artifact-id }}", restore_new="artifact-ids: 1")
        self.assertActionRejected(
            "", "", "takes the run of something but the tool's id",
            restore_old="run-id: ${{ steps.choose.outputs.run-id }}",
            restore_new="run-id: ${{ github.run_id }}")

    def test_a_choice_not_made_by_the_tool_is_rejected(self):
        self.assertActionRejected(
            "", "", "does not choose its artifact with the tool",
            restore_old="bazel run //tools:disk_cache_artifact",
            restore_new="bazel run //tools:other")
        self.assertActionRejected(
            "", "", "decides what to take itself (artifacts?name)",
            restore_old="        mkdir -p ~/.cache/bazel-disk-cache\n",
            restore_new="        mkdir -p ~/.cache/bazel-disk-cache\n"
                        "        gh api repos/o/r/actions/artifacts?name=x\n")

    def test_a_lookup_that_can_fail_the_job_is_rejected(self):
        self.assertActionRejected(
            "", "", "a failed lookup can fail the job",
            restore_old='>>"$GITHUB_OUTPUT" || true',
            restore_new='>>"$GITHUB_OUTPUT"')

    def test_an_unfiltered_tool_output_is_rejected(self):
        self.assertActionRejected(
            "", "", "not filtered to its three lines",
            restore_old="grep -E '^(artifact-id|run-id|name)="
                        "[A-Za-z0-9_-]+$'", restore_new="cat")

    def test_a_run_that_holds_an_expression_is_rejected(self):
        self.assertActionRejected(
            '--used-since="$EPOCH"', "--used-since=${{ inputs.epoch }}",
            "a `run:` holds a ${{ }}")
        self.assertActionRejected(
            "", "", "a `run:` holds a ${{ }}",
            restore_old='"Disk cache artifact $ARTIFACT_NAME',
            restore_new='"Disk cache artifact ${{ steps.choose.outputs.'
                        'name }}')

    def test_an_upload_that_can_fail_the_job_is_rejected(self):
        self.assertActionRejected(
            "      id: upload\n      if: ${{ always() && steps.trim."
            "outcome == 'success' }}\n      continue-on-error: true\n",
            "      id: upload\n      if: ${{ always() && steps.trim."
            "outcome == 'success' }}\n", "a failed upload can fail the job")

    def test_a_direct_upload_of_the_disk_cache_is_rejected(self):
        upload = ("      - name: Upload it\n        uses: actions/"
                  "upload-artifact@0000000000000000000000000000000000000000\n"
                  "        with:\n          path: ~/.cache/bazel-disk-cache\n")
        self.assertRejected(GOOD + upload, "uploads the disk cache untrimmed")
        self.assertActionRejected(
            "", "", "uploads the disk cache untrimmed",
            restore_old="    - name: Download the artifact\n",
            restore_new=upload.replace("      - name", "    - name")
            .replace("\n        ", "\n      ") +
            "    - name: Download the artifact\n")

    def test_a_first_test_step_without_the_id_is_rejected(self):
        # Any later step with the id is not the one that tells the save
        # whether the tests began.
        warm = ("      - name: Warm\n        run: bazel test //x:y\n")
        found = "\n".join(problems(GOOD.replace(
            "      - name: Test\n", warm + "      - name: Test\n")))
        self.assertIn("the test step has no `id: test`", found)

    def test_a_save_that_may_run_without_the_trim_program_is_rejected(self):
        # The restore builds it on `save:` and its own `if`.
        for old, new in (
                ("save: ${{ github.event_name == 'push' }}",
                 "save: ${{ github.event_name == 'push' && "
                 "github.ref == 'refs/heads/other' }}"),
                ("        if: ${{ inputs.cold != true }}\n        uses: "
                 "./.github/actions/disk-cache-restore",
                 "        if: ${{ inputs.cold != true && "
                 "github.ref == 'refs/heads/other' }}\n        uses: "
                 "./.github/actions/disk-cache-restore")):
            self.assertIn(old, GOOD)
            self.assertIn("built no trim program", "\n".join(
                problems(GOOD.replace(old, new))))

    def test_a_save_with_no_name_or_the_wrong_prefix_is_rejected(self):
        self.assertRejected(GOOD.replace(
            "name: bazel-disk-v2-presubmit-0", "name: presubmit-0"),
            "does not start with")

    def test_a_save_with_no_id_on_the_test_step_is_rejected(self):
        self.assertIn("the test step has no `id: test`", "\n".join(
            problems(GOOD.replace("        id: test\n", ""))))

    def test_a_save_without_an_if_is_rejected(self):
        found = "\n".join(problems(GOOD.replace(
            "        if: " + SAVE_IF + "\n", "")))
        self.assertIn("the save has no if:", found)

    def test_a_save_skipped_by_a_cancel_is_rejected(self):
        self.assertIn("does not run in a cancelled job", "\n".join(
            problems(GOOD.replace("always()", "!cancelled()"))))

    def test_a_save_of_a_job_whose_tests_never_began_is_rejected(self):
        for old in (" && steps.test.outcome != ''",
                    " && steps.test.outcome != 'skipped'"):
            self.assertIn("though the tests never began", "\n".join(
                problems(GOOD.replace(old, ""))))

    def test_a_save_on_cold_or_in_a_pull_request_is_rejected(self):
        self.assertIn("runs on `cold`", "\n".join(problems(GOOD.replace(
            " && inputs.cold != true", "", 1))))
        self.assertIn("may run in a pull request", "\n".join(problems(
            GOOD.replace(" && github.event_name == 'push' && steps",
                         " && steps"))))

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


def deleted_with_free(text, free_gib):
    """What prepare.sh's first section deletes on a hosted runner with
    `free_gib` GiB free: the section runs with functions for df, rm and
    sudo, so nothing is deleted here."""
    section = text[text.index("# --- Free the runner's disk"):
                   text.index("# --- 0. Host tools")]
    fakes = f"""\
set -euo pipefail
SUDO=sudo
RUNNER_ENVIRONMENT=github-hosted
df() {{
    case "$*" in
    *--output=avail*) printf 'Avail\\n%s\\n' {free_gib * 1024 * 1024} ;;
    esac
}}
rm() {{ shift; printf 'DELETED %s\\n' "$@"; }}
sudo() {{ "$@"; }}
"""
    out = subprocess.run(["bash", "-c", fakes + section], check=True,
                         capture_output=True, text=True).stdout
    return [line.removeprefix("DELETED ") for line in out.splitlines()
            if line.startswith("DELETED ")]


# prepare.sh's rm -rf without the github-hosted `if`: it still names
# RUNNER_ENVIRONMENT in a comment above, as the real file does.
UNGUARDED = """\
# GitHub sets RUNNER_ENVIRONMENT=github-hosted on its own runners only.
df -h / || true
$SUDO rm -rf /usr/local/lib/android
df -h / || true
"""


def gate_exec_problems(text):
    """Steps that run ci_test_driver through the gate without exec: the
    runner signals only a step's top process (actions/runner ProcessInvoker),
    so without exec a cancelled job's test run goes on as an orphan; with it
    the gate, then ci_test_driver (db7042c84), pass the signal on."""
    out = []
    for step in steps(text):
        run = step["body"].split("run:", 1)[-1] if step["run"] else ""
        if ("bazel run //tools:ci_test_driver" in run
                and "exec python3 -I tools/agents/bazel_gate.py" not in run):
            out.append(f"job {step['job']}, step {step['name']!r}: runs the "
                       "gate without exec")
    return out


class GateExecTest(unittest.TestCase):
    def test_every_test_driver_step_execs_the_gate(self):
        for path in WORKFLOWS:
            self.assertEqual(gate_exec_problems(read(path)), [], path)

    def test_a_step_without_exec_is_rejected(self):
        text = """\
jobs:
  fast:
    steps:
      - name: Test
        run: python3 -I tools/agents/bazel_gate.py bazel run //tools:ci_test_driver
"""
        self.assertEqual(len(gate_exec_problems(text)), 1)
        self.assertEqual(
            gate_exec_problems(text.replace("run: python3", "run: exec python3")),
            [])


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

    def test_the_toolchains_go_only_from_a_runner_short_of_space(self):
        # Run 51916027541: every hosted runner had 85 GB free, and deleting
        # 22 GB took 43 to 186 s of each job.
        self.assertEqual(deleted_with_free(read(PREPARE[0]), 85), [])
        self.assertEqual(deleted_with_free(read(PREPARE[0]), 14),
                         list(PREINSTALLED))

    def test_external_repos_are_not_links_into_an_unsaved_contents_cache(self):
        # With a repo contents cache, external/<repo> is a symlink into it,
        # and the LLVM save tars the link (354 bytes in run 50621104275).
        # An empty value disables the cache. Text-level: CI cannot run here.
        values = re.findall(r"--repo_contents_cache=(\S*?)\"",
                            read(PREPARE[0]))
        self.assertEqual([""], values)

    def test_without_kvm_every_class_keeps_the_old_ceiling(self):
        # The classes of test/qemu/guest_limits.bzl are KVM's; what TCG takes
        # is unmeasured, so a guest test keeps the 7200 s it had before them.
        limits = re.findall(r"--test_timeout=(\S+?)\"", read(PREPARE[0]))
        self.assertEqual(["7200,7200,7200,7200"], limits)

    def test_presubmit_reports_the_disk_at_each_stage(self):
        names = [s["name"] for s in steps(read(WORKFLOWS[0]))
                 if s["job"] == "presubmit"]
        for report in REPORTS:
            self.assertIn(report, names)
        test = [i for i, n in enumerate(names)
                if n and n.startswith("Test (")]
        self.assertEqual(len(test), 1)
        self.assertLess(names.index(REPORTS[0]), test[0])
        self.assertGreater(names.index(REPORTS[1]), test[0])
        self.assertGreater(names.index(REPORTS[2]), test[0])
        self.assertLess(names.index(REPORTS[2]),
                        names.index("Save the Bazel disk cache"))

    def test_the_reports_run_even_when_the_test_fails(self):
        for s in steps(read(WORKFLOWS[0])):
            if s["name"] in REPORTS:
                self.assertIn("!cancelled()", s["if"] or "")
                self.assertIn("df -h /", s["body"])
                self.assertIn("du -sh", s["body"])


# The kernels' cache (row F1615): the kernel builds took about 75 of the 120
# minutes of the last `fast` run, one after another, and every job that runs
# the tests would build them again. One cache of the kernels' outputs, keyed
# by what the builds do, is restored by each job that runs tests and saved by
# one job only.
KERNEL_PREFIX = "bazel-kernels-v1-"
# Jobs that run tests and have no kernel step, each with its reason.
EXEMPT = {
    # The analyzer's test is a host binary that boots no guest: it needs no
    # kernel, and the job starts at once (StaticAnalyzerTest).
    "static-analyzer": "its one test boots no guest",
    "clang-tidy": "its one test boots no guest",
    # The gate checks out each commit of the range and judges it by that
    # commit's own tree, whose kernels need not be this tree's.
    "history": "its gate builds the range's own commits",
}
RUN_PATTERN = re.compile(
    r"bazel (test|coverage)\b|coverage\.sh|noisy\.sh|ci_test_driver"
    r"|mutate\.py")
CONFIG_TOKEN = re.compile(
    r"--config=(asan|ubsan|msan|coverage_build|\$\{\{ matrix\.config \}\})"
    r"|(\$DCFS_NOISY_CONFIG)")
TEST_ONLY_CONFIG = ("test", "coverage")
LABEL = re.compile(r"//[\w/.-]+:\w+")

# The jobs that compute a key of their own, and so save it: the plain key
# (fast; asan and ubsan have the same, measured; msan is assumed to) and
# coverage's. The others
# restore, and build the kernels they need on a hit only.
# (`fast` is the fixtures' name for the job that saves the plain key: CI has
# no such job any more; `kernels` builds that cache.)
SAVING_JOBS = ("fast", "coverage")
CACHED_KERNELS = []  # set from the command line: cached_kernel=<label>
# The one target of them all (test/env/BUILD.bazel), which the workflow builds.
KERNEL_TARGETS = ["//test/env:cached_kernels"]
BAZELRC = []  # set from the command line: bazelrc=<path>


def run_text(step):
    """The step's `run` script without its comment lines."""
    m = re.search(r"^        run:(.*)\n((?:(?!        \S).*\n)*)", step["body"],
                  re.M)
    if not m:
        return ""
    lines = (m.group(1) + "\n" + m.group(2)).splitlines()
    return "\n".join(l for l in lines if not l.lstrip().startswith("#"))


def test_steps(text):
    """The steps that run tests, whatever their name, but not history's."""
    return [s for s in steps(text)
            if s["job"] not in EXEMPT and RUN_PATTERN.search(run_text(s))]


def kernel_restores(text):
    return [s for s in steps(text)
            if (s["uses"] or "").startswith("actions/cache/restore@")
            and KERNEL_PREFIX in s["body"]]


def kernel_saves(text):
    return [s for s in steps(text)
            if (s["uses"] or "").startswith(
                ("actions/cache/save@", "actions/cache@"))
            and "bazel-kernel-cache" in s["body"]]


def build_step(job_steps):
    """The step that builds the kernels, or None."""
    for s in job_steps:
        run = run_text(s)
        if "bazel build" in run and "bazel-kernel-cache" in run:
            return s
    return None


KEY_COMMAND = re.compile(
    r"^python3 -I tools/agents/bazel_gate\.py bazel run\s+"
    r"//tools:ci_kernel_key\s+--(?P<flags>[^>]*?)\s*>>\"\$GITHUB_OUTPUT\"$")


def key_step(job_steps):
    """The step that computes the kernel cache's key, or None. What the key
    hashes is the tool's (//tools:ci_kernel_key_test); the workflow runs the
    tool, and nothing else."""
    for s in job_steps:
        if "ci_kernel_key" in run_text(s):
            return s
    return None


def key_flags(step):
    """The text the key step passes the tool, or None when its command is
    not the tool's one line."""
    m = KEY_COMMAND.match(run_text(step).strip())
    return None if m is None else m.group("flags")


# The key that the job `kernels` computed, as a job that waits for it reads it.
SHARED_KEY = "${{ needs.kernels.outputs.kernel_key }}"


def waits_for_kernels(text, job):
    return bool(re.search(r"^    needs: kernels$", job_texts(text).get(job, ""),
                          re.M))


def shared_key_problems(text, job, before):
    """What is wrong with the key of a job that waits for `kernels`: it takes
    the plain key that job computed. Computing it again took each of 17 jobs
    of run 51916027541 32 to 59 s for the same answer: the action keys of the
    kernels are equal under the sanitizers. A build whose keys differed would
    rebuild its kernels, since a hit is checked by action key."""
    out = []
    where = f"job {job}"
    if key_step(before) is not None:
        out.append(f"{where}: computes the key that `kernels` has computed")
    for restore in [s for s in kernel_restores(text) if s in before]:
        if f"key: {KERNEL_PREFIX}plain-{SHARED_KEY}\n" not in restore["body"]:
            out.append(f"{where}: the kernel cache key is not that of "
                       "`kernels`")
    source = key_step([s for s in steps(text) if s["job"] == "kernels"])
    if source is None or (key_flags(source) or "").strip():
        out.append(f"{where}: `kernels` computes no plain key to share")
    elif (f"    outputs:\n      kernel_key: ${{{{ steps.{source['id']}"
          ".outputs.hash }}\n") not in job_texts(text)["kernels"]:
        out.append(f"{where}: `kernels` does not give its key as an output")
    return out


def configs(step):
    """The sanitizer configs a step passes, as a set of strings; `bazel
    coverage` and coverage.sh run with .bazelrc's coverage options, which
    are the `coverage_build` config."""
    run = run_text(step)
    found = {a or b for a, b in CONFIG_TOKEN.findall(run)}
    if re.search(r"coverage\.sh|bazel coverage", run):
        found.add("coverage_build")
    return found


def test_only_configs(bazelrc):
    """Configs that .bazelrc defines under `test:` or `coverage:` only."""
    seen = {}
    for m in re.finditer(r"^(\w+):(\w+)\s", bazelrc, re.M):
        seen.setdefault(m.group(2), set()).add(m.group(1))
    return {name for name, commands in seen.items()
            if commands <= set(TEST_ONLY_CONFIG)}


def coverage_problems(bazelrc):
    """What is wrong with .bazelrc's coverage options: they are the config
    `coverage_build`, which CI's kernel steps also build with (the options
    change the kernels' action keys, so the kernels it builds are the ones
    `bazel coverage` runs on), and `coverage` itself only names it."""
    out = []
    if not re.search(r"^coverage --config=coverage_build$", bazelrc, re.M):
        out.append("coverage does not use --config=coverage_build")
    if not re.search(r"^build:coverage_build --collect_code_coverage$",
                     bazelrc, re.M):
        out.append("build:coverage_build does not collect code coverage")
    for m in re.finditer(r"^coverage (--\S+)", bazelrc, re.M):
        # The combined report is the coverage command's alone and changes no
        # action: a build cannot take it.
        if m.group(1) not in ("--config=coverage_build",
                              "--combined_report=lcov"):
            out.append(f"{m.group(1)}: a coverage option outside "
                       "coverage_build")
    return out


def restore_keys_problems(text, jobs):
    """What is wrong with the kernel cache restores' `restore-keys`. A key
    change restores the newest older cache of the same build, so that only
    the changed actions rebuild: Bazel's disk cache is content addressed, and
    every hit is checked by action key, so an older cache is safe. The prefix
    is the key's own, up to the hash: a build never restores another build's
    (coverage's options change every action key, so its entries would only
    weigh on the cache)."""
    out = []
    prefixes = {}
    for restore in kernel_restores(text):
        if restore["job"] not in jobs:
            continue
        where = f"job {restore['job']}"
        m = re.search(r"key: (\S*?)\$\{\{", restore["body"])
        keys = re.search(r"restore-keys: \|\n((?:\s+\S.*\n?)+)",
                         restore["body"])
        if keys is None:
            out.append(f"{where}: the kernel cache restore has no "
                       "restore-keys")
            continue
        if m is None or keys.group(1).split() != [m.group(1)]:
            out.append(f"{where}: the kernel cache restore-keys is not its "
                       "key's prefix")
            continue
        key = key_step([s for s in steps(text) if s["job"] == restore["job"]])
        flags = key_flags(key) if key is not None else None
        prefixes.setdefault("coverage_build" in (flags or ""),
                            set()).add(m.group(1))
    for a in prefixes.get(True, ()):
        for b in prefixes.get(False, ()):
            if a.startswith(b) or b.startswith(a):
                out.append("kernel caches of different builds share a "
                           f"prefix: {a!r} and {b!r}")
    return out


def key_without_targets(text):
    """The jobs that run //tools:ci_kernel_key in a workflow with no
    DCFS_KERNEL_TARGETS at its top level: the tool then ends with an error
    (every C++ shard of the mutation rotation's first night, run
    51773312134)."""
    if re.search(r"^  DCFS_KERNEL_TARGETS: \S", text, re.M):
        return []
    return sorted({s["job"] for s in steps(text)
                   if "ci_kernel_key" in run_text(s)})


# Jobs whose tests boot no guest: TLC runs on the runner itself.
NO_KERNEL_JOBS = ("formal-nightly",)


def kernel_problems(text, bazelrc, targets):
    """What is wrong with the kernels' cache steps, as strings."""
    out = []
    all_steps = steps(text)
    env = dict(re.findall(r"^  (DCFS_KERNEL_TARGETS): (.*)$", text, re.M))
    # The workflow-level env of the kernel targets, `$DCFS_KERNEL_TARGETS`.
    expand = lambda run: run.replace(
        "$DCFS_KERNEL_TARGETS", env.get("DCFS_KERNEL_TARGETS", ""))
    expected = sorted(targets)
    only = test_only_configs(bazelrc)
    jobs = []
    for t in test_steps(text):
        if t["job"] not in jobs and t["job"] not in NO_KERNEL_JOBS:
            jobs.append(t["job"])
    for job in jobs:
        job_steps = [s for s in all_steps if s["job"] == job]
        first = [s for s in job_steps if s in test_steps(text)][0]
        before = job_steps[: job_steps.index(first)]
        where = f"job {job}"
        if not [s for s in kernel_restores(text) if s in before]:
            out.append(f"{where}: no kernel cache restore before the Test step")
        build = build_step(before)
        if build is None:
            out.append(f"{where}: the kernel build step is not before the "
                       "Test step")
        else:
            run = expand(run_text(build))
            for name in re.findall(r"--config=(\w+)", run):
                if name in only:
                    out.append(f"{where}: the kernel build passes "
                               f"--config={name}, which .bazelrc defines "
                               "only for test")
            if configs(build) != configs(first):
                out.append(f"{where}: the kernel build's sanitizer config "
                           f"{sorted(configs(build))} is not the Test "
                           f"step's {sorted(configs(first))}")
            if "--remote_download_outputs=all" not in run:
                # The kernel step's disk cache is not the Test step's: an
                # output left remote-only (the *_provides.txt of a kernel,
                # the debian trees its genrules use as tools) is "Lost
                # inputs no longer available remotely" there (CI run
                # 50719294952).
                out.append(f"{where}: the kernel build does not pass "
                           "--remote_download_outputs=all")
            if sorted(set(LABEL.findall(run))) != expected:
                out.append(f"{where}: the kernel build's targets are not "
                           f"{' '.join(expected)}")
        key = key_step(before)
        if waits_for_kernels(text, job):
            out += shared_key_problems(text, job, before)
        elif key is None:
            out.append(f"{where}: no step before the Test step computes the "
                       "key with //tools:ci_kernel_key")
        else:
            if key_flags(key) is None:
                out.append(f"{where}: the key step is not the one line "
                           "`bazel run //tools:ci_kernel_key -- FLAGS >> "
                           "$GITHUB_OUTPUT` through the gate")
            for name in re.findall(r"--config=(\w+)", run_text(key)):
                if name in only:
                    out.append(f"{where}: the key step passes "
                               f"--config={name}, which .bazelrc defines "
                               "only for test")
            if build is not None and configs(key) != configs(build):
                out.append(f"{where}: the key step's config is not the "
                           "build's")
            for restore in [s for s in kernel_restores(text) if s in before]:
                m = re.search(rf"steps\.{key['id']}\.outputs\.",
                              restore["body"])
                if not key["id"] or not m:
                    out.append(f"{where}: the kernel cache key does not come "
                               "from the key step")
    out += restore_keys_problems(text, jobs)
    for job in jobs:
        job_steps = [s for s in all_steps if s["job"] == job]
        first = [s for s in job_steps if s in test_steps(text)][0]
        chain = [("key step", key_step(job_steps)),
                 ("kernel cache restore",
                  next(iter([s for s in kernel_restores(text)
                             if s["job"] == job]), None)),
                 ("kernel build step", build_step(job_steps)),
                 ("kernel cache save",
                  next(iter([s for s in kernel_saves(text)
                             if s["job"] == job]), None)),
                 ("first Test step", first)]
        chain = [(n, s) for n, s in chain if s is not None]
        for (a, x), (b, y) in zip(chain, chain[1:]):
            if job_steps.index(x) >= job_steps.index(y):
                out.append(f"job {job}: the {a} is not before the {b}")
    for job in jobs:
        saves = [x for x in kernel_saves(text) if x["job"] == job]
        if job in SAVING_JOBS and not saves:
            out.append(f"job {job}: no kernel cache save")
        if job not in SAVING_JOBS and saves:
            out.append(f"job {job}: saves the kernel cache, which only "
                       f"{', '.join(SAVING_JOBS)} do")
        job_steps = [x for x in all_steps if x["job"] == job]
        build = build_step(job_steps)
        restore = next(iter([x for x in kernel_restores(text)
                             if x["job"] == job]), None)
        if build is None or restore is None:
            continue
        # The whole condition, so that `... || always()` is no hit-only.
        hit_only = ((build["if"] or "").strip() == "${{ steps." + restore["id"]
                    + ".outputs.cache-hit == 'true' }}")
        if job in SAVING_JOBS and hit_only:
            out.append(f"job {job}: the kernel build runs on a hit only, "
                       "and a miss would never save")
        if job not in SAVING_JOBS and not hit_only:
            out.append(f"job {job}: the kernel build does not run on a hit "
                       "only")
    for save in kernel_saves(text):
        where = f"job {save['job']}"
        if "cache-hit != 'true'" not in (save["if"] or ""):
            out.append(f"{where}: the kernel cache save does not require a "
                       "key miss")
        builds = [s for s in all_steps[: all_steps.index(save)]
                  if s["job"] == save["job"] and s["id"]
                  and "bazel-kernel-cache" in run_text(s)
                  and "bazel build" in run_text(s)]
        if not builds or (f"steps.{builds[-1]['id']}.outcome == 'success'"
                          not in (save["if"] or "")):
            out.append(f"{where}: the kernel cache save does not require "
                       "its build step to have succeeded")
        out += trim_problems(all_steps, save, builds)
    return out


def trim_problems(all_steps, save, builds):
    """What is wrong with the trim of the kernel cache before its save: the
    disk cache sets an entry's modification time when it reads or writes it
    (Bazel's DiskCacheClient, `refresh`), so what is older than the start of
    the build was not used by it, and a restore of older caches (restore-keys)
    would otherwise only grow the cache."""
    out = []
    where = f"job {save['job']}"
    before = all_steps[: all_steps.index(save)]
    trims = [s for s in before if s["job"] == save["job"]
             and "trim_disk_cache" in run_text(s)]
    build = builds[-1] if builds else None
    trims = [t for t in trims
             if build is None or all_steps.index(t) > all_steps.index(build)]
    if not trims:
        return [f"{where}: the kernel cache save has no trim of the cache to "
                "what the build used, between the build and the save"]
    trim = trims[-1]
    run = run_text(trim)
    if not re.search(r"--older-than=\$\{\{ steps\.(\w+)\.outputs\.epoch \}\}", run):
        return [f"{where}: the kernel cache trim does not pass the build's "
                "start (--older-than=${{ steps.ID.outputs.epoch }})"]
    start_id = re.search(r"--older-than=\$\{\{ steps\.(\w+)\.", run).group(1)
    if not re.search(r"\$HOME/\.cache/bazel-kernel-cache\s*$", run.strip()):
        out.append(f"{where}: the kernel cache trim is not of the kernel "
                   "cache")
    starts = [s for s in before if s["job"] == save["job"]
              and s["id"] == start_id]
    if (not starts or build is None
            or all_steps.index(starts[0]) > all_steps.index(build)
            or not re.search(r'epoch=\$\(date \+%s\)" >>"\$GITHUB_OUTPUT"',
                             run_text(starts[0]))):
        out.append(f"{where}: the kernel build's start is not recorded "
                   "before it (epoch=$(date +%s) to $GITHUB_OUTPUT)")
    if trim["id"] is None or (f"steps.{trim['id']}.outcome == 'success'"
                              not in (save["if"] or "")):
        out.append(f"{where}: the kernel cache save does not require its "
                   "trim to have succeeded")
    return out


def _job(name, flags, test, saver=False, prefix="plain"):
    """A job of the good workflow: key, restore, build, save (a saver only),
    test. A job that does not save builds the kernels on a hit only."""
    flags = f" {flags}" if flags else ""
    when = "" if saver else """\
        if: ${{ steps.kernels.outputs.cache-hit == 'true' }}
"""
    start = """\
      - name: Record when the kernel build starts
        id: kernelstart
        run: echo "epoch=$(date +%s)" >>"$GITHUB_OUTPUT"
""" if saver else ""
    trim = """\
      - name: Trim the kernel cache to what the build used
        id: kerneltrim
        if: ${{ steps.kernels.outputs.cache-hit != 'true' && \
            steps.kernelbuild.outcome == 'success' }}
        run: python3 -I tools/agents/bazel_gate.py bazel run \
          //tools:trim_disk_cache -- \
          --older-than=${{ steps.kernelstart.outputs.epoch }} \
          $HOME/.cache/bazel-kernel-cache
""" if saver else ""
    save = """\
      - name: Save the kernel cache
        if: ${{ steps.kernels.outputs.cache-hit != 'true' && \
            steps.kernelbuild.outcome == 'success' && \
            steps.kerneltrim.outcome == 'success' }}
        uses: actions/cache/save@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-kernel-cache
          key: ${{ steps.kernels.outputs.cache-primary-key }}
""" if saver else ""
    return f"""\
  {name}:
    steps:
      - name: Compute the kernel cache key
        id: kernelkey
        run: python3 -I tools/agents/bazel_gate.py bazel run \
          //tools:ci_kernel_key --{flags} >>"$GITHUB_OUTPUT"
      - name: Restore the kernel cache
        id: kernels
        uses: actions/cache/restore@0000000000000000000000000000000000000000
        with:
          path: ~/.cache/bazel-kernel-cache
          key: bazel-kernels-v1-{prefix}-${{{{ steps.kernelkey.outputs.hash }}}}
          restore-keys: |
            bazel-kernels-v1-{prefix}-
{start}      - name: Build the kernels
        id: kernelbuild
{when}        run: bazel build --remote_download_outputs=all \
          --disk_cache=$HOME/.cache/bazel-kernel-cache{flags} \
          $DCFS_KERNEL_TARGETS
{trim}{save}      - name: Test
        run: {test}
"""


def _drop(text, name, count=1):
    """The workflow without the first `count` steps named `name`."""
    return re.sub(rf"      - name: {name}\n(?:        .*\n|          .*\n)*",
                  "", text, count=count)


def _sharing_job():
    """A job that waits for `kernels` and takes its key."""
    job = _drop(_job("ubsan", "--config=ubsan",
                     "bazel run //tools:ci_test_driver -- --config=ubsan"),
                "Compute the kernel cache key")
    return job.replace("  ubsan:\n", "  ubsan:\n    needs: kernels\n").replace(
        "${{ steps.kernelkey.outputs.hash }}", SHARED_KEY)


KERNELS_JOB = """\
  kernels:
    outputs:
      kernel_key: ${{ steps.kernelkey.outputs.hash }}
    steps:
      - name: Compute the plain key
        id: kernelkey
        run: python3 -I tools/agents/bazel_gate.py bazel run \
//tools:ci_kernel_key -- >>"$GITHUB_OUTPUT"
"""


def _workflow(asan_saves=False):
    return ("""\
env:
  DCFS_KERNEL_TARGETS: //k:a //k:b
jobs:
""" + _job("fast", "", "bazel run //tools:ci_test_driver -- --config=fast",
           saver=True)
            + _job("asan", "--config=asan",
                   "bazel run //tools:ci_test_driver -- --config=asan",
                   saver=asan_saves)
            + _job("coverage", "--config=coverage_build",
                   "./.github/ci/coverage.sh --config=presubmit",
                   saver=True, prefix="coverage")
            + _sharing_job() + KERNELS_JOB)

KERNEL_GOOD = _workflow()

BAZELRC_GOOD = """\
test:fast --test_size_filters=small
build:asan --strip=never
coverage:asan --config=asan
coverage --config=coverage_build
build:coverage_build --collect_code_coverage
"""

TARGETS_GOOD = ["//k:a", "//k:b"]


def _block(name):
    return rf"      - name: {name}\n(?:        .*\n|          .*\n)*"


def _in_save(text, old, new):
    """The workflow with `old` replaced in the first Save the kernel cache
    step (the trim before it has the same conditions)."""
    block = re.search(_block("Save the kernel cache"), text).group(0)
    assert old in block, old
    return text.replace(block, block.replace(old, new, 1), 1)


def _move_after(text, name, after):
    """The workflow with the first step `name` moved to follow the first
    step `after` (which comes later in the file)."""
    block = re.search(_block(name), text).group(0)
    text = text.replace(block, "", 1)
    end = re.search(_block(after), text).end()
    return text[:end] + block + text[end:]


def _without(text, needle, count=1):
    """The workflow with `needle` removed from the first `count` places."""
    assert needle in text, needle
    return text.replace(needle, "", count)


KERNEL_FIXTURES = (
    ("a job with no kernel restore before its Test step",
     lambda t: _drop(t, "Restore the kernel cache", 1),
     "job fast: no kernel cache restore before"),
    ("a Test step before the kernel build",
     lambda t: t.replace("  fast:\n    steps:\n", "  fast:\n    steps:\n"
                         "      - name: Test early\n"
                         "        run: bazel test //x\n", 1),
     "the kernel build step is not before the Test step", 4),
    ("a kernel build with a test-only config",
     lambda t: t.replace("--disk_cache", "--config=fast --disk_cache", 1),
     "which .bazelrc defines only for test"),
    ("a kernel build with another sanitizer than the tests",
     lambda t: t.replace("bazel-kernel-cache --config=asan",
                         "bazel-kernel-cache"),
     "is not the Test step's", 2),
    ("a kernel build that leaves its outputs remote-only",
     lambda t: _without(t, "--remote_download_outputs=all ", 1),
     "does not pass --remote_download_outputs=all"),
    ("a kernel build of the wrong targets",
     lambda t: t.replace("  DCFS_KERNEL_TARGETS: //k:a //k:b",
                         "  DCFS_KERNEL_TARGETS: //k:a"),
     "the kernel build's targets are not", 4),
    ("a kernel cache restore with no restore-keys",
     lambda t: t.replace("          restore-keys: |\n"
                         "            bazel-kernels-v1-plain-\n", "", 1),
     "job fast: the kernel cache restore has no restore-keys"),
    ("a kernel cache restore of another prefix than its key",
     lambda t: t.replace("            bazel-kernels-v1-plain-\n",
                         "            bazel-kernels-v1-\n", 1),
     "job fast: the kernel cache restore-keys is not its key's prefix"),
    ("a coverage kernel cache that restores the plain one's entries",
     lambda t: t.replace("bazel-kernels-v1-coverage-", "bazel-kernels-v1-plain-"),
     "kernel caches of different builds share a prefix"),
    ("a kernel cache save with no trim to what the build used",
     lambda t: _drop(t, "Trim the kernel cache to what the build used", 1),
     "job fast: the kernel cache save has no trim"),
    ("a trim that does not pass the build's start",
     lambda t: t.replace("--older-than=${{ steps.kernelstart.outputs.epoch }}",
                         "--older-than=0", 1),
     "job fast: the kernel cache trim does not pass the build's start"),
    ("a trim of another directory",
     lambda t: t.replace("$HOME/.cache/bazel-kernel-cache\n", "$HOME/x\n", 1),
     "job fast: the kernel cache trim is not of the kernel cache"),
    ("a trim whose start is recorded after the build",
     lambda t: _move_after(t, "Record when the kernel build starts",
                           "Build the kernels"),
     "job fast: the kernel build's start is not recorded before it"),
    ("a save that ignores the trim's outcome",
     lambda t: re.sub(r" &&\s+steps\.kerneltrim\.outcome == 'success'", "",
                      t, count=1),
     "job fast: the kernel cache save does not require its trim"),
    ("a key that does not come from the key step",
     lambda t: t.replace("steps.kernelkey.outputs.hash", "github.sha", 1),
     "does not come from the key step"),
    ("no step computing the key with the tool",
     lambda t: t.replace("//tools:ci_kernel_key", "//tools:other", 1),
     "no step before the Test step computes the key with"),
    ("a key step that is not the tool's one line",
     lambda t: t.replace(' >>"$GITHUB_OUTPUT"', " >/dev/null", 1),
     "the key step is not the one line"),
    ("a job that computes again the key it waited for",
     lambda t: t.replace("  ubsan:\n    needs: kernels\n    steps:\n",
                         "  ubsan:\n    needs: kernels\n    steps:\n"
                         + re.search(_block("Compute the plain key"),
                                     t).group(0), 1),
     "job ubsan: computes the key that `kernels` has computed"),
    ("a job that waits and takes another key",
     lambda t: t.replace(SHARED_KEY, "${{ github.sha }}", 1),
     "job ubsan: the kernel cache key is not that of `kernels`"),
    ("a shared key of another build",
     lambda t: t.replace(KERNELS_JOB, KERNELS_JOB.replace(
         "ci_kernel_key --", "ci_kernel_key -- --config=asan")),
     "job ubsan: `kernels` computes no plain key to share"),
    ("a key that `kernels` keeps to itself",
     lambda t: t.replace("    outputs:\n      kernel_key: "
                         "${{ steps.kernelkey.outputs.hash }}\n", "", 1),
     "job ubsan: `kernels` does not give its key as an output"),
    ("a key step after the restore",
     lambda t: _move_after(t, "Compute the kernel cache key",
                           "Restore the kernel cache"),
     "job fast: the key step is not before the kernel cache restore"),
    ("a restore after the build",
     lambda t: _move_after(t, "Restore the kernel cache",
                           "Build the kernels"),
     "job fast: the kernel cache restore is not before the kernel build"),
    ("a save before the build",
     lambda t: _move_after(t, "Build the kernels", "Save the kernel cache"),
     "job fast: the kernel build step is not before the kernel cache save",
     3),
    ("a save after the tests",
     lambda t: _move_after(t, "Save the kernel cache", "Test"),
     "job fast: the kernel cache save is not before the first Test step"),
    ("a coverage build without coverage's config",
     lambda t: t.replace("bazel-kernel-cache --config=coverage_build",
                         "bazel-kernel-cache", 1),
     "the kernel build's sanitizer config", 2),
    ("a coverage key without coverage's config",
     lambda t: t.replace("//tools:ci_kernel_key -- --config=coverage_build",
                         "//tools:ci_kernel_key --", 1),
     "the key step's config is not the build's"),
    ("a job that does not save",
     lambda t: _drop(t, "Save the kernel cache", 1),
     "job fast: no kernel cache save"),
    ("no job that saves",
     lambda t: t.replace("actions/cache/save@", "actions/other@"),
     "no kernel cache save", 2),
    ("a job that must not save but does",
     lambda t: _workflow(asan_saves=True),
     "job asan: saves the kernel cache, which only fast, coverage do", 2),
    ("a non-saving job whose build also runs on a miss",
     lambda t: t.replace("        if: ${{ steps.kernels.outputs.cache-hit == "
                         "'true' }}\n", "", 1),
     "job asan: the kernel build does not run on a hit only"),
    ("a saving job whose build runs on a hit only",
     lambda t: t.replace("        id: kernelbuild\n        run: bazel build",
                         "        id: kernelbuild\n        if: ${{ steps."
                         "kernels.outputs.cache-hit == 'true' }}\n"
                         "        run: bazel build", 1),
     "job fast: the kernel build runs on a hit only"),
    ("a key step with a test-only config",
     lambda t: t.replace("//tools:ci_kernel_key -- >>", "//tools:ci_kernel_key "
                         "-- --config=fast >>", 1),
     "the key step passes --config=fast"),
    ("a save that does not require a key miss",
     lambda t: _in_save(t, "steps.kernels.outputs.cache-hit != 'true' && ",
                        ""),
     "does not require a key miss"),
    ("a save that does not require the build to have succeeded",
     lambda t: _in_save(t, "steps.kernelbuild.outcome == 'success'", "true"),
     "does not require its build step to have succeeded"),
    ("a save after another step's outcome",
     lambda t: _in_save(t, "steps.kernelbuild.outcome",
                        "steps.kernels.outcome"),
     "does not require its build step to have succeeded"),
)


class KernelCacheTest(unittest.TestCase):
    def test_every_test_job_is_seen(self):
        # Guards the parser: with no Test step found, the checks pass. Every
        # job that runs tests is named, coverage and noisy as well.
        jobs = {s["job"] for s in test_steps(read(WORKFLOWS[0]))}
        self.assertEqual(jobs, {
            "presubmit", "coverage", "full", "xfstests", "asan",
            "ubsan", "msan", "noisy", "sanitizers-weekly",
            "xfstests-sanitizers-weekly", "sibylfs-weekly",
            "kernels-push", "kernels-nightly",
            "kernels-sanitizers-nightly", "manual-nightly",
            "formal-nightly"})

    def test_the_kernel_targets_are_listed(self):
        self.assertIn("//third_party/linux:uml_6_18", CACHED_KERNELS)
        self.assertIn("//third_party/linux:qemu_6_18", CACHED_KERNELS)

    def test_the_workflow_caches_the_kernels(self):
        self.assertEqual(kernel_problems(
            read(WORKFLOWS[0]), read(BAZELRC[0]), KERNEL_TARGETS), [])

    def test_the_test_only_configs_are_read_from_bazelrc(self):
        # Guards .bazelrc's parser: fast and presubmit are the ones the
        # build step must not pass.
        only = test_only_configs(read(BAZELRC[0]))
        self.assertTrue({"fast", "presubmit"} <= only, only)
        self.assertFalse({"asan", "ubsan"} & only, only)

    def test_the_coverage_options_are_one_config(self):
        self.assertEqual(coverage_problems(read(BAZELRC[0])), [])
        self.assertEqual(coverage_problems(BAZELRC_GOOD), [])
        for what, text, message in (
                ("an option outside the config",
                 BAZELRC_GOOD + "coverage --copt=-O0\n", "--copt=-O0"),
                ("no config",
                 BAZELRC_GOOD.replace("coverage --config=coverage_build\n",
                                      ""), "does not use"),
                ("no coverage collection",
                 BAZELRC_GOOD.replace("build:coverage_build "
                                      "--collect_code_coverage\n", ""),
                 "does not collect")):
            found = coverage_problems(text)
            self.assertEqual(len(found), 1, (what, found))
            self.assertIn(message, found[0], what)

    def test_the_good_kernel_fixture_is_accepted(self):
        self.assertEqual(
            kernel_problems(KERNEL_GOOD, BAZELRC_GOOD, TARGETS_GOOD), [])

    def test_bad_kernel_fixtures_are_rejected(self):
        for what, mutate, message, *count in KERNEL_FIXTURES:
            text = mutate(KERNEL_GOOD)
            self.assertNotEqual(text, KERNEL_GOOD, what)
            found = kernel_problems(text, BAZELRC_GOOD, TARGETS_GOOD)
            # One problem, the one the fixture means to test, unless the
            # fixture says how many its one defect causes.
            self.assertEqual(len(found), (count or [1])[0], (what, found))
            self.assertTrue([f for f in found if message in f], (what, found))

def after_kernels():
    return "!cancelled() && (needs.kernels.result == 'success' || " \
           "needs.kernels.result == 'failure')"


# The jobs that start when the kernel cache is saved, not when `fast` ends:
# run 50861432183 had them all wait 164 minutes for `fast`, 49.5 of them its
# kernel build; the `kernels` job builds only that, and ends in about ten
# minutes when the cache hits. They run when it fails, too (they build the
# kernels they need themselves).
AFTER_KERNELS_JOBS = ("presubmit", "kernels-push", "full", "xfstests",
                      "asan", "ubsan", "msan")
# Jobs that need no kernel cache and wait for nothing, with their conditions
# (the weekly schedule runs none of them).
INDEPENDENT_JOBS = {
    "kernels": "github.event_name != 'schedule'",
    "coverage": "github.event_name != 'schedule'",
    "reproducible": "github.event_name != 'schedule'",
    "static-analyzer": "github.event_name != 'schedule'",
    "history": "!cancelled() && (github.event_name == 'push' || "
               "github.event_name == 'pull_request')",
    "clang-tidy": "github.event_name != 'schedule'",
}


def job_conditions(text):
    """For each job whose `needs` is `kernels`, its job-level `if:` (None when
    absent), as the text inside `${{ }}`; and for the others, the same under
    the key of the job with the needs in a tuple."""
    out = {}
    job = None
    in_jobs = False
    for line in text.splitlines():
        if line.startswith("jobs:"):
            in_jobs = True
        elif in_jobs and re.match(r"^  [A-Za-z0-9_-]+:\s*$", line):
            job = line.strip().rstrip(":")
            out[job] = {"needs": None, "if": None}
        elif job and line.startswith("    needs: "):
            out[job]["needs"] = line[len("    needs: "):].strip()
        elif job and line.startswith("    if: "):
            m = re.match(r"    if: \$\{\{ (.*) \}\}$", line)
            out[job]["if"] = m.group(1) if m else line
    job_conditions.all = out
    return {j: c["if"] for j, c in out.items() if c["needs"] == "kernels"}


def after_kernels_problems(text):
    out = []
    conds = job_conditions(text)
    if sorted(conds) != sorted(AFTER_KERNELS_JOBS):
        out.append(f"jobs needing kernels are {sorted(conds)}, not "
                   f"{sorted(AFTER_KERNELS_JOBS)}")
    for job, cond in conds.items():
        if cond != after_kernels():
            out.append(f"job {job}: if is {cond!r}, not {after_kernels()!r}")
    for job, want in INDEPENDENT_JOBS.items():
        found = job_conditions.all.get(job)
        if not found:
            out.append(f"no job {job}")
        elif found["needs"] is not None:
            out.append(f"job {job} waits for {found['needs']}")
        elif found["if"] != want:
            out.append(f"job {job}: if is {found['if']!r}, not {want!r}")
    return out


def runs(cond, kernels_result, event="push"):
    """Evaluate a job condition for the kernels job's result and the event."""
    expr = (cond.replace("!cancelled()", "True")
            .replace("&&", " and ").replace("||", " or ")
            .replace("needs.kernels.result", repr(kernels_result))
            .replace("github.event_name", repr(event)))
    return eval(expr, {"__builtins__": {}})  # pylint: disable=eval-used


class KernelKeyTargetsTest(unittest.TestCase):
    def test_every_workflow_that_runs_the_tool_names_the_kernels(self):
        for path in WORKFLOWS:
            with self.subTest(path=path):
                self.assertEqual(key_without_targets(read(path)), [])

    def test_a_key_step_with_no_kernels_named_is_found(self):
        text = read(WORKFLOWS[0])
        without = text.replace("  DCFS_KERNEL_TARGETS: ", "  OTHER: ", 1)
        self.assertNotEqual(text, without)
        self.assertIn("kernels", key_without_targets(without))


class AfterKernelsTest(unittest.TestCase):
    """Run 50674309721: fast failed on 7 tests and ten jobs were skipped,
    because `needs: fast` alone runs a job only when fast succeeded; so a job
    that needs `kernels` runs when it fails as well."""

    def test_every_job_after_the_kernels_runs_when_they_fail(self):
        for path in WORKFLOWS[:1]:
            self.assertEqual(after_kernels_problems(read(path)), [], path)

    def test_no_job_waits_for_fast(self):
        text = read(WORKFLOWS[0])
        job_conditions(text)
        self.assertEqual([j for j, c in job_conditions.all.items()
                          if c["needs"] == "fast"], [])
        self.assertNotIn("needs.fast.", text)

    def test_a_job_with_no_condition_is_rejected(self):
        text = "jobs:\n  asan:\n    needs: kernels\n    steps:\n"
        self.assertTrue(after_kernels_problems(text))

    def test_a_job_waiting_for_fast_is_rejected(self):
        text = read(WORKFLOWS[0]).replace(
            "  coverage:\n", "  coverage:\n    needs: fast\n", 1)
        self.assertTrue(after_kernels_problems(text))

    def test_the_condition_is_the_one_for_success_and_failure(self):
        for event in ("push", "pull_request", "schedule", "workflow_dispatch"):
            for result, expect in (("success", True), ("failure", True),
                                   ("skipped", False), ("cancelled", False)):
                self.assertEqual(runs(after_kernels(), result, event), expect)

    def test_the_weekly_schedule_skips_the_jobs(self):
        # kernels is skipped on the schedule (its own if:), and `skipped` is
        # neither success nor failure.
        conds = job_conditions(read(WORKFLOWS[0]))
        self.assertTrue(conds)
        for job, cond in conds.items():
            self.assertFalse(runs(cond, "skipped", "schedule"), job)
            self.assertFalse(runs(cond, "cancelled", "push"), job)
            self.assertTrue(runs(cond, "failure", "push"), job)
        for job, cond in INDEPENDENT_JOBS.items():
            self.assertFalse(runs(cond, "skipped", "schedule"), job)
            self.assertTrue(runs(cond, "skipped", "push"), job)

    def test_history_runs_for_a_pull_request_only_besides_a_push(self):
        cond = INDEPENDENT_JOBS["history"]
        self.assertTrue(runs(cond, "skipped", "pull_request"))
        self.assertFalse(runs(cond, "skipped", "workflow_dispatch"))


# The nightly and the weekly schedule of ci.yml.
NIGHTLY_CRON = "11 8 * * *"
WEEKLY_CRON = "17 5 * * 1"
NIGHTLY_JOBS = ("kernels-nightly", "kernels-sanitizers-nightly",
                "manual-nightly", "formal-nightly")
# Jobs that run on the weekly schedule, with the condition's cron test.
WEEKLY_JOBS = ("noisy", "sanitizers-weekly",
               "xfstests-sanitizers-weekly", "sibylfs-weekly")


def job_block(text, job):
    """The lines of one job of the workflow, as one string."""
    m = re.search(r"^  %s:\n(.*?)(?=^  [A-Za-z0-9_-]+:\n|\Z)" % re.escape(job),
                  text, re.M | re.S)
    return m.group(1) if m else None


def nightly_problems(text):
    out = []
    if re.search(r"^  mutation[A-Za-z0-9_-]*:$|mutate\.py", text, re.M):
        out.append("ci.yml runs mutants: mutation.yml's rotation runs every "
                   "one once a week (russ, 2026-12-24)")
    crons = re.findall(r'^    - cron: "([^"]+)"', text, re.M)
    if crons != [WEEKLY_CRON, NIGHTLY_CRON]:
        out.append(f"the schedule is {crons}, not the weekly and the nightly")
    for job in NIGHTLY_JOBS:
        block = job_block(text, job) or ""
        if not re.search(r"^    if: .*github\.event\.schedule == '%s'"
                         % re.escape(NIGHTLY_CRON), block, re.M):
            out.append(f"job {job} does not run on the nightly cron")
    for job in WEEKLY_JOBS:
        block = job_block(text, job) or ""
        cond = re.search(r"^    if: (.*)$", block, re.M)
        if not cond or f"github.event.schedule == '{WEEKLY_CRON}'" \
                not in cond.group(1):
            out.append(f"weekly job {job} does not test for the weekly cron")
    for job in ("kernels", "osv", "badges"):
        block = job_block(text, job) or ""
        cond = re.search(r"^    if: (.*)$", block, re.M)
        text_if = cond.group(1) if cond else ""
        if "github.event_name != 'schedule'" not in text_if and \
                f"github.event.schedule != '{NIGHTLY_CRON}'" not in text_if:
            out.append(f"job {job} would run on the nightly")
    return out


def concurrency_problems(text):
    """The workflow's concurrency group keeps each kind of run apart.

    GitHub keeps one pending run per group and cancels the one before it,
    so a group shared by a push and a schedule lets either cancel the
    other: the weekly run of 2026-12-21 (50808140897) cancelled the
    pending push run for f14e7feb8. Each event, and each of the two
    crons, needs a group of its own."""
    match = re.search(r"^concurrency:\n(?:  #.*\n)*  group: (.*)$", text,
                      re.M)
    if not match:
        return ["the workflow has no concurrency group"]
    group = match.group(1)
    out = []
    if "github.event_name" not in group:
        out.append("the concurrency group does not name the event, so a "
                   "schedule and a push share it")
    suffixes = dict(re.findall(
        r"github\.event\.schedule == '([^']*)' && '([^']*)'", group))
    for cron in (NIGHTLY_CRON, WEEKLY_CRON):
        if cron not in suffixes:
            out.append(f"the concurrency group does not tell the cron "
                       f"'{cron}' apart")
    if len(set(suffixes.values())) < len(suffixes):
        out.append("two crons share a concurrency group suffix")
    return out


class ConcurrencyGroupTest(unittest.TestCase):
    """No kind of run can cancel another kind's pending run."""

    def test_the_workflow_keeps_each_kind_of_run_apart(self):
        self.assertEqual(concurrency_problems(read(WORKFLOWS[0])), [])

    def test_a_group_shared_by_push_and_schedule_is_rejected(self):
        text = re.sub(r"^(concurrency:\n(?:  #.*\n)*)  group: .*$",
                      r"\1  group: ci-${{ github.workflow }}-"
                      r"${{ github.ref }}",
                      read(WORKFLOWS[0]), count=1, flags=re.M)
        self.assertEqual(len(concurrency_problems(text)), 3)

    def test_two_crons_with_one_suffix_are_rejected(self):
        text = read(WORKFLOWS[0]).replace(
            f"'{WEEKLY_CRON}' && '-weekly'", f"'{WEEKLY_CRON}' && '-nightly'")
        self.assertEqual(concurrency_problems(text),
                         ["two crons share a concurrency group suffix"])


class SchedulesTest(unittest.TestCase):
    """What runs on ci.yml's two schedules."""

    def test_the_workflow_has_its_nightly_and_weekly_jobs(self):
        self.assertEqual(nightly_problems(read(WORKFLOWS[0])), [])

    def test_a_mutation_job_is_rejected(self):
        for job in ("mutation-nightly", "mutation-changed"):
            text = read(WORKFLOWS[0]).replace(
                "\n  manual-nightly:\n",
                f"\n  {job}:\n    x: 1\n\n  manual-nightly:\n", 1)
            self.assertTrue(any("runs mutants" in p
                                for p in nightly_problems(text)), job)

    def test_a_nightly_job_that_is_gone_is_rejected(self):
        text = read(WORKFLOWS[0]).replace("  manual-nightly:\n",
                                          "  manual-weekly:\n", 1)
        self.assertEqual(nightly_problems(text), [
            "job manual-nightly does not run on the nightly cron"])

    def test_a_weekly_job_that_runs_on_any_schedule_is_rejected(self):
        text = read(WORKFLOWS[0]).replace(
            f"github.event.schedule == '{WEEKLY_CRON}'",
            "github.event_name == 'schedule'")
        self.assertTrue(nightly_problems(text))


# The mutation rotation (russ, 2026-12-24: "no random sampling. The tests
# must be deterministic. ... you can partition it into 7 groups that run on
# each night in the week"): mutation.yml runs group K of seven every night,
# K the UTC weekday of the run's created_at.
ROTATION_CRON = "23 3 * * *"
# The largest group of the real scopes (2026-12-24) and the measured cost of
# a mutant and of a baseline, in machine-minutes: a shard must stay under four
# hours by them.
ROTATION_COST = {"cpp": (370, 2.6, 12), "tla": (1229, 4.2, 10)}
ROTATION_SHARD_MINUTES = 240
# The account runs 20 jobs at once: the rotation takes 6, and the night of the
# largest group, over those runners, must fit in 20 hours.
ROTATION_PARALLEL = 6
ROTATION_NIGHT_HOURS = 20
# What may not appear in anything the rotation runs.
ROTATION_FORBIDDEN = ("--seed", "--sample", "--max-mutants",
                      "--per-function", "--time-budget", "--all",
                      "run_number")


def code_lines(text):
    return "\n".join(l for l in text.splitlines()
                     if not l.lstrip().startswith("#"))


def rotation_problems(text, ci):
    out = []
    jobs = {j: job_block(text, j) for j in ("group", "mutate", "report")}
    for job, block in jobs.items():
        if block is None:
            out.append(f"no job {job}")
    if out:
        return out
    code = code_lines(text)
    crons = re.findall(r'^    - cron: "([^"]+)"', text, re.M)
    if crons != [ROTATION_CRON]:
        out.append(f"the schedule is {crons}, not every day at the weekly "
                   f"run's time of day ({ROTATION_CRON})")
    if not re.search(r"^      group:\n(?:        .*\n)*?        default: \"\"",
                     text, re.M):
        out.append("workflow_dispatch has no group input, empty by default")
    for needle in ROTATION_FORBIDDEN:
        if needle in code:
            out.append(f"the rotation uses {needle}: it chooses mutants "
                       f"by a seed, a sample or a clock")
    pick = code_lines(jobs["group"])
    if "--jq .created_at" not in pick:
        out.append("the group does not read the run's created_at")
    if not re.search(r'date -u -d "\$created" \+%u', pick):
        out.append("the group is not the weekday (date -u -d \"$created\" "
                   "+%u) of the run's created_at")
    if "needs: group" not in jobs["mutate"] or \
            "GROUP: ${{ needs.group.outputs.group }}" not in jobs["mutate"]:
        out.append("the shards do not take the group from the first job")
    mutate = code_lines(jobs["mutate"])
    if len(re.findall(r'generate (?:--lang tla )?--group "\$GROUP/7"',
                      " ".join(mutate.split()))) != 2:
        out.append("the shards do not generate group $GROUP/7 of both "
                   "languages")
    if mutate.count("--trim-disk-cache ~/.cache/bazel-disk-cache") != 2:
        out.append("a shard leaves what its mutants built in the disk cache "
                   "(--trim-disk-cache): about 1 GB each, of 110 free")
    if mutate.count("--manifest-out") != 2:
        out.append("a language's shards write no manifest")
    if not re.search(r"^      max-parallel: %d$" % ROTATION_PARALLEL,
                     jobs["mutate"], re.M):
        out.append(f"the shards have no max-parallel of {ROTATION_PARALLEL} "
                   f"over both languages together")
    if not re.search(r"^    timeout-minutes: 350$", jobs["mutate"], re.M):
        out.append("the shards have no timeout-minutes of 350")
    entries = re.findall(r"^          - \{lang: (\w+), shard: (\d+), "
                         r"shards: (\d+)\}$", jobs["mutate"], re.M)
    for lang, (mutants, cost, baseline) in ROTATION_COST.items():
        mine = [(int(k), int(n)) for l, k, n in entries if l == lang]
        counts = {n for _, n in mine}
        if len(counts) != 1 or sorted(k for k, _ in mine) != list(
                range(1, counts.copy().pop() + 1 if counts else 1)):
            out.append(f"the {lang} shards are not 1..N of one N")
            continue
        n = counts.pop()
        minutes = mutants * cost / n + baseline
        if minutes >= ROTATION_SHARD_MINUTES:
            out.append(f"a {lang} shard of {n} takes {minutes:.0f} minutes "
                       f"by the sizing, not under four hours")
    night = 0
    for lang, (mutants, cost, baseline) in ROTATION_COST.items():
        shards = sum(1 for l, _, _ in entries if l == lang)
        night += mutants * cost + shards * baseline
    parallel = re.search(r"^      max-parallel: (\d+)$", jobs["mutate"], re.M)
    hours = night / int(parallel.group(1) if parallel else 1) / 60
    if hours > ROTATION_NIGHT_HOURS:
        out.append(f"the night of the largest group takes {hours:.1f} hours "
                   f"over its runners, not within "
                   f"{ROTATION_NIGHT_HOURS}")
    out.extend(rotation_setup_problems(ci, jobs["mutate"]))
    out.extend(rotation_fetch_problems(jobs["report"]))
    report = code_lines(jobs["report"])
    if "mutate.py rotation --group" not in " ".join(report.split()):
        out.append("the report does not run `mutate.py rotation`")
    if "needs: [group, mutate]" not in jobs["report"]:
        out.append("the report does not wait for the group and the shards")
    for name in ("mutation-group-${{ needs.group.outputs.group }}",
                 "mutation-group-${{ needs.group.outputs.group }}-survivors"):
        if f"name: {name}\n" not in jobs["report"]:
            out.append(f"the report uploads no artifact {name}")
    if "name: badge-mutation" not in jobs["report"]:
        out.append("the report no longer uploads the mutation badge")
    return out


def rotation_setup_problems(ci, mutate):
    """The shards run guests as the nightly's do: the kernel cache linked in
    before the C++ mutants, no server trimming the disk cache under them, and
    one restore per presubmit shard."""
    out = []
    shards = re.search(r"^        shard: \[([\d, ]+)\]",
                       job_block(ci, "presubmit") or "", re.M)
    if not shards:
        out.append("presubmit's matrix has no `shard: [...]` line to hold "
                   "the rotation's restores against")
    if "build --experimental_disk_cache_gc_max_size=0" not in mutate:
        out.append("the rotation's idle servers trim the disk cache the "
                   "mutants use")
    for shard in (shards.group(1).replace(" ", "").split(",")
                  if shards else []):
        if f"artifacts: bazel-disk-v2-presubmit-{shard}\n" not in mutate:
            out.append(f"the rotation does not restore the disk cache of "
                       f"presubmit shard {shard}")
    if not re.search(r"restore-keys: \|\n +bazel-kernels-v1-plain-\n", mutate):
        out.append("the rotation does not restore the newest plain kernels")
    for name in ("Restore the kernel cache",
                 "Link the kernel cache into the disk cache"):
        m = re.search(r"- name: %s\n(?:        .*\n)*?        if: (.*)\n"
                      % re.escape(name), mutate)
        if not m or "matrix.lang == 'cpp'" not in m.group(1):
            out.append(f"no step '{name}' for the C++ shards")
    if "- name: Disk left after the mutants" not in mutate:
        out.append("the shards do not say how much disk the mutants left")
    return out


def rotation_fetch_problems(report):
    """The fetch of the earlier results fails red: pipefail, and no command
    that can fail is followed by `|| continue`."""
    m = re.search(r"- name: Fetch the latest earlier result of each group\n"
                  r"(.*?)(?=^      - |\Z)", report, re.M | re.S)
    if not m:
        return ["the report has no step that fetches the earlier results"]
    code = code_lines(m.group(1))
    out = []
    if "set -euo pipefail" not in code:
        out.append("the fetch of the earlier results has no pipefail, so "
                   "a failed listing reads as no earlier run")
    if re.search(r"gh .*\|\| *(continue|true|\{)", code):
        out.append("the fetch of the earlier results swallows a failure "
                   "of gh with `||`")
    if re.search(r"gh api[^\n]*\|\s*jq", code):
        out.append("the listing is piped into jq, which hides its failure")
    return out


class RotationTest(unittest.TestCase):
    """mutation.yml is the rotation, with nothing chosen by chance."""

    def text(self):
        return read(WORKFLOWS[1])

    def test_the_workflow_is_the_rotation(self):
        self.assertEqual(rotation_problems(self.text(), read(WORKFLOWS[0])),
                         [])

    def refused(self, text, fragment):
        problems = rotation_problems(text, read(WORKFLOWS[0]))
        self.assertTrue(any(fragment in p for p in problems), problems)

    def test_a_seed_in_the_scheduled_path_is_rejected(self):
        text = self.text().replace(
            '--group "$GROUP/7" --out mutants.json',
            '--group "$GROUP/7" --seed ${{ github.run_number }} '
            '--out mutants.json', 1)
        self.refused(text, "--seed")
        self.refused(text, "run_number")

    def test_a_sample_in_the_scheduled_path_is_rejected(self):
        for flag in ("--max-mutants 90", "--per-function 2", "--sample 30",
                     "--all"):
            text = self.text().replace(
                'generate --lang tla\n          --group',
                f'generate --lang tla {flag}\n          --group', 1)
            self.assertNotEqual(text, self.text())
            self.refused(text, flag.split()[0])

    def test_a_group_not_from_created_at_is_rejected(self):
        text = self.text().replace(' -d "$created"', "", 1)
        self.refused(text, "weekday")
        text = self.text().replace("--jq .created_at", "--jq .run_number", 1)
        self.refused(text, "created_at")

    def test_a_missing_weekday_is_rejected(self):
        text = self.text().replace("+%u", "+%j", 1)
        self.refused(text, "weekday")
        text = self.text().replace('- cron: "23 3 * * *"',
                                   '- cron: "23 3 * * 0"')
        self.refused(text, "every day")

    def test_a_time_budget_is_rejected(self):
        text = self.text().replace(
            "run --tier small", "run --tier small --time-budget 300", 1)
        self.refused(text, "--time-budget")

    def test_a_shard_that_would_pass_four_hours_is_rejected(self):
        text = self.text().replace("shards: 5}", "shards: 4}")
        self.refused(text, "cpp")
        text = self.text().replace(
            "          - {lang: tla, shard: 23, shards: 23}\n", "")
        self.refused(text, "tla shards are not 1..N")

    def test_kernels_restored_by_an_exact_key_only_are_rejected(self):
        text = self.text().replace(
            "            bazel-kernels-v1-plain-\n",
            "            bazel-kernels-v1-other-\n", 1)
        self.refused(text, "newest plain kernels")

    def test_a_shard_that_leaves_its_builds_is_rejected(self):
        text = self.text().replace(
            "--trim-disk-cache ~/.cache/bazel-disk-cache", "", 1)
        self.refused(text, "leaves what its mutants built")

    def test_a_shard_without_a_manifest_is_rejected(self):
        text = self.text().replace(
            "--manifest-out rotation-cpp", "--summary-out rotation-cpp", 1)
        self.refused(text, "manifest")

    def test_a_parallelism_other_than_six_is_rejected(self):
        text = self.text().replace("max-parallel: 6", "max-parallel: 8", 1)
        self.refused(text, "max-parallel")

    def test_a_night_over_twenty_hours_is_rejected(self):
        text = self.text().replace("max-parallel: 6", "max-parallel: 5", 1)
        self.refused(text, "hours")

    def test_a_rotation_without_the_kernel_cache_is_rejected(self):
        text = self.text().replace(
            "- name: Link the kernel cache into the disk cache",
            "- name: Link the kernels", 1)
        self.refused(text, "Link the kernel cache")

    def test_a_rotation_whose_servers_trim_the_cache_is_rejected(self):
        text = self.text().replace(
            "build --experimental_disk_cache_gc_max_size=0", "", 1)
        self.refused(text, "trim the disk cache")

    def test_a_presubmit_shard_the_rotation_does_not_restore_is_rejected(
            self):
        text = read(WORKFLOWS[0]).replace(
            "shard: [0, 1, 2]", "shard: [0, 1, 2, 3]", 1)
        mutate = job_block(self.text(), "mutate")
        problems = rotation_setup_problems(text, mutate)
        self.assertEqual(problems, ["the rotation does not restore the disk "
                                    "cache of presubmit shard 3"])

    def test_a_rotation_with_no_disk_report_is_rejected(self):
        text = self.text().replace("Disk left after the mutants", "Disk", 1)
        self.refused(text, "how much disk")

    def test_a_fetch_without_pipefail_is_rejected(self):
        text = self.text().replace("set -euo pipefail\n          mkdir -p "
                                   "groups", "mkdir -p groups", 1)
        self.refused(text, "pipefail")

    def test_a_download_that_may_fail_quietly_is_rejected(self):
        text = self.text().replace(
            '-D "groups/$g"\n', '-D "groups/$g" || continue\n', 1)
        self.refused(text, "swallows")

    def test_a_listing_piped_into_jq_is_rejected(self):
        text = self.text().replace(
            'per_page=100")\n', 'per_page=100" | cat\n', 1)
        text = text.replace('per_page=100" | cat\n', 'per_page=100" | jq .\n')
        self.refused(text, "piped into jq")

    def test_a_report_that_does_not_compare_is_rejected(self):
        text = self.text().replace("mutate.py rotation", "mutate.py report")
        self.refused(text, "rotation")


# GitHub's cache quota is 10 GB for the repository (decimal, to be safe).
# Run 50861432183 (2026-12-21): 19 disk caches a push, ~1 GB each, evicted the
# kernel caches and the LLVM cache, which every later run rebuilt cold (the
# kernels 34 to 60 minutes each in fast and coverage); on 2026-12-25 five
# GB of disk caches a push still evicted the coverage job's kernels within 90
# minutes. The budget, in GB of the compressed archives that actions/cache
# reports: the fixed caches here, which are all that remain in the quota, since
# the disk caches are artifacts now (below); the 4.34 GB leaves 5.6, 1 GB of
# it the margin, for a new kernel set or a changed lock file.
QUOTA_BYTES = 10 * 1000**3
FIXED_GB = (
    ("repository cache (945384818 B, without the 1.94 GB LLVM archive that "
     "the push drops before the save)", 0.95, 1),
    ("extracted LLVM (573855290 B)", 0.58, 1),
    ("kernel caches, the plain key and coverage's (342227910 B each with "
     "nine kernels)", 0.35, 2),
    ("Clang libraries in the coverage configuration (the outputs of the six "
     "tests tagged llvm_static_analyzer, small and medium, under "
     "--config=coverage_build, built by coverage's own step with "
     "--build_tests_only --test_tag_filters: 809 MB in the entries of "
     "2026-12-25, 408 MB in the one of 2026-12-26)", 0.81, 1),
    ("static analyzer (the outputs of //third_party/llvm:static_analyzer_test "
     "and of the extractor's targets, 5,988 actions, 6889570304 B of files, "
     "1299959958 B compressed, run 51916027541)", 1.30, 1),
)
FIXED_BYTES = int(sum(gb * n for _, gb, n in FIXED_GB) * 1000**3)
# The disk caches of xfstests, asan, ubsan and msan are gone: in runs
# 50696102686, 50719294952, 50814093389 and 50861432183 the sanitizer shards
# that restored their own cache took 28-36 (asan), 20-25 (ubsan) and 22-40
# (msan) minutes in the test step, and the same shards restoring fast's
# 21-31, 19-21 and 28-34: no gain from a cache of their own. presubmit's
# shards took 22-39 minutes with their own cache and 76 and 106 without.

# What the disk-cache artifacts add up to is no part of the cache quota. Of a
# push: presubmit's three shards (DCFS_SAVED_DISK_CACHE_GIB 2) and full's three
# (1) save an artifact each, trimmed to those GiB of files and zipped at level
# 1; the ratio of zip to files is not measured yet (the nightly's artifact of
# 2026-12-25, 1,277,929,883 B, is the only measured size, of a delta whose
# files were not counted), so it is declared at 0.5, which the next push's
# summary lines ("Disk cache artifact ... bytes zipped") confirm or correct.
# zstd -3 got 0.33 (full-0 of run 50814093389: 1409529781 B for 4 GiB).
ARTIFACT_COMPRESSION = 0.5
# The most one push may add to the artifacts, over the artifacts' retention
# days: GitHub documents no storage quota for a public repository's artifacts
# (docs.github.com, "About billing for GitHub Actions", "Configuring the
# retention period for GitHub Actions artifacts and logs": only the retention,
# 1 to 90 days), so this is the declared bound; raising it is a decision.
ARTIFACT_PER_PUSH_MAX_BYTES = 55 * 1000**3 // 10
# Room for the next push's first save before the oldest entries go.
MARGIN_BYTES = 1000**3


def matrix_count(job_text):
    """How many legs the job's matrix has (1 for none)."""
    m = re.search(r"^        \w+: \[(.*)\]\s*$", job_text, re.M)
    return len(m.group(1).split(",")) if m else 1


def job_texts(text):
    out = {}
    for m in re.finditer(r"^  ([A-Za-z0-9_-]+):\n(.*?)(?=^  [A-Za-z0-9_-]+:\n|\Z)",
                         text.split("\njobs:\n", 1)[1], re.M | re.S):
        out[m.group(1)] = m.group(2)
    return out


def artifact_bytes(text, prepare_text, pushes=True):
    """What the saving steps of the jobs add in a run: for each job, its save
    steps times its matrix legs times its trim limit (the job's
    DCFS_SAVED_DISK_CACHE_GIB, else prepare.sh's DISK_CACHE_MAX_GIB) times
    the zip ratio. `pushes`: the saves of a push; else those of other runs."""
    default = int(re.search(r"^DISK_CACHE_MAX_GIB=(\d+)$", prepare_text,
                            re.M).group(1))
    total = 0
    jobs = job_texts(text)
    for save in saves(text):
        if ("github.event_name == 'push'" in (save["if"] or "")) != pushes:
            continue
        body = jobs[save["job"]]
        m = re.search(r"DCFS_SAVED_DISK_CACHE_GIB: (\d+)", body)
        gib = int(m.group(1)) if m else default
        legs = 1 if "matrix.build == 'plain'" in (save["if"] or "") \
            else matrix_count(body)
        total += int(legs * gib * 1024**3 * ARTIFACT_COMPRESSION)
    return total


def quota_problems(text, prepare_text):
    out = []
    total = FIXED_BYTES
    if total + MARGIN_BYTES > QUOTA_BYTES:
        out.append(f"the declared caches can take {total / 1e9:.2f} GB of "
                   f"the {QUOTA_BYTES / 1e9:.0f} GB quota with a margin of "
                   f"{MARGIN_BYTES / 1e9:.2f} GB: fewer or smaller caches")
    if cache_saves(text):
        out.append("a disk cache is saved as an actions/cache entry: it "
                   "counts against the quota")
    pushed = artifact_bytes(text, prepare_text)
    if pushed > ARTIFACT_PER_PUSH_MAX_BYTES:
        out.append(f"a push's artifacts can take {pushed / 1e9:.2f} GB, over "
                   f"the declared {ARTIFACT_PER_PUSH_MAX_BYTES / 1e9:.0f} GB")
    return out


class QuotaTest(unittest.TestCase):
    def test_one_pushs_saves_leave_the_fixed_caches_in_the_quota(self):
        self.assertTrue(PREPARE)
        self.assertEqual(
            quota_problems(read(WORKFLOWS[0]), read(PREPARE[0])), [])

    def test_the_repository_cache_is_budgeted_without_the_llvm_archive(self):
        # 3,679 MB with the 1,939 MB archive (run of 2026-12-22): the cache
        # the drop step leaves is under 2 GB, and the budget says so.
        repo = [gb for what, gb, _ in FIXED_GB
                if what.startswith("repository cache")]
        self.assertEqual(len(repo), 1)
        self.assertLess(repo[0], 2.0)

    def test_the_budget_counts_each_saving_step_once_per_leg(self):
        text = read(WORKFLOWS[0])
        # presubmit's 3 legs of 2 GiB (what the removed `fast` had, 3 GiB,
        # went to them), full's 3 legs of 1 GiB and clang-tidy's 1 GiB.
        want = int((3 * 2 + 3 * 1 + 1) * 1024**3 * ARTIFACT_COMPRESSION)
        self.assertAlmostEqual(artifact_bytes(text, read(PREPARE[0])), want,
                               delta=8)
        # The nightly's artifact: one leg of prepare.sh's 4 GiB.
        self.assertAlmostEqual(
            artifact_bytes(text, read(PREPARE[0]), pushes=False),
            int(4 * 1024**3 * ARTIFACT_COMPRESSION), delta=8)

    def test_every_job_that_does_not_save_still_restores_a_family_cache(self):
        jobs = job_texts(read(WORKFLOWS[0]))
        for job in ("coverage", "xfstests", "asan", "ubsan", "msan"):
            body = jobs[job]
            self.assertRegex(body, r"artifacts: bazel-disk-v2-presubmit-",
                             f"job {job} restores no family's disk cache")

    def test_every_job_that_runs_bazel_tests_restores_the_disk_cache(self):
        # The jobs without one have a cache of their own or build no test:
        # `kernels` builds the kernels only, `static-analyzer` and
        # `reproducible` build in their own output bases, osv and reports
        # run no Bazel test.
        own = {"kernels", "static-analyzer", "reproducible", "osv",
               "badges", "reports"}
        text = read(WORKFLOWS[0])
        for job, body in job_texts(text).items():
            runs_bazel = re.search(
                r"ci_test_driver|bazel test|bazel coverage|bazel_gate", body)
            if runs_bazel and job not in own:
                self.assertIn(RESTORE_USES, body,
                              f"job {job} restores no disk cache")
        self.assertGreaterEqual(len(restores(text)), 17)

    def test_a_disk_cache_saved_as_a_cache_is_over_the_quota(self):
        text = read(WORKFLOWS[0])
        at = text.index("      - name: Save the Bazel disk cache\n")
        bad = text[:at] + CACHE_SAVE + text[at:]
        self.assertIn("counts against the quota",
                      "\n".join(quota_problems(bad, read(PREPARE[0]))))

    def test_a_push_that_saves_more_artifacts_than_declared_is_rejected(self):
        # Each of full's shards at 4 GiB instead of 1.
        text = read(WORKFLOWS[0])
        self.assertIn("DCFS_SAVED_DISK_CACHE_GIB: 1", text)
        self.assertTrue(quota_problems(text.replace(
            "DCFS_SAVED_DISK_CACHE_GIB: 1", "DCFS_SAVED_DISK_CACHE_GIB: 4"),
            read(PREPARE[0])))


# The fixed caches live only if every push touches them (restores them)
# before any save: GitHub evicts the least recently accessed, across the keys
# of every push. Each job below runs on every push; the restore steps are
# looked up by the key prefix they restore.
TOUCHED_BY = {
    "kernels": ("bazel-repo-", "bazel-llvm-", "bazel-kernels-v1-"),
    "presubmit": ("bazel-repo-", "bazel-llvm-", "bazel-kernels-v1-"),
    "coverage": ("bazel-kernels-v1-", "bazel-clang-cov-v1-"),
    # Its cache is saved on a miss only, so every push's restore is what keeps
    # it from being the least recently accessed entry (42 minutes remote, hours
    # on a runner to rebuild).
    "static-analyzer": ("bazel-repo-", "bazel-llvm-", "bazel-analyzer-v1-"),
}


def untouched(text):
    out = []
    jobs = job_texts(text)
    for job, prefixes in TOUCHED_BY.items():
        restores = [s["body"] for s in steps(text)
                    if s["job"] == job
                    and (s["uses"] or "").startswith("actions/cache/restore@")]
        for prefix in prefixes:
            if not any(f"key: {prefix}" in body for body in restores):
                out.append(f"job {job} does not restore {prefix}")
        if job not in jobs:
            out.append(f"no job {job}")
    return out


def pushless_saves(text):
    """Disk-cache saves that a pull request would run: the restore reads, a
    save is of a push or a run of main (a pull request's ref is not)."""
    out = []
    for s in saves(text):
        cond = s["if"] or ""
        if ("github.event_name == 'push'" not in cond
                and "github.ref == 'refs/heads/main'" not in cond):
            out.append(f"job {s['job']}, step {s['name']!r}: runs on pull "
                       "requests, which must restore read-only")
    return out


def llvm_restores_of_one_key(text):
    """Restores of the extracted LLVM that a changed key leaves empty-handed.
    The key hashes MODULE.bazel whole, so a new dependency that LLVM does not
    use changes it (run 51916027541: 186 s to extract the same toolchain
    again). Bazel checks what it restores against the marker file, so an older
    entry is reused or fetched again, never wrong."""
    return [f"job {s['job']}: {s['name']}" for s in steps(text)
            if (s["uses"] or "").startswith("actions/cache/restore@")
            and "key: bazel-llvm-" in s["body"]
            and not re.search(r"restore-keys: \|\n +bazel-llvm-\n",
                              s["body"] + "\n")]


def reports_problems(text):
    """ci.yml's job `reports` alone runs the tools that make the badges and the
    time tables: each is C++, and built in every job it cost every job the
    build. It must wait for each job that uploads an input, or that input is
    silently left out, and must not have the write access of `badges`."""
    jobs = {j: code_lines(b) for j, b in job_texts(text).items()}
    reports = jobs.get("reports")
    if reports is None:
        return ["no job reports"]
    out = []
    needs = re.search(r"^    needs:\n((?:      - .*\n)*)", reports, re.M)
    waits = set(re.findall(r"- ([\w-]+)", needs.group(1))) if needs else set()
    for job, body in jobs.items():
        if job == "reports":
            continue
        if re.search(r"run //tools(/badges:badge_json|:ci_profile)", body):
            out.append(f"job {job} builds a report tool")
        if (re.search(r"name: (badge-input|bazel-profile)-", body)
                and job not in waits):
            out.append(f"reports does not wait for job {job}")
    if "contents: write" in reports:
        out.append("reports may write to the repository")
    if "bazel" in jobs["badges"]:
        out.append("job badges, which may write, runs Bazel")
    return out


class ReportsTest(unittest.TestCase):
    def test_one_read_only_job_makes_every_report(self):
        self.assertEqual(reports_problems(read(WORKFLOWS[0])), [])

    def test_a_broken_reports_job_is_rejected(self):
        text = read(WORKFLOWS[0])
        run = "        run: exec bazel run //tools:ci_profile -- x\n"
        for old, new, problem in (
                ("      - asan\n", "", "reports does not wait for job asan"),
                ("  asan:\n", "  asan:\n" + run,
                 "job asan builds a report tool"),
                ("  badges:\n", "  badges:\n        run: bazel info\n",
                 "job badges, which may write, runs Bazel"),
                ("  reports:\n", "  reports:\n      contents: write\n",
                 "reports may write to the repository"),
                ("  reports:\n", "  report:\n", "no job reports")):
            self.assertIn(old, text)
            self.assertEqual(reports_problems(text.replace(old, new, 1)),
                             [problem])


class LlvmRestoreTest(unittest.TestCase):
    def test_a_changed_key_restores_the_newest_older_toolchain(self):
        for path in WORKFLOWS:
            self.assertEqual(llvm_restores_of_one_key(read(path)), [], path)

    def test_a_restore_of_the_one_key_is_rejected(self):
        text = read(WORKFLOWS[0])
        lines = "          restore-keys: |\n            bazel-llvm-\n"
        self.assertIn(lines, text)
        self.assertEqual(
            len(llvm_restores_of_one_key(text.replace(lines, "", 1))), 1)


class FixedCachesTouchedTest(unittest.TestCase):
    def test_every_push_restores_each_fixed_cache(self):
        self.assertEqual(untouched(read(WORKFLOWS[0])), [])

    def test_a_job_that_stops_restoring_one_is_rejected(self):
        text = read(WORKFLOWS[0])
        self.assertTrue(untouched(text.replace(
            "key: bazel-llvm-", "key: bazel-llvmx-")))
        self.assertTrue(untouched(text.replace(
            "key: bazel-kernels-v1-", "key: bazel-kernels-v2-")))
        self.assertTrue(untouched(text.replace(
            "key: bazel-analyzer-v1-", "key: bazel-analyzerx-v1-")))

    def test_only_a_push_saves_a_disk_cache(self):
        self.assertEqual(pushless_saves(read(WORKFLOWS[0])), [])
        self.assertEqual(len([s for s in steps(read(WORKFLOWS[0]))
                              if s["name"] == "Save the Bazel disk cache"]),
                         4)

    def test_no_cache_save_runs_on_a_pull_request(self):
        # A pull request's entry is scoped to its ref, so main never restores
        # it, yet it counts against the shared quota, and it is saved just
        # when the request changes a key: the case that evicts main's caches.
        saving = [s for s in steps(read(WORKFLOWS[0]))
                  if (s["uses"] or "").startswith("actions/cache/save@")]
        self.assertGreater(len(saving), 20)
        self.assertEqual(
            [f"{s['job']}: {s['name']}" for s in saving
             if "github.event_name == 'push'" not in (s["if"] or "")], [])

    def test_a_save_that_a_pull_request_would_run_is_rejected(self):
        text = read(WORKFLOWS[0])
        at = text.index("name: Save the Bazel disk cache")
        text = text[:at] + text[at:].replace(
            " && github.event_name == 'push'", "", 1)
        self.assertTrue(pushless_saves(text))


# The static analyzer's library is 3,914 actions (42 minutes on the remote
# executors, a 224 MB binary): its targets carry this tag, no per-push job
# builds or tests them, and one job of their own does.
ANALYZER_TAG = "llvm_static_analyzer"
ANALYZER_CACHE = "~/.cache/bazel-analyzer-cache"


def analyzer_problems(text):
    out = []
    block = job_block(text, "static-analyzer")
    if block is None:
        return ["no job static-analyzer"]
    if re.search(r"^    needs:", block, re.M):
        out.append("the job waits for another: it needs no kernel")
    timeout = re.search(r"^    timeout-minutes: (\d+)$", block, re.M)
    # 42 minutes remote times the largest ratio of a runner to the remote
    # executors (4.4, formal/BUILD.bazel), 185 minutes.
    if not timeout or not 185 <= int(timeout.group(1)) <= 360:
        out.append("the timeout is not between the cold estimate (185 "
                   "minutes) and GitHub's limit (360)")
    job_steps = [s for s in steps(text) if s["job"] == "static-analyzer"]
    names = [s["name"] for s in job_steps]
    if not any("prepare.sh" in (s["run"] or "") for s in job_steps):
        out.append("the job does not run prepare.sh")
    restores = [s for s in job_steps
                if (s["uses"] or "").startswith("actions/cache/restore@")]
    for prefix in ("bazel-repo-", "bazel-llvm-"):
        if not any(f"key: {prefix}" in s["body"] for s in restores):
            out.append(f"the job does not restore {prefix}")
    own = [s for s in restores if ANALYZER_CACHE in s["body"]]
    if len(own) != 1:
        return out + ["the job has no restore of the analyzer's cache"]
    restore = own[0]
    key = re.search(r"^          key: (.*)$", restore["body"], re.M).group(1)
    if not key.startswith("bazel-analyzer-v1-${{ hashFiles("):
        out.append("the analyzer cache's key is not the versioned hash")
    # The extractor's files may not exist yet (hashFiles of a path with no
    # match is fine), so the key names the globs, not existing files.
    for pin in ("'MODULE.bazel'", "'MODULE.bazel.lock'", "'.bazelversion'",
                "'third_party/llvm/*.bazel'", "'tools/fuse_extract/*.bazel'",
                "'tools/fuse_extract/*.bzl'", "'third_party/linux/linux.bzl'",
                "'third_party/libcxx_msan/llvm_raw.BUILD'"):
        if pin not in key:
            out.append(f"the analyzer cache's key does not hash {pin}")
    keys = re.search(r"^          restore-keys: \|\n"
                     r"            (bazel-analyzer-v1-)\n", restore["body"],
                     re.M)
    if not keys:
        out.append("the analyzer restore has no restore-keys of its own "
                   "prefix bazel-analyzer-v1-: a key change would rebuild "
                   "everything")
    if "inputs.cold != true" not in (restore["if"] or ""):
        out.append("the analyzer restore ignores `cold`")
    saves_ = [s for s in job_steps
              if (s["uses"] or "").startswith("actions/cache/save@")
              and ANALYZER_CACHE in s["body"]]
    # A `--nobuild` step (the module of test/non_root_module) builds nothing.
    build = [s for s in job_steps if "bazel build" in run_text(s)
             and "--nobuild" not in run_text(s)]
    trims = [s for s in job_steps if "trim_disk_cache" in run_text(s)]
    starts = [s for s in job_steps if "date +%s" in run_text(s)]
    if len(trims) != 1 or len(starts) != 1:
        return out + ["the job has not one start record and one trim"]
    trim, start = trims[0], starts[0]
    if f"--older-than=${{{{ steps.{start['id']}.outputs.epoch }}}}" \
            not in run_text(trim) \
            or "$HOME/.cache/bazel-analyzer-cache" not in run_text(trim):
        out.append("the trim does not keep what the build used of the "
                   "analyzer's cache (--older-than=START)")
    for needle in ("github.event_name == 'push'",
                   "steps.analyzer.outputs.cache-hit != 'true'",
                   f"steps.{build[0]['id']}.outcome == 'success'"
                   if build else "x", "inputs.cold != true"):
        if needle not in (trim["if"] or ""):
            out.append(f"the analyzer trim lacks {needle}")
    if len(saves_) != 1 or len(build) != 1:
        return out + ["the job has not one build and one save of the "
                      "analyzer's cache"]
    save, build = saves_[0], build[0]
    if not (job_steps.index(restore) < job_steps.index(start)
            < job_steps.index(build) < job_steps.index(trim)
            < job_steps.index(save)):
        out.append("restore, start, build, trim and save are not in that "
                   "order")
    if f"steps.{trim['id']}.outcome == 'success'" not in (save["if"] or ""):
        out.append("the analyzer save does not wait for a successful trim")
    for needle in (f"--disk_cache=$HOME/.cache/bazel-analyzer-cache",
                   f"--build_tag_filters={ANALYZER_TAG}"):
        if needle not in build["body"]:
            out.append(f"the build lacks {needle}")
    if "cache-hit != 'true'" not in (build["if"] or ""):
        out.append("the build runs on a hit")
    for needle in ("github.event_name == 'push'",
                   "steps.analyzer.outputs.cache-hit != 'true'",
                   f"steps.{build['id']}.outcome == 'success'",
                   "inputs.cold != true"):
        if needle not in (save["if"] or ""):
            out.append(f"the analyzer save lacks {needle}")
    tests = [s for s in job_steps if "ci_test_driver" in run_text(s)]
    if len(tests) != 1 or f"--tag={ANALYZER_TAG}" not in run_text(tests[0]) \
            or "--disk_cache=$HOME/.cache/bazel-analyzer-cache" \
            not in run_text(tests[0]):
        out.append("the test step is not the driver on the tag with the "
                   "analyzer's disk cache")
    elif job_steps.index(tests[0]) < job_steps.index(save):
        out.append("the tests run before the cache is saved")
    # No other job names the tag or the cache: a per-push job that built the
    # analyzer would compile it from source on every run.
    for job, body in job_texts(text).items():
        if job not in ("static-analyzer", "coverage", "presubmit") and (
                ANALYZER_TAG in body or "bazel-analyzer" in body):
            out.append(f"job {job} names the analyzer's tag or cache")
    return out


class StaticAnalyzerTest(unittest.TestCase):
    def test_the_job_is_in_the_workflow_and_right(self):
        self.assertEqual(analyzer_problems(read(WORKFLOWS[0])), [])

    def test_a_missing_job_is_rejected(self):
        self.assertTrue(analyzer_problems("jobs:\n  fast:\n    steps:\n"))

    def mutated(self, old, new):
        text = read(WORKFLOWS[0])
        at = text.index("\n  static-analyzer:\n")
        self.assertIn(old, text[at:])
        return text[:at] + text[at:].replace(old, new, 1)

    def test_bad_jobs_are_rejected(self):
        for old, new in (
            ("    if: ${{ github.event_name != 'schedule' }}\n",
             "    needs: kernels\n"
             "    if: ${{ github.event_name != 'schedule' }}\n"),
            ("timeout-minutes: 300", "timeout-minutes: 120"),
            ("bazel-analyzer-v1-${{", "bazel-analyzer-v0-${{"),
            ("'third_party/llvm/*.bazel'", "'third_party/llvm/x'"),
            ("'tools/fuse_extract/*.bazel', ", ""),
            ("'tools/fuse_extract/*.bzl', ", ""),
            ("          restore-keys: |\n            bazel-analyzer-v1-\n", ""),
            ("          restore-keys: |\n            bazel-analyzer-v1-\n",
             "          restore-keys: |\n            bazel-disk-v2-\n"),
            ("--older-than=${{ steps.analyzerstart",
             "--x=${{ steps.analyzerstart"),
            (" && steps.analyzerbuild.outcome == 'success' && "
             "steps.analyzertrim.outcome == 'success' }}",
             " && steps.analyzerbuild.outcome == 'success' }}"),
            ("--build_tag_filters=llvm_static_analyzer", "--nobuild"),
            ("bazel build --nobuild", "bazel build"),
            ("steps.analyzer.outputs.cache-hit != 'true' && "
             "steps.analyzerbuild", "steps.analyzerbuild"),
            ("github.event_name == 'push' && steps.analyzer.outputs",
             "steps.analyzer.outputs"),
            ("--tag=llvm_static_analyzer --disk_cache", "--disk_cache"),
        ):
            self.assertTrue(analyzer_problems(self.mutated(old, new)), old)

    def test_a_per_push_job_that_names_the_tag_is_rejected(self):
        text = read(WORKFLOWS[0]).replace(
            "bazel run //tools:ci_test_driver -- --config=asan",
            "bazel run //tools:ci_test_driver -- --config=asan "
            "--tag=llvm_static_analyzer", 1)
        self.assertTrue(analyzer_problems(text))


# The 32 manual sibylfs_full shards (//test/qemu) hold exact divergence pins,
# so a weekly job runs them (//tools:unrun_exact_pins_test counts a manual test
# covered by a step that selects its tag): on the weekly cron only (or by
# hand), never per push, sharded by a matrix, restoring caches and saving none.
SIBYLFS_TAG = "sibylfs_full"


def sibylfs_problems(text):
    block = job_block(text, "sibylfs-weekly")
    if block is None:
        return ["no job sibylfs-weekly"]
    out = []
    cond = re.search(r"^    if: (.*)$", block, re.M)
    cond = cond.group(1) if cond else ""
    if f"github.event.schedule == '{WEEKLY_CRON}'" not in cond:
        out.append("the job does not test for the weekly cron")
    if "github.event_name == 'schedule'" in cond or "!=" in cond \
            or "push" in cond or "pull_request" in cond:
        out.append("the job's condition admits a run other than the weekly "
                   "cron and a dispatch")
    if not re.search(r"^      sibylfs:$", text, re.M):
        out.append("workflow_dispatch has no sibylfs input")
    elif "inputs.sibylfs" not in cond:
        out.append("the job ignores the sibylfs input")
    job_steps = [s for s in steps(text) if s["job"] == "sibylfs-weekly"]
    drivers = [s for s in job_steps if "ci_test_driver" in run_text(s)]
    if len(drivers) != 1 or f"--tag={SIBYLFS_TAG}" not in run_text(drivers[0]):
        out.append(f"the job has not one driver step on --tag={SIBYLFS_TAG}")
    elif "--include-manual" not in run_text(drivers[0]):
        out.append("the driver step leaves out --include-manual: the tag's "
                   "tests are manual, so the listing would be empty")
    elif "--shard=${{ matrix.shard }}/" not in run_text(drivers[0]):
        out.append("the driver step takes no matrix shard")
    if not re.search(r"^    timeout-minutes: (\d+)$", block, re.M) or int(
            re.search(r"^    timeout-minutes: (\d+)$", block, re.M).group(1)
    ) >= 360:
        out.append("the timeout is missing or not under GitHub's 360 minutes")
    for s in job_steps:
        if (s["uses"] or "").startswith(("actions/cache/save@",
                                         "actions/cache@")) or (
                s["uses"] == SAVE_USES):
            out.append(f"step {s['name']} saves a cache")
        if "trim_disk_cache" in run_text(s):
            out.append(f"step {s['name']} trims a cache it never saves")
    return out


class SibylfsWeeklyTest(unittest.TestCase):
    def test_the_job_is_weekly_sharded_by_tag_and_saves_nothing(self):
        self.assertEqual(sibylfs_problems(read(WORKFLOWS[0])), [])

    def test_a_missing_job_is_rejected(self):
        self.assertTrue(sibylfs_problems("jobs:\n  fast:\n    steps:\n"))

    def mutated(self, old, new):
        text = read(WORKFLOWS[0])
        at = text.index("\n  sibylfs-weekly:\n")
        self.assertIn(old, text[at:])
        return text[:at] + text[at:].replace(old, new, 1)

    def test_bad_jobs_are_rejected(self):
        for old, new in (
            (f"github.event.schedule == '{WEEKLY_CRON}'",
             "github.event_name == 'schedule'"),
            (f"github.event.schedule == '{WEEKLY_CRON}'",
             f"github.event.schedule != '{NIGHTLY_CRON}'"),
            ("--tag=sibylfs_full", "--sizes=enormous"),
            ("--include-manual ", ""),
            ("--shard=${{ matrix.shard }}/", "--shard=0/"),
            ("timeout-minutes: ", "timeout-minutes: 3"),
            ("      - name: Upload the Bazel profile\n",
             "      - name: Save\n"
             "        uses: actions/cache/save@x\n"
             "      - name: Upload the Bazel profile\n"),
        ):
            self.assertTrue(sibylfs_problems(self.mutated(old, new)), old)

    def test_no_other_job_names_the_tag(self):
        # A per-push job that named it would run 32 enormous guests a push.
        self.assertEqual([j for j, b in job_texts(read(WORKFLOWS[0])).items()
                          if SIBYLFS_TAG in b], ["sibylfs-weekly"])


# The history gate's named tree checks (kAfterExtra of history_gate_main.cc)
# are run by the `fast` job and not by the `history` job, which in CI's modes
# leaves them out (2026-12-22: they took 5690 s of its 5805 s). So the job
# that runs them must run all of them, on every push and pull request.
GATE_SOURCE = []  # set from the command line: gate_source=<path>
TOOLS_BUILD = []  # set from the command line: tools_build=<path>
DRIVER_SOURCE = []  # set from the command line: driver_source=<path>
# The tags the test driver leaves out of `--config=fast`'s run.
DRIVER_EXCLUDED_TAGS = ("manual", "xfstests", "llvm_static_analyzer")


def after_extra_labels(source):
    """The labels of kAfterExtra, read from the gate's source."""
    m = re.search(r"kAfterExtra\s*=\s*std::to_array<std::string_view>\(\s*\{"
                  r"(.*?)\}\);", source, re.S)
    return re.findall(r'"(//[^"]+)"', m.group(1)) if m else []


def driver_exclusions(source):
    """The labels of kWithoutKvmExcluded and kSanitizerWeeklyTests, which the
    test driver leaves out of some runs, read from its source."""
    out = {}
    for name in ("kWithoutKvmExcluded", "kSanitizerWeeklyTests"):
        m = re.search(r"constexpr std::string_view %s\[\] = \{(.*?)\};"
                      % name, source, re.S)
        out[name] = re.findall(r'"(//[^"]+)"', m.group(1)) if m else None
    return out


# A filter on which tests Bazel runs, on any line that applies to every run.
TEST_FILTER = re.compile(r"--(test_tag_filters|test_size_filters|"
                         r"test_timeout_filters|test_lang_filters)\b")


def bazelrc_filter_problems(bazelrc):
    out = []
    for line in bazelrc.splitlines():
        if re.match(r"(test|build|common)(:fast|:presubmit)?\s", line) and \
                TEST_FILTER.search(line) and \
                line not in ("test:fast --test_size_filters=small",
                             "test:presubmit --test_size_filters="
                             "small,medium"):
            out.append(f".bazelrc filters the tests of every run: {line}")
    return out


def rule_text(build, name):
    """The text of the rule of BUILD text `build` named `name`, or None."""
    m = re.search(r'^[a-z_]+\(\n(?:(?!^\)).*\n)*?    name = "%s",\n'
                  r'(?:(?!^\)).*\n)*^\)' % re.escape(name), build, re.M)
    return m.group(0) if m else None


def presubmit_problems(workflow, bazelrc, build, labels, driver=None):
    """Why `presubmit` would not run every label on a push and a pull
    request (it replaced the `fast` job, whose tests were its own)."""
    out = bazelrc_filter_problems(bazelrc)
    for name, left_out in (driver or {}).items():
        if left_out is None:
            out.append(f"{name} was not read from the test driver")
            continue
        for label in labels:
            if label in left_out:
                out.append(f"{label} is in {name}, which the driver leaves "
                           "out of some runs")
    if not labels:
        out.append("no label of kAfterExtra was read")
    job_conditions(workflow)  # fills job_conditions.all
    presubmit = job_conditions.all.get("presubmit")
    kernels = job_conditions.all.get("kernels")
    if not presubmit or not kernels:
        return ["no presubmit or kernels job"]
    for event in ("push", "pull_request"):
        for result in ("success", "failure"):
            kernels_runs = runs(kernels["if"], "skipped", event)
            if not kernels_runs or not runs(presubmit["if"], result, event):
                out.append(f"presubmit does not run on {event} "
                           f"(kernels {result})")
    block = job_block(workflow, "presubmit") or ""
    runs_ = re.findall(r"^        run: (.*)$", block, re.M)
    want = ("exec python3 -I tools/agents/bazel_gate.py bazel run "
            "//tools:ci_test_driver -- --config=presubmit "
            "--sizes=small,medium --shard=${{ matrix.shard }}/3")
    if want not in runs_:
        out.append("presubmit has no unfiltered `ci_test_driver -- "
                   "--config=presubmit --sizes=small,medium --shard=I/3` step")
    if not re.search(r"^        shard: \[0, 1, 2\]$", block, re.M):
        out.append("presubmit's matrix is not the three shards 0, 1, 2")
    flags = re.findall(r"^test:presubmit (.*)$", bazelrc, re.M)
    if flags != ["--test_size_filters=small,medium"]:
        out.append(f"--config=presubmit is {flags}, not small and medium")
    for label in labels:
        package, name = label[2:].split(":")
        if package != "tools":
            out.append(f"{label} is not in //tools")
            continue
        rule = rule_text(build, name)
        if rule is None:
            out.append(f"no rule for {label}")
            continue
        if not re.search(r'^    size = "(small|medium)",$', rule, re.M):
            out.append(f"{label} is not small or medium, which presubmit "
                       "needs")
        for tag in DRIVER_EXCLUDED_TAGS:
            if re.search(r'"%s"' % tag, rule):
                out.append(f"{label} is tagged {tag}, which the driver "
                           "leaves out")
    return out


class PresubmitRunsTheTreeChecksTest(unittest.TestCase):
    def setUp(self):
        self.workflow = read(WORKFLOWS[0])
        self.bazelrc = read(BAZELRC[0])
        self.build = read(TOOLS_BUILD[0])
        self.labels = after_extra_labels(read(GATE_SOURCE[0]))
        self.driver = driver_exclusions(read(DRIVER_SOURCE[0]))

    def problems(self, **changes):
        args = dict(workflow=self.workflow, bazelrc=self.bazelrc,
                    build=self.build, labels=self.labels,
                    driver=self.driver)
        args.update(changes)
        return presubmit_problems(**args)

    def test_the_labels_are_read_from_the_gate(self):
        self.assertGreaterEqual(len(self.labels), 8)
        self.assertIn("//tools:repo_shape_test", self.labels)

    def test_presubmit_runs_every_tree_check_on_push_and_pull_request(self):
        self.assertEqual(self.problems(), [])

    def test_presubmit_restricted_to_schedule_is_rejected(self):
        broken = re.sub(
            r"(^  presubmit:\n(?:.*\n)*?    if: )[^\n]*",
            r"\1${{ github.event_name == 'schedule' }}", self.workflow,
            count=1, flags=re.M)
        self.assertNotEqual(broken, self.workflow)
        self.assertTrue(self.problems(workflow=broken))

    def test_a_filtered_presubmit_step_is_rejected(self):
        broken = self.workflow.replace("--sizes=small,medium --shard=${{ "
                                       "matrix.shard }}/3\n",
                                       "--sizes=small,medium --shard=${{ "
                                       "matrix.shard }}/3 --tag=x\n", 1)
        self.assertNotEqual(broken, self.workflow)
        self.assertTrue(self.problems(workflow=broken))

    def test_a_tree_check_fast_would_not_run_is_rejected(self):
        for extra in ("//tools:ci_disk_cache_test_nonexistent",
                      "//third_party/x:y"):
            self.assertTrue(self.problems(labels=self.labels + [extra]))
        large = self.build.replace(
            'name = "totw_citations_test",\n    size = "small",',
            'name = "totw_citations_test",\n    size = "large",', 1)
        self.assertNotEqual(large, self.build)
        self.assertTrue(self.problems(build=large))
        manual = self.build.replace(
            'name = "gpl_link_test",\n    size = "small",\n    timeout',
            'name = "gpl_link_test",\n    size = "small",\n    tags = '
            '["manual"],\n    timeout', 1)
        self.assertNotEqual(manual, self.build)
        self.assertTrue(self.problems(build=manual))

    def test_the_driver_lists_are_read(self):
        for name, left_out in self.driver.items():
            self.assertTrue(left_out, name)

    def test_a_label_the_driver_leaves_out_is_rejected(self):
        for name in self.driver:
            driver = dict(self.driver)
            driver[name] = driver[name] + [self.labels[0]]
            self.assertTrue(self.problems(driver=driver), name)

    def test_a_filter_on_a_plain_line_of_bazelrc_is_rejected(self):
        for line in ("test --test_tag_filters=-x", "build --test_size_filters="
                     "small", "common --test_timeout_filters=short",
                     "test --test_lang_filters=py"):
            self.assertTrue(self.problems(bazelrc=self.bazelrc + line + "\n"),
                            line)

    def test_a_tag_filter_in_fast_config_is_rejected(self):
        self.assertTrue(self.problems(
            bazelrc=self.bazelrc + "test:fast --test_tag_filters=-x\n"))


# The LLVM release archive (1.94 GB, the sha256 `llvm_distribution` pins in
# MODULE.bazel) is incompressible and more than half of the repository cache
# (3,679 MB of bazel-repo-*, 2026-12-22); the jobs restore the extracted
# repository (bazel-llvm-*) and never ask for it, so a push drops it before
# the save. Caches cannot be overwritten, so the smaller one has a key prefix
# of its own, and its restore-keys do not bring the old one back.
# The shape of MODULE.bazel's llvm_distribution call that the drop step's sed
# reads (tools/cache_trust_allow.txt only shrinks, so the test is not handed
# MODULE.bazel; the step itself fails when the pin has another shape).
MODULE_SHAPE = (
    'llvm_distribution(\n    name = "dcfs_llvm",\n    llvm_major_version = '
    '"22",\n    runtime_debs = {\n        "https://x/y.deb": [\n'
    '            "' + "3" * 64 + '",\n            "lib",\n        ],\n'
    '    },\n    sha256 = "' + "d" * 64 + '",\n    url = "https://x/'
    'LLVM-22.1.8-Linux-X64.tar.xz",\n)\n')
REPO_KEY = re.compile(
    r"key: bazel-repo-(v\d+-)?\$\{\{ hashFiles\('MODULE\.bazel\.lock'\) \}\}")
# Jobs and workflows that restore bazel-repo- and not bazel-llvm-, each with
# its reason: they build in output bases of their own, or need no toolchain.
NO_LLVM_RESTORE = {
    "reproducible": "two builds in output bases of their own",
}


def drop_command(step):
    """The shell command of a drop step, or None."""
    return run_text(step) if "content_addressable" in run_text(step) else None


def repo_cache_problems(text, saving=True):
    """`saving`: the workflow saves the repository cache (ci.yml; mutation.yml
    only restores it)."""
    out = []
    all_steps = steps(text)
    saves_ = [s for s in all_steps if s["name"] == "Save the repository cache"]
    if saving and not saves_:
        out.append("no save of the repository cache")
    for save in saves_:
        before = all_steps[all_steps.index(save) - 1]
        cmd = drop_command(before)
        if cmd is None:
            out.append(f"job {save['job']}: the step before the repository "
                       "cache's save does not drop the LLVM archive")
            continue
        if not before["id"]:
            out.append(f"job {save['job']}: the drop has no id")
        elif save["if"] != before["if"].replace(
                " }}", f" && steps.{before['id']}.outcome == 'success' }}}}"):
            out.append(f"job {save['job']}: the save's `if` is not the "
                       "drop's and its success: a failed drop would save "
                       "the big cache under a key that cannot be replaced")
        if "$HOME/.cache/bazel-repo-cache/content_addressable/sha256/" \
                not in cmd or "MODULE.bazel" not in cmd \
                or "sha256" not in cmd or "/file" not in cmd \
                or '"${#hash}" = 64' not in cmd:
            out.append(f"job {save['job']}: the drop does not remove the "
                       "pinned archive of the repository cache by its hash "
                       "read from MODULE.bazel")
        if "df0e1ecf" in cmd:
            out.append(f"job {save['job']}: the drop copies the hash")
    for job, body in job_texts(text).items():
        if "path: ~/.cache/bazel-repo-cache" in body \
                and "restore@" in body and "key: bazel-llvm-" not in body \
                and job not in NO_LLVM_RESTORE:
            out.append(f"job {job} restores bazel-repo- and not bazel-llvm-")
    for m in re.finditer(r"^( *)key: (bazel-repo-.*)$", text, re.M):
        if not REPO_KEY.search(m.group(0)) or "bazel-repo-v2-" not in m.group(0):
            out.append(f"repository cache key {m.group(2)} is not the v2 one")
    for m in re.finditer(r"restore-keys: \|\n((?: +bazel-repo-.*\n)+)", text):
        if "bazel-repo-v2-" not in m.group(1) \
                or m.group(1).count("bazel-repo-") != 1:
            out.append("a restore-keys of bazel-repo- brings the old, "
                       "bigger cache back")
    return out


class RepoCacheTest(unittest.TestCase):
    def test_the_archive_is_dropped_and_the_key_is_new(self):
        for workflow in WORKFLOWS:
            self.assertEqual(
                repo_cache_problems(read(workflow),
                                    saving=workflow.endswith("ci.yml")), [],
                workflow)

    def drop_step(self):
        """The one text of the drop steps: every job's is the same, so a run
        of it stands for them all."""
        texts = {run_text(step) for step in steps(read(WORKFLOWS[0]))
                 if drop_command(step)}
        self.assertEqual(len(texts), 1, texts)
        return texts.pop().split("\n", 1)[1]  # past the `|`

    def run_drop(self, module_text, names, script=None):
        """Run the drop step's own `run` text over a MODULE.bazel and a
        repository cache holding the files `names`; returns the exit status
        and what is left."""
        with tempfile.TemporaryDirectory() as home:
            with open(os.path.join(home, "MODULE.bazel"), "w") as f:
                f.write(module_text)
            top = os.path.join(home, ".cache/bazel-repo-cache/"
                               "content_addressable/sha256")
            for name in names:
                os.makedirs(os.path.join(top, name))
                with open(os.path.join(top, name, "file"), "w") as f:
                    f.write("x")
            done = subprocess.run(
                ["bash", "-e", "-c", script or self.drop_step()], cwd=home,
                env={"HOME": home, "PATH": os.environ["PATH"]},
                capture_output=True, text=True, check=False)
            return done.returncode, sorted(
                n for n in os.listdir(top)
                if os.path.exists(os.path.join(top, n, "file")))

    def test_the_step_removes_the_pinned_archive_and_nothing_else(self):
        pinned, other = "d" * 64, "e" * 64
        self.assertEqual(self.run_drop(MODULE_SHAPE, [pinned, other]),
                         (0, [other]))

    def test_the_step_fails_and_removes_nothing_without_a_pin(self):
        pinned, other = "d" * 64, "e" * 64
        bad = MODULE_SHAPE.replace(f'    sha256 = "{pinned}",\n', "")
        status, left = self.run_drop(bad, [pinned, other])
        self.assertNotEqual(status, 0)
        self.assertEqual(left, sorted([pinned, other]))

    def test_a_broken_pattern_is_caught_by_the_run(self):
        pinned, other = "d" * 64, "e" * 64
        broken = self.drop_step().replace("sha256 = ", "sha257 = ")
        self.assertNotEqual(broken, self.drop_step())
        status, left = self.run_drop(MODULE_SHAPE, [pinned, other], broken)
        self.assertNotEqual(status, 0)
        self.assertEqual(left, sorted([pinned, other]))

    def test_a_save_that_ignores_a_failed_drop_is_rejected(self):
        text = read(WORKFLOWS[0]).replace(
            " && steps.repodrop.outcome == 'success'", "", 1)
        self.assertTrue(repo_cache_problems(text))

    def test_a_save_without_the_drop_is_rejected(self):
        text = read(WORKFLOWS[0])
        at = text.index("      - name: Leave the LLVM release archive out")
        end = text.index("      - name: Save the repository cache", at)
        self.assertTrue(repo_cache_problems(text[:at] + text[end:]))

    def test_the_old_key_and_a_job_without_the_llvm_restore_are_rejected(self):
        text = read(WORKFLOWS[0])
        self.assertTrue(repo_cache_problems(
            text.replace("bazel-repo-v2-${{", "bazel-repo-${{", 1)))
        self.assertTrue(repo_cache_problems(
            text.replace("            bazel-repo-v2-\n",
                         "            bazel-repo-\n", 1)))
        self.assertTrue(repo_cache_problems(
            text.replace("key: bazel-llvm-", "key: bazel-llvmx-")))


# The kernel variants of the guest tests (test/qemu/kernel_variants.bzl): every
# one is manual and tagged with its kernel, since development runs on 6.18 alone
# and CI finds what another kernel breaks (russ, 2026-12-22). A nightly job
# names each kernel's tag, and a job of every push the tag of the small set
# chosen for it (//tools:manual_tests_accounted_test and
# //tools:unrun_exact_pins_test read a literal `--tag=` of a step's `run:`; a
# matrix expression in the tag would not count), restoring caches and saving
# none. At most two of the nightly jobs at once: the mutation shards take up to
# 12 of the account's 20.
KERNEL_TAGS = ("dcfs-kernel-6-12", "dcfs-kernel-7-3")
KERNELS_MAX_PARALLEL = 2


def kernels_problems(text):
    block = job_block(text, "kernels-nightly")
    if block is None:
        return ["no job kernels-nightly"]
    out = []
    cond = re.search(r"^    if: (.*)$", block, re.M)
    cond = cond.group(1) if cond else ""
    if f"github.event.schedule == '{NIGHTLY_CRON}'" not in cond:
        out.append("the job does not test for the nightly cron")
    if "github.event_name == 'schedule'" in cond or "!=" in cond \
            or "push" in cond or "pull_request" in cond:
        out.append("the job's condition admits a run other than the nightly "
                   "cron and a dispatch")
    if not re.search(r"^      kernels:$", text, re.M):
        out.append("workflow_dispatch has no kernels input")
    elif "inputs.kernels" not in cond:
        out.append("the job ignores the kernels input")
    job_steps = [s for s in steps(text) if s["job"] == "kernels-nightly"]
    drivers = [s for s in job_steps if "ci_test_driver" in run_text(s)]
    for tag in KERNEL_TAGS:
        mine = [s for s in drivers if f"--tag={tag} " in run_text(s) + " "]
        if len(mine) != 1:
            out.append(f"the job has not one driver step on --tag={tag}")
            continue
        run = run_text(mine[0])
        if "--include-manual" not in run:
            out.append(f"the step of {tag} leaves out --include-manual")
        if not re.search(r"--shard=\$\{\{ matrix\.shard \}\}/\d+", run):
            out.append(f"the step of {tag} takes no matrix shard")
        if "--local_test_jobs=4" not in run:
            out.append(f"the step of {tag} does not run 4 guests at a time")
        want = tag.replace("dcfs-kernel-", "")
        if f"matrix.kernel == '{want}'" not in (mine[0]["if"] or ""):
            out.append(f"the step of {tag} does not run on its kernel's legs")
    if len(drivers) != len(KERNEL_TAGS):
        out.append("the job has a driver step that is not a kernel's")
    # The shards are held for every job, by ShardsTest.
    kernels = [t.replace("dcfs-kernel-", "") for t in KERNEL_TAGS]
    listed = re.search(r"^        kernel: \[(.*)\]\s*$", block, re.M)
    if not listed or re.findall(r"'([^']*)'", listed.group(1)) != kernels:
        out.append(f"the job's kernels are not {kernels}")
    par = re.search(r"^      max-parallel: (\d+)$", block, re.M)
    if not par or int(par.group(1)) > KERNELS_MAX_PARALLEL:
        out.append(f"the job has no max-parallel of {KERNELS_MAX_PARALLEL} "
                   "or fewer")
    limit = re.search(r"^    timeout-minutes: (\d+)$", block, re.M)
    if not limit or int(limit.group(1)) >= 360:
        out.append("the timeout is missing or not under GitHub's 360 minutes")
    for s in job_steps:
        if (s["uses"] or "").startswith(("actions/cache/save@",
                                         "actions/cache@")) or (
                s["uses"] == SAVE_USES):
            out.append(f"step {s['name']} saves a cache")
        if "trim_disk_cache" in run_text(s):
            out.append(f"step {s['name']} trims a cache it never saves")
    for job, body in job_texts(text).items():
        if job != "kernels-nightly" and any(t in body for t in KERNEL_TAGS):
            out.append(f"job {job} names a kernel tag")
    return out


class KernelsNightlyTest(unittest.TestCase):
    def test_the_job_is_nightly_literal_in_its_tags_and_saves_nothing(self):
        self.assertEqual(kernels_problems(read(WORKFLOWS[0])), [])

    def test_a_missing_job_is_rejected(self):
        self.assertTrue(kernels_problems("jobs:\n  fast:\n    steps:\n"))

    def mutated(self, old, new):
        text = read(WORKFLOWS[0])
        at = text.index("\n  kernels-nightly:\n")
        self.assertIn(old, text[at:])
        return text[:at] + text[at:].replace(old, new, 1)

    def test_bad_jobs_are_rejected(self):
        for old, new in (
            (f"github.event.schedule == '{NIGHTLY_CRON}'",
             "github.event_name == 'schedule'"),
            ("--tag=dcfs-kernel-6-12 ", "--tag=dcfs-kernel-${{ matrix.kernel }} "),
            ("--tag=dcfs-kernel-7-3 ", "--tag=dcfs-kernel-6-12 "),
            ("--include-manual", "--sizes=small"),
            ("--local_test_jobs=4", "--local_test_jobs=1"),
            ("--shard=${{ matrix.shard }}/", "--shard=0/"),
            ("max-parallel: 2", "max-parallel: 4"),
            ("timeout-minutes: ", "timeout-minutes: 3"),
            ("matrix.kernel == '7-3'", "matrix.kernel == '6-12'"),
            ("kernel: ['6-12', '7-3']", "kernel: ['6-12']"),
            ("      - name: Upload the Bazel profile\n",
             "      - name: Save\n"
             "        uses: actions/cache/save@x\n"
             "      - name: Upload the Bazel profile\n"),
        ):
            self.assertTrue(kernels_problems(self.mutated(old, new)), old)

    def test_no_other_job_names_a_kernel_tag(self):
        # A per-push job that named one would run 350 guests a push.
        named = [j for j, b in job_texts(read(WORKFLOWS[0])).items()
                 if any(t in b for t in KERNEL_TAGS)]
        self.assertEqual(named, ["kernels-nightly"])


def shard_problems(text):
    """A job that deals its tests over a matrix runs every shard: the shards
    of its matrix are 0 to N-1 for the /N of each of its driver runs. Else a
    part of the tests is run by nothing, and every job is green."""
    out = []
    for job, block in job_texts(text).items():
        counts = {int(n) for n in re.findall(
            r"--shard=\$\{\{ matrix\.shard \}\}/(\d+)", block)}
        if not counts:
            if "--shard=${{ matrix.shard }}/" in block:
                out.append(f"job {job} has a shard count that is no number")
            continue
        if len(counts) > 1:
            out.append(f"job {job} deals over {sorted(counts)} shards at once")
            continue
        want = list(range(counts.pop()))
        if re.search(r"^        exclude:", block, re.M):
            out.append(f"job {job} excludes legs of its matrix")
        listed = re.search(r"^        shard: \[([\d, ]*)\]\s*$", block, re.M)
        if listed:
            dealt = {job: [int(n) for n in
                           re.findall(r"\d+", listed.group(1))]}
        else:  # one `{suite: S, shard: I, ...}` a leg
            dealt = {}
            for leg in re.findall(r"^          - \{(.*)\}", block, re.M):
                suite = re.search(r"suite: ([\w-]+)", leg)
                shard = re.search(r"shard: (\d+)", leg)
                if suite and shard:
                    dealt.setdefault(suite.group(1), []).append(
                        int(shard.group(1)))
        if not dealt:
            out.append(f"job {job} has no shard matrix this check can read")
        for name, shards in dealt.items():
            if sorted(shards) != want:
                out.append(f"job {job} runs shards {shards} of {name}, not "
                           f"{want}")
    return out


class ShardsTest(unittest.TestCase):
    def test_every_sharded_job_runs_every_shard(self):
        for path in WORKFLOWS:
            self.assertEqual(shard_problems(read(path)), [], path)

    def test_the_sharded_jobs_are_seen(self):
        text = read(WORKFLOWS[0])
        seen = {j for j, b in job_texts(text).items()
                if "--shard=${{ matrix.shard }}/" in b}
        self.assertLessEqual({"presubmit", "full", "asan", "ubsan", "msan",
                              "noisy", "sibylfs-weekly", "kernels-nightly"},
                             seen)

    def test_a_missing_shard_is_rejected_in_every_job(self):
        text = read(WORKFLOWS[0])
        jobs = [j for j, b in job_texts(text).items()
                if "--shard=${{ matrix.shard }}/" in b]
        for job in jobs:
            at = text.index(f"\n  {job}:\n")
            for pattern, new in ((r"/(\d)( |\n)", r"/9\2"),
                                 (r"shard: \[0, ", "shard: ["),
                                 (r"shard: 0", "shard: 1")):
                tail = re.sub(pattern if pattern[0] != "/" else
                              r"(matrix\.shard \}\})/\d( |\n)",
                              new if pattern[0] != "/" else r"\1/9\2",
                              text[at:], count=1)
                bad = text[:at] + tail
                if job_texts(bad)[job] == job_texts(text)[job]:
                    continue  # the other form of matrix
                with self.subTest(job=job, new=new):
                    self.assertTrue(shard_problems(bad))


PUSH_KERNEL_TAG = "dcfs-kernel-push"


def kernels_push_problems(text):
    job_steps = [s for s in steps(text) if s["job"] == "kernels-push"]
    if not job_steps:
        return ["no job kernels-push"]
    out = []
    # job_conditions holds the condition of every job that waits for the
    # kernels to the one that runs it on each push (AfterKernelsTest).
    if "kernels-push" not in job_conditions(text):
        out.append("the job does not wait for the kernels job")
    drivers = [run_text(s) for s in job_steps if "ci_test_driver" in
               run_text(s)]
    if len(drivers) != 1:
        out.append("the job has not one driver step")
    for run in drivers:
        for word in (f"--tag={PUSH_KERNEL_TAG}", "--include-manual",
                     "--local_test_jobs=4"):
            if word not in run.split():
                out.append(f"the driver step lacks {word}")
        if "--shard" in run:
            out.append("the driver step runs a part of the set")
    if "continue-on-error" in (job_block(text, "kernels-push") or ""):
        out.append("a red kernel would not fail the push")
    for s in job_steps:
        if (s["uses"] or "").startswith(("actions/cache/save@",
                                         "actions/cache@")) or (
                s["uses"] == SAVE_USES):
            out.append(f"step {s['name']} saves a cache")
    return out


class KernelsPushTest(unittest.TestCase):
    def test_every_push_runs_the_whole_push_set(self):
        self.assertEqual(kernels_push_problems(read(WORKFLOWS[0])), [])

    def test_bad_jobs_are_rejected(self):
        text = read(WORKFLOWS[0])
        at = text.index("\n  kernels-push:\n")
        for old, new in (
            ("\n  kernels-push:\n", "\n  kernels-other:\n"),
            ("    needs: kernels\n", ""),
            ("--tag=dcfs-kernel-push ", "--tag=dcfs-kernel-6-12 "),
            (" --include-manual", ""),
            ("--local_test_jobs=4", "--local_test_jobs=4 --shard=0/2"),
            ("    timeout-minutes:",
             "    continue-on-error: true\n    timeout-minutes:"),
        ):
            self.assertIn(old, text[at:])
            bad = text[:at] + text[at:].replace(old, new, 1)
            self.assertTrue(kernels_push_problems(bad), old)


# A step that is only this command has the driver's exit status. The driver
# adds --keep_going to its `bazel test` (ci_test_driver_test).
TEST_DRIVER = ("exec python3 -I tools/agents/bazel_gate.py bazel run "
               "//tools:ci_test_driver -- ")


def runs_the_driver(run, targets):
    """The step is one command, the driver on the targets."""
    return (run.strip().startswith(TEST_DRIVER + "--targets=" + targets)
            and not re.search(r"[|;&\n]", run.strip()))


def manual_nightly_problems(text):
    """The manual guest tests that run nowhere else run every night, in the
    plain build and under each sanitizer (row F2015)."""
    block = job_block(text, "manual-nightly")
    if block is None:
        return ["no job manual-nightly"]
    out = []
    if "\n        build: [plain, asan, ubsan, msan]\n" not in block:
        out.append("the job's matrix is not plain, asan, ubsan and msan")
    if "matrix.build != 'plain' && format('--config={0}', matrix.build)" not in (
            block):
        out.append("BUILD_CONFIG does not name the build's config")
    runs = [run_text(s) for s in steps(text) if s["job"] == "manual-nightly"]
    tests = [r for r in runs if "//test/qemu:daily_manual_tests" in r]
    if len(tests) != 1:
        out.append("the job has not one step that runs the daily suite")
    for run in tests:
        if not runs_the_driver(run, "//test/qemu:daily_manual_tests "
                               "$BUILD_CONFIG "):
            out.append("the test step is not the driver on the daily suite")
    return out


class ManualNightlyTest(unittest.TestCase):

    def test_the_workflow_runs_the_daily_suite_every_night(self):
        self.assertEqual(manual_nightly_problems(read(WORKFLOWS[0])), [])

    def test_bad_jobs_are_rejected(self):
        text = read(WORKFLOWS[0])
        at = text.index("\n  manual-nightly:\n")
        for old, new in (
            ("\n  manual-nightly:\n", "\n  manual-other:\n"),
            ("build: [plain, asan, ubsan, msan]",
             "build: [plain, asan, ubsan]"),
            ("format('--config={0}', matrix.build)", "''"),
            ("//test/qemu:daily_manual_tests", "//test/qemu:postsubmit_tests"),
            ("exec python3", "true || exec python3"),
            ("--local_test_jobs=4 --test_output=errors",
             "--local_test_jobs=4 --test_output=errors || true"),
            ("daily_manual_tests $BUILD_CONFIG", "daily_manual_tests")):
            with self.subTest(old=old):
                self.assertIn(old, text[at:])
                bad = text[:at] + text[at:].replace(old, new, 1)
                self.assertNotEqual(manual_nightly_problems(bad), [])


def formal_nightly_problems(text):
    """The models that run nowhere else run every night (row F2015): all of the
    daily suite, the ones it leaves out of its `bazel test` by `bazel run`."""
    block = job_block(text, "formal-nightly")
    if block is None:
        return ["no job formal-nightly"]
    out = []
    matrix = re.search(r"^        models:\n((?:          - \S+\n)+)", block,
                       re.M)
    models = re.findall(r"- (\S+)", matrix.group(1)) if matrix else []
    if "others" not in models:
        out.append("the job's matrix lacks `others`")
    job_steps = [s for s in steps(text) if s["job"] == "formal-nightly"]
    tests = [s for s in job_steps
             if "//formal:daily_manual_tests" in run_text(s)]
    if len(tests) != 1:
        out.append("the job has not one step that runs the daily suite")
    for step in tests:
        run = run_text(step)
        left_out = re.findall(r"(?<=,)-//formal:([^\s,]+)", run)
        if sorted(left_out) != sorted(m for m in models if m != "others"):
            out.append("a model the suite leaves out is not in the matrix")
        if not runs_the_driver(run, "//formal:daily_manual_tests,"):
            out.append("the test step is not the driver on the daily suite")
        if "if: ${{ matrix.models == 'others' }}\n" not in step["body"]:
            out.append("the daily suite does not run for `others`")
    alone = [s for s in job_steps
             if re.fullmatch(r"exec python3 -I tools/agents/bazel_gate\.py "
                             r"bazel run --profile=\S+( --\S+)* "
                             r"//formal:\$MODELS", run_text(s).strip())]
    if len(alone) != 1:
        out.append("the job has not one step that runs a model by itself")
    for step in alone:
        if "if: ${{ matrix.models != 'others' }}\n" not in step["body"]:
            out.append("the models left out do not run by themselves")
    return out


class FormalNightlyTest(unittest.TestCase):

    def test_the_workflow_runs_the_daily_models_every_night(self):
        self.assertEqual(formal_nightly_problems(read(WORKFLOWS[0])), [])

    def test_bad_jobs_are_rejected(self):
        text = read(WORKFLOWS[0])
        at = text.index("\n  formal-nightly:\n")
        for old, new in (
            ("\n  formal-nightly:\n", "\n  formal-other:\n"),
            ("          - others\n", ""),
            ("          - atime_view_epoch_w16_test\n", ""),
            ("--targets=//formal:daily_manual_tests",
             "--targets=//formal:every_test"),
            (",-//formal:atime_view_unfolded_w16_test", ""),
            ("//formal:$MODELS", "//formal:$OTHER"),
            ("//formal:$MODELS", "//formal:$MODELS || true"),
            ("matrix.models != 'others'", "matrix.models == 'none'"),
            ("matrix.models == 'others'", "matrix.models == 'none'"),
            ("exec python3 -I tools/agents/bazel_gate.py bazel run //tools",
             "true || python3 -I tools/agents/bazel_gate.py bazel run //tools"
             )):
            with self.subTest(old=old):
                self.assertIn(old, text[at:])
                bad = text[:at] + text[at:].replace(old, new, 1)
                self.assertNotEqual(formal_nightly_problems(bad), [])


def kernels_sanitizers_problems(text):
    """The push set runs under both sanitizers every night: the only run of
    dcfs under them on a kernel other than 6.18."""
    block = job_block(text, "kernels-sanitizers-nightly")
    if block is None:
        return ["no job kernels-sanitizers-nightly"]
    out = []
    if not re.search(r"^        config: \[asan, ubsan\]\s*$", block, re.M):
        out.append("the job's matrix is not asan and ubsan")
    job_steps = [s for s in steps(text)
                 if s["job"] == "kernels-sanitizers-nightly"]
    drivers = [run_text(s) for s in job_steps
               if "ci_test_driver" in run_text(s)]
    if len(drivers) != 1:
        out.append("the job has not one driver step")
    for run in drivers:
        for word in ("--config=${{ matrix.config }}",
                     f"--tag={PUSH_KERNEL_TAG}", "--include-manual"):
            if word not in run:
                out.append(f"the driver step lacks {word}")
        if "--shard" in run:
            out.append("the driver step runs a part of the set")
    if "continue-on-error" in block:
        out.append("a red sanitizer would not fail the run")
    for s in job_steps:
        if (s["uses"] or "").startswith(("actions/cache/save@",
                                         "actions/cache@")) or (
                s["uses"] == SAVE_USES):
            out.append(f"step {s['name']} saves a cache")
    return out


class KernelsSanitizersTest(unittest.TestCase):
    def test_the_push_set_runs_under_both_sanitizers_nightly(self):
        self.assertEqual(kernels_sanitizers_problems(read(WORKFLOWS[0])), [])

    def test_bad_jobs_are_rejected(self):
        text = read(WORKFLOWS[0])
        at = text.index("\n  kernels-sanitizers-nightly:\n")
        for old, new in (
            ("\n  kernels-sanitizers-nightly:\n", "\n  kernels-other:\n"),
            ("config: [asan, ubsan]", "config: [asan]"),
            ("--config=${{ matrix.config }} --tag=", "--tag="),
            ("--tag=dcfs-kernel-push", "--weekly"),
            (" --include-manual", ""),
            ("--include-manual", "--include-manual --shard=0/2"),
            ("    timeout-minutes:",
             "    continue-on-error: true\n    timeout-minutes:"),
        ):
            self.assertIn(old, text[at:])
            bad = text[:at] + text[at:].replace(old, new, 1)
            self.assertTrue(kernels_sanitizers_problems(bad), old)


# `fast`'s guard against a host Android SDK runs `bazel build --nobuild`, which
# fetches every repository of the module graph: 3.7 and 5.1 minutes in the
# last two runs, before the caches that hold those downloads were restored.
# It still tests what its comment says after them: the android repository
# rules write nothing into the repository cache (it holds downloads), the
# restores bring back the disk cache and the extracted LLVM only, and the
# runner's output base is empty, so the rules run with ANDROID_HOME empty.
GUARD = "Guard against a host Android SDK"


def guard_order_problems(text):
    job_steps = [s for s in steps(text) if s["job"] == "presubmit"]
    names = [s["name"] for s in job_steps]
    if GUARD not in names:
        return ["no guard step in fast"]
    at = names.index(GUARD)
    out = []
    for before in ("Restore the repository cache",
                   "Restore the extracted LLVM toolchain",
                   "Restore the Bazel disk cache"):
        if before not in names or names.index(before) > at:
            out.append(f"the guard runs before `{before}`")
    guard = job_steps[at]
    if "ANDROID_HOME=" not in run_text(guard) or \
            "bazel build --nobuild" not in run_text(guard):
        out.append("the guard no longer runs a bazel build --nobuild with "
                   "ANDROID_HOME set to an empty directory")
    return out


class AndroidGuardOrderTest(unittest.TestCase):
    def test_the_guard_runs_after_the_restores_it_downloads_for(self):
        self.assertEqual(guard_order_problems(read(WORKFLOWS[0])), [])

    def test_a_guard_before_the_restores_is_rejected(self):
        text = read(WORKFLOWS[0])
        a = text.index("      - name: Guard against a host Android SDK\n")
        b = text.index("      - name: Restore the repository cache\n", a)
        guard = text[a:b]
        moved = text[:a] + text[b:]
        at = moved.index("      - name: Prepare the runner",
                         moved.index("\n  presubmit:\n"))
        end = moved.index("      - name:", at + 10)
        moved = moved[:end] + guard + moved[end:]
        self.assertTrue(guard_order_problems(moved))


# The Clang libraries in the coverage configuration (4,363 actions, 3,191
# compiles since //tools/fuse_extract landed, 6fdacdd8b) were built by `coverage`
# on every push. Its own step builds them with a disk cache of its own, as the
# kernel step does, so that the outputs stay in the output base and `bazel
# coverage` finds them up to date: the options must be coverage's
# (--config=coverage_build; measured: `bazel coverage` over the five tagged
# tests after that build ran 52 processes, 3,512 action cache hits).
CLANG_CACHE = "~/.cache/bazel-clang-cache"
CLANG_KEY = "bazel-clang-cov-v1-"


def coverage_clang_problems(text):
    out = []
    job_steps = [s for s in steps(text) if s["job"] == "coverage"]
    restores = [s for s in job_steps
                if (s["uses"] or "").startswith("actions/cache/restore@")
                and CLANG_CACHE in s["body"]]
    if len(restores) != 1:
        return ["the coverage job has no restore of the Clang libraries' cache"]
    restore = restores[0]
    key = re.search(r"^          key: (.*)$", restore["body"], re.M).group(1)
    if not key.startswith(CLANG_KEY + "${{ hashFiles("):
        out.append("the Clang cache's key is not the versioned hash")
    for pin in ("'MODULE.bazel'", "'MODULE.bazel.lock'", "'.bazelversion'",
                "'third_party/llvm/*.bazel'", "'tools/fuse_extract/*.bazel'",
                "'tools/fuse_extract/*.bzl'", "'third_party/linux/linux.bzl'",
                "'third_party/libcxx_msan/llvm_raw.BUILD'",
                "'.bazelrc'"):
        if pin not in key:
            out.append(f"the Clang cache's key does not hash {pin}")
    if not re.search(r"restore-keys: \|\n            %s\n" % CLANG_KEY,
                     restore["body"]):
        out.append("the Clang restore has no restore-keys of its own prefix")
    if "inputs.cold != true" not in (restore["if"] or ""):
        out.append("the Clang restore ignores `cold`")
    starts = [s for s in job_steps if "date +%s" in run_text(s)
              and "clang" in (s["name"] or "").lower()]
    builds = [s for s in job_steps if "bazel-clang-cache" in run_text(s)
              and "bazel build" in run_text(s)]
    trims = [s for s in job_steps if "trim_disk_cache" in run_text(s)
             and "bazel-clang-cache" in run_text(s)]
    saves_ = [s for s in job_steps
              if (s["uses"] or "").startswith("actions/cache/save@")
              and CLANG_CACHE in s["body"]]
    if not (len(starts) == len(builds) == len(trims) == len(saves_) == 1):
        return out + ["the job has not one start, build, trim and save of "
                      "the Clang cache"]
    start, build, trim, save = starts[0], builds[0], trims[0], saves_[0]
    tests = [s for s in job_steps if "coverage.sh" in run_text(s)]
    if len(tests) != 1:
        return out + ["the job has not one coverage.sh step"]
    order = [restore, start, build, trim, save, tests[0]]
    if [job_steps.index(s) for s in order] != sorted(
            job_steps.index(s) for s in order):
        out.append("restore, start, build, trim, save and the test are not "
                   "in that order")
    run = run_text(build)
    for needle in (f"--disk_cache=$HOME/.cache/bazel-clang-cache",
                   "--config=coverage_build",
                   "--remote_download_outputs=all",
                   "--build_tests_only",
                   f"--test_tag_filters={ANALYZER_TAG}",
                   "--test_size_filters=small,medium"):
        if needle not in run:
            out.append(f"the Clang build lacks {needle}")
    if "build_tag_filters" in run:
        out.append("the Clang build selects by --build_tag_filters, which "
                   "does not narrow tests: --build_tests_only takes the "
                   "test filters (every small and medium test, 24 GB)")
    if "cache-hit" in (build["if"] or ""):
        out.append("the Clang build skips on a hit: the test step does not "
                   "read this cache, so the outputs must be built into the "
                   "output base every run")
    if f"--older-than=${{{{ steps.{start['id']}.outputs.epoch }}}}" \
            not in run_text(trim):
        out.append("the Clang trim does not keep what the build used")
    for step, label, need in (
            (trim, "trim", f"steps.{build['id']}.outcome == 'success'"),
            (save, "save", f"steps.{trim['id']}.outcome == 'success'")):
        for needle in ("github.event_name == 'push'",
                       f"steps.{restore['id']}.outputs.cache-hit != 'true'",
                       "inputs.cold != true", need):
            if needle not in (step["if"] or ""):
                out.append(f"the Clang {label} lacks {needle}")
    if "coverage_build" not in run_text(tests[0]) and \
            "--config=presubmit" not in run_text(tests[0]):
        out.append("the coverage run's options are not the build's")
    for job, body in job_texts(text).items():
        if job != "coverage" and "bazel-clang-cache" in body:
            out.append(f"job {job} names the Clang cache")
    return out


class CoverageClangCacheTest(unittest.TestCase):
    def test_the_job_has_the_cache_and_the_step(self):
        self.assertEqual(coverage_clang_problems(read(WORKFLOWS[0])), [])

    def test_a_missing_cache_is_rejected(self):
        self.assertTrue(coverage_clang_problems(
            "jobs:\n  coverage:\n    steps:\n"))

    def mutated(self, old, new):
        text = read(WORKFLOWS[0])
        at = text.index("\n  coverage:\n")
        self.assertIn(old, text[at:])
        return text[:at] + text[at:].replace(old, new, 1)

    def test_bad_jobs_are_rejected(self):
        for old, new in (
            ("bazel-clang-cov-v1-${{", "bazel-clang-cov-v0-${{"),
            ("'tools/fuse_extract/*.bzl', ", ""),
            ("'.bazelrc'", "'.bazelversion'"),
            ("          restore-keys: |\n"
             "            bazel-clang-cov-v1-\n", ""),
            ("--older-than=${{ steps.clangstart", "--x=${{ steps.clangstart"),
            ("--config=coverage_build --build_tests_only",
             "--build_tests_only"),
            ("--build_tests_only --test_tag_filters=llvm_static_analyzer",
             "--build_tests_only"),
            ("--test_size_filters=small,medium -- //...",
             "--build_tag_filters=llvm_static_analyzer -- //..."),
            ("--remote_download_outputs=all --disk_cache=$HOME/.cache/"
             "bazel-clang-cache", "--disk_cache=$HOME/.cache/"
             "bazel-clang-cache"),
            (" && steps.clangtrim.outcome == 'success'", ""),
            (" && steps.clangcache.outputs.cache-hit != 'true' && "
             "steps.clangbuild", " && steps.clangbuild"),
        ):
            self.assertTrue(coverage_clang_problems(self.mutated(old, new)),
                            old)

    def test_no_other_job_names_the_cache(self):
        text = read(WORKFLOWS[0]).replace(
            "bazel run //tools:ci_test_driver -- --config=presubmit",
            "bazel run //tools:ci_test_driver -- --config=presubmit "
            "--disk_cache=$HOME/.cache/bazel-clang-cache", 1)
        self.assertTrue(coverage_clang_problems(text))


# The `fast` job (small tests) was removed: its tests were presubmit's. A test
# is run by some push job whatever its size, so that a new size or tag cannot
# fall between the jobs: Bazel has four sizes, presubmit runs the small and the
# medium tests, full the large and the enormous, and the driver leaves out only
# the tags that have a job of their own.
BAZEL_SIZES = {"small", "medium", "large", "enormous"}
OWN_JOB_TAGS = {"manual": "no job: run by name", "xfstests": "xfstests",
                "clang_tidy": "clang-tidy",
                "llvm_static_analyzer": "static-analyzer"}


def driver_tags(source):
    """The tags the driver's whole-suite query leaves out, read from its
    source: `manual|xfstests|`, clang-tidy's (kClangTidyTag) and the
    analyzer's (kStaticAnalyzerTag, which analyzer_dependents.h defines as
    llvm_static_analyzer)."""
    m = re.search(r"except attr\(tags, 'manual\|xfstests\|\",\s*"
                  r"kClangTidyTag, \"\|\", kStaticAnalyzerTag", source)
    tidy = re.search(r'kClangTidyTag = "(\w+)"', source)
    return (["manual", "xfstests", tidy.group(1), "llvm_static_analyzer"]
            if m and tidy else [])


def sizes_problems(text, driver_tags):
    out = []
    covered = set()
    for job in ("presubmit", "full"):
        block = job_block(text, job) or ""
        ran = re.findall(r"--sizes=([a-z,]+)", block)
        if not ran:
            out.append(f"job {job} names no --sizes")
        for sizes in ran:
            covered |= set(sizes.split(","))
        job_conditions(text)
        found = job_conditions.all.get(job)
        if not found or not runs(found["if"], "success", "push"):
            out.append(f"job {job} does not run on a push")
    if covered != BAZEL_SIZES:
        out.append(f"the sizes the push jobs run are {sorted(covered)}, "
                   f"not {sorted(BAZEL_SIZES)}")
    if set(driver_tags) != set(OWN_JOB_TAGS):
        out.append(f"the driver leaves out {sorted(driver_tags)}, not the "
                   f"tags with a job of their own {sorted(OWN_JOB_TAGS)}")
    for tag, job in OWN_JOB_TAGS.items():
        if job.startswith("no job"):
            continue
        if job not in job_texts(text):
            out.append(f"the tag {tag} has no job {job}")
        elif not re.search(rf"--tag={tag}(?![\w-])", job_block(text, job)):
            out.append(f"job {job} does not run every test tagged {tag}")
    return out


def untested_build_problems(text):
    block = job_block(text, "presubmit") or ""
    out = []
    step = re.search(r"- name: Build what no test needs \(shard 0\)\n"
                     r"((?:        .*\n)+)", block)
    if not step:
        return ["presubmit has no step that builds what no test needs"]
    body = step.group(1)
    if "matrix.shard == 0" not in body:
        out.append("the untested build runs on every shard")
    if "!cancelled()" not in body:
        out.append("a red test hides the untested build")
    for needle in ("bazel build --keep_going",
                   "--skip_incompatible_explicit_targets",
                   "--target_pattern_file=",
                   "except deps(tests(//...) except attr(tags,'manual|xfstests|"
                   "llvm_static_analyzer', tests(//...)))",
                   "style_findings"):
        if needle not in body:
            out.append(f"the untested build lacks {needle}")
    return out


class PushJobsCoverEveryTestTest(unittest.TestCase):
    def setUp(self):
        self.text = read(WORKFLOWS[0])
        self.tags = driver_tags(read(DRIVER_SOURCE[0]))

    def test_the_sizes_and_tags_the_push_jobs_cover_are_all_of_them(self):
        self.assertEqual(sorted(self.tags), sorted(OWN_JOB_TAGS))
        self.assertEqual(sizes_problems(self.text, self.tags), [])

    def test_a_missing_size_is_rejected(self):
        broken = self.text.replace("--sizes=small,medium --shard",
                                   "--sizes=small --shard", 1)
        self.assertNotEqual(broken, self.text)
        self.assertTrue(sizes_problems(broken, self.tags))

    def test_a_new_excluded_tag_is_rejected(self):
        self.assertTrue(sizes_problems(self.text, self.tags + ["slow"]))

    def test_the_build_of_what_no_test_needs_is_in_presubmit_shard_0(self):
        self.assertEqual(untested_build_problems(self.text), [])
        self.assertTrue(untested_build_problems(self.text.replace(
            "Build what no test needs (shard 0)", "Build it", 1)))
        self.assertTrue(untested_build_problems(self.text.replace(
            "--skip_incompatible_explicit_targets ", "", 1)))
        self.assertTrue(untested_build_problems(self.text.replace(
            "if: ${{ !cancelled() && matrix.shard == 0 }}",
            "if: ${{ matrix.shard == 0 }}", 1)))


# The base of the coverage job's diff check and of the history job's gate is
# the last commit of main whose own step passed (tools/last_judged.h), not
# `github.event.before`: CI runs one push at a time and a newer push cancels
# the pending one, so the range of a cancelled run was never judged and a red
# check was forgotten by the next push (run 51236694270).
JUDGED = (("coverage", "diff-coverage-judged", "diffcov"),
          ("history", "history-judged", "gate"))
# The last commit each step passed at before it left a marker (the coverage
# job of run 51200366265, the history job of run 51236694270).
JUDGED_FALLBACK = {
    "diff-coverage-judged": "30e22cf623153dab24d5d397299dc0339d27d235",
    "history-judged": "05d6d33c0c14520f6ef3b83e51ce41a3d5137937"}


def judged_problems(text):
    out = []
    if "github.event.before" in text:
        out.append("a job still takes github.event.before as its base")
    all_steps = steps(text)
    for job, marker, verdict_step in JUDGED:
        block = job_block(text, job) or ""
        if not re.search(r"^    permissions:\n      contents: read\n"
                         r"      actions: read$", block, re.M):
            out.append(f"{job}: no `actions: read` for the lookup")
        found = [s for s in all_steps if s["job"] == job
                 and "//tools:last_judged" in run_text(s)]
        if len(found) != 1:
            out.append(f"{job}: not one step that finds the last judged "
                       "commit")
            continue
        find = found[0]
        run = run_text(find)
        for needle in (f"--marker={marker}", "--branch=main",
                       f"--fallback={JUDGED_FALLBACK[marker]}",
                       "--head=${{ github.sha }}", '>>"$GITHUB_OUTPUT"'):
            if needle not in run:
                out.append(f"{job}: the lookup lacks {needle}")
        if "GH_TOKEN: ${{ github.token }}" not in find["body"]:
            out.append(f"{job}: the lookup has no GH_TOKEN of the job")
        if "echo" in run and "GH_TOKEN" in run:
            out.append(f"{job}: the lookup could print the token")
        if "github.event_name == 'push'" not in (find["if"] or ""):
            out.append(f"{job}: a pull request keeps its own base, so the "
                       "lookup runs on a push only")
        verdict = [s for s in all_steps
                   if s["job"] == job and s["id"] == verdict_step]
        if len(verdict) != 1:
            out.append(f"{job}: no step with id {verdict_step}")
            continue
        body = verdict[0]["body"]
        if f"steps.{find['id']}.outputs.base" not in body:
            out.append(f"{job}: the base is not the lookup's")
        if "pull_request.base.sha" not in body:
            out.append(f"{job}: a pull request lost its own base")
        markers = [s for s in all_steps if s["job"] == job
                   and (s["uses"] or "").startswith("actions/upload-artifact@")
                   and f"name: {marker}" in s["body"]]
        if len(markers) != 1:
            out.append(f"{job}: not one upload of {marker}")
        elif f"steps.{verdict_step}.outcome == 'success'" not in (
                markers[0]["if"] or "") \
                or "github.event_name == 'push'" not in markers[0]["if"]:
            out.append(f"{job}: {marker} is uploaded without the verdict's "
                       "success on a push")
        if job == "coverage" and f"steps.{find['id']}.outcome == 'success'" \
                not in (verdict[0]["if"] or ""):
            out.append("coverage: the diff check runs after a failed lookup")
    return out


def coverage_events_missed(text):
    """The events of a change on which the coverage job does not run. The
    history gate leaves diff coverage to it on both (Gate::DiffCoverage)."""
    job_conditions(text)
    condition = job_conditions.all["coverage"]["if"]
    return [event for event in ("push", "pull_request")
            if not runs(condition, "success", event)]


class LastJudgedBaseTest(unittest.TestCase):
    def test_both_jobs_judge_from_the_last_run_that_passed(self):
        self.assertEqual(judged_problems(read(WORKFLOWS[0])), [])

    def test_the_coverage_job_judges_every_push_and_pull_request(self):
        text = read(WORKFLOWS[0])
        self.assertEqual(coverage_events_missed(text), [])
        start = text.index("\n  coverage:\n")
        broken = text[:start] + text[start:].replace(
            "github.event_name != 'schedule'",
            "github.event_name == 'push'", 1)
        self.assertNotEqual(text, broken)
        self.assertEqual(coverage_events_missed(broken), ["pull_request"])

    def mutated(self, old, new):
        # From the coverage job on: the jobs before it have `actions: read`
        # too, for the disk cache.
        text = read(WORKFLOWS[0])
        at = text.index("\n  coverage:\n")
        self.assertIn(old, text[at:])
        return text[:at] + text[at:].replace(old, new, 1)

    def test_bad_workflows_are_rejected(self):
        for old, new in (
            ("steps.diffbase.outputs.base }}", "github.event.before }}"),
            ("--marker=history-judged", "--marker=diff-coverage-judged"),
            (f"--fallback={JUDGED_FALLBACK['history-judged']} >>",
             "--fallback= >>"),
            ("      actions: read\n    steps:", "    steps:"),
            ("          name: diff-coverage-judged\n",
             "          name: other\n"),
            ("if: ${{ github.event_name == 'push' && steps.gate.outcome == "
             "'success' }}\n        uses: actions/upload-artifact",
             "if: ${{ always() }}\n        uses: actions/upload-artifact"),
            ("          GH_TOKEN: ${{ github.token }}\n        run: python3 -I"
             " tools/agents/bazel_gate.py bazel run //tools:last_judged -- "
             "--branch=main --marker=diff-coverage-judged", "        run: python3 -I"
             " tools/agents/bazel_gate.py bazel run //tools:last_judged -- "
             "--branch=main --marker=diff-coverage-judged"),
        ):
            self.assertTrue(judged_problems(self.mutated(old, new)), old)


# A Debian tree (third_party/debian, a tree artifact) that a local action only
# prefetched is partial on disk; Bazel then runs its unpack again and deletes
# the tree under the actions that read it (F1558). Any cache Bazel does not
# fetch whole from makes one: the remote cache, and a disk cache alone, which
# is CI's (run 51258327957, full (0): idle_long_test_uml, exit 36). So the
# trees come down whole in every configuration.
DEBIAN_TREES = ("host", "guest", "python", "xfstests", "flock")


def tree_problems(bazelrc):
    found = re.findall(r"^common --remote_download_regex=(\S+)$", bazelrc, re.M)
    out = []
    for tree in DEBIAN_TREES:
        path = ("bazel-out/k8-fastbuild/bin/third_party/debian/"
                f"trixie_{tree}_tree")
        for name in (path, path + "/usr/share/perl/5.40/CPAN/LWP"):
            if not any(re.fullmatch(regex, name) for regex in found):
                out.append(f"{name} is not fetched whole in every "
                           "configuration")
    return out


class DebianTreesTest(unittest.TestCase):
    def test_the_trees_are_fetched_whole_in_every_configuration(self):
        self.assertEqual(tree_problems(read(BAZELRC[0])), [])

    def test_the_setting_of_one_configuration_is_rejected(self):
        text = read(BAZELRC[0])
        narrowed = text.replace("common --remote_download_regex=",
                                "common:remote --remote_download_regex=")
        self.assertNotEqual(text, narrowed)
        self.assertTrue(tree_problems(narrowed))


def job_permissions(text, job):
    block = job_block(text, job) or ""
    m = re.search(r"^    permissions:\n((?:      .*\n)+)", block, re.M)
    return m.group(1) if m else ""


def disk_artifact_problems(text, is_ci):
    """The rules of the disk cache in an artifact: the artifact comes from the
    tool that checks its run (tools/disk_cache_artifact_test.cc holds the
    source filter), `actions: read` and `contents: read` in the jobs that
    restore or save and no write permission anywhere, and in ci.yml the
    `cold` input turns every restore and save off."""
    out = []
    if re.search(r"^\s+actions: (write|admin)\s*$", text, re.M):
        out.append("a job has `actions: write`")
    for job in {s["job"] for s in restores(text) + saves(text)}:
        perms = job_permissions(text, job)
        for want in ("contents: read", "actions: read"):
            if not re.search(rf"^      {want}$", perms, re.M):
                out.append(f"job {job} lacks `{want}`")
    for s in restores(text) + saves(text):
        cond = s["if"] or ""
        if is_ci and "inputs.cold != true" not in cond:
            out.append(f"step {s['name']} runs on `cold`")
        if "continue-on-error" in s["body"]:
            out.append(f"step {s['name']} hides a failure")
    return out


class DiskArtifactTest(unittest.TestCase):

    def test_the_workflows_hold_the_rules(self):
        for path in WORKFLOWS:
            self.assertEqual(disk_artifact_problems(
                read(path), path_name(path) == "ci.yml"), [], path)

    def test_planted_violations_are_refused(self):
        text = read(WORKFLOWS[0])
        at = text.index("\n  presubmit:\n")
        for old, new in (
                # a write permission, or none to read artifacts
                ("      actions: read\n", "      actions: write\n"),
                ("      actions: read\n", ""),
                ("      contents: read\n      actions: read\n",
                 "      actions: read\n"),
                # a restore that `cold` does not turn off
                ("        if: ${{ inputs.cold != true }}\n        uses: "
                 "./.github/actions/disk-cache-restore\n",
                 "        uses: ./.github/actions/disk-cache-restore\n"),
                # a save that `cold` does not turn off
                ("always() && inputs.cold != true && github.event_name == "
                 "'push' && steps.test.outcome != ''",
                 "always() && github.event_name == 'push' && "
                 "steps.test.outcome != ''")):
            with self.subTest(workflow=old):
                self.assertIn(old, text[at:])
                bad = text[:at] + text[at:].replace(old, new, 1)
                self.assertNotEqual(disk_artifact_problems(bad, True), [])

    def test_every_job_that_restores_is_listed(self):
        # Every job that restores presubmit's cache read-only, and the two
        # that save: the list the change's report gives, and a guard against
        # a job that quietly keeps the old restore.
        text = read(WORKFLOWS[0])
        jobs = sorted({s["job"] for s in restores(text)})
        self.assertEqual(jobs, sorted([
            "presubmit", "full", "coverage", "history", "xfstests", "asan",
            "ubsan", "msan", "noisy", "sibylfs-weekly", "kernels-push",
            "kernels-nightly", "kernels-sanitizers-nightly",
            "manual-nightly", "formal-nightly", "sanitizers-weekly",
            "xfstests-sanitizers-weekly", "clang-tidy"]))
        self.assertEqual(sorted({s["job"] for s in saves(text)}),
                         ["clang-tidy", "full", "manual-nightly", "presubmit"])
        for path in WORKFLOWS[1:]:
            self.assertEqual(
                [s for s in steps(read(path)) if "bazel-disk-cache" in
                 s["body"] and (s["uses"] or "").startswith("actions/cache")],
                [], path)


if __name__ == "__main__":
    args =[a for a in sys.argv[1:] if a.startswith("workflow=")]
    WORKFLOWS[:] = [a.split("=", 1)[1] for a in args]
    PREPARE[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                  if a.startswith("prepare=")]
    BAZELRC[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                  if a.startswith("bazelrc=")]
    SAVE_ACTION_FILE[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                           if a.startswith("save_action=")]
    RESTORE_ACTION_FILE[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                              if a.startswith("restore_action=")]
    CACHED_KERNELS[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                         if a.startswith("cached_kernel=")]
    GATE_SOURCE[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                      if a.startswith("gate_source=")]
    TOOLS_BUILD[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                      if a.startswith("tools_build=")]
    DRIVER_SOURCE[:] = [a.split("=", 1)[1] for a in sys.argv[1:]
                        if a.startswith("driver_source=")]
    sys.argv[1:] = [a for a in sys.argv[1:]
                    if not a.startswith(("workflow=", "prepare=", "bazelrc=",
                                         "save_action=", "restore_action=",
                                         "cached_kernel=", "gate_source=",
                                         "tools_build=", "driver_source="))]
    unittest.main()
