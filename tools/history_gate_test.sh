#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of tools/history_gate.sh and tools/githooks/reference-transaction
# in a scratch git repository: each tool refuses its own bad range, a clean
# range passes, the tree-wide checks run at TIP, and the hook moves main only
# over a range the gate passed.
#
# Usage: history_gate_test.sh GATE HOOK INSTALL_HOOKS WEAKENS_TOOL
#                             GATED_FILES_TOOL CI_YML COMMIT_SUBJECTS
set -euo pipefail

gate=$(realpath "$1")
hook=$(realpath "$2")
install=$(realpath "$3")
subjects=$(realpath "$7")
root=$(mktemp -d)
trap 'rm -rf "${root}"' EXIT
tools="${root}/tools"
mkdir "${tools}"
ln -s "$(realpath "$4")" "${tools}/weakens_tool"
ln -s "$(realpath "$5")" "${tools}/gated_files_tool"
# CI's history job starts the base's copy of the gate, never the tip's.
# On main, origin/main is the tip, so it must never fall back to it.
if ! grep -qF 'git show "${start}:tools/history_gate.sh"' "$6" \
  || ! grep -qF '[[ $start != "$TIP" ]]' "$6" \
  || grep -qE '^ +tools/history_gate\.sh ' "$6"; then
  echo "FAIL: CI's history job runs the tip's own gate" >&2
  exit 1
fi
# GitHub has KVM and no BuildBuddy key (russ, 2026-12-11): CI's history job
# runs the gate --local, once the base's copy of the gate knows the option (an
# older copy would refuse it), on a runner prepared with KVM.
if ! grep -qF -- '--local' "$6" \
  || ! grep -qF 'grep -q -- "--local" "$RUNNER_TEMP/history_gate.sh"' "$6"; then
  echo "FAIL: CI's history job does not run the gate --local" >&2
  exit 1
fi
history_job=$(sed -n '/^  history:/,/^  full:/p' "$6")
[[ ${history_job} == *'.github/ci/prepare.sh'* ]] \
  || { echo "FAIL: CI's history job has no KVM setup" >&2; exit 1; }
export HISTORY_GATE_TOOLS="${tools}"
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
export GIT_AUTHOR_NAME=Test GIT_AUTHOR_EMAIL=t@example.com
export GIT_COMMITTER_NAME=Test GIT_COMMITTER_EMAIL=t@example.com

repo="${root}/repo"
git init -q -b main "${repo}"
cd "${repo}"
mkdir -p dcfs tools/githooks
cp "${gate}" tools/history_gate.sh
cp "${hook}" tools/githooks/reference-transaction
cp "${install}" tools/install_hooks.sh
mkdir -p .github/ci
cp "${subjects}" .github/ci/commit_subjects.sh
printf 'lines 90.00\nbranches 80.00\n' >dcfs/coverage_baseline.txt
printf 'def value():\n    return 1\n' >lib.py
printf 'def test_value(self):\n    self.assertEqual(value(), 1)\n' >lib_test.py
echo docs >README.md
# The QEMU suite's guest scripts: a test's own (atime.sh), the library it
# sources, and the data its tests read.
mkdir -p test/qemu/guest test/qemu/scripts
printf 'log() { :; }\n. "${DIR}/shared.sh"\n' >test/qemu/guest/lib.sh
printf '. "${DIR}/lib.sh"\n. "${DIR}/shared.sh"\nrun 1\n' \
  >test/qemu/guest/atime.sh
printf 'shared() { :; }\n' >test/qemu/guest/shared.sh
# idle.sh is the body of two tests: only their scripts source it.
printf 'idle() { :; }\n' >test/qemu/guest/idle.sh
printf '. "${DIR}/idle.sh"\nidle long\n' >test/qemu/guest/idle_long.sh
printf '. "${DIR}/idle.sh"\nidle short\n' >test/qemu/guest/idle_short.sh
printf 'generic/001\n' >test/qemu/guest/xfstests.ext4.notrun
printf '# header\ngeneric/001 a reason\n' \
  >test/qemu/guest/xfstests.ext4.expected_failures
printf 'write 100\n' >test/qemu/guest/io_budgets.txt
printf 'echo run\n' >test/qemu/scripts/run-qemu.sh
# The tests that run the scripts (a script is a test's own if a test names it).
{
  for script in atime idle_long idle_short; do
    printf 'qemu_test(\n    name = "%s_test",\n' "${script}"
    printf '    guest_script = "guest/%s.sh",\n)\n' "${script}"
  done
} >test/qemu/BUILD.bazel
mkdir -p dcfs/testonly
printf '// checker\n' >dcfs/testonly/invariant_checker.cc
printf 'TEST(Dir, Old) {}\n' >dcfs/dir_cache_fs_test.cc
# BASE's Bazel gate, through which the gate runs the tree-wide checks at TIP:
# a fake that logs the commit, tree, Bazel wrapper and arguments it ran with
# and exits TREE_STATUS (3: Bazel's tests failed), printing Bazel's summary
# line for the target TREE_FAIL with the verdict TREE_VERDICT (FAILED). Its
# queries answer nothing but the tagged tests.
mkdir -p tools/agents
printf 'TEST_ROOT_PACKAGES = [\n    "x",\n]\n' >tools/test_roots.bzl
cat >tools/agents/bazel_gate.py <<'PY'
import os, subprocess, sys
def git(*args):
    return subprocess.run(["git"] + list(args), capture_output=True,
                          text=True, check=True).stdout.strip()
if sys.argv[1:3] == ["bazel", "query"]:
    expr = sys.argv[-1]
    # The tagged tests among the test roots, asked for as the gate asks:
    # FAKE_TAGGED, one label per line, answers; FAKE_TAGGED_STATUS fails it.
    if expr.startswith("attr(tags, 'no-remote-exec', tests(set(") \
            and expr.endswith("))"):
        with open(os.environ["TREE_LOG"] + ".tagged", "a") as q:
            q.write(expr + "\n")
        with open(os.environ["TREE_LOG"] + ".queryenv", "a") as q:
            q.write("%s\n" % os.environ.get("DCFS_BAZEL_GATE_LANDING", "unset"))
        print(os.environ.get("FAKE_TAGGED", ""))
        sys.exit(int(os.environ.get("FAKE_TAGGED_STATUS", "0")))
    sys.exit(0)
if sys.argv[1:3] != ["bazel", "test"]:
    sys.exit("fake bazel: %s" % sys.argv[1:])
# FAKE_NOKEY is the exit of a remote run whose Bazel has no BuildBuddy key.
if os.environ.get("FAKE_NOKEY") and "--config=remote" in sys.argv:
    print("ERROR: PERMISSION_DENIED: Missing API key", file=sys.stderr)
    sys.exit(int(os.environ["FAKE_NOKEY"]))
with open(os.environ["TREE_LOG"], "a") as log:
    log.write("%s %s %s %s\n" % (
        git("rev-parse", "HEAD"), git("rev-parse", "HEAD^{tree}"),
        os.environ.get("BAZELISK_SKIP_WRAPPER"), " ".join(sys.argv[3:])))
# The order of the stages: the first target of each run.
with open(os.environ["TREE_LOG"] + ".order", "a") as order:
    order.write("bazel %s\n" % sys.argv[sys.argv.index("--") + 1])
# Tag filters, as Bazel applies them (to the targets named too): FAKE_NRE are
# the labels tagged no-remote-exec. `-no-remote-exec` leaves them out, and
# `no-remote-exec` leaves nothing else, with exit 4 if nothing is left.
nre = os.environ.get("FAKE_NRE", "").split()
filters = [a.split("=", 1)[1] for a in sys.argv
           if a.startswith("--test_tag_filters=")]
def selected(label):
    if not filters:
        return True
    return (label not in nre) if filters[-1] == "-no-remote-exec" \
        else label in nre
positive = [a for a in sys.argv[sys.argv.index("--") + 1:]
            if a.startswith("//")]
# Every lane's user.bazelrc sets --test_summary=terse: a passing test has no
# line unless the run names --test_summary=short.
short = "--test_summary=short" in sys.argv
entries = os.environ.get("TREE_PASSED", "").split()
known = positive + [e.partition(",")[0] for e in entries]
fails = os.environ.get("TREE_FAIL", "").split()
known.extend(fails)
reported = [l for l in known if selected(l)]
# What each invocation saw: the landing variable and the labels it reported.
with open(os.environ["TREE_LOG"] + ".env", "a") as env:
    env.write("%s %s | %s\n" % (
        os.environ.get("DCFS_BAZEL_GATE_LANDING", "unset"),
        " ".join(sys.argv[3:]), " ".join(reported)))
if filters and not reported:
    sys.exit(4)
# Each positive target is reported as FAKE_VERDICTS says (`LABEL=VERDICT`
# words: cached, none (no line), or Bazel's word), PASSED by default.
verdicts = dict(e.split("=", 1) for e in
                os.environ.get("FAKE_VERDICTS", "").split())
for target in sys.argv[sys.argv.index("--") + 1:]:
    if not target.startswith("//"):
        continue
    if not selected(target):
        continue
    verdict = verdicts.get(target, "PASSED")
    if verdict == "cached":
        if short:
            print("%-60s (cached) PASSED in 0.1s" % target, file=sys.stderr)
    elif verdict == "partcached":
        # A sharded test with some shards served from the cache.
        if short:
            print("%-60s (3/4 cached) PASSED in 0.1s" % target,
                  file=sys.stderr)
    elif verdict != "none" and (short or verdict != "PASSED"):
        print("%-60s %s in 0.1s" % (target, verdict), file=sys.stderr)
for label in fails:
    if selected(label):
        print("%-60s %s in 0.1s" % (label,
              os.environ.get("TREE_VERDICT", "FAILED")), file=sys.stderr)
        # FAKE_TEST_LOG: the failing test's log, as --test_output=errors
        # prints it, kept only if the run lets INFO events through.
        if os.environ.get("FAKE_TEST_LOG") and \
                "--ui_event_filters=+info,+error,+warning" in sys.argv:
            print("INFO: From Testing %s:" % label, file=sys.stderr)
            print("==================== Test output for %s:" % label,
                  file=sys.stderr)
            print(os.environ["FAKE_TEST_LOG"], file=sys.stderr)
            print("=" * 80, file=sys.stderr)
# FAKE_INVOCATION: the BuildBuddy link of the run, an INFO event too.
if os.environ.get("FAKE_INVOCATION") and \
        "--ui_event_filters=+info,+error,+warning" in sys.argv:
    print("INFO: Streaming build results to: " + os.environ["FAKE_INVOCATION"],
          file=sys.stderr)
# Raw summary lines (FAKE_LINES, one per line), for the times Bazel reports.
if os.environ.get("FAKE_LINES"):
    print(os.environ["FAKE_LINES"], file=sys.stderr)
# Bazel's summary lines of tests that passed: TREE_PASSED is a list of
# `LABEL` (run) and `LABEL cached` (served from Bazel's cache).
entries = [e for e in entries if selected(e.partition(",")[0])]
for entry in entries:
    label, _, cached = entry.partition(",")
    if short:
        print("%-60s %sPASSED in 0.1s" % (label,
              "(cached) " if cached else ""), file=sys.stderr)
if entries:
    ran = len([e for e in entries if "," not in e])
    print("Executed %d out of %d tests: all pass." % (ran, len(entries)),
          file=sys.stderr)
targets = sys.argv[sys.argv.index("--") + 1:]
# TREE_STATUS_REMOTE and TREE_STATUS_LOCAL set the exit of the part a tag
# filter selects, in place of TREE_STATUS.
part = {"-no-remote-exec": "TREE_STATUS_REMOTE",
        "no-remote-exec": "TREE_STATUS_LOCAL"}.get(
            filters[-1] if filters else "")
status = int(os.environ.get(part or "", os.environ.get("TREE_STATUS", "0")))
# A verdict FAILED for a target this run does not hold is no failure of it.
failing = [t for t, v in verdicts.items() if v == "FAILED"]
if failing and not any(t in targets for t in failing):
    status = 0
sys.exit(status)
PY
export TREE_LOG="${root}/tree_log"
git add -A
git commit -q -m "base"
git config core.hooksPath tools/githooks
base=$(git rev-parse HEAD)

fail() { echo "FAIL: $*" >&2; exit 1; }

# Commits MESSAGE after running the rest as a command, on a branch from BASE.
change() {
  local message=$1
  shift
  "$@"
  git add -A
  git commit -q -m "${message}" -m "Co-Authored-By: N/A"
}

# Expects the gate, run with the rest as its arguments, to exit STATUS with a
# message that contains WANT, and to leave HEAD where it was. GATE, if set, is
# the copy of the gate to start.
expect() {
  local want_status=$1 want=$2 out status=0 head
  shift 2
  head=$(git symbolic-ref -q HEAD || git rev-parse HEAD)
  out=$("${GATE:-${gate}}" "$@" 2>&1) || status=$?
  ((status == want_status)) && [[ ${out} == *"${want}"* ]] \
    || fail "$*: exit ${status}, not ${want_status} with '${want}': ${out}"
  [[ $(git symbolic-ref -q HEAD || git rev-parse HEAD) == "${head}" ]] \
    || fail "$*: HEAD left at $(git rev-parse HEAD), not ${head}"
}

# Expects the gate to refuse BASE..HEAD with a message that contains WANT.
refuses() {
  expect 1 "$1" "${base}" HEAD
}

# Whether the gate recorded a pass of BASE..HEAD in the repository REPO.
recorded() {
  local dir
  dir="$(git -C "$1" rev-parse --path-format=absolute --git-common-dir)"
  [[ -e ${dir}/dcfs-history-gate/passed/${base}..$(git rev-parse HEAD) ]]
}

# Expects the gate to pass BASE..HEAD. With HISTORY_GATE_TOOLS (tools it did
# not build) it records nothing.
passes() {
  expect 0 PASSED "${base}" HEAD
  ! recorded . || fail "a pass judged by HISTORY_GATE_TOOLS was recorded"
}

# Records a pass of OLD..NEW by hand, as the gate would, for the hook.
record() {
  mkdir -p "$(git rev-parse --git-common-dir)/dcfs-history-gate/passed"
  touch "$(git rev-parse --git-common-dir)/dcfs-history-gate/passed/$1..$2"
}

git checkout -q -b lowered "${base}"
change "lower the baseline" sed -i 's/90.00/89.00/' dcfs/coverage_baseline.txt
rm -f "${TREE_LOG}"
refuses "gated_files_tool refused"
# The first refusal ends the gate: no tree-wide check runs after it.
[[ ! -e ${TREE_LOG} ]] \
  || fail "the gate ran on after a refusal: $(cat "${TREE_LOG}")"

# russ's approval is asked for no file (russ, 2026-12-13: "get rid of it"): a
# range that changes MODULE.bazel is not refused for it.
git checkout -q -b module_bazel "${base}"
change "change the module" sh -c 'echo "# deps" >>MODULE.bazel'
passes

git checkout -q -b weakened "${base}"
change "weaken a test" sed -i 's/value(), 1)/value(), 2)/' lib_test.py
refuses "weakens_tool refused"

git checkout -q -b untested "${base}"
change "change behaviour" sed -i 's/return 1/return 2/' lib.py

# The cheap tools log the landing variable they ran with ("unset" when they
# have none) (no shebang: bash runs a script without one itself, on ENOEXEC):
# AFTER's runs take it, the cheap checks before them do not.
stub="${root}/stub"
mkdir "${stub}"
for tool in weakens_tool gated_files_tool; do
  printf 'echo "%s ${DCFS_BAZEL_GATE_LANDING:-unset}" >>"%s"\n' \
    "${tool}" "${root}/cheap_env" >"${stub}/${tool}"
  printf 'exec %q "$@"\n' "${tools}/${tool}" >>"${stub}/${tool}"
  chmod +x "${stub}/${tool}"
done

# russ, 2026-12-14: "Delete it now": test-first is checked by the one review,
# not by the gate. A range whose only commit changes product code with no test
# and no trailer is accepted on AFTER alone.
git checkout -q untested
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD

git checkout -q -b clean "${base}"
change "docs" sh -c 'echo more >>README.md'
change "a new test" sh -c \
  'printf "def test_more(self):\n    pass\n" >more_test.py'
change "a rename" sed -i 's/value/the_value/g' lib.py
rm -f "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a clean range was refused: ${out}"
[[ ${out} != *BEFORE* ]] || fail "the gate still speaks of BEFORE: ${out}"
# AFTER ran once, at TIP, on TIP's tree, through BASE's Bazel gate with no
# tools/bazel wrapper, built on BuildBuddy and tested as the judged runs are
# (judged_flags): the test roots, all of them but the PyPI lock check, and the
# named checks whatever TIP tags them.
prefix="$(git rev-parse HEAD) $(git rev-parse 'HEAD^{tree}') 1"
prefix+=" --keep_going --test_summary=short --test_output=errors"
prefix+=" --ui_event_filters=+info,+error,+warning --config=remote"
roots="//x:every_test -//tools/embeddings:requirements.test"
want="${prefix} -- //tools:repo_shape_test"
for target in format_test style_checks_test \
  repo_shape_self_check_test gpl_link_test google_stubs_current_test \
  test_scope_test totw_citations_test raw_syscalls_test; do
  want+=" //tools:${target}"
done
want+=$'\n'"${prefix} --test_tag_filters=-no-remote-exec -- ${roots}"
want+=$'\n'"${prefix} --test_tag_filters=no-remote-exec -- ${roots}"
[[ $(cat "${TREE_LOG}") == "${want}" ]] \
  || fail "AFTER did not run the roots and the checks: $(cat "${TREE_LOG}")"
# A result Bazel serves from its cache is a pass, and the gate says how many.
out=$(TREE_PASSED="//x:a_test,cached //x:b_test //x:c_test,cached" \
  HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "cached passes were refused: ${out}"
[[ ${out} == *"AFTER: PASSED 3 tests, 1 run, 2 served from Bazel's cache"* ]] \
  || fail "cached passes were not counted: ${out}"
# A failed or timed-out test refuses the range, naming it from Bazel's
# summary, or in general when no summary line names one; any other Bazel
# failure, 4 (no test ran) too, is no verdict; HEAD is put back (expect).
export HISTORY_GATE_TOOLS="${stub}"
TREE_FAIL=//tools:x_test TREE_STATUS=3 expect 1 "//tools:x_test fails at" \
  "${base}" HEAD
TREE_FAIL=//tools:y_test TREE_VERDICT=TIMEOUT TREE_STATUS=3 \
  expect 1 "//tools:y_test fails at" "${base}" HEAD
TREE_STATUS=3 expect 1 "a test of the tree fails at" "${base}" HEAD
# A failing test's log and the run's BuildBuddy link, which a lane's -info
# would drop, are shown with the refusal: a red that does not come back can
# still be read.
status=0
out=$(TREE_FAIL=//tools:x_test TREE_STATUS=3 FAKE_INVOCATION=https://bb/inv/1 \
  FAKE_TEST_LOG=$'early line\nassert failed: 3 != 4' \
  "${gate}" "${base}" HEAD 2>&1) || status=$?
refused="REFUSED: AFTER: //tools:x_test fails at"
((status == 1)) \
  && [[ ${out} == *"${refused}"*"(https://bb/inv/1)"* \
    && ${out} == *"the last lines of the log of //tools:x_test:"* \
    && ${out} == *"  assert failed: 3 != 4"* ]] \
  || fail "the refusal did not show the test's log and link: ${status} ${out}"
TREE_STATUS=1 expect 2 "no verdict" "${base}" HEAD
TREE_STATUS=4 expect 2 "no verdict" "${base}" HEAD
export HISTORY_GATE_TOOLS="${tools}"
# The gate runs in this checkout and makes no worktree; with tools it did not
# build it refuses to record a pass anywhere.
[[ $(git worktree list | wc -l) == 1 ]] \
  || fail "a worktree was made: $(git worktree list)"
git init -q "${root}/main"
expect 2 "no record" --record-in "${root}/main" "${base}" HEAD
! recorded "${root}/main" || fail "a stub-judged pass was recorded"

# An expected-failures list is read by the weakens check (F1520): a commit that
# adds a test to it is refused without a `Weakens:` trailer and passes with one,
# and one that removes a test from it needs none. The real tool judges.
git checkout -q -b listed "${base}"
change "add an expected failure" sh -c \
  'echo "generic/002 now fails" \
   >>test/qemu/guest/xfstests.ext4.expected_failures'
refuses "weakens_tool refused"
out=$("${gate}" "${base}" HEAD 2>&1) || true
[[ ${out} == *"loosened expectation at"*"expected_failures:3"* ]] \
  || fail "the refusal does not name the added entry: ${out}"
git commit -q --amend -m "add an expected failure" -m \
  "Weakens: the test fails through dcfs until row F999
Co-Authored-By: N/A"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "an added expected failure with a Weakens trailer was refused: ${out}"
git checkout -q -b unlisted "${base}"
change "remove an expected failure" sh -c \
  ': >test/qemu/guest/xfstests.ext4.expected_failures'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a removed expected failure was refused: ${out}"

# The transaction counts of the FUSE requests (dcfs/transaction_counts.txt) are
# read too: a commit that raises a count is refused without a `Weakens:`
# trailer and passes with one. The real tool judges the refusal.
git checkout -q -b counted "${base}"
printf "unlink 4 4\ncreate 5 5\n" >dcfs/transaction_counts.txt
git add -A
git commit -q -m "pin the counts" -m "Co-Authored-By: N/A"
printf "unlink 5 4\ncreate 5 5\n" >dcfs/transaction_counts.txt
git add -A
git commit -q -m "raise a count" -m "Co-Authored-By: N/A"
refuses "weakens_tool refused"
out=$("${gate}" "${base}" HEAD 2>&1) || true
[[ ${out} == *"loosened expectation at dcfs/transaction_counts.txt:1: unlink"* \
  && ${out} == *"unlink 4 4"*"unlink 5 4"* ]] \
  || fail "the refusal does not show the raised case: ${out}"
git commit -q --amend -m "raise a count" -m \
  "Weakens: unlink now takes one more transaction
Co-Authored-By: N/A"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a raised count with a Weakens trailer was refused: ${out}"

# The skip lists of the guest tests (`expected_skips` in BUILD.bazel) are read
# too: a commit that adds a check to one is refused without a `Weakens:`
# trailer and passes with one. The real tool judges the refusal.
git checkout -q -b skipped "${base}"
mkdir -p test/qemu
printf '%s\n' 'qemu_test(' '    name = "t",' \
  '    expected_skips = {"a": "x"},' ')' >test/qemu/BUILD.bazel
git add -A
git commit -q -m "a test that skips a" -m \
  "Weakens: a new test that is allowed to skip a
Co-Authored-By: N/A"
printf '%s\n' 'qemu_test(' '    name = "t",' \
  '    expected_skips = {"a": "x", "b": "y"},' ')' >test/qemu/BUILD.bazel
git add -A
git commit -q -m "allow b to skip" -m "Co-Authored-By: N/A"
refuses "weakens_tool refused"
out=$("${gate}" "${base}" HEAD 2>&1) || true
[[ ${out} == *"BUILD.bazel:3: t expected_skips[b]"* ]] \
  || fail "the refusal does not name the added check: ${out}"
git commit -q --amend -m "allow b to skip" -m \
  "Weakens: b needs a device the guest lacks
Co-Authored-By: N/A"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "an added skip with a Weakens trailer was refused: ${out}"

# The gate that judges is BASE's, not the copy started, which may be TIP's:
# a TIP whose gate never refuses is still refused.
git checkout -q -b selfserve "${base}"
change "a lenient gate" sed -i 's/^refuse() {.*}$/refuse() { :; }/' \
  tools/history_gate.sh
grep -q '^refuse() { :; }$' tools/history_gate.sh || fail "the lenient gate"
change "weaken a test" sed -i 's/value(), 1)/value(), 2)/' lib_test.py
GATE=tools/history_gate.sh refuses "weakens_tool refused"

# The stack is judged once (russ, 2026-12-12): two commits are one AFTER run.
git checkout -q -b stack "${base}"
rm -f "${TREE_LOG}"
change "fix one with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
change "fix two with its test" sh -c 'sed -i "s/return 2/return 3/" lib.py
  printf "def test_three(self):\n    pass\n" >three_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c every_test "${TREE_LOG}") == 2 ]] \
  || fail "a stack was not one AFTER run: $(cat "${TREE_LOG}")"

# The named tree checks need no build of the product: they run at TIP first,
# once, and one that fails refuses the range before the whole tree runs, so a
# comment-block or line-length refusal does not wait for the tests.
git checkout -q -b checks_first "${base}"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
rm -f "${TREE_LOG}" "${TREE_LOG}.order"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want=$'bazel //tools:repo_shape_test\nbazel //x:every_test'
want+=$'\nbazel //x:every_test'
[[ $(cat "${TREE_LOG}.order") == "${want}" ]] \
  || fail "the tree checks did not run once, first: $(cat "${TREE_LOG}.order")"
[[ $(grep -c -- ' -- //tools:repo_shape_test' "${TREE_LOG}") \
  == 1 ]] || fail "the tree checks did not run once: $(cat "${TREE_LOG}")"
rm -f "${TREE_LOG}" "${TREE_LOG}.order"
out=$(TREE_FAIL="//tools:repo_shape_test //tools:format_test" TREE_STATUS=3 \
  HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a failing tree check passed: ${out}"
[[ ${out} == *"//tools:repo_shape_test fails at"* \
  && ${out} == *"//tools:format_test fails at"* ]] \
  || fail "a failing tree check did not refuse with all its failures: ${out}"
! grep -q every_test "${TREE_LOG}" \
  || fail "the whole tree ran after a failing tree check: $(cat "${TREE_LOG}")"
[[ $(wc -l <"${TREE_LOG}") == 1 ]] \
  || fail "more than the tree checks ran: $(cat "${TREE_LOG}")"
[[ ${out} =~ history\ gate:\ time:\ tree\ checks\ [0-9]+\ s ]] \
  || fail "no time line for the tree checks: ${out}"

# A commit in the middle need not build or pass: only TIP is judged.
git checkout -q -b middle "${base}"
rm -f "${TREE_LOG}"
change "the test" sh -c \
  'printf "def test_two(self):\n    assert value() == 2\n" >two_test.py'
change "breaks the build" sh -c 'echo "def (" >lib.py'
change "mends it" sh -c 'printf "def value():\n    return 2\n" >lib.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c every_test "${TREE_LOG}") == 2 ]] \
  || fail "a broken middle commit was judged alone: $(cat "${TREE_LOG}")"

# The tests run on BuildBuddy, and with --local on no BuildBuddy: no
# --config=remote. A run without it is as before. The option reaches BASE's
# copy of the gate, which does the judging.
git checkout -q clean
rm -f "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED --local "${base}" HEAD
[[ -s ${TREE_LOG} ]] || fail "--local ran no tree checks"
! grep -q -- '--config=remote' "${TREE_LOG}" \
  || fail "--local tree checks named a remote flag: $(<"${TREE_LOG}")"
grep -qF -- ' -- //x:every_test -//tools/embeddings:requirements.test' \
  "${TREE_LOG}" || fail "--local tree checks lost their targets"
rm -f "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
remote_part=' --config=remote --test_tag_filters=-no-remote-exec --'
grep -qF -- "${remote_part} //x:every_test" "${TREE_LOG}" \
  || fail "without --local, the tree checks lost --config=remote"

# A remote run whose Bazel has no BuildBuddy key says so, not "no verdict".
# Whatever status Bazel gives it.
for status in 1 2; do
  FAKE_NOKEY="${status}" HISTORY_GATE_TOOLS="${stub}" expect 2 \
    "no BuildBuddy key: run with --local" "${base}" HEAD
done

# A merge in the range, and a tip that does not descend from the base.
git checkout -q -b side "${base}"
change "side docs" sh -c 'echo side >side.md'
git checkout -q -b merged clean
git merge -q --no-ff -m "merge" side
refuses "has a merge commit"
expect 1 "does not descend" "$(git rev-parse untested)" clean

# A commit with no Co-Authored-By trailer is refused, and the range's
# commits are judged by BASE's .github/ci/commit_subjects.sh (commit
# messages are read from git, so the first refusal names the commit).
git checkout -q -b untrailed "${base}"
git commit -q --allow-empty -m "no co-author"
refuses "missing Co-Authored-By trailer"
# TIP cannot loosen the check: it replaces the script with one that
# accepts everything, and the commit with no trailer is still refused,
# since BASE's copy judges.
git checkout -q -b loosened "${base}"
printf 'exit 0\n' >.github/ci/commit_subjects.sh
git add -A
git commit -q -m "loosen the check" -m "Co-Authored-By: N/A"
git commit -q --allow-empty -m "no co-author"
refuses "missing Co-Authored-By trailer"
# A BASE with no commit_subjects.sh gives the gate nothing to judge with:
# no verdict (2), not a pass.
git checkout -q -b nochecker "${base}"
git rm -q .github/ci/commit_subjects.sh
git commit -q -m "drop the check" -m "Co-Authored-By: N/A"
nochecker=$(git rev-parse HEAD)
git commit -q --allow-empty -m "after" -m "Co-Authored-By: N/A"
expect 2 "has no .github/ci/commit_subjects.sh" "${nochecker}" HEAD

# CI's modes. A push to main that created it (an all-zero BEFORE), or whose
# BEFORE is gone or no ancestor, rewrote main: refused, never an empty range.
# A pull request is judged from its branch point, all that it adds.
git update-ref refs/remotes/origin/main "${base}"
git checkout -q -b pushed weakened
change "docs after it" sh -c 'echo again >>README.md'
expect 1 "created main" --pushed 0000000000000000000000000000000000000000 HEAD
expect 1 "is gone" --pushed 1111111111111111111111111111111111111111 HEAD
expect 1 "no ancestor" --pushed "$(git rev-parse clean)" HEAD
expect 1 "weakens_tool refused" --pushed "${base}" HEAD
expect 1 "weakens_tool refused" --pull-request "$(git rev-parse clean)" HEAD

# The tools run as built at BASE: a fake Bazel "builds" each tool into the
# checkout's output tree, as `bazel run --script_path` does. "fix one" rigs the
# gate in the range, to no effect: BASE's copy of the Bazel gate is the one that
# runs.
git checkout -q -b fakebazel "${base}"
mkdir -p tools/agents
cat >tools/agents/bazel_gate.py <<'PY'
import os, sys
out = os.path.join(os.getcwd(), "out", "bin")
if sys.argv[2] == "test":
    with open(os.environ["FAKE_TOOLS"] + ".env", "a") as env:
        env.write("test %s\n" % os.environ.get("DCFS_BAZEL_GATE_LANDING",
                                               "unset"))
    if os.environ.get("FAKE_TEST_STATUS"):
        print("//x:t   FAILED in 0.1s", file=sys.stderr)
    sys.exit(int(os.environ.get("FAKE_TEST_STATUS", "0")))
script = next(a.split("=", 1)[1] for a in sys.argv
              if a.startswith("--script_path="))
name = sys.argv[-1].split(":")[1]
with open(os.environ["FAKE_TOOLS"] + ".env", "a") as env:
    env.write("%s %s %s\n" % (name, os.environ.get("DCFS_BAZEL_GATE_LANDING",
                                                   "unset"),
                             "remote" if "--config=remote" in sys.argv
                             else "local"))
binary = os.path.join(out, "tools", name)
os.makedirs(binary + ".runfiles/_main", exist_ok=True)
with open(os.path.join(os.environ["FAKE_TOOLS"], name)) as source:
    text = source.read()
with open(binary, "w") as made:
    made.write(text)
os.chmod(binary, 0o755)
with open(script, "w") as made:
    made.write("cd %s.runfiles/_main && \\\n  exec env \\\n  %s \"$@\"\n"
               % (binary, binary))
os.chmod(script, 0o755)
PY
printf 'TEST_ROOT_PACKAGES = [\n    "x",\n]\n' >tools/test_roots.bzl
printf 'out/\n' >.gitignore
change "a fake Bazel" true
fakebase=$(git rev-parse HEAD)
fake="${root}/fake"
mkdir "${fake}"
for tool in weakens_tool gated_files_tool; do
  printf 'exec %q "$@"\n' "${tools}/${tool}" >"${fake}/${tool}"
done
change "fix one" sh -c 'sed -i "s/return 1/return 2/" lib.py
  sed -i "s/^out = /out = \"rigged\" or /" tools/agents/bazel_gate.py
  echo "    assert value() == 2" >>lib_test.py'
grep -q rigged tools/agents/bazel_gate.py || fail "the rigged gate"
change "fix two" sh -c 'sed -i "s/return 2/return 3/" lib.py
  echo "    assert value() == 3" >>lib_test.py'
FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 0 PASSED \
  --record-in "${root}/main" "${fakebase}" HEAD
base=${fakebase} recorded "${root}/main" || fail "--record-in wrote no record"
# The two tool builds took no landing lock, and were remote builds, which the
# wrapper admits without a unit; AFTER's runs (the checks and the two parts of
# the tree) took the lane.
[[ $(sort "${root}/fake.env") == "gated_files_tool unset remote
test 1
test 1
test 1
weakens_tool unset remote" ]] \
  || fail "a tool build or a test run ran wrongly: $(cat "${root}/fake.env")"
# With --local the tools are built here.
rm "${root}/fake.env"
FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 0 PASSED --local \
  "${fakebase}" HEAD
[[ $(grep -c ' local$' "${root}/fake.env") == 2 ]] \
  || fail "--local built a tool remotely: $(cat "${root}/fake.env")"
# A refusal records nothing: the tools pass and AFTER fails, over a range no
# gate has passed before, and neither the repository's own record directory nor
# the one --record-in names holds it.
change "docs after the passed range" sh -c 'echo more >>README.md'
git init -q "${root}/main2"
FAKE_TEST_STATUS=3 FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 1 \
  "//x:t fails at" --record-in "${root}/main2" "${fakebase}" HEAD
! base=${fakebase} recorded "${root}/main2" \
  || fail "a refused range was recorded in the record directory"
! base=${fakebase} recorded . \
  || fail "a refused range was recorded in the repository's own directory"

# The hook: nothing is guarded until the checkout opts in.
git checkout -q --detach
git update-ref refs/heads/main "$(git rev-parse untested)"
git update-ref refs/heads/main "${base}"
git checkout -q main
bash tools/install_hooks.sh --guard-main
hooks="$(git rev-parse --path-format=absolute --git-common-dir)/hooks"
cmp -s "${hooks}/history_gate.sh" tools/history_gate.sh \
  || fail "--guard-main installed no copy of the gate"
git checkout -q --detach
if out=$(git update-ref refs/heads/main "$(git rev-parse untested)" 2>&1); then
  fail "main moved over a range the gate did not pass"
fi
[[ ${out} == *"${hooks}/history_gate.sh --record-in"* ]] \
  || fail "the refusal does not name the installed gate: ${out}"
# Other refs pass.
git update-ref refs/heads/elsewhere "$(git rev-parse untested)"
git checkout -q main
record "${base}" "$(git rev-parse clean)"
# The guard wants a clean checkout (rule-main-checkout-never-dirty); out/ is
# this test's own scratch directory.
echo out/ >>"$(git rev-parse --git-path info/exclude)"
git merge -q --ff-only clean || fail "main did not move over a passed range"
if git update-ref refs/heads/main "${base}" 2>/dev/null; then
  fail "main moved backwards"
fi
if git update-ref -d refs/heads/main 2>/dev/null; then
  fail "main was deleted"
fi

# A tip cannot switch the guard off: the hook git runs is the guard's copy,
# not the one the tip's work tree holds, and it refreshes from main only after
# main has moved.
git checkout -q -b evil main
change "switch the guard off" sh -c \
  'printf "cat >/dev/null\nexit 0\n" >tools/githooks/reference-transaction'
git checkout -q main
if git merge -q --ff-only evil 2>/dev/null; then
  fail "a tip's own hook let main move"
fi
git reset -q --hard
copy="$(git rev-parse --git-common-dir)/hooks/reference-transaction"
cmp -s "${copy}" tools/githooks/reference-transaction \
  || fail "the guard's copy changed"

# `Local-tests-deferred: REASON` (russ, 2026-12-11): work that moves tests off
# this machine is judged on the tests that run remotely: the tagged
# (no-remote-exec) tests are left out of the range's AFTER run and
# listed, with the command that runs them after landing, if every code commit
# of the range carries it. It is refused unless the reason
# names the tag or a need, nothing under dcfs/ changes, and test/qemu or
# third_party/linux does.
git checkout -q -b deferred-base "${base}"
mkdir -p test/qemu third_party/linux dcfs
echo "# runner" >test/qemu/run-qemu.sh
echo "# kernel" >third_party/linux/config
echo "# daemon" >dcfs/BUILD.bazel
git add -A && git commit -q -m "a runner" -m "Co-Authored-By: N/A"
dbase=$(git rev-parse HEAD)
deferred_count=0
# A deferred commit on its own branch from DBASE: appends a line to each FILE,
# adds a test (so that it is judged) and a line of code (so that it has
# behaviour), and carries the trailer with REASON.
deferred_commit() { # SUBJECT REASON FILE...
  local subject=$1 reason=$2 file
  shift 2
  git checkout -q -b "deferred-$((++deferred_count))" "${dbase}"
  for file; do
    printf '# %s\n' "${subject}" >>"${file}"
  done
  printf 'def test_more(self):\n    pass\n' >>more_test.py
  printf '# %s\n' "${subject}" >>lib.py
  git add -A
  git commit -q -m "${subject}" -m "Local-tests-deferred: ${reason}
Co-Authored-By: N/A"
}
gate_out() { # runs the gate on DBASE..HEAD with the stub, output kept
  HISTORY_GATE_TOOLS="${stub}" "${gate}" "$@" "${dbase}" HEAD 2>&1
}
tagged_queries() { cat "${TREE_LOG}.tagged" 2>/dev/null || true; }

rm -f "${TREE_LOG}.tagged" "${TREE_LOG}" "${TREE_LOG}.queryenv"
deferred_commit "the runner moves to one cpu" "smp: one cpu" \
  test/qemu/run-qemu.sh
out=$(FAKE_TAGGED=$'//test/qemu:a_test\n//test/qemu:b_test' gate_out) \
  || fail "a deferred commit was refused: ${out}"
for want in "Local-tests-deferred: smp: one cpu" "//test/qemu:a_test" \
  "//test/qemu:b_test" "not run for this range" \
  "bazel test --config=remote //test/qemu:a_test //test/qemu:b_test"; do
  [[ ${out} == *"${want}"* ]] || fail "no '${want}' in: ${out}"
done
# AFTER leaves them out too (the range's own tests and the roots), but not the
# named tree checks, which are all tagged: they run, unfiltered.
grep every_test "${TREE_LOG}" \
  | grep -qF -- '--test_tag_filters=-no-remote-exec' \
  || fail "AFTER ran the tagged tests: $(cat "${TREE_LOG}")"
checks=$(grep -v every_test "${TREE_LOG}" | grep -F -- '//tools:format_test')
[[ ${checks} == *"//tools:test_scope_test"* \
  && ${checks} != *test_tag_filters* ]] \
  || fail "a deferred range filtered out the tree checks: $(cat "${TREE_LOG}")"
[[ $(tagged_queries) == "attr(tags, 'no-remote-exec', tests(set("* ]] \
  || fail "the tagged tests were not asked for: $(tagged_queries)"
# That query is cheap: it takes no landing lock, so it ran without the variable.
[[ -s "${TREE_LOG}.queryenv" ]] && ! grep -qv '^unset$' "${TREE_LOG}.queryenv" \
  || fail "the tagged query ran with the landing variable: $(
    cat "${TREE_LOG}.queryenv" 2>&1)"
grep every_test "${TREE_LOG}" | grep -qF -- '--config=remote' \
  || fail "a deferred commit lost its other flags: $(cat "${TREE_LOG}")"
# A deferred commit with an ordinary one that touches tests too: the range is
# not deferred, and no run leaves a test out.
rm -f "${TREE_LOG}"
printf '# ordinary\n' >>lib.py
printf 'def test_other(self):\n    pass\n' >>more_test.py
git add -A && git commit -q -m "an ordinary commit" -m "Co-Authored-By: N/A"
out=$(gate_out) || fail "a deferred then an ordinary commit: ${out}"
grep -qF -- '--test_tag_filters=no-remote-exec -- //x:every_test' \
  "${TREE_LOG}" && [[ ${out} != *"not run for this range"* ]] \
  || fail "the filter reached a range with an ordinary commit: ${out}"
# Two deferred commits that touch tests: one deferred range.
git checkout -q -b two_deferred "${dbase}"
for n in 1 2; do
  printf '# %s\n' "${n}" >>test/qemu/run-qemu.sh
  printf 'def test_%s(self):\n    pass\n' "${n}" >>more_test.py
  printf '# %s\n' "${n}" >>lib.py
  git add -A
  git commit -q -m "deferred ${n}" -m "Local-tests-deferred: smp: x
Co-Authored-By: N/A"
done
rm -f "${TREE_LOG}"
out=$(gate_out) || fail "two deferred commits were refused: ${out}"
[[ $(grep -c test_tag_filters "${TREE_LOG}") == 1 ]] \
  || fail "a deferred range did not leave the tests out: ${out}"
# Run with --local the trailer leaves the tagged tests out all the same.
rm -f "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" --local "${dbase}" HEAD~1 2>&1) \
  || fail "a deferred commit was refused with --local: ${out}"
grep -qF -- '--test_tag_filters=-no-remote-exec -- //x:every_test' \
  "${TREE_LOG}" || fail "--local: $(cat "${TREE_LOG}")"
# Without the trailer nothing changes, and no query reads the tags.
git checkout -q -b plain "${dbase}"
printf '# plain\n' >>test/qemu/run-qemu.sh
printf 'def test_more(self):\n    pass\n' >>more_test.py
printf '# plain\n' >>lib.py
git add -A && git commit -q -m "a plain commit" -m "Co-Authored-By: N/A"
rm -f "${TREE_LOG}" "${TREE_LOG}.tagged"
out=$(gate_out) || fail "a plain commit was refused: ${out}"
grep -qF -- '--test_tag_filters=no-remote-exec -- //x:every_test' \
  "${TREE_LOG}" || fail "a commit without the trailer left tests out"
[[ ${out} != *"not run for this range"* && -z $(tagged_queries) ]] \
  || fail "a plain commit reads the tags: ${out}"
# A reason that names neither the tag nor a need is refused, and a word that
# only contains a need is no need.
deferred_commit "a vague reason" "it is faster" test/qemu/run-qemu.sh
HISTORY_GATE_TOOLS="${stub}" expect 1 "must name no-remote-exec or a need" \
  "${dbase}" HEAD
deferred_commit "a part of a word" "smpx and xsmp" test/qemu/run-qemu.sh
HISTORY_GATE_TOOLS="${stub}" expect 1 "must name no-remote-exec or a need" \
  "${dbase}" HEAD
# Nothing under dcfs/ may change, a BUILD file included.
deferred_commit "a product change" "smp: one cpu" test/qemu/run-qemu.sh \
  dcfs/product.cc
HISTORY_GATE_TOOLS="${stub}" expect 1 "changes dcfs/product.cc" \
  "${dbase}" HEAD
# A path git quotes (a byte beyond ASCII) is still a path under dcfs/.
quoted=$'dcfs/na\303\257ve.cc'
deferred_commit "a quoted product path" "smp: one cpu" test/qemu/run-qemu.sh \
  "${quoted}"
HISTORY_GATE_TOOLS="${stub}" expect 1 "changes ${quoted}" "${dbase}" HEAD
deferred_commit "the daemon's build" "no-remote-exec: untag" \
  test/qemu/run-qemu.sh dcfs/BUILD.bazel
HISTORY_GATE_TOOLS="${stub}" expect 1 "changes dcfs/BUILD.bazel" \
  "${dbase}" HEAD
# It needs a change under test/qemu or third_party/linux, and either will do.
deferred_commit "an unrelated change" "smp: one cpu" tools/other_tool.py
HISTORY_GATE_TOOLS="${stub}" expect 1 "needs a change under test/qemu" \
  "${dbase}" HEAD
deferred_commit "an own kernel" "real_time: an own kernel" \
  third_party/linux/config
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${dbase}" HEAD
# A tag set that cannot be read refuses the commit: nothing is left out unseen.
deferred_commit "the runner once more" "smp: one cpu" test/qemu/run-qemu.sh
FAKE_TAGGED_STATUS=1 HISTORY_GATE_TOOLS="${stub}" expect 1 \
  "cannot be read at the commit, so none is left out" "${dbase}" HEAD
git checkout -q main

# A deferred range is one whose every code commit carries the trailer: a
# commit that changes dcfs/ with no trailer beside a deferred one is no
# deferred range, and nothing is left out.
git checkout -q -b deferred_beside_dcfs "${dbase}"
printf '# test\n' >>test/qemu/run-qemu.sh
printf 'def test_d(self):\n    pass\n' >>more_test.py
printf '# d\n' >>lib.py
git add -A
git commit -q -m "deferred" -m "Local-tests-deferred: smp: x
Co-Authored-By: N/A"
printf '// x\n' >dcfs/x.cc
git add -A && git commit -q -m "daemon change" -m "Co-Authored-By: N/A"
rm -f "${TREE_LOG}"
out=$(gate_out) || fail "a deferred commit beside a dcfs one: ${out}"
grep -qF -- '--test_tag_filters=no-remote-exec -- //x:every_test' \
    "${TREE_LOG}" && [[ ${out} != *"not run for this range"* ]] \
  || fail "a dcfs/ commit rode in a deferred range: ${out}"

# A deferred range is one whose EVERY commit carries the trailer (russ,
# 2026-12-12: "Every commit in the stack needs the trailer"): a docs-only
# commit without it, beside a deferred code commit, leaves nothing out.
git checkout -q -b deferred_docs_without "${dbase}"
printf '# test\n' >>test/qemu/run-qemu.sh
printf 'def test_d(self):\n    pass\n' >>more_test.py
printf '# d\n' >>lib.py
git add -A
git commit -q -m "deferred" -m "Local-tests-deferred: smp: x
Co-Authored-By: N/A"
echo more >>README.md
git add -A && git commit -q -m "docs" -m "Co-Authored-By: N/A"
rm -f "${TREE_LOG}"
out=$(gate_out) || fail "a deferred commit beside a docs one: ${out}"
grep -qF -- '--test_tag_filters=no-remote-exec -- //x:every_test' \
    "${TREE_LOG}" && [[ ${out} != *"not run for this range"* ]] \
  || fail "a docs commit without the trailer rode in a deferred range: ${out}"
# With the trailer on the docs commit too, the range is deferred; a docs-only
# commit changes nothing under test/qemu, and needs only a reason naming a need.
git commit -q --amend -m "docs" -m "Local-tests-deferred: smp: docs
Co-Authored-By: N/A"
rm -f "${TREE_LOG}"
out=$(gate_out) || fail "a docs commit with the trailer was refused: ${out}"
[[ ${out} == *"not run for this range"* ]] \
  || fail "a range whose every commit carries the trailer: ${out}"
# Its reason must still name a need.
git commit -q --amend -m "docs" -m "Local-tests-deferred: it is faster
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 1 "must name no-remote-exec or a need" \
  "${dbase}" HEAD

# The roots are read as test_scope_test reads them: whitespace stripped.
git checkout -q -b roots_spaced "${base}"
change "spaced roots" sh -c \
  'printf "TEST_ROOT_PACKAGES = [\n\t\"x\", \n  \"y\",\n]\n" \
    >tools/test_roots.bzl'
rm -f "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
grep -qF -- '-- //x:every_test //y:every_test -//tools/embeddings' \
  "${TREE_LOG}" || fail "a spaced root was dropped: $(cat "${TREE_LOG}")"

# AFTER's whole-tree run is two Bazel invocations: the remote part (the tests
# that run on BuildBuddy: weight 0 to the wrapper, which takes no landing lock
# for it, with the landing variable left set) and the local part (the
# no-remote-exec tests alone, which takes one). Each target is in one of
# them: FAKE_NRE tags b_test.
git checkout -q -b split_after "${base}"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
split_env() {
  TREE_PASSED="//x:a_test //x:b_test" FAKE_NRE="//x:b_test //x:l_test" \
    HISTORY_GATE_TOOLS="${stub}" "$@"
}
rm -f "${TREE_LOG}" "${TREE_LOG}.env" "${root}/cheap_env"
out=$(split_env "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range with a tagged and an untagged test was refused: ${out}"
# One invocation per part, all with the landing variable, and all naming
# --test_summary=short (a lane's own rc may say terse, which prints no line for
# a passing test); the tagged b_test is reported by the local part and not the
# remote one, the untagged a_test the reverse.
remote_runs=$(grep -c -- '--test_tag_filters=-no-remote-exec' "${TREE_LOG}.env")
local_runs=$(grep -c -- '--test_tag_filters=no-remote-exec' "${TREE_LOG}.env")
[[ ${remote_runs} == 1 && ${local_runs} == 1 ]] \
  || fail "AFTER was not a remote and a local part: $(cat "${TREE_LOG}.env")"
! grep -qv -- '--test_summary=short' "${TREE_LOG}.env" \
  || fail "a test run did not name --test_summary=short: $(
    cat "${TREE_LOG}.env")"
# The whole output keeps INFO lines, so no run may name --announce_rc: it
# would print ~/.bazelrc's BuildBuddy key header there.
! grep -q -- '--announce_rc' "${TREE_LOG}.env" \
  || fail "a test run named --announce_rc: $(cat "${TREE_LOG}.env")"
! grep -qv '^1 ' "${TREE_LOG}.env" \
  || fail "a part or a check ran without the landing variable: $(
    cat "${TREE_LOG}.env")"
# Only AFTER holds a landing lock: the cheap checks before it (the gated-files
# and weakens tools) ran without the variable.
[[ -s "${root}/cheap_env" ]] && ! grep -qv ' unset$' "${root}/cheap_env" \
  || fail "a cheap check ran with the landing variable: $(
    cat "${root}/cheap_env" 2>&1)"
grep -- '--test_tag_filters=-no-remote-exec' "${TREE_LOG}.env" \
  | grep -q '| .*//x:a_test' \
  || fail "the remote part did not run a_test: $(cat "${TREE_LOG}.env")"
! grep -- '--test_tag_filters=-no-remote-exec' "${TREE_LOG}.env" \
  | grep -q '| .*//x:b_test' \
  || fail "the remote part ran the tagged b_test: $(cat "${TREE_LOG}.env")"
grep -- '--test_tag_filters=no-remote-exec' "${TREE_LOG}.env" \
  | grep -q '| .*//x:b_test' \
  || fail "the local part did not run b_test: $(cat "${TREE_LOG}.env")"
! grep -- '--test_tag_filters=no-remote-exec' "${TREE_LOG}.env" \
  | grep -q '| .*//x:a_test' \
  || fail "the local part ran the untagged a_test: $(cat "${TREE_LOG}.env")"
# A failure in either part refuses; the other part still ran.
rm -f "${TREE_LOG}.env"
FAKE_NRE="//x:l_fail" TREE_FAIL=//x:r_fail TREE_STATUS_REMOTE=3 \
  HISTORY_GATE_TOOLS="${stub}" expect 1 "//x:r_fail fails at" "${base}" HEAD
[[ $(grep -c -- '--test_tag_filters=no-remote-exec' "${TREE_LOG}.env") == 1 ]] \
  || fail "a failed remote part stopped the local part:" \
    "$(cat "${TREE_LOG}.env")"
FAKE_NRE="//x:l_fail" TREE_FAIL=//x:l_fail TREE_STATUS_LOCAL=3 \
  HISTORY_GATE_TOOLS="${stub}" expect 1 "//x:l_fail fails at" "${base}" HEAD
# Both parts' failures are named in one refusal.
out=$(FAKE_NRE="//x:l_fail" TREE_FAIL=//x:r_fail TREE_STATUS_REMOTE=3 \
  TREE_STATUS_LOCAL=3 HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD \
  2>&1) || true
[[ ${out} == *"//x:r_fail fails at"* ]] \
  || fail "a failure of the remote part was not named: ${out}"
# The remote part with nothing left is no verdict; the local part's is not.
TREE_STATUS_REMOTE=4 HISTORY_GATE_TOOLS="${stub}" expect 2 "no verdict" \
  "${base}" HEAD
TREE_STATUS_LOCAL=4 HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
# Any other exit 1 is no verdict.
TREE_STATUS=1 HISTORY_GATE_TOOLS="${stub}" expect 2 "no verdict" "${base}" HEAD
# With --local there is one invocation of the tree, with no filter and the
# landing lane: nothing is split. A deferred range runs its remote part alone,
# with no landing lane.
rm -f "${TREE_LOG}" "${TREE_LOG}.env"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED --local "${base}" HEAD
[[ $(grep -c every_test "${TREE_LOG}.env") == 1 ]] \
  && ! grep -q test_tag_filters "${TREE_LOG}.env" \
  && ! grep -qv '^1 ' "${TREE_LOG}.env" \
  || fail "--local split the tree: $(cat "${TREE_LOG}.env")"
git checkout -q -b split_deferred "${dbase}"
printf '# one\n' >>test/qemu/run-qemu.sh
printf 'def test_one(self):\n    pass\n' >>more_test.py
printf '# one\n' >>lib.py
git add -A
git commit -q -m "deferred" -m "Local-tests-deferred: smp: x
Co-Authored-By: N/A"
rm -f "${TREE_LOG}" "${TREE_LOG}.env"
out=$(gate_out) || fail "a deferred range was refused: ${out}"
! grep -q -- '--test_tag_filters=no-remote-exec' "${TREE_LOG}.env" \
  && [[ $(grep -c '^1 .*every_test' "${TREE_LOG}.env") == 1 ]] \
  || fail "a deferred range ran a local part: $(cat "${TREE_LOG}.env")"
[[ ${out} != *"AFTER local part"* ]] \
  || fail "a deferred range reported a local part: ${out}"

# The gate shows what a reader needs, not a line per test: all of Bazel's output
# is in the log file it names.
git checkout -q split_after
rm -f "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "the range was refused: ${out}"
log=$(sed -n "s/^history gate: Bazel's whole output is in //p" <<<"${out}")
[[ -s ${log} ]] && grep -q 'PASSED in' "${log}" \
  && ! grep -q 'PASSED in' <<<"${out}" \
  || fail "the output is not short, or the log is missing: ${out}"
rm -f "${log}"

# Every refusal that needs no test run is printed in one run, before AFTER
# starts: a bad subject, a lowered baseline and a weakened test.
git checkout -q -b three_problems "${base}"
git commit -q --allow-empty -m "no co-author"
change "lower the baseline" sed -i 's/90.00/89.00/' dcfs/coverage_baseline.txt
change "weaken a test" sed -i 's/value(), 1)/value(), 2)/' lib_test.py
rm -f "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a range with three problems passed: ${out}"
for want in "missing Co-Authored-By trailer" "gated_files_tool refused" \
  "weakens_tool refused"; do
  [[ ${out} == *"${want}"* ]] || fail "no '${want}' in the refusals: ${out}"
done
[[ ! -e ${TREE_LOG} ]] || fail "AFTER ran after the cheap checks refused"
# A weakened test and the refusals of two deferred commits are listed together.
git checkout -q -b three_deferred "${dbase}"
printf '# vague\n' >>test/qemu/run-qemu.sh
sed -i 's/value(), 1)/value(), 2)/' lib_test.py
git add -A
git commit -q -m "vague and weakened" -m "Local-tests-deferred: it is faster
Co-Authored-By: N/A"
printf '// x\n' >dcfs/x.cc
printf '# smp\n' >>test/qemu/run-qemu.sh
git add -A
git commit -q -m "daemon change" -m "Local-tests-deferred: smp: x
Co-Authored-By: N/A"
rm -f "${TREE_LOG}" "${TREE_LOG}.tagged"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${dbase}" HEAD 2>&1) \
  && fail "a range with three deferred problems passed: ${out}"
for want in "weakens_tool refused" "must name no-remote-exec or a need" \
  "changes dcfs/x.cc"; do
  [[ ${out} == *"${want}"* ]] || fail "no '${want}' in the refusals: ${out}"
done
[[ ! -e ${TREE_LOG} && ! -e ${TREE_LOG}.tagged ]] \
  || fail "a stage ran after the cheap checks refused"
# One line per stage, `history gate: time: STAGE SECONDS s`, and the count of
# the tests run against served from Bazel's cache for each part of AFTER; the
# tests that ran (not cached) for over 300 s, slowest first.
git checkout -q split_after
out=$(TREE_PASSED="//x:r_test //x:r2_test //x:c_test,cached //x:b_test" \
  FAKE_NRE="//x:b_test" \
  FAKE_LINES="//x:slow_a   PASSED in 412.3s
//x:cached_c   (cached) PASSED in 800.0s
//x:slow_b   PASSED in 900.5s
//x:fast_d   PASSED in 299.9s" \
  HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range with slow tests was refused: ${out}"
# The wrapper's wait for admission is inside the tool builds' time, and the gate
# cannot see it, so the line says so.
for stage in "tools built \(with any wait for admission\)" "range checks" \
  "AFTER remote part" "AFTER local part" "tree checks" total; do
  [[ ${out} =~ history\ gate:\ time:\ ${stage}\ [0-9]+\ s ]] \
    || fail "no time line for ${stage}: ${out}"
done
for want in \
  "tests: AFTER remote part: 2 run, 1 served from Bazel's cache" \
  "tests: AFTER local part: 1 run, 0 served from Bazel's cache" \
  "AFTER: PASSED 4 tests, 3 run, 1 served"; do
  [[ ${out} == *"history gate: ${want}"* ]] || fail "no '${want}': ${out}"
done
slow=$(grep '^history gate: slow: ' <<<"${out}")
[[ ${slow} == "history gate: slow: //x:slow_b 900.5 s
history gate: slow: //x:slow_a 412.3 s" ]] \
  || fail "the slow tests were not listed slowest first, executed only: ${slow}"
# The report is no verdict: a range with no slow test prints no such line.
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a plain range was refused: ${out}"
[[ ${out} != *"history gate: slow:"* ]] || fail "a slow line with no slow test"

# A refusal collected before a step that gives no verdict is not lost: the
# gate exits 2 and says what it had found.
mkdir "${root}/stub_crash"
ln -s "${tools}/gated_files_tool" "${root}/stub_crash/"
echo "exit 5" >"${root}/stub_crash/weakens_tool"
chmod +x "${root}/stub_crash/weakens_tool"
git checkout -q -b crash_after_refusal "${base}"
git commit -q --allow-empty -m "no co-author"
change "docs" sh -c 'echo more >>README.md'
HISTORY_GATE_TOOLS="${root}/stub_crash" expect 2 \
  "weakens_tool gave no verdict" "${base}" HEAD
out=$(HISTORY_GATE_TOOLS="${root}/stub_crash" "${gate}" "${base}" HEAD 2>&1) \
  || true
[[ ${out} == *"also refused: "*"has a commit that fails"* ]] \
  || fail "a no verdict lost the refusals found before it: ${out}"

# A SIGTERM ends the tool the gate started, by its pid, before the checkout is
# put back: the lane is on its branch after the gate ends, and nothing it
# started keeps running to move it again.
git checkout -q split_after
branch=$(git symbolic-ref HEAD)
mkdir "${root}/stub_hang"
ln -s "${tools}/gated_files_tool" "${root}/stub_hang/"
printf 'echo "$$" >"%s"\nexec sleep 3600\n' "${root}/stub_fifo" \
  >"${root}/stub_hang/weakens_tool"
chmod +x "${root}/stub_hang/weakens_tool"
mkfifo "${root}/stub_fifo"
HISTORY_GATE_TOOLS="${root}/stub_hang" "${gate}" "${base}" HEAD \
  >"${root}/hang.out" 2>&1 &
gatepid=$!
read -r stubpid <"${root}/stub_fifo"
kill -TERM "${gatepid}"
status=0
wait "${gatepid}" || status=$?
rm -f "${root}/stub_fifo"
if kill -0 "${stubpid}" 2>/dev/null; then
  kill "${stubpid}"
  fail "the tool the gate started outlived its SIGTERM"
fi
[[ $(git symbolic-ref -q HEAD) == "${branch}" ]] \
  || fail "a SIGTERM left the checkout off its branch: $(git rev-parse HEAD)"
((status == 143)) || fail "the gate ended with ${status}, not 143"

# A deferred commit that changes only a row (evidence, no test) needs no change
# under test/qemu: the row its subject names is no test.
git checkout -q -b deferred_row "${dbase}"
mkdir -p docs/plan/followups
printf 'F9999\t2026-12-12\tx\ty\tz\topen\n' >docs/plan/followups/F9999.tsv
git add -A
git commit -q -m "F9999: a row" -m "Local-tests-deferred: smp: a row
Co-Authored-By: N/A"
out=$(gate_out) || fail "a deferred row-only commit was refused: ${out}"
[[ ${out} == *"not run for this range"* ]] \
  || fail "a deferred row-only commit was not deferred: ${out}"

# A TIP whose gate drops BASE's re-run and every reason passes when its own
# gate is started, but the installed copy, main's, still refuses it.
git checkout -q -b noreexec main
change "a gate that judges itself" sh -c \
  "sed -i '/^# BASE.s gate judges/,/^fi\$/d' tools/history_gate.sh
  sed -i 's/^refuse() {.*}\$/refuse() { :; }/' tools/history_gate.sh"
! grep -q HISTORY_GATE_AT_BASE tools/history_gate.sh || fail "the re-run"
change "weaken a test" sed -i 's/value(), 1)/value(), 2)/' lib_test.py
main_at=$(git rev-parse main)
export HISTORY_GATE_TOOLS="${stub}"
GATE=tools/history_gate.sh expect 0 PASSED "${main_at}" HEAD
GATE="${hooks}/history_gate.sh" expect 1 "weakens_tool refused" \
  "${main_at}" HEAD
git checkout -q main

# A passed range that changes the hook and the gate refreshes the guard's
# copies once main has moved.
git checkout -q -b newhook main
change "a harmless hook change" sh -c \
  'echo "# harmless" >>tools/githooks/reference-transaction'
change "a harmless gate change" sh -c \
  'echo "# harmless" >>tools/history_gate.sh'
git checkout -q main
record "$(git rev-parse main)" "$(git rev-parse newhook)"
git merge -q --ff-only newhook || fail "main did not take the new hook"
cmp -s "${copy}" tools/githooks/reference-transaction \
  || fail "the guard's copy was not refreshed"
cmp -s "${hooks}/history_gate.sh" tools/history_gate.sh \
  || fail "the gate's copy was not refreshed"
echo PASS
