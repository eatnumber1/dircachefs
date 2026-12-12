#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of tools/history_gate.sh and tools/githooks/reference-transaction
# in a scratch git repository: each tool refuses its own bad range, a clean
# range passes, the split of a commit and the tests-only pair reach
# test_first_tool as they should, the tree-wide checks run at TIP, and the
# hook moves main only over a range the gate passed.
#
# Usage: history_gate_test.sh GATE HOOK INSTALL_HOOKS TEST_FIRST_TOOL
#                             WEAKENS_TOOL GATED_FILES_TOOL CI_YML
#                             COMMIT_SUBJECTS
set -euo pipefail

gate=$(realpath "$1")
hook=$(realpath "$2")
install=$(realpath "$3")
subjects=$(realpath "$8")
shift
root=$(mktemp -d)
trap 'rm -rf "${root}"' EXIT
tools="${root}/tools"
mkdir "${tools}"
ln -s "$(realpath "$3")" "${tools}/test_first_tool"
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
echo 'tools/gated_files.txt | the list' >tools/gated_files.txt
printf 'def value():\n    return 1\n' >lib.py
printf 'def test_value(self):\n    self.assertEqual(value(), 1)\n' >lib_test.py
echo docs >README.md
# BASE's Bazel gate, through which the gate runs the tree-wide checks at TIP:
# a fake that logs the commit, tree, Bazel wrapper and arguments it ran with
# and exits TREE_STATUS (3: Bazel's tests failed), printing Bazel's summary
# line for the target TREE_FAIL with the verdict TREE_VERDICT (FAILED). Its
# queries of a judged commit's test graph (over BASE's test roots) answer
# nothing.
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
        print(os.environ.get("FAKE_TAGGED", ""))
        sys.exit(int(os.environ.get("FAKE_TAGGED_STATUS", "0")))
    sys.exit(0)
if sys.argv[1:3] != ["bazel", "test"]:
    sys.exit("fake bazel: %s" % sys.argv[1:])
with open(os.environ["TREE_LOG"], "a") as log:
    log.write("%s %s %s %s\n" % (
        git("rev-parse", "HEAD"), git("rev-parse", "HEAD^{tree}"),
        os.environ.get("BAZELISK_SKIP_WRAPPER"), " ".join(sys.argv[3:])))
if os.environ.get("TREE_FAIL"):
    print("%-60s %s in 0.1s" % (os.environ["TREE_FAIL"],
          os.environ.get("TREE_VERDICT", "FAILED")), file=sys.stderr)
sys.exit(int(os.environ.get("TREE_STATUS", "0")))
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

git checkout -q -b weakened "${base}"
change "weaken a test" sed -i 's/value(), 1)/value(), 2)/' lib_test.py
refuses "weakens_tool refused"

git checkout -q -b untested "${base}"
change "change behaviour" sed -i 's/return 1/return 2/' lib.py
refuses "changes behaviour (lib.py) with no test"
# A commit that changes code and has no test of its own is refused at once,
# before any Bazel run, and the refusal says what would let it through.
msg="add a test, a No-behaviour-change trailer,"
msg+=" or name the failing test with Fixes-test:"
refuses "${msg}"

# The split and the pair reach test_first_tool; a stub stands in for its run,
# which needs Bazel, and logs what it was given.
# A judged run forces no test local: a test unfit for emulation carries the
# no-remote-exec tag itself (//tools:no_remote_exec_budgets_test and
# //tools:no_remote_exec_accel_test keep the tags honest), so an untagged
# test's remote result is a verdict. The Bazel also keeps test.xml.
judged_flags() {
  local flag
  for flag in --modify_execution_info=TestRunner=+no-remote-exec \
    --test_env=DCFS_JUDGE=kvm; do
    ! grep -qxF -- "${flag}" "${root}/flags" \
      || fail "a judged test_first_tool ran its Bazel with ${flag}"
  done
  grep -qxF -- '--remote_download_regex=.*/test\.xml$' "${root}/flags" \
    || fail "a judged test_first_tool ran its Bazel without test.xml"
}
stub="${root}/stub"
mkdir "${stub}"
ln -s "${tools}/weakens_tool" "${tools}/gated_files_tool" "${stub}/"
cat >"${stub}/test_first_tool" <<EOF
#!/bin/bash
for arg; do
  case \${arg} in
    --non_test_files) exec "${tools}/test_first_tool" "\$@" ;;
    --green_only) green=1 ;;
    --fixes_test=*) fixes=\${arg#*=} ;;
    --first=*) first=\${arg#*=} ;;
    --last=*) last=\${arg#*=} ;;
    # Like the real flag: comma-separated, and the last occurrence wins.
    --bazel_flag=*) echo "\${arg#*=}" | tr , '\\n' >"${root}/flags"
      flagsline=\${arg#*=} ;;
  esac
done
echo "\${last:-none} \${flagsline:-}" >>"${root}/flags_log"
if [[ -n \${green} ]]; then
  # A waived commit: its parent is FIRST, and no stage runs there.
  echo "green \${first} \$(git rev-parse "\${last}^")" >>"${root}/log"
  [[ -z \${fixes} ]] || echo "fixes \${fixes}" >>"${root}/log"
  status=\$(cat "${root}/stub_exit" 2>/dev/null || echo 0)
  [[ \${status} == 3 ]] && echo "test-first: REJECTED" \
    || echo "test-first: ACCEPTED"
  exit "\${status}"
fi
{
  echo "first-parent \$(git rev-parse "\${first}^")"
  echo "first-files \$(git diff-tree --no-commit-id --name-only -r \
    "\${first}" | paste -sd' ')"
  echo "last-tree \$(git rev-parse "\${last}^{tree}")"
} >>"${root}/log"
[[ ! -e "${root}/stub_litter" ]] || touch litter
# With stub_build_refused, a split whose tests carry a BUILD file is refused,
# as a BUILD file that changes a library beside the test is.
if [[ -e "${root}/stub_build_refused" ]] \
  && git diff-tree --no-commit-id --name-only -r "\${first}" \
    | grep -q BUILD.bazel; then
  printf 'test-first: REJECTED\nrejected: a BUILD file\n'
  exit 3
fi
if [[ -e "${root}/stub_nokey" ]]; then
  echo "ERROR: PERMISSION_DENIED: Missing API key" >&2
  exit "\$(cat "${root}/stub_nokey")"
fi
status=\$(cat "${root}/stub_exit" 2>/dev/null || echo 0)
if [[ \${status} == 3 ]]; then
  echo "test-first: REJECTED"
else
  echo "test-first: ACCEPTED"
fi
exit "\${status}"
EOF
chmod +x "${stub}/test_first_tool"

git checkout -q -b clean "${base}"
change "docs" sh -c 'echo more >>README.md'
change "a new test" sh -c \
  'printf "def test_more(self):\n    pass\n" >more_test.py'
change "a rename" sed -i 's/value/the_value/g' lib.py
# Git reads trailers from the last paragraph only: the waiver and the
# co-author share it.
git commit -q --amend -m "a rename" -m "No-behaviour-change: a rename only
Co-Authored-By: N/A"
rm -f "${TREE_LOG}" "${root}/log"
HISTORY_GATE_TOOLS="${stub}" passes
# The waived commit runs its tests once, at the commit, with its parent as
# FIRST and no stage there; the test-only commit before it is no pair for it.
parent=$(git rev-parse HEAD^)
[[ $(cat "${root}/log") == "green ${parent} ${parent}" ]] \
  || fail "the waived commit was not judged green-only: $(cat "${root}/log")"
# Its failing tests refuse it, and the refusal ends the gate.
echo 3 >"${root}/stub_exit"
rm -f "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 1 "the tests that read it fail" \
  "${base}" HEAD
rm "${root}/stub_exit"
[[ ! -e ${TREE_LOG} ]] \
  || fail "the gate ran on after a refusal: $(cat "${TREE_LOG}")"
rm -f "${root}/log"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
# The tree-wide checks ran once, all of //tools but the PyPI lock check and
# the named checks whatever TIP tags them, at TIP, on TIP's tree, through
# BASE's Bazel gate with no tools/bazel wrapper, built on BuildBuddy and
# tested as the judged runs are (judged_flags): a test tagged no-remote-exec
# runs here, the rest remotely.
want="$(git rev-parse HEAD) $(git rev-parse 'HEAD^{tree}') 1"
want+=" --config=remote"
want+=" -- //tools/... -//tools/embeddings:requirements.test"
for target in repo_shape_test format_test style_checks_test \
  repo_shape_self_check_test gpl_link_test google_stubs_current_test \
  test_scope_test totw_citations_test raw_syscalls_test; do
  want+=" //tools:${target}"
done
[[ $(cat "${TREE_LOG}") == "${want}" ]] \
  || fail "the tree checks did not run once at TIP: $(cat "${TREE_LOG}")"
# A failed or timed-out test refuses the range, naming it from Bazel's
# summary, or in general when no summary line names one; any other Bazel
# failure, 4 (no test ran) too, is no verdict; HEAD is put back (expect).
# The waived commit of this range runs through the stub: the real tool needs
# Bazel for its green stage.
export HISTORY_GATE_TOOLS="${stub}"
TREE_FAIL=//tools:x_test TREE_STATUS=3 expect 1 "//tools:x_test fails at" \
  "${base}" HEAD
TREE_FAIL=//tools:y_test TREE_VERDICT=TIMEOUT TREE_STATUS=3 \
  expect 1 "//tools:y_test fails at" "${base}" HEAD
TREE_STATUS=3 expect 1 "a test under //tools fails at" "${base}" HEAD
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

# The gate that judges is BASE's, not the copy started, which may be TIP's:
# a TIP whose gate never refuses is still refused.
git checkout -q -b selfserve "${base}"
change "a lenient gate" sed -i 's/^refuse() {.*}$/refuse() { :; }/' \
  tools/history_gate.sh
grep -q '^refuse() { :; }$' tools/history_gate.sh || fail "the lenient gate"
change "change behaviour" sed -i 's/return 1/return 2/' lib.py
GATE=tools/history_gate.sh refuses "with no test"

# A Fixes-test: commit has no test of its own: its named tests (the trailers
# of the last paragraph, each a comma list) are the red stage, run at its
# parent with the parent's graph, and its readers and dependents the green one.
rm -f "${root}/log"
git checkout -q -b fixes "${base}"
change "fix with named tests" sh -c 'sed -i "s/return 1/return 2/" lib.py'
git commit -q --amend -m "fix with named tests" \
  -m "Fixes-test: //x:a_test, //x:b_test
Fixes-test: //x:c_test
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want="green ${base} ${base}"$'\n'"fixes //x:a_test,//x:b_test,//x:c_test"
[[ $(cat "${root}/log") == "${want}" ]] \
  || fail "the Fixes-test: commit was not judged with its tests:" \
    "$(cat "${root}/log")"
# The tests it names must fail first: the tool's refusal refuses the commit.
echo 3 >"${root}/stub_exit"
HISTORY_GATE_TOOLS="${stub}" expect 1 "Fixes-test:" "${base}" HEAD
rm "${root}/stub_exit"
# A value wrapped onto an indented line is one value: unfolded, not split.
rm -f "${root}/log"
git commit -q --amend -m "fix with a wrapped list" \
  -m "Fixes-test: //x:a_test,
    //x:b_test
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want="green ${base} ${base}"$'\n'"fixes //x:a_test,//x:b_test"
[[ $(cat "${root}/log") == "${want}" ]] \
  || fail "a wrapped Fixes-test: value was split: $(cat "${root}/log")"
# A commit with tests of its own and a Fixes-test: both are judged, the tests
# of its own as any commit's (split from its code) and the named ones.
rm -f "${root}/log"
git checkout -q -b fixes_and_tests "${base}"
change "fix with a test and a name" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    self.assertTrue(value() == 2)" >>lib_test.py'
git commit -q --amend -m "fix with a test and a name" \
  -m "Fixes-test: //x:a_test
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want="first-parent ${base}"$'\n'"first-files lib_test.py"
want+=$'\n'"last-tree $(git rev-parse 'HEAD^{tree}')"
want+=$'\n'"green ${base} ${base}"$'\n'"fixes //x:a_test"
[[ $(cat "${root}/log") == "${want}" ]] \
  || fail "a commit with tests and a Fixes-test: was not judged by both:" \
    "$(cat "${root}/log")"
git checkout -q fixes
rm -f "${root}/log"
# One commit cannot both change no behaviour and fix a failing test.
git commit -q --amend -m "fix and no change" -m "Fixes-test: //x:a_test
No-behaviour-change: none
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 1 "both" "${base}" HEAD
rm -f "${root}/log"

git checkout -q -b split "${base}"
rm -f "${root}/log"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    self.assertTrue(value() == 2)" >>lib_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
# The judged runs build and test on BuildBuddy: a guest test stays local by
# its no-remote-exec tag, the rest need not load this machine.
grep -qx -- '--config=remote' "${root}/flags" \
  || fail "test_first_tool ran its Bazel without --config=remote"
judged_flags
want="first-parent ${base}
first-files lib_test.py
last-tree $(git rev-parse 'HEAD^{tree}')"
[[ $(cat "${root}/log") == "${want}" ]] || fail "split: $(cat "${root}/log")"

rm "${root}/log" "${root}/flags"
git checkout -q -b pair "${base}"
change "the test" sh -c \
  'printf "def test_two(self):\n    assert value() == 2\n" >two_test.py'
change "the fix" sed -i 's/return 1/return 2/' lib.py
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want="first-parent ${base}"$'\n'"first-files two_test.py"
[[ $(head -2 "${root}/log") == "${want}" ]] || fail "pair: $(cat "${root}/log")"
grep -qx -- '--config=remote' "${root}/flags" \
  || fail "the pair's test_first_tool ran its Bazel without --config=remote"
judged_flags

# With --local the judged runs and the tree checks name no BuildBuddy: no
# --config=remote, and no --remote_download_regex, which only a remote run
# needs. A run without it is as before. The option reaches BASE's copy of the
# gate, which does the judging.
rm -f "${root}/flags" "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED --local "${base}" HEAD
[[ ! -e ${root}/flags ]] || ! grep -q remote "${root}/flags" \
  || fail "a --local judged run named a remote flag: $(<"${root}/flags")"
[[ -s ${TREE_LOG} ]] || fail "--local ran no tree checks"
! grep -q remote "${TREE_LOG}" \
  || fail "--local tree checks named a remote flag: $(<"${TREE_LOG}")"
grep -qF -- ' -- //tools/... -//tools/embeddings:requirements.test' \
  "${TREE_LOG}" || fail "--local tree checks lost their targets"
rm -f "${root}/flags" "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
grep -qx -- '--config=remote' "${root}/flags" \
  || fail "without --local, a judged run lost --config=remote"
grep -qF -- ' --config=remote -- //tools/...' "${TREE_LOG}" \
  || fail "without --local, the tree checks lost --config=remote"

# A remote run whose Bazel has no BuildBuddy key says so, not "no verdict".
# Whatever status the tool gives it: a failed build can read as a refusal (3).
for status in 1 3; do
  echo "${status}" >"${root}/stub_nokey"
  HISTORY_GATE_TOOLS="${stub}" expect 2 \
    "no BuildBuddy key: run with --local" "${base}" HEAD
done
rm "${root}/stub_nokey"

# test_first_tool's refusal (3) refuses the range; any other failure is no
# verdict (2); HEAD is put back either way (expect).
# A judged run that leaves a file behind: the tree checks would read it, not
# TIP's tree, so the gate gives no verdict.
touch "${root}/stub_litter"
HISTORY_GATE_TOOLS="${stub}" expect 2 "not clean" "${base}" HEAD
rm "${root}/stub_litter" litter
echo 3 >"${root}/stub_exit"
HISTORY_GATE_TOOLS="${stub}" expect 1 REFUSED "${base}" HEAD
echo 2 >"${root}/stub_exit"
HISTORY_GATE_TOOLS="${stub}" expect 2 "no verdict" "${base}" HEAD
rm "${root}/stub_exit"

# The first refusal ends the gate: the commit after the refused one is not
# judged, and no tree-wide check runs.
rm -f "${root}/log" "${TREE_LOG}"
git checkout -q -b refused_twice "${base}"
change "fix one with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
change "fix two with its test" sh -c 'sed -i "s/return 2/return 3/" lib.py
  echo "    assert value() == 3" >>lib_test.py'
echo 3 >"${root}/stub_exit"
HISTORY_GATE_TOOLS="${stub}" expect 1 REFUSED "${base}" HEAD
rm "${root}/stub_exit"
[[ $(grep -c '^first-parent' "${root}/log") == 1 ]] \
  || fail "the gate judged on after a refusal: $(cat "${root}/log")"
[[ ! -e ${TREE_LOG} ]] \
  || fail "the gate ran on after a refusal: $(cat "${TREE_LOG}")"

# A split refused with its BUILD files and accepted without them passes, and
# a passing range prints no REJECTED: the first try is a note.
rm -f "${root}/log"
git checkout -q -b build_retry "${base}"
change "fix with test and target" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    self.assertTrue(value() == 2)" >>lib_test.py
  echo "# the target" >BUILD.bazel'
touch "${root}/stub_build_refused"
status=0
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) || status=$?
rm "${root}/stub_build_refused"
((status == 0)) && [[ ${out} == *PASSED* ]] \
  || fail "the split without its BUILD files did not pass: ${out}"
[[ $(grep -c '^first-files' "${root}/log") == 2 ]] \
  || fail "no retry without the BUILD files: $(cat "${root}/log")"
[[ ${out} != *REJECTED* ]] || fail "a passing range printed REJECTED: ${out}"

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
git checkout -q -b pushed untested
change "docs after it" sh -c 'echo again >>README.md'
expect 1 "created main" --pushed 0000000000000000000000000000000000000000 HEAD
expect 1 "is gone" --pushed 1111111111111111111111111111111111111111 HEAD
expect 1 "no ancestor" --pushed "$(git rev-parse clean)" HEAD
expect 1 "lib.py) with no test" --pushed "${base}" HEAD
expect 1 "lib.py) with no test" --pull-request "$(git rev-parse clean)" HEAD

# The tools run as built at BASE even when a judged run rebuilds them: a fake
# Bazel "builds" each tool into the checkout's output tree, as `bazel run
# --script_path` does, and test_first_tool, run as a judge, rewrites itself
# there as a `bazel test` of a commit that changes it would. A slice further
# up the range gets the test graph of its parent's BUILD files, queried with
# BASE's Bazel gate and no tools/bazel wrapper: "fix one" rigs the gate in the
# range, to no effect.
git checkout -q -b fakebazel "${base}"
mkdir -p tools/agents
cat >tools/agents/bazel_gate.py <<'PY'
import os, subprocess, sys
out = os.path.join(os.getcwd(), "out", "bin")
graph = "graph at %s\n" % subprocess.run(
    ["git", "rev-parse", "HEAD"], capture_output=True, text=True,
    check=True).stdout.strip()
if sys.argv[2] == "query":
    # Bazelisk would run a tools/bazel of the checkout unless told not to.
    if os.environ.get("BAZELISK_SKIP_WRAPPER") != "1":
        graph = "a tools/bazel wrapper ran\n"
    sys.stdout.write(graph)
    sys.exit(0)
if sys.argv[2] == "test":
    sys.exit(0)
if sys.argv[2] == "build":
    os.makedirs(os.path.join(out, "tools"), exist_ok=True)
    for name in ("test_graph", "test_list"):
        with open(os.path.join(out, "tools", name), "w") as made:
            made.write(graph)
    if not os.path.islink("bazel-bin"):
        os.symlink(out, "bazel-bin")
    sys.exit(0)
script = next(a.split("=", 1)[1] for a in sys.argv
              if a.startswith("--script_path="))
name = sys.argv[-1].split(":")[1]
binary = os.path.join(out, "tools", name)
os.makedirs(binary + ".runfiles/_main", exist_ok=True)
with open(os.path.join(os.environ["FAKE_TOOLS"], name)) as source:
    text = source.read().replace("@OUT@", out)
with open(binary, "w") as made:
    made.write(text)
os.chmod(binary, 0o755)
with open(script, "w") as made:
    made.write("cd %s.runfiles/_main && \\\n  exec env \\\n  %s \"$@\"\n"
               % (binary, binary))
os.chmod(script, 0o755)
PY
printf 'TEST_ROOT_PACKAGES = [\n    "x",\n]\n' >tools/test_roots.bzl
printf 'out/\nbazel-bin\n' >.gitignore
change "a fake Bazel" true
fakebase=$(git rev-parse HEAD)
fake="${root}/fake"
mkdir "${fake}"
cat >"${fake}/test_first_tool" <<SH
mark=base
graph=none
for arg; do
  case \${arg} in
    --non_test_files) exec "${tools}/test_first_tool" "\$@" ;;
    --test_graph=*) graph=\$(cat "\${arg#*=}") ;;
    --last_test_graph=*) cat "\${arg#*=}" >>"${root}/lastmarks" ;;
    --green_only) echo green >>"${root}/greens" ;;
  esac
done
echo "\${mark} \${graph}" >>"${root}/marks"
sed -i 's/^mark=base/mark=rebuilt/' @OUT@/tools/test_first_tool
SH
for tool in weakens_tool gated_files_tool; do
  printf 'exec %q "$@"\n' "${tools}/${tool}" >"${fake}/${tool}"
done
change "fix one" sh -c 'sed -i "s/return 1/return 2/" lib.py
  sed -i "s/^graph = .graph at/graph = \"rigged\" or \"graph at/" \
    tools/agents/bazel_gate.py
  echo "    assert value() == 2" >>lib_test.py'
grep -q rigged tools/agents/bazel_gate.py || fail "the rigged gate"
change "fix two" sh -c 'sed -i "s/return 2/return 3/" lib.py
  echo "    assert value() == 3" >>lib_test.py'
FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 0 PASSED \
  --record-in "${root}/main" "${fakebase}" HEAD
base=${fakebase} recorded "${root}/main" || fail "--record-in wrote no record"
want="base none"$'\n'"base graph at $(git rev-parse HEAD^)"
[[ $(cat "${root}/marks") == "${want}" ]] \
  || fail "a judged run used a rebuilt tool or BASE's graph:" \
    "$(<"${root}/marks")"
# Each judged run gets the graph of its commit too, for the tests of its code.
want="graph at $(git rev-parse HEAD^)"$'\n'"graph at $(git rev-parse HEAD)"
[[ $(cat "${root}/lastmarks") == "${want}" ]] \
  || fail "a judged run lacked its commit's graph: $(<"${root}/lastmarks")"

# A waived commit directly on BASE is judged green-only with its own commit's
# graph, so the tests it adds are found: the parent's graph is BASE's, which
# lacks them. With no deleted file the parent's graph is not queried: the
# commit's serves for both (--test_graph's readers of a deleted file are the
# only use of the parent's).
rm -f "${root}/marks" "${root}/lastmarks" "${root}/greens"
git checkout -q -b waived_on_base "${fakebase}"
change "a test and a rename" sh -c \
  'sed -i "s/value/the_value/g" lib.py
  printf "def test_new(self):\n    assert the_value() == 1\n" >new_test.py
  echo data >old.txt
  echo moved >old_moved.txt'
git commit -q --amend -m "a test and a rename" -m "No-behaviour-change: a rename
Co-Authored-By: N/A"
added=$(git rev-parse HEAD)
FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 0 PASSED \
  "${fakebase}" HEAD
[[ $(cat "${root}/greens") == green ]] \
  || fail "the waived commit's tests did not run green-only"
[[ $(cat "${root}/lastmarks") == "graph at ${added}" ]] \
  || fail "a green-only run lacked its commit's graph: $(<"${root}/lastmarks")"
[[ $(cat "${root}/marks") == "base graph at ${added}" ]] \
  || fail "a green-only run did not use its commit's graph for both:" \
    "$(<"${root}/marks")"
# A waived commit that deletes a file reads the parent's graph for the readers
# of the deleted file.
rm -f "${root}/marks" "${root}/lastmarks"
change "delete the data" sh -c 'git rm -q old.txt
  echo "# kept" >>lib.py'
git commit -q --amend -m "delete the data" -m "No-behaviour-change: a revert
Co-Authored-By: N/A"
FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 0 PASSED \
  "${fakebase}" HEAD
want="base graph at ${added}"$'\n'"base graph at ${added}"
[[ $(cat "${root}/marks") == "${want}" ]] \
  || fail "a deleting green-only run lacked its parent's graph:" \
    "$(<"${root}/marks")"
deleted=$(git rev-parse HEAD)
# A renamed file is a deleted one too: git must not pair it with its new name.
change "rename the data" sh -c 'git mv old_moved.txt new_moved.txt
  echo "# renamed" >>lib.py'
git commit -q --amend -m "rename the data" -m "No-behaviour-change: a move
Co-Authored-By: N/A"
rm -f "${root}/marks" "${root}/lastmarks"
FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 0 PASSED \
  "${fakebase}" HEAD
want="base graph at ${added}"$'\n'"base graph at ${added}"
want+=$'\n'"base graph at ${deleted}"
[[ $(cat "${root}/marks") == "${want}" ]] \
  || fail "a renaming green-only run lacked its parent's graph:" \
    "$(<"${root}/marks")"
want="graph at ${added}"$'\n'"graph at ${deleted}"
want+=$'\n'"graph at $(git rev-parse HEAD)"
[[ $(cat "${root}/lastmarks") == "${want}" ]] \
  || fail "a green-only run lacked its commit's graph: $(<"${root}/lastmarks")"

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
# (no-remote-exec) tests are left out of its judged runs and listed, with the
# command that runs them after landing. It is refused unless the reason names
# the tag or a need, nothing under dcfs/ changes, and test/qemu or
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

rm -f "${root}/flags" "${root}/flags_log" "${TREE_LOG}.tagged"
deferred_commit "the runner moves to one cpu" "smp: one cpu" \
  test/qemu/run-qemu.sh
out=$(FAKE_TAGGED=$'//test/qemu:a_test\n//test/qemu:b_test' gate_out) \
  || fail "a deferred commit was refused: ${out}"
for want in "Local-tests-deferred: smp: one cpu" "//test/qemu:a_test" \
  "//test/qemu:b_test" "not run for this commit" \
  "bazel test --config=remote //test/qemu:a_test //test/qemu:b_test"; do
  [[ ${out} == *"${want}"* ]] || fail "no '${want}' in: ${out}"
done
[[ $(tagged_queries) == "attr(tags, 'no-remote-exec', tests(set("* ]] \
  || fail "the tagged tests were not asked for: $(tagged_queries)"
flags=$(cat "${root}/flags")
grep -qxF -- '--test_tag_filters=-no-remote-exec' "${root}/flags" \
  || fail "a deferred commit still runs the tagged tests: ${flags}"
grep -qxF -- '--config=remote' "${root}/flags" \
  || fail "a deferred commit lost its other flags: ${flags}"
# A deferred commit followed by an ordinary one: the filter does not reach the
# second, which keeps its tagged tests.
rm -f "${root}/flags_log"
printf '# ordinary\n' >>lib.py
printf 'def test_other(self):\n    pass\n' >>more_test.py
git add -A && git commit -q -m "an ordinary commit" -m "Co-Authored-By: N/A"
out=$(gate_out) || fail "a deferred then an ordinary commit: ${out}"
[[ $(wc -l <"${root}/flags_log") == 2 \
  && $(grep -c test_tag_filters "${root}/flags_log") == 1 ]] \
  || fail "the filter did not stop at the deferred commit: $(cat \
    "${root}/flags_log")"
[[ $(tail -n1 "${root}/flags_log") != *test_tag_filters* ]] \
  || fail "the ordinary commit left tests out"
# Run with --local the trailer leaves the tagged tests out all the same.
rm -f "${root}/flags"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" --local "${dbase}" HEAD~1 2>&1) \
  || fail "a deferred commit was refused with --local: ${out}"
[[ $(cat "${root}/flags") == '--test_tag_filters=-no-remote-exec' ]] \
  || fail "--local: $(cat "${root}/flags")"
# Without the trailer nothing changes, and no query reads the tags.
git checkout -q -b plain "${dbase}"
printf '# plain\n' >>test/qemu/run-qemu.sh
printf 'def test_more(self):\n    pass\n' >>more_test.py
printf '# plain\n' >>lib.py
git add -A && git commit -q -m "a plain commit" -m "Co-Authored-By: N/A"
rm -f "${root}/flags" "${TREE_LOG}.tagged"
out=$(gate_out) || fail "a plain commit was refused: ${out}"
! grep -qF 'test_tag_filters' "${root}/flags" \
  || fail "a commit without the trailer left tests out"
[[ ${out} != *"not run for this commit"* && -z $(tagged_queries) ]] \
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

# A TIP whose gate drops BASE's re-run and every reason passes when its own
# gate is started, but the installed copy, main's, still refuses it.
git checkout -q -b noreexec main
change "a gate that judges itself" sh -c \
  "sed -i '/^# BASE.s gate judges/,/^fi\$/d' tools/history_gate.sh
  sed -i 's/^refuse() {.*}\$/refuse() { :; }/' tools/history_gate.sh"
! grep -q HISTORY_GATE_AT_BASE tools/history_gate.sh || fail "the re-run"
change "change behaviour" sed -i 's/return 1/return 2/' lib.py
main_at=$(git rev-parse main)
GATE=tools/history_gate.sh expect 0 PASSED "${main_at}" HEAD
GATE="${hooks}/history_gate.sh" expect 1 "with no test" "${main_at}" HEAD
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
