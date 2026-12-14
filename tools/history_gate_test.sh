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
with open(os.environ["TREE_LOG"], "a") as log:
    log.write("%s %s %s %s\n" % (
        git("rev-parse", "HEAD"), git("rev-parse", "HEAD^{tree}"),
        os.environ.get("BAZELISK_SKIP_WRAPPER"), " ".join(sys.argv[3:])))
# The order of the stages, with the stub's BEFORE: the first target of each run.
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
# NAMED_STATUS is the exit of the run that holds NAMED_TARGET (the named run of
# a BEFORE test), and nothing else: 4 is a filter that left it nothing.
named_status = os.environ.get("NAMED_STATUS") \
    if os.environ.get("NAMED_TARGET") in positive else None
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
if (filters and not reported) or named_status == "4":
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
# A named target that is no target, or is incompatible: Bazel's exit 1.
targets = sys.argv[sys.argv.index("--") + 1:]
for key, text in (
        ("FAKE_NOSUCH", "ERROR: Skipping '%s': no such target '%s': not there"),
        ("FAKE_INCOMPAT", "ERROR: Target %s is incompatible and cannot be "
                          "built, but was explicitly requested.")):
    if os.environ.get(key) in targets:
        print(text.replace("%s", os.environ[key]), file=sys.stderr)
        sys.exit(1)
# TREE_STATUS_REMOTE and TREE_STATUS_LOCAL set the exit of the part a tag
# filter selects, in place of TREE_STATUS.
part = {"-no-remote-exec": "TREE_STATUS_REMOTE",
        "no-remote-exec": "TREE_STATUS_LOCAL"}.get(
            filters[-1] if filters else "")
status = int(os.environ.get(part or "", os.environ.get("TREE_STATUS", "0")))
if named_status is not None:
    status = int(named_status)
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
# range that changes MODULE.bazel with no trailer is not refused for it.
git checkout -q -b module_bazel "${base}"
echo "# deps" >>MODULE.bazel
git add -A
git commit -q -m "change the module" -m "No-behaviour-change: a comment
Co-Authored-By: N/A"
passes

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
# Each tool logs the landing variable it ran with ("unset" when it has none)
# (no shebang: bash runs a script without one itself, on ENOEXEC):
# BEFORE's run takes it, the cheap checks before it do not.
for tool in weakens_tool gated_files_tool; do
  printf 'echo "%s ${DCFS_BAZEL_GATE_LANDING:-unset}" >>"%s"\n' \
    "${tool}" "${root}/cheap_env" >"${stub}/${tool}"
  printf 'exec %q "$@"\n' "${tools}/${tool}" >>"${stub}/${tool}"
  chmod +x "${stub}/${tool}"
done
cat >"${stub}/test_first_tool" <<EOF
#!/bin/bash
for arg; do
  case \${arg} in
    --file_sides | --non_test_files)
      if [[ -e "${root}/stub_nt" ]]; then
        echo "stub: it will not list" >&2
        exit "\$(cat "${root}/stub_nt")"
      fi
      exec "${tools}/test_first_tool" "\$@" ;;
    --fixes_test=*) fixes=\${arg#*=} ;;
    --tests_only_files=*) echo "\${arg#*=}" >>"${root}/lenient_log" ;;
    --required_files=*) required=\${arg#*=} ;;
    --bazel_log=*) bazel_log=\${arg#*=} ;;
    --first=*) first=\${arg#*=} ;;
    --last=*) last=\${arg#*=} ;;
    # Like the real flag: comma-separated, and the last occurrence wins.
    --bazel_flag=*) echo "\${arg#*=}" | tr , '\\n' >"${root}/flags"
      flagsline=\${arg#*=} ;;
  esac
done
# Which judged call this is (the gate asks up to two questions), and the names
# of the flags it gave, for a test that pins what BEFORE hands the tool.
call=\$((\$(cat "${root}/stub_calls" 2>/dev/null || echo 0) + 1))
echo "\${call}" >"${root}/stub_calls"
printf '%s\n' "\$@" | sed 's/=.*//' | sort | paste -sd' ' \
  >>"${root}/args_log"
# What the call is told to do: stub_exit.N, then stub_exit; the same for the
# lines it prints (stub_rejected, stub_red).
per_call() { # NAME
  if [[ -e "${root}/\$1.\${call}" ]]; then echo "${root}/\$1.\${call}"
  else echo "${root}/\$1"; fi
}
echo "\${last:-none} \${flagsline:-}" >>"${root}/flags_log"
echo "\${DCFS_BAZEL_GATE_LANDING:-unset}" >>"${root}/before_env"
echo BEFORE >>"${TREE_LOG}.order"
# With stub_hang the tool never ends: it tells the test its pid and sleeps.
if [[ -e "${root}/stub_hang" ]]; then
  echo "\$\$" >"${root}/stub_fifo"
  exec sleep 3600
fi
{
  echo "first-parent \$(git rev-parse "\${first}^")"
  echo "first-files \${required//,/ }"
  echo "last-tree \$(git rev-parse "\${last}^{tree}")"
  [[ -z \${fixes:-} ]] || echo "fixes \${fixes}"
} >>"${root}/log"
# The files the question put back as BASE has them: where its tree differs
# from the tip's.
git diff --name-only "\${first}" "\${last}" | paste -sd' ' \
  >>"${root}/reverts_log"
# The targets it ran at FIRST (the real tool's "ran:" line): its own, and the
# named ones.
ran=\$(cat "${root}/stub_ran" 2>/dev/null || echo //x:own_test)
[[ -z \${fixes:-} ]] || ran+=" \${fixes//,/ }"
[[ ! -e "${root}/stub_litter" ]] || touch litter
# What Bazel printed in the run (stub_bazel_out), as the real tool appends it.
if [[ -e "${root}/stub_bazel_out" && -n \${bazel_log:-} ]]; then
  cat "${root}/stub_bazel_out" >>"\${bazel_log}"
fi
if [[ -e "${root}/stub_nokey" ]]; then
  echo "ERROR: PERMISSION_DENIED: Missing API key" >&2
  exit "\$(cat "${root}/stub_nokey")"
fi
# Bazel's summary line, as the real tool passes it on (STUB_EXECUTED).
[[ -z \${STUB_EXECUTED:-} ]] || echo "Executed \${STUB_EXECUTED}" >&2
status=\$(cat "\$(per_call stub_exit)" 2>/dev/null || echo 0)
if [[ \${status} == 3 ]]; then
  echo "test-first: REJECTED"
  [[ ! -e "\$(per_call stub_rejected)" ]] || cat "\$(per_call stub_rejected)"
else
  echo "test-first: ACCEPTED"
  [[ ! -e "\$(per_call stub_red)" ]] || cat "\$(per_call stub_red)"
fi
echo "ran: \${ran}"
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
# Every code commit of the range says it changes no behaviour: no BEFORE run,
# whatever the tool would say of the tests, and the range passes on AFTER.
echo 3 >"${root}/stub_exit"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range of waived commits was refused: ${out}"
rm "${root}/stub_exit"
[[ ${out} == *"BEFORE: not run"* && ! -e ${root}/log ]] \
  || fail "a waived range ran BEFORE: ${out} $(cat "${root}/log")"
# AFTER ran once, at TIP, on TIP's tree, through BASE's Bazel gate with no
# tools/bazel wrapper, built on BuildBuddy and tested as the judged runs are
# (judged_flags): the test roots, all of them but the PyPI lock check, and the
# named checks whatever TIP tags them.
prefix="$(git rev-parse HEAD) $(git rev-parse 'HEAD^{tree}') 1"
prefix+=" --keep_going --test_summary=short --config=remote"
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
git commit -q -m "pin the counts" -m "No-behaviour-change: a data file
Co-Authored-By: N/A"
printf "unlink 5 4\ncreate 5 5\n" >dcfs/transaction_counts.txt
git add -A
git commit -q -m "raise a count" -m "No-behaviour-change: a data file
Co-Authored-By: N/A"
refuses "weakens_tool refused"
out=$("${gate}" "${base}" HEAD 2>&1) || true
[[ ${out} == *"loosened expectation at dcfs/transaction_counts.txt:1: unlink"* \
  && ${out} == *"unlink 4 4"*"unlink 5 4"* ]] \
  || fail "the refusal does not show the raised case: ${out}"
git commit -q --amend -m "raise a count" -m \
  "No-behaviour-change: a data file
Weakens: unlink now takes one more transaction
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
git commit -q -m "a test that skips a" -m "No-behaviour-change: a build file
Weakens: a new test that is allowed to skip a
Co-Authored-By: N/A"
printf '%s\n' 'qemu_test(' '    name = "t",' \
  '    expected_skips = {"a": "x", "b": "y"},' ')' >test/qemu/BUILD.bazel
git add -A
git commit -q -m "allow b to skip" -m "No-behaviour-change: a build file
Co-Authored-By: N/A"
refuses "weakens_tool refused"
out=$("${gate}" "${base}" HEAD 2>&1) || true
[[ ${out} == *"BUILD.bazel:3: t expected_skips[b]"* ]] \
  || fail "the refusal does not name the added check: ${out}"
git commit -q --amend -m "allow b to skip" -m \
  "No-behaviour-change: a build file
Weakens: b needs a device the guest lacks
Co-Authored-By: N/A"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "an added skip with a Weakens trailer was refused: ${out}"

# What counts as a test (russ, 2026-12-13: "I thought we were a TDD project.
# What have you been doing if not tests first?"): test sources and their data
# are tests; the helpers and the harness, under test/ and testonly/ too, are
# code, and a commit that changes them needs a test that fails first. BEFORE
# asks two questions, each on the tip with one kind of the range's code put
# back as BASE has it: the product files of unwaived commits, or their harness
# files. The stub records what the gate handed the tool: the files the tree
# differs from the tip in (reverts_log), the files it judges (first-files) and
# those of them that need not fail (lenient_log).
fresh() {
  local name
  for name in log stub_calls args_log reverts_log lenient_log stub_exit \
    stub_rejected stub_red stub_red.1 stub_red.2 \
    stub_exit.1 stub_exit.2 stub_rejected.1 stub_rejected.2; do
    rm -f "${root}/${name}"
  done
}
calls() { cat "${root}/stub_calls" 2>/dev/null || echo 0; }
# The files the question put back as BASE has them, of the Nth call.
reverts() { sed -n "$1p" "${root}/reverts_log"; }
# 1. The invariant checker changes beside a new case: a harness-only range. The
#    checker stays on BASE, only the test is put there, and only the harness
#    question runs.
fresh
git checkout -q -b checker_with_case "${base}"
change "change the checker and add a case" sh -c \
  'echo "// stricter" >>dcfs/testonly/invariant_checker.cc
   echo "TEST(Dir, New) {}" >>dcfs/dir_cache_fs_test.cc'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a harness range with a test was refused: ${out}"
[[ $(sed -n 2p "${root}/log") == "first-files dcfs/dir_cache_fs_test.cc" \
  && $(reverts 1) == "dcfs/testonly/invariant_checker.cc" ]] \
  || fail "the harness question put back the wrong files: $(
    cat "${root}/log" "${root}/reverts_log")"
[[ $(calls) == 1 && ${out} == *"harness question"* \
  && ${out} != *"product question"* ]] \
  || fail "a harness-only range asked the wrong questions: ${out}"
# 2. The new case passes on BASE: BEFORE refuses, and the refusal lists the
#    files by side.
fresh
echo 3 >"${root}/stub_exit"
printf 'rejected: //x:own_test passed at the first commit\n' \
  >"${root}/stub_rejected"
HISTORY_GATE_TOOLS="${stub}" expect 1 \
  "        dcfs/testonly/invariant_checker.cc" "${base}" HEAD
HISTORY_GATE_TOOLS="${stub}" expect 1 "      harness code:" "${base}" HEAD
HISTORY_GATE_TOOLS="${stub}" expect 1 "harness question): the tests" \
  "${base}" HEAD
fresh
# 3. A change to the QEMU runner alone has no test: refused at once, naming the
#    script as the file that makes the commit code and listing it as harness
#    code; with the waiver, BEFORE is skipped.
git checkout -q -b runner_only "${base}"
change "change the runner" sh -c \
  'echo "echo more" >>test/qemu/scripts/run-qemu.sh'
refuses "changes behaviour (test/qemu/scripts/run-qemu.sh) with no test"
refuses "is code, not a test"
refuses "      harness code:
        test/qemu/scripts/run-qemu.sh"
git commit -q --amend -m "change the runner" -m "No-behaviour-change: a comment
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ ! -e "${root}/log" ]] || fail "BEFORE ran for a waived change"
# 4. The runner changes with a new test that needs a helper the range adds: the
#    helper is code and stays off BASE, the test fails to build there, and the
#    gate says it is red by build, the weak kind of red of a harness change.
fresh
git checkout -q -b runner_with_helper "${base}"
change "change the runner and add a test" sh -c \
  'echo "echo more" >>test/qemu/scripts/run-qemu.sh
   echo "int h();" >test/qemu/helper.h
   echo "#include \"test/qemu/helper.h\"" >test/qemu/helped_test.cc'
printf 'red by build: //x:own_test\n' >"${root}/stub_red"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a test red by build was refused: ${out}"
[[ $(sed -n 2p "${root}/log") == "first-files test/qemu/helped_test.cc" \
  && $(reverts 1) == "test/qemu/helper.h test/qemu/scripts/run-qemu.sh" ]] \
  || fail "the harness files were not put back: $(
    cat "${root}/log" "${root}/reverts_log")"
[[ ${out} == *"BEFORE: red by build: //x:own_test"* \
  && ${out} == *"red by a failing case: 0, red by build only: 1"* \
  && ${out} == *"may be no more than its test needing the helper"* ]] \
  || fail "the gate did not say it was red by build: ${out}"
# 5. A guest test's own script (named by a test) is a test, so a change to it
#    alone is tests-only (BEFORE is not run); the guest library is harness
#    code, and needs a test.
fresh
git checkout -q -b guest_test_only "${base}"
change "change a guest test" sh -c 'echo "run 2" >>test/qemu/guest/atime.sh'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ ! -e "${root}/log" ]] || fail "BEFORE ran for a tests-only change"
git checkout -q -b guest_library "${base}"
change "change the guest library" sh -c \
  'echo "log2() { :; }" >>test/qemu/guest/lib.sh'
refuses "changes behaviour (test/qemu/guest/lib.sh) with no test"
# 6. Expected-outcome data changed alone is tests-only.
git checkout -q -b data_only "${base}"
change "shrink the notrun list" sh -c \
  ': >test/qemu/guest/xfstests.ext4.notrun'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ ! -e "${root}/log" ]] || fail "BEFORE ran for a data-only change"
# 7. A product-only range: one call, on the tip with the product files put back
#    as BASE has them, judging the tests and nothing else.
fresh
git checkout -q -b product_only "${base}"
change "change behaviour with a test" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   printf "def test_two(self):\n    pass\n" >>lib_test.py'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a product range with a test was refused: ${out}"
[[ $(calls) == 1 && $(cat "${root}/args_log") \
  == "--bazel_flag --bazel_log --first --last --question_mode \
--required_files --workspace" \
  && $(sed -n 2p "${root}/log") == "first-files lib_test.py" \
  && $(reverts 1) == "lib.py" \
  && ${out} == *"product question"* && ${out} != *"harness question"* ]] \
  || fail "a product-only range changed BEFORE's call: $(
    cat "${root}/args_log")"
# 8. A range that changes the product and the guest library, and a guest test
#    that calls a helper the range adds: both questions run, each on the tip
#    with its own kind of code put back, and both must be red.
fresh
git checkout -q -b product_and_helper "${base}"
change "change behaviour and the guest library" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range red under both questions was refused: ${out}"
[[ $(calls) == 2 \
  && $(sed -n 2p "${root}/log") == "first-files test/qemu/guest/atime.sh" \
  && $(sed -n 5p "${root}/log") == "first-files test/qemu/guest/atime.sh" \
  && $(reverts 1) == "lib.py" \
  && $(reverts 2) == "test/qemu/guest/lib.sh" \
  && ${out} == *"(product question)"* && ${out} == *"(harness question)"* ]] \
  || fail "the two questions put back the wrong code: $(
    cat "${root}/log" "${root}/reverts_log")"
# The guest test passes with the product put back: refused by the product
# question; the harness question runs too, and the refusals are decided after.
fresh
echo 3 >"${root}/stub_exit.1"
printf 'rejected: //x:own_test passed at the first commit\n' \
  >"${root}/stub_rejected.1"
HISTORY_GATE_TOOLS="${stub}" expect 1 "(product question): the tests" \
  "${base}" HEAD
[[ $(calls) == 2 ]] || fail "the harness question did not run after a refusal"
# It is red under the product question but passes with the harness put back: the
# harness question refuses.
fresh
echo 3 >"${root}/stub_exit.2"
printf 'rejected: //x:own_test passed at the first commit\n' \
  >"${root}/stub_rejected.2"
HISTORY_GATE_TOOLS="${stub}" expect 1 "(harness question): the tests" \
  "${base}" HEAD
[[ $(calls) == 2 ]] || fail "the harness question did not run"
# 9. A waiver applies to the question its commit calls for: the product commit
#    waived, the harness commit not (only the harness question runs), and the
#    other way round.
fresh
git checkout -q -b waived_product "${base}"
change "change behaviour" sh -c 'sed -i "s/return 1/return 2/" lib.py'
git commit -q --amend -m "change behaviour" -m "No-behaviour-change: a rename
Co-Authored-By: N/A"
change "change the checker with a test" sh -c \
  'echo "// stricter" >>dcfs/testonly/invariant_checker.cc
   echo "TEST(Dir, New) {}" >>dcfs/dir_cache_fs_test.cc'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a waived product commit beside a harness commit failed: ${out}"
[[ $(calls) == 1 && ${out} == *"harness question"* \
  && ${out} != *"product question"* ]] \
  || fail "a waived product commit still asked its question: ${out}"
fresh
git checkout -q -b waived_harness "${base}"
change "change the checker" sh -c \
  'echo "// x" >>dcfs/testonly/invariant_checker.cc'
git commit -q --amend -m "change the checker" -m "No-behaviour-change: a comment
Co-Authored-By: N/A"
change "change behaviour with a test" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   printf "def test_two(self):\n    pass\n" >>lib_test.py'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a waived harness commit beside a product commit failed: ${out}"
[[ $(calls) == 1 && ${out} == *"product question"* \
  && ${out} != *"harness question"* ]] \
  || fail "a waived harness commit still asked its question: ${out}"
# 10. A Fixes-test: belongs to the question of its commit: a product commit's
#     goes to the product question, and not to the harness one.
fresh
git checkout -q -b fixes_product "${base}"
change "fix behaviour" sh -c 'sed -i "s/return 1/return 2/" lib.py'
git commit -q --amend -m "fix behaviour" -m "Fixes-test: //x:fixed_test
Co-Authored-By: N/A"
change "change the checker with a test" sh -c \
  'echo "// stricter" >>dcfs/testonly/invariant_checker.cc
   echo "TEST(Dir, Newer) {}" >>dcfs/dir_cache_fs_test.cc'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c '^fixes' "${root}/log") == 1 \
  && $(sed -n 4p "${root}/log") == "fixes //x:fixed_test" ]] \
  || fail "a Fixes-test: was given to the wrong question: $(cat "${root}/log")"

# 11. The side of a guest script is decided once, on TIP's tree: a commit that
#     adds a script that nothing names yet is not a code commit if a later
#     commit makes a test name it, however the range is split.
fresh
git checkout -q -b split_range "${base}"
change "add a guest script" sh -c 'echo "run 3" >test/qemu/guest/new.sh'
change "a test that runs it" sh -c \
  'printf "qemu_test(\n    guest_script = \"guest/new.sh\",\n)\n" \
    >>test/qemu/BUILD.bazel'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ ! -e "${root}/log" ]] || fail "BEFORE ran for a range of tests only"

# 12. The questions are symmetric: each puts back one kind of code and holds
#     everything else at the tip. A harness commit with no test, a product
#     commit, and a tests-only commit: the harness question puts back the
#     checker and not lib.py, so that the test is red there only for want of
#     the harness change; the product question puts back lib.py and not the
#     checker. The test is the tests-only commit's: it need not fail in either
#     (the range needs a red), and the gate says so.
fresh
git checkout -q -b symmetric "${base}"
change "change the checker" sh -c \
  'echo "// stricter" >>dcfs/testonly/invariant_checker.cc'
change "change behaviour" sh -c 'sed -i "s/return 1/return 2/" lib.py'
change "add a test" sh -c \
  'printf "def test_two(self):\n    pass\n" >>lib_test.py'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a symmetric range with a test was refused: ${out}"
[[ $(calls) == 2 \
  && $(sed -n 2p "${root}/log") == "first-files lib_test.py" \
  && $(sed -n 5p "${root}/log") == "first-files lib_test.py" \
  && $(reverts 1) == "lib.py" \
  && $(reverts 2) == "dcfs/testonly/invariant_checker.cc" \
  && $(cat "${root}/lenient_log") == "lib_test.py"$'\n'"lib_test.py" ]] \
  || fail "the questions did not put back one kind each: $(
    cat "${root}/log" "${root}/reverts_log")"
# 13. A commit that declares no behaviour change is at the tip in both
#     questions: its rename puts nothing back, so its fallout makes nothing
#     red for the others, and what the other commit puts back is its own.
fresh
git checkout -q -b waived_context "${base}"
change "rename in the helper and the product" sh -c \
  'echo "// renamed" >>dcfs/testonly/invariant_checker.cc
   sed -i "s/value/the_value/g" lib.py'
git commit -q --amend -m "rename" -m "No-behaviour-change: a rename only
Co-Authored-By: N/A"
change "change other behaviour with a test" sh -c \
  'echo "def other(): return 1" >other.py
   printf "def test_other(self):\n    pass\n" >other_test.py'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range with a waived commit was refused: ${out}"
[[ $(calls) == 1 \
  && $(sed -n 2p "${root}/log") == "first-files other_test.py" \
  && $(reverts 1) == "other.py" ]] \
  || fail "the waived commit's files were put back: $(
    cat "${root}/log" "${root}/reverts_log")"
# 14. The body of tests' scripts is a test, and a script a library also sources
#     is not: a change to idle.sh alone is tests-only, one to shared.sh needs a
#     test.
fresh
git checkout -q -b idle_body "${base}"
change "change the body of idle" sh -c \
  'echo "idle more" >>test/qemu/guest/idle.sh'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ ! -e "${root}/log" ]] || fail "BEFORE ran for a change to a tests' body"
git checkout -q -b shared_helper "${base}"
change "change the shared helper" sh -c \
  'echo "shared more" >>test/qemu/guest/shared.sh'
refuses "changes behaviour (test/qemu/guest/shared.sh) with no test"
# 15. A harness file in an unwaived commit of its own, beside a product commit
#     with a test: the product question judges both commits' tests (the
#     harness commit's need not fail) and puts back the product; the harness
#     question judges the harness commit's test, runs the product commit's
#     as lenient, and puts back the harness.
fresh
git checkout -q -b separate_harness "${base}"
change "change behaviour with a test" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   printf "def test_two(self):\n    pass\n" >>lib_test.py'
change "change the guest library with a test" sh -c \
  'echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a product and a harness commit were refused: ${out}"
[[ $(calls) == 2 \
  && $(sed -n 2p "${root}/log") \
    == "first-files lib_test.py test/qemu/guest/atime.sh" \
  && $(sed -n 5p "${root}/log") \
    == "first-files lib_test.py test/qemu/guest/atime.sh" \
  && $(reverts 1) == "lib.py" \
  && $(reverts 2) == "test/qemu/guest/lib.sh" \
  && $(sed -n 1p "${root}/lenient_log") == "test/qemu/guest/atime.sh" \
  && $(sed -n 2p "${root}/lenient_log") == "lib_test.py" ]] \
  || fail "the questions judged the wrong tests: $(
    cat "${root}/log" "${root}/reverts_log" "${root}/lenient_log")"
# 16. A Fixes-test: on a commit that changes product and harness code goes to
#     both questions: each must see it fail on its own tree.
fresh
git checkout -q -b fixes_mixed "${base}"
change "fix both" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   echo "// stricter" >>dcfs/testonly/invariant_checker.cc'
git commit -q --amend -m "fix both" -m "Fixes-test: //x:fixed_test
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c '^fixes //x:fixed_test' "${root}/log") == 2 ]] \
  || fail "a mixed commit's Fixes-test: did not reach both: $(
    cat "${root}/log")"

# 17. U (unwaived product) changes dcfs code with no test of it and touches a
#     line of a test that reads a list W (waived) renamed in: the product
#     question puts back U's code only; W's rename, the list and the test are
#     at the tip, so nothing is red for W's change.
fresh
git checkout -q -b reviewer_one "${base}"
change "rename a check in the list and in the product" sh -c \
  'echo "generic/001 renamed" >test/qemu/guest/xfstests.ext4.expected_failures
   echo "# renamed" >>lib.py'
git commit -q --amend -m "rename a check" -m "No-behaviour-change: a rename
Co-Authored-By: N/A"
change "change the core, touch a line of a test" sh -c \
  'echo "def core(): return 1" >core.py
   echo "# a comment" >>lib_test.py'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "the reviewer's first range was refused before Bazel: ${out}"
[[ $(sed -n 2p "${root}/log") == "first-files lib_test.py" \
  && $(reverts 1) == "core.py" ]] \
  || fail "W's files were put back, or U's were not: $(
    cat "${root}/log" "${root}/reverts_log")"
# 18. P (unwaived product) fixes a case and removes it from a list with its own
#     test; H (unwaived harness) changes the runner untested and touches a
#     comment in a guest test script: the harness question puts back the runner
#     alone, judges H's script and runs P's test and list as lenient.
fresh
git checkout -q -b reviewer_two "${base}"
change "fix a case, remove it from the list" sh -c \
  'echo "def fixed(): return 1" >fixed.py
   : >test/qemu/guest/xfstests.ext4.expected_failures
   printf "def test_fixed(self):\n    pass\n" >fixed_test.py'
change "change the runner, touch a guest test" sh -c \
  'echo "echo more" >>test/qemu/scripts/run-qemu.sh
   echo "# a comment" >>test/qemu/guest/atime.sh'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "the reviewer's second range was refused before Bazel: ${out}"
[[ $(calls) == 2 \
  && $(reverts 1) == "fixed.py" \
  && $(reverts 2) == "test/qemu/scripts/run-qemu.sh" \
  && $(sed -n 5p "${root}/log") == "first-files fixed_test.py \
test/qemu/guest/atime.sh test/qemu/guest/xfstests.ext4.expected_failures" \
  && $(sed -n 2p "${root}/lenient_log") \
    == "fixed_test.py,test/qemu/guest/xfstests.ext4.expected_failures" ]] \
  || fail "the second range's questions were wrong: $(
    cat "${root}/log" "${root}/reverts_log" "${root}/lenient_log")"
# 19. One commit: a new harness file, a new test of it, a BUILD edit and a new
#     non-test rule, and a module file (product code: the product question
#     puts it back): both questions run, and nothing refuses it or retries.
fresh
git checkout -q -b wide_commit "${base}"
change "everything at once" sh -c \
  'echo "int h();" >test/qemu/helper.h
   echo "#include \"test/qemu/helper.h\"" >test/qemu/helped_test.cc
   printf "cc_binary(name = \"tool\")\n" >>test/qemu/BUILD.bazel
   echo "module(name = \"x\")" >MODULE.bazel'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "the wide commit was refused: ${out}"
[[ $(calls) == 2 \
  && $(reverts 1) == "MODULE.bazel" \
  && $(reverts 2) == "test/qemu/helper.h" \
  && $(sed -n 2p "${root}/log") \
    == "first-files test/qemu/BUILD.bazel test/qemu/helped_test.cc" \
  && ${out} != *"judged again without them"* ]] \
  || fail "the wide commit was not judged at the tip: $(
    cat "${root}/log" "${root}/reverts_log")"
# 20. The macro landed first (waived) is at the tip, and a question that judged
#     nothing says so, not that the tests do not fail.
fresh
git checkout -q -b macro_first "${base}"
change "land the macro" sh -c 'echo "# macro" >>test/qemu/qemu_test.bzl'
git commit -q --amend -m "land the macro" -m "No-behaviour-change: a default
Co-Authored-By: N/A"
change "change the runner with a test" sh -c \
  'echo "echo more" >>test/qemu/scripts/run-qemu.sh
   printf "int h();\n" >test/qemu/helped_test.cc'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range after its macro was refused: ${out}"
[[ $(reverts 1) == "test/qemu/scripts/run-qemu.sh" ]] \
  || fail "the landed macro was put back: $(cat "${root}/reverts_log")"
fresh
echo 3 >"${root}/stub_exit"
printf 'rejected: the BUILD file of package test/qemu does not load\n' \
  >"${root}/stub_rejected"
printf 'judged nothing: x\n' >>"${root}/stub_rejected"
HISTORY_GATE_TOOLS="${stub}" expect 1 "nothing was judged on the tip" \
  "${base}" HEAD
HISTORY_GATE_TOOLS="${stub}" expect 1 "does not load" "${base}" HEAD
fresh

# 21. A Fixes-test: range with a row commit, a README commit and the fix: the
#     question has no required file, stays a question (the Fixes target must
#     fail on its tree), and nothing else is judged.
fresh
git checkout -q -b fixes_beside_docs "${base}"
change "a row" sh -c 'echo "row" >notes_row.tsv'
change "a readme" sh -c 'echo more >>README.md'
change "the fix" sh -c 'sed -i "s/return 1/return 2/" lib.py'
git commit -q --amend -m "the fix" -m "Fixes-test: //x:fixed_test
Co-Authored-By: N/A"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a Fixes-test: range beside rows and docs was refused: ${out}"
[[ $(calls) == 1 && $(grep -c '^fixes //x:fixed_test' "${root}/log") == 1 \
  && $(sed -n 2p "${root}/log") == "first-files " \
  && $(cat "${root}/args_log") == *--question_mode* \
  && ${out} != *"first commit touches"* ]] \
  || fail "the Fixes-test: question was not a question: $(
    cat "${root}/log" "${root}/args_log")"

# 22. A product file both a waived and an unwaived commit change cannot be put
#     back for the one only: refused up front, naming the file and both.
fresh
git checkout -q -b shared_file "${base}"
change "a rename" sh -c 'sed -i "s/value/the_value/g" lib.py'
git commit -q --amend -m "rename" -m "No-behaviour-change: a rename only
Co-Authored-By: N/A"
change "change behaviour with a test" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   printf "def test_two(self):\n    pass\n" >>lib_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 1 "land the No-behaviour-change commit" \
  "${base}" HEAD
[[ $(calls) == 0 ]] || fail "a shared file was judged"

# 23. Two questions, one commit: each needs a counted red of its own, and a
#     target that passed with a case of the range in one must be red in the
#     other.
fresh
git checkout -q -b two_questions "${base}"
change "change behaviour and the guest library" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
printf 'red by case: //x:p_test\n' >"${root}/stub_red.1"
printf 'passed with a case of the range: //x:h_test\n' >>"${root}/stub_red.1"
printf 'red by case: //x:h_test\n' >"${root}/stub_red.2"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "each target red in some question was refused: ${out}"
[[ ${out} == *"combined verdict"* ]] || fail "no combined verdict: ${out}"
fresh
printf 'red by case: //x:p_test\n' >"${root}/stub_red.1"
printf 'passed with a case of the range: //x:h_test\n' >>"${root}/stub_red.1"
printf 'red by build, but it holds no case of the range: %s\n' \
  'not counted: //x:h_test' >"${root}/stub_red.2"
HISTORY_GATE_TOOLS="${stub}" expect 1 "make the case fail without the \
range's code, or, if it tests nothing the range changes, put its edit in a \
tests-only commit" "${base}" HEAD
# A question with no counted red of its own is refused by that question.
fresh
echo 3 >"${root}/stub_exit.2"
printf 'rejected: no required target of the question is red\n' \
  >"${root}/stub_rejected.2"
HISTORY_GATE_TOOLS="${stub}" expect 1 "(harness question)" "${base}" HEAD

# 24. A question with no red names its question and the files put back, and
#     says what to do: add a test, or declare no behaviour change.
fresh
git checkout -q -b no_red "${base}"
change "change the guest library with a test" sh -c \
  'echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
echo 3 >"${root}/stub_exit"
printf 'rejected: no required target of the question is red: none failed\n' \
  >"${root}/stub_rejected"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a question with no red was accepted: ${out}"
[[ ${out} == *"(harness question): no test of the range fails for want of \
these files, put back as"*"test/qemu/guest/lib.sh: add one, or put their \
change in a commit that declares No-behaviour-change if it changes none"* ]] \
  || fail "the no-red refusal does not say what to do: ${out}"
fresh

# 25. The weak-red note appears when every counted red is by build, and is
#     absent when one is by a failing case.
fresh
git checkout -q -b weak_red "${base}"
change "change behaviour with a test" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   printf "def test_two(self):\n    pass\n" >>lib_test.py'
printf 'red by build: //x:own_test: ERROR: x\n' >"${root}/stub_red.1"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a weak red was refused: ${out}"
[[ ${out} == *"weak red (product question): stronger: land the macro"* ]] \
  || fail "no weak-red note for a red by build only: ${out}"
fresh
printf 'red by case: //x:a_test\nred by build: //x:own_test: ERROR: x\n' \
  >"${root}/stub_red.1"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a red by case was refused: ${out}"
[[ ${out} != *"weak red"* ]] \
  || fail "a weak-red note beside a red by a failing case: ${out}"
fresh

# 26. A commit that changes only MODULE.bazel (or .bazelrc) is product code: it
#     needs a test or a waiver, and with a test the product question puts it
#     back.
fresh
git checkout -q -b module_only "${base}"
change "pin a patch" sh -c 'echo "# patch" >>MODULE.bazel'
HISTORY_GATE_TOOLS="${stub}" expect 1 "with no test of its own" "${base}" HEAD
change "its test" sh -c \
  'printf "def test_mod(self):\n    pass\n" >mod_test.py'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a module change with a test was refused: ${out}"
[[ $(reverts 1) == "MODULE.bazel" ]] \
  || fail "the module file was not put back: $(cat "${root}/reverts_log")"
fresh
git checkout -q -b bazelrc_only "${base}"
change "a flag" sh -c 'echo "build --copt=-DNDEBUG" >.bazelrc'
HISTORY_GATE_TOOLS="${stub}" expect 1 "with no test of its own" "${base}" HEAD

# 27. A product commit's tests run in the harness question as tests the
#     question does not count (the product question must show them).
fresh
git checkout -q -b product_then_harness "${base}"
change "change behaviour with a test" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   printf "def test_two(self):\n    pass\n" >>lib_test.py'
change "change the guest library with a test" sh -c \
  'echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a product and a harness commit were refused: ${out}"
[[ $(sed -n 1p "${root}/args_log") != *--uncounted_files* \
  && $(sed -n 2p "${root}/args_log") == *--uncounted_files* ]] \
  || fail "the product commit's tests count in the harness question: $(
    tr '\n' '|' <"${root}/args_log") $(cat "${root}/reverts_log")"

# 28. Only a plain "red by case:" or a counted "red by build:" counts: a red in
#     cases the range does not change is no red of the range's.
fresh
printf 'red by case: //x:p_test\n' >"${root}/stub_red.1"
printf 'passed with a case of the range: //x:h_test\n' >>"${root}/stub_red.1"
printf 'red by case, but only in cases the range does not change: %s\n' \
  '//x:h_test' >"${root}/stub_red.2"
HISTORY_GATE_TOOLS="${stub}" expect 1 "make the case fail without the \
range's code" "${base}" HEAD

# 29. A Fixes-test: of a commit that changes product and harness code must fail
#     in both questions; failing in one only says to split the commit.
fresh
git checkout -q -b fixes_mixed_split "${base}"
change "fix both" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   echo "// stricter" >>dcfs/testonly/invariant_checker.cc'
git commit -q --amend -m "fix both" -m "Fixes-test: //x:fixed_test
Co-Authored-By: N/A"
echo 3 >"${root}/stub_exit.2"
printf 'rejected: //x:fixed_test passed at the first commit\n' \
  >"${root}/stub_rejected.2"
HISTORY_GATE_TOOLS="${stub}" expect 1 "split the commit: put the half the \
test does not need in its own commit" "${base}" HEAD
fresh

# 30. A target that failed outside its cases (its trace check, after the
#     cases passed) is a counted red by case, and no weak-red note follows.
fresh
git checkout -q -b outside_cases "${base}"
change "change behaviour and the guest library" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
printf 'red by case: //x:p_test\n' >"${root}/stub_red.1"
printf 'passed with a case of the range: //x:h_test\n' >>"${root}/stub_red.1"
printf 'red by build: //x:h_other: ERROR: x\n' >"${root}/stub_red.2"
printf 'red by case (the target failed outside its cases): //x:h_test: %s\n' \
  'INVALID: ident@2: the model explains 3 of 5 events' >>"${root}/stub_red.2"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a target red outside its cases was not counted: ${out}"
[[ ${out} == *"BEFORE: red by case (the target failed outside its cases): \
//x:h_test"* && ${out} != *"weak red (harness question)"* ]] \
  || fail "the outside-cases red was not shown, or called weak: ${out}"
fresh

# 31. A question accepted on red in unchanged cases only is named as weak, and
#     the combined line does not say every question has a counted red.
fresh
git checkout -q -b unchanged_only "${base}"
change "change behaviour and the guest library" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
printf 'red by case, but only in cases the range does not %s\n' \
  'change: //x:p_test' >"${root}/stub_red.1"
printf 'red by case: //x:h_test\n' >"${root}/stub_red.2"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a question accepted on unchanged cases was refused: ${out}"
[[ ${out} == *"product question: accepted on red in unchanged cases only \
(weak)"* && ${out} != *"every question has a counted red"* \
  && ${out} == *"combined verdict: the product question accepted on red in \
unchanged cases only (weak)"* ]] \
  || fail "the weak question was not named: ${out}"
fresh

# 32. A question that gave no verdict (exit 2) leaves Bazel's output of it in
#     the gate's own log, and the gate says where.
fresh
git checkout -q -b no_verdict_raw "${base}"
change "change behaviour with a test" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   printf "def test_two(self):\n    pass\n" >>lib_test.py'
echo 2 >"${root}/stub_exit"
echo "RAW-BAZEL-OUTPUT-OF-THE-QUESTION" >"${root}/stub_bazel_out"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a question with no verdict was accepted: ${out}"
raw_log=$(sed -n "s/.*Bazel's output of the question is in //p" <<<"${out}" \
  | head -n1)
[[ -n ${raw_log} && -f ${raw_log} ]] \
  && grep -q RAW-BAZEL-OUTPUT-OF-THE-QUESTION "${raw_log}" \
  || fail "the raw Bazel output of a no-verdict was not kept: ${out}"
rm -f "${root}/stub_exit" "${root}/stub_bazel_out"
fresh

# 33. A changed case that passes in the product question and fails in the
#     harness question is accepted; one that passes in both is refused at the
#     end, after both questions ran, with the per-case message.
fresh
git checkout -q -b case_across "${base}"
change "change behaviour and the guest library" sh -c \
  'sed -i "s/return 1/return 2/" lib.py
   echo "check_new() { :; }" >>test/qemu/guest/lib.sh
   echo "check_new" >>test/qemu/guest/atime.sh'
printf 'red by case: //x:p_test\ncase did not fail: FooTest.New\n' \
  >"${root}/stub_red.1"
printf 'red by case: //x:h_test\ncase red: FooTest.New\n' >"${root}/stub_red.2"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a case red in the other question was refused: ${out}"
fresh
printf 'red by case: //x:p_test\ncase did not fail: FooTest.New\n' \
  >"${root}/stub_red.1"
printf 'red by case: //x:h_test\ncase did not fail: FooTest.New\n' \
  >"${root}/stub_red.2"
HISTORY_GATE_TOOLS="${stub}" expect 1 "FooTest.New did not fail at the first \
commit in any target that ran it" "${base}" HEAD
[[ $(calls) == 2 ]] || fail "the harness question did not run: $(calls)"
fresh

# The gate that judges is BASE's, not the copy started, which may be TIP's:
# a TIP whose gate never refuses is still refused.
git checkout -q -b selfserve "${base}"
change "a lenient gate" sed -i 's/^refuse() {.*}$/refuse() { :; }/' \
  tools/history_gate.sh
grep -q '^refuse() { :; }$' tools/history_gate.sh || fail "the lenient gate"
change "change behaviour" sed -i 's/return 1/return 2/' lib.py
GATE=tools/history_gate.sh refuses "with no test"

# A Fixes-test: commit has no test of its own: its named tests (the trailers
# of the last paragraph, each a comma list) run on BASE's code in BEFORE, with
# no test files put there, and must fail.
rm -f "${root}/log"
git checkout -q -b fixes "${base}"
change "fix with named tests" sh -c 'sed -i "s/return 1/return 2/" lib.py'
git commit -q --amend -m "fix with named tests" \
  -m "Fixes-test: //x:a_test, //x:b_test
Fixes-test: //x:c_test
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want="first-parent ${base}"$'\n'"first-files "
want+=$'\n'"last-tree $(git rev-parse 'HEAD^{tree}')"
want+=$'\n'"fixes //x:a_test,//x:b_test,//x:c_test"
[[ $(cat "${root}/log") == "${want}" ]] \
  || fail "the Fixes-test: commit was not judged with its tests:" \
    "$(cat "${root}/log")"
# The tests it names must fail first: the tool's refusal refuses the range.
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
[[ $(tail -n1 "${root}/log") == "fixes //x:a_test,//x:b_test" ]] \
  || fail "a wrapped Fixes-test: value was split: $(cat "${root}/log")"
# A commit with tests of its own and a Fixes-test: one run has both: the
# tests of its own put on BASE's code and the named ones.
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
want+=$'\n'"fixes //x:a_test"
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

# The stack is judged once (russ, 2026-12-12): two code commits with a test
# each are one BEFORE run, whose tests are both commits' on BASE's code, and
# one AFTER run.
git checkout -q -b stack "${base}"
rm -f "${root}/log" "${TREE_LOG}"
change "fix one with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
change "fix two with its test" sh -c 'sed -i "s/return 2/return 3/" lib.py
  printf "def test_three(self):\n    pass\n" >three_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want="first-parent ${base}"$'\n'"first-files lib_test.py three_test.py"
want+=$'\n'"last-tree $(git rev-parse 'HEAD^{tree}')"
[[ $(cat "${root}/log") == "${want}" ]] \
  || fail "a stack was not one BEFORE run: $(cat "${root}/log")"
[[ $(grep -c every_test "${TREE_LOG}") == 2 ]] \
  || fail "a stack was not one AFTER run: $(cat "${TREE_LOG}")"

# The named tree checks need no build of the product: they run at TIP before
# BEFORE, once, and one that fails refuses the range before BEFORE starts, so a
# comment-block or line-length refusal does not wait for the tests.
git checkout -q -b checks_first "${base}"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
rm -f "${root}/log" "${root}/flags_log" "${TREE_LOG}" "${TREE_LOG}.order"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want=$'bazel //tools:repo_shape_test\nBEFORE\nbazel //x:own_test'
want+=$'\nbazel //x:own_test\nbazel //x:every_test\nbazel //x:every_test'
[[ $(cat "${TREE_LOG}.order") == "${want}" ]] \
  || fail "the tree checks did not run once, before BEFORE: $(
    cat "${TREE_LOG}.order")"
[[ $(grep -c -- ' -- //tools:repo_shape_test' "${TREE_LOG}") \
  == 1 ]] || fail "the tree checks did not run once: $(cat "${TREE_LOG}")"
rm -f "${root}/log" "${root}/flags_log" "${TREE_LOG}" "${TREE_LOG}.order"
out=$(TREE_FAIL="//tools:repo_shape_test //tools:format_test" TREE_STATUS=3 \
  HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a failing tree check passed: ${out}"
[[ ${out} == *"//tools:repo_shape_test fails at"* \
  && ${out} == *"//tools:format_test fails at"* \
  && ${out} != *"history gate: time: BEFORE "* ]] \
  || fail "a failing tree check did not refuse before BEFORE: ${out}"
[[ ! -e ${root}/flags_log && ! -e ${root}/log ]] \
  || fail "BEFORE ran after a failing tree check"
! grep -q every_test "${TREE_LOG}" \
  || fail "the whole tree ran after a failing tree check: $(cat "${TREE_LOG}")"
[[ ${out} =~ history\ gate:\ time:\ tree\ checks\ [0-9]+\ s ]] \
  || fail "no time line for the tree checks: ${out}"

# A commit in the middle need not build or pass: the tests come first, a
# commit breaks the build, the next mends it; only BASE-with-tests and TIP are
# judged. The tests need not come first in the order either.
git checkout -q -b middle "${base}"
rm -f "${root}/log" "${TREE_LOG}"
change "the test" sh -c \
  'printf "def test_two(self):\n    assert value() == 2\n" >two_test.py'
change "breaks the build" sh -c 'echo "def (" >lib.py'
change "mends it" sh -c 'printf "def value():\n    return 2\n" >lib.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c '^first-parent' "${root}/log") == 1 \
  && $(grep -c every_test "${TREE_LOG}") == 2 ]] \
  || fail "a broken middle commit was judged alone: $(cat "${root}/log")"
git checkout -q -b tests_last "${base}"
rm -f "${root}/log"
change "the fix, tests later" sh -c 'sed -i "s/return 1/return 2/" lib.py'
change "the test" sh -c \
  'printf "def test_two(self):\n    assert value() == 2\n" >two_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c '^first-parent' "${root}/log") == 1 ]] \
  || fail "tests after the code were not one BEFORE run: $(cat "${root}/log")"
# The range's tests failing to fail on BASE refuse it; and a range with a
# behaviour commit and no test in any of its commits is refused at once.
echo 3 >"${root}/stub_exit"
HISTORY_GATE_TOOLS="${stub}" expect 1 \
  "BEFORE (product question): the tests of" "${base}" HEAD
rm "${root}/stub_exit"
git checkout -q -b waived_and_untested "${base}"
change "a rename" sed -i 's/value/the_value/g' lib.py
git commit -q --amend -m "a rename" -m "No-behaviour-change: a rename only
Co-Authored-By: N/A"
# (Another file than the rename's: a file both a waived and an unwaived commit
# change is refused up front, case 22.)
change "change behaviour" sh -c 'echo "def other(): return 1" >other.py'
rm -f "${root}/log"
HISTORY_GATE_TOOLS="${stub}" expect 1 "with no test of its own" "${base}" HEAD
[[ ! -e ${root}/log ]] || fail "a refusal at once ran BEFORE"
# One waived commit and one with a test: BEFORE runs, once, for the second.
change "its test" sh -c \
  'printf "def test_two(self):\n    assert the_value() == 2\n" >two_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
want="first-parent ${base}"$'\n'"first-files two_test.py"
want+=$'\n'"last-tree $(git rev-parse 'HEAD^{tree}')"
[[ $(cat "${root}/log") == "${want}" ]] \
  || fail "a waived and a tested commit: $(cat "${root}/log")"
# The test files a code commit added and a later commit deleted are no test of
# the range: it is refused at once, before the tree checks.
git checkout -q -b test_deleted "${base}"
change "change behaviour, a test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "# nothing" >gone_test.py'
change "drop the test" git rm -q gone_test.py
rm -f "${root}/log" "${root}/flags_log" "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a range whose test was deleted passed: ${out}"
[[ ${out} == *"with no test of its own"* && ! -e ${TREE_LOG} ]] \
  || fail "a deleted test was not refused at once: ${out}"
# A range that cannot pass BEFORE is refused before it runs anything: its
# unwaived code commits own no test file (a ratchet list or a row is evidence,
# no test), the range has no test file besides, and no Fixes-test: names one.
# Every such commit is named with the files that make it code, and the way out.
git checkout -q -b two_untested "${base}"
change "change behaviour once" sed -i 's/return 1/return 2/' lib.py
change "change behaviour twice" sh -c 'echo "x = 1" >util.py
  echo "1 shell line" >tools/repo_shape_guest_shell_lines.txt'
one=$(git rev-parse --short=12 HEAD~1)
two=$(git rev-parse --short=12 HEAD)
rm -f "${root}/log" "${root}/flags_log" "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a range of code with no test passed: ${out}"
for want in "${one}: changes behaviour (lib.py)" \
  "${two}: changes behaviour (util.py)" "with no test of its own" \
  "Two ways out: a test in that commit that fails on BASE, or a" \
  "No-behaviour-change trailer if it changes no behaviour"; do
  [[ ${out} == *"${want}"* ]] || fail "no '${want}' in the refusal: ${out}"
done
[[ ! -e ${root}/flags_log && ! -e ${TREE_LOG} ]] \
  || fail "a stage ran after a range with no test was refused"
# Another commit's test file is the range's red: no refusal, and a note names
# the code commits that own none.
git checkout -q -b tests_elsewhere "${base}"
change "the test" sh -c \
  'printf "def test_two(self):\n    assert value() == 2\n" >two_test.py'
change "the fix" sed -i 's/return 1/return 2/' lib.py
fix=$(git rev-parse --short=12 HEAD)
rm -f "${root}/log"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "tests in another commit were refused: ${out}"
[[ ${out} == *"history gate: note: "*"${fix}"*"own no test file"* \
  && -s ${root}/log ]] \
  || fail "no note for a code commit with no test of its own: ${out}"
# A code commit with a test of its own, and a range of waived commits, need
# no note.
git checkout -q stack
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a code commit with its test was refused: ${out}"
[[ ${out} != *"history gate: note: "* ]] || fail "a note for a tested commit"
git checkout -q clean
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a waived range was refused: ${out}"
[[ ${out} != *"history gate: note: "* ]] || fail "a note for a waived range"

# A Fixes-test: of any commit counts for the whole range.
git checkout -q -b fixes_in_one "${base}"
rm -f "${root}/log"
change "fix, names a test" sh -c 'sed -i "s/return 1/return 2/" lib.py'
git commit -q --amend -m "fix, names a test" -m "Fixes-test: //x:a_test
Co-Authored-By: N/A"
change "another change" sh -c 'echo "# more" >>lib.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c '^first-parent' "${root}/log") == 1 \
  && $(tail -n1 "${root}/log") == "fixes //x:a_test" ]] \
  || fail "a Fixes-test: of one commit did not count: $(cat "${root}/log")"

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
grep -qF -- ' -- //x:every_test -//tools/embeddings:requirements.test' \
  "${TREE_LOG}" || fail "--local tree checks lost their targets"
rm -f "${root}/flags" "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
grep -qx -- '--config=remote' "${root}/flags" \
  || fail "without --local, a judged run lost --config=remote"
remote_part=' --config=remote --test_tag_filters=-no-remote-exec --'
grep -qF -- "${remote_part} //x:every_test" "${TREE_LOG}" \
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

# The first refusal ends the gate: no AFTER run follows a refused BEFORE.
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
# (The named tree checks ran before BEFORE; the whole tree did not.)
! grep -q every_test "${TREE_LOG}" \
  || fail "the gate ran on after a refusal: $(cat "${TREE_LOG}")"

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
# there as a `bazel test` of a commit that changes it would. "fix one" rigs
# the gate in the range, to no effect.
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
    if os.environ.get("FAKE_TEST_STATUS"):
        print("//x:t   FAILED in 0.1s", file=sys.stderr)
    sys.exit(int(os.environ.get("FAKE_TEST_STATUS", "0")))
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
with open(os.environ["FAKE_TOOLS"] + ".env", "a") as env:
    env.write("%s %s %s\n" % (name, os.environ.get("DCFS_BAZEL_GATE_LANDING",
                                                   "unset"),
                             "remote" if "--config=remote" in sys.argv
                             else "local"))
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
    --non_test_files | --file_sides) exec "${tools}/test_first_tool" "\$@" ;;
  esac
done
echo "\${mark} \${graph}" >>"${root}/marks"
echo "judge \${DCFS_BAZEL_GATE_LANDING:-unset}" >>"${root}/fake.env"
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
# The three tool builds took no landing lock, and were remote builds, which
# the wrapper admits without a unit; BEFORE's run took the lock.
[[ $(sort "${root}/fake.env") == "gated_files_tool unset remote
judge 1
test_first_tool unset remote
weakens_tool unset remote" ]] \
  || fail "a tool build or the judge ran wrongly: $(cat "${root}/fake.env")"
want="base none"
[[ $(cat "${root}/marks") == "${want}" ]] \
  || fail "a judged run used a rebuilt tool: $(<"${root}/marks")"
# With --local the tools are built here.
rm "${root}/fake.env" "${root}/marks"
FAKE_TOOLS="${fake}" HISTORY_GATE_TOOLS="" expect 0 PASSED --local \
  "${fakebase}" HEAD
[[ $(grep -c ' local$' "${root}/fake.env") == 3 ]] \
  || fail "--local built a tool remotely: $(cat "${root}/fake.env")"
# A refusal records nothing: BEFORE passes (the fake tool accepts) and AFTER
# fails, over a range no gate has passed before, and neither the repository's
# own record directory nor the one --record-in names holds it.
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
# (no-remote-exec) tests are left out of the range's BEFORE and AFTER runs and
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

rm -f "${root}/flags" "${root}/flags_log" "${TREE_LOG}.tagged" "${TREE_LOG}" \
  "${TREE_LOG}.queryenv"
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
flags=$(cat "${root}/flags")
grep -qxF -- '--test_tag_filters=-no-remote-exec' "${root}/flags" \
  || fail "a deferred commit still runs the tagged tests: ${flags}"
grep -qxF -- '--config=remote' "${root}/flags" \
  || fail "a deferred commit lost its other flags: ${flags}"
# A deferred commit with an ordinary one that touches tests too: the range is
# not deferred, and no run leaves a test out.
rm -f "${root}/flags_log" "${root}/flags" "${TREE_LOG}"
printf '# ordinary\n' >>lib.py
printf 'def test_other(self):\n    pass\n' >>more_test.py
git add -A && git commit -q -m "an ordinary commit" -m "Co-Authored-By: N/A"
out=$(gate_out) || fail "a deferred then an ordinary commit: ${out}"
! grep -q test_tag_filters "${root}/flags_log" \
  && grep -qF -- '--test_tag_filters=no-remote-exec -- //x:every_test' \
    "${TREE_LOG}" && [[ ${out} != *"not run for this range"* ]] \
  || fail "the filter reached a range with an ordinary commit: ${out}"
# The deferred commit changes the runner (harness code) and lib.py (product):
# BEFORE asks both questions, once each.
[[ $(wc -l <"${root}/flags_log") == 2 ]] \
  || fail "the range did not ask BEFORE's two questions: $(
    cat "${root}/flags_log")"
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
rm -f "${root}/flags_log" "${TREE_LOG}"
out=$(gate_out) || fail "two deferred commits were refused: ${out}"
# (BEFORE's two questions, product and harness, each leave the tests out.)
[[ $(grep -c test_tag_filters "${root}/flags_log") == 2 \
  && $(grep -c test_tag_filters "${TREE_LOG}") == 2 ]] \
  || fail "a deferred range did not leave the tests out on both runs: ${out}"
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
rm -f "${root}/flags_log" "${TREE_LOG}"
out=$(gate_out) || fail "a deferred commit beside a dcfs one: ${out}"
! grep -q test_tag_filters "${root}/flags_log" \
  && grep -qF -- '--test_tag_filters=no-remote-exec -- //x:every_test' \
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
rm -f "${root}/flags_log" "${TREE_LOG}"
out=$(gate_out) || fail "a deferred commit beside a docs one: ${out}"
! grep -q test_tag_filters "${root}/flags_log" \
  && grep -qF -- '--test_tag_filters=no-remote-exec -- //x:every_test' \
    "${TREE_LOG}" && [[ ${out} != *"not run for this range"* ]] \
  || fail "a docs commit without the trailer rode in a deferred range: ${out}"
# With the trailer on the docs commit too, the range is deferred; a docs-only
# commit changes nothing under test/qemu, and needs only a reason naming a need.
git commit -q --amend -m "docs" -m "Local-tests-deferred: smp: docs
Co-Authored-By: N/A"
rm -f "${root}/flags_log" "${TREE_LOG}"
out=$(gate_out) || fail "a docs commit with the trailer was refused: ${out}"
grep -q test_tag_filters "${root}/flags_log" \
  && [[ ${out} == *"not run for this range"* ]] \
  || fail "a range whose every commit carries the trailer: ${out}"
# Its reason must still name a need.
git commit -q --amend -m "docs" -m "Local-tests-deferred: it is faster
Co-Authored-By: N/A"
HISTORY_GATE_TOOLS="${stub}" expect 1 "must name no-remote-exec or a need" \
  "${dbase}" HEAD

# AFTER shows BEFORE's own tests pass at TIP: each is named, and one the roots
# would leave out (a test tagged manual at TIP) or skip is no pass. A pass the
# gate cannot read is none.
git checkout -q -b own_after "${base}"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
echo //x:a_test >"${root}/stub_ran"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
for verdict in none SKIPPED "NO STATUS"; do
  FAKE_VERDICTS="//x:a_test=${verdict// /_}" HISTORY_GATE_TOOLS="${stub}" \
    expect 1 "//x:a_test, a test BEFORE ran" "${base}" HEAD
done
# BEFORE passes (the test fails on BASE) and AFTER fails: refused.
FAKE_VERDICTS="//x:a_test=FAILED" TREE_STATUS=3 \
  HISTORY_GATE_TOOLS="${stub}" expect 1 "//x:a_test fails at" "${base}" HEAD
rm "${root}/stub_ran"

# A test a Fixes-test: names runs at TIP in an invocation of its own that never
# serves a cached result, so that a rerun of the same tree (an earlier gate run
# has cached the pass) passes like the first; one that fails there refuses.
git checkout -q -b fixes_fresh "${base}"
change "fix, names a test" sh -c 'sed -i "s/return 1/return 2/" lib.py'
git commit -q --amend -m "fix, names a test" -m "Fixes-test: //x:fixed_test
Co-Authored-By: N/A"
rm -f "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(grep -c -- --nocache_test_results "${TREE_LOG}") == 1 ]] \
  && grep -- --nocache_test_results "${TREE_LOG}" \
    | grep -q -- '//x:fixed_test' \
  || fail "the Fixes-test target did not run uncached: $(cat "${TREE_LOG}")"
FAKE_VERDICTS="//x:fixed_test=cached" HISTORY_GATE_TOOLS="${stub}" \
  expect 0 PASSED "${base}" HEAD
FAKE_VERDICTS="//x:fixed_test=FAILED" TREE_STATUS=3 \
  HISTORY_GATE_TOOLS="${stub}" expect 1 "//x:fixed_test fails at" "${base}" HEAD
# The own test of a range may be cached: it is no Fixes-test.
git checkout -q -b own_cached "${base}"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
FAKE_VERDICTS="//x:own_test=cached" HISTORY_GATE_TOOLS="${stub}" \
  expect 0 PASSED "${base}" HEAD
# So may some of a sharded own test's shards: "(3/4 cached) PASSED".
FAKE_VERDICTS="//x:own_test=partcached" HISTORY_GATE_TOOLS="${stub}" \
  expect 0 PASSED "${base}" HEAD

# The tests of the range come from commits that are not waived code commits: a
# rename's updated test, which fails on BASE for the rename, is no test for a
# behaviour commit that has none.
git checkout -q -b waived_test_stands_in "${base}"
change "a rename and its test" sh -c 'sed -i "s/value/the_value/g" lib.py
  echo "    assert the_value() == 1" >>lib_test.py'
git commit -q --amend -m "a rename and its test" \
  -m "No-behaviour-change: a rename
Co-Authored-By: N/A"
change "change behaviour" sh -c 'echo "def other(): return 1" >other.py'
HISTORY_GATE_TOOLS="${stub}" expect 1 "with no test of its own" "${base}" HEAD
# A waived commit's test passing on BASE does not get a good range refused:
# BEFORE runs on the unwaived commit's tests alone.
rm -f "${root}/log"
change "its test" sh -c \
  'printf "def test_two(self):\n    assert the_value() == 2\n" >two_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(sed -n 2p "${root}/log") == "first-files two_test.py" ]] \
  || fail "BEFORE took a waived commit's test: $(cat "${root}/log")"

# A test file only commits that change no code touch (a tests-only commit) need
# not fail: the tool is told which. One a code commit also changes is not
# named, and a range with no such file names none.
git checkout -q -b tests_only_file "${base}"
rm -f "${root}/log" "${root}/lenient_log"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
change "a test of its own" sh -c \
  'printf "def test_two(self):\n    pass\n" >two_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(cat "${root}/lenient_log") == two_test.py ]] \
  || fail "the tests-only file was not named: $(cat "${root}/lenient_log")"
rm -f "${root}/lenient_log"
change "tests-only edit of the code commit's test" sh -c \
  'echo "    assert True" >>lib_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ $(cat "${root}/lenient_log") == two_test.py ]] \
  || fail "a file a code commit changes was named: $(cat "${root}/lenient_log")"
# A range of a code commit's tests alone names none.
git checkout -q -b no_tests_only "${base}"
rm -f "${root}/lenient_log"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
[[ ! -e ${root}/lenient_log ]] \
  || fail "no file was tests-only: $(cat "${root}/lenient_log")"

# A refused BEFORE keeps Bazel's output of the run in the log file the gate
# names, and prints each refused target's own summary line.
git checkout -q tests_only_file
printf '%s\n' "INFO: Build completed" \
  "//x:own_test                            FAILED TO BUILD" \
  "//x:other_test                          PASSED in 1.0s" \
  >"${root}/stub_bazel_out"
printf '%s\n' "rejected: //x:other_test passed at the first commit" \
  >"${root}/stub_rejected"
echo 3 >"${root}/stub_exit"
status=0
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) || status=$?
rm -f "${root}/stub_exit" "${root}/stub_rejected" "${root}/stub_bazel_out"
((status == 1)) || fail "a refused BEFORE exited ${status}: ${out}"
[[ ${out} == *"BEFORE: //x:other_test: //x:other_test"*"PASSED in 1.0s"* ]] \
  || fail "the refused target's verdict line was not printed: ${out}"
kept=$(sed -n "s/^history gate: Bazel's whole output is in //p" <<<"${out}")
[[ -n ${kept} ]] && grep -qF "//x:own_test " "${kept}" \
  || fail "BEFORE's Bazel output was not kept in ${kept}: ${out}"
rm -f "${kept}"

# The roots are read as test_scope_test reads them: whitespace stripped.
git checkout -q -b roots_spaced "${base}"
change "spaced roots" sh -c \
  'printf "TEST_ROOT_PACKAGES = [\n\t\"x\", \n  \"y\",\n]\n" \
    >tools/test_roots.bzl'
git commit -q --amend -m "spaced roots" -m "No-behaviour-change: spacing
Co-Authored-By: N/A"
rm -f "${TREE_LOG}"
HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
grep -qF -- '-- //x:every_test //y:every_test -//tools/embeddings' \
  "${TREE_LOG}" || fail "a spaced root was dropped: $(cat "${TREE_LOG}")"

# A test BEFORE ran that is no target at TIP (the range removed or renamed it)
# has nothing to pass there: its removal is judged by the weakens check, and
# the rest of the named tests run again without it. One that is incompatible
# there is a refusal with its reason, not no verdict.
git checkout -q own_after
echo //x:a_test >"${root}/stub_ran"
# ... but a range that removes a test says so: a Weakens: trailer names it, by
# label or name, as a whole word (`a_test_b` does not name `a_test`).
FAKE_NOSUCH=//x:a_test HISTORY_GATE_TOOLS="${stub}" \
  expect 1 "//x:a_test, a test BEFORE ran, is removed by the range with no" \
  "${base}" HEAD
git checkout -q -b removed_other own_after
git commit -q --allow-empty -m "drops a_test_b" \
  -m "Weakens: a_test_b is dropped
Co-Authored-By: N/A"
FAKE_NOSUCH=//x:a_test HISTORY_GATE_TOOLS="${stub}" \
  expect 1 "with no Weakens: trailer naming it" "${base}" HEAD
git checkout -q -b removed_named own_after
git commit -q --allow-empty -m "drops a_test" \
  -m "Weakens: a_test is dropped, its rule goes
Co-Authored-By: N/A"
echo //x:a_test >"${root}/stub_ran"
FAKE_NOSUCH=//x:a_test HISTORY_GATE_TOOLS="${stub}" \
  expect 0 "//x:a_test, a test BEFORE ran, is removed by the range" \
  "${base}" HEAD
echo "//x:a_test //x:b_test" >"${root}/stub_ran"
rm -f "${TREE_LOG}"
FAKE_NOSUCH=//x:a_test HISTORY_GATE_TOOLS="${stub}" \
  expect 0 "its removal is judged by the weakens check" "${base}" HEAD
git checkout -q own_after
echo //x:a_test >"${root}/stub_ran"
FAKE_INCOMPAT=//x:a_test HISTORY_GATE_TOOLS="${stub}" \
  expect 1 "//x:a_test, a test BEFORE ran, is incompatible" "${base}" HEAD
# Any other exit 1 is still no verdict.
TREE_STATUS=1 HISTORY_GATE_TOOLS="${stub}" expect 2 "no verdict" \
  "${base}" HEAD
rm "${root}/stub_ran"

# A tool that will not list a commit's files says so: a refusal (3) refuses,
# any other status is no verdict; neither ends the gate silently.
echo 3 >"${root}/stub_nt"
HISTORY_GATE_TOOLS="${stub}" expect 1 "would not list its files" "${base}" HEAD
echo 2 >"${root}/stub_nt"
HISTORY_GATE_TOOLS="${stub}" expect 2 "no verdict" "${base}" HEAD
rm "${root}/stub_nt"

# AFTER's whole-tree run is two Bazel invocations: the remote part (the tests
# that run on BuildBuddy: weight 0 to the wrapper, which takes no landing lock
# for it, with the landing variable left set) and the local part (the
# no-remote-exec tests alone, which takes one). Each target is in one of
# them: FAKE_NRE tags b_test.
git checkout -q -b split_after "${base}"
change "fix with its test" sh -c 'sed -i "s/return 1/return 2/" lib.py
  echo "    assert value() == 2" >>lib_test.py'
echo "//x:a_test //x:b_test" >"${root}/stub_ran"
split_env() {
  FAKE_NRE="//x:b_test //x:l_test" HISTORY_GATE_TOOLS="${stub}" "$@"
}
rm -f "${TREE_LOG}" "${TREE_LOG}.env" "${root}/cheap_env" "${root}/before_env"
out=$(split_env "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range with a tagged and an untagged test was refused: ${out}"
# One invocation per part, all with the landing variable, and all naming
# --test_summary=short (a lane's own rc may say terse, which prints no line for
# a passing test); the tagged
# BEFORE target is reported by
# the local part and not the remote one, the untagged one the reverse.
remote_runs=$(grep -c -- '--test_tag_filters=-no-remote-exec' "${TREE_LOG}.env")
local_runs=$(grep -c -- '--test_tag_filters=no-remote-exec' "${TREE_LOG}.env")
[[ ${remote_runs} == 2 && ${local_runs} == 2 ]] \
  || fail "AFTER was not a remote and a local part: $(cat "${TREE_LOG}.env")"
! grep -qv -- '--test_summary=short' "${TREE_LOG}.env" \
  || fail "a test run did not name --test_summary=short: $(
    cat "${TREE_LOG}.env")"
! grep -qv '^1 ' "${TREE_LOG}.env" \
  || fail "a part or a check ran without the landing variable: $(
    cat "${TREE_LOG}.env")"
# Only BEFORE onward holds a landing lock: the cheap checks before it (the
# gated-files and weakens tools) ran without the variable, BEFORE's run with it.
[[ -s "${root}/cheap_env" ]] && ! grep -qv ' unset$' "${root}/cheap_env" \
  || fail "a cheap check ran with the landing variable: $(
    cat "${root}/cheap_env" 2>&1)"
[[ -s "${root}/before_env" ]] && ! grep -qv '^1$' "${root}/before_env" \
  || fail "BEFORE ran without the landing variable: $(
    cat "${root}/before_env" 2>&1)"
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
# The named checks and the Fixes-test run are not split: they hold the landing
# lane as before. A BEFORE target may be in either part: both were required
# PASSED above, a_test in one and b_test in the other.
# A failure in either part refuses; the other part still ran.
rm -f "${TREE_LOG}.env"
FAKE_NRE="//x:l_fail" TREE_FAIL=//x:r_fail TREE_STATUS_REMOTE=3 \
  HISTORY_GATE_TOOLS="${stub}" expect 1 "//x:r_fail fails at" "${base}" HEAD
[[ $(grep -c -- '--test_tag_filters=no-remote-exec' "${TREE_LOG}.env") == 2 ]] \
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
# A named BEFORE target that neither part reports is no pass.
FAKE_NRE="//x:b_test" FAKE_VERDICTS="//x:b_test=none" \
  HISTORY_GATE_TOOLS="${stub}" expect 1 "//x:b_test, a test BEFORE ran" \
  "${base}" HEAD
# The remote part with nothing left is no verdict; the local part's is not.
TREE_STATUS_REMOTE=4 HISTORY_GATE_TOOLS="${stub}" expect 2 "no verdict" \
  "${base}" HEAD
TREE_STATUS_LOCAL=4 HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED "${base}" HEAD
rm "${root}/stub_ran"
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

# The named tree checks run first, in an invocation of their own: one that
# fails refuses the range with every failure of theirs, and neither the
# whole-tree parts nor the Fixes-test run start.
git checkout -q fixes_fresh
rm -f "${TREE_LOG}"
out=$(TREE_FAIL="//tools:repo_shape_test //tools:format_test" TREE_STATUS=3 \
  HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a failing tree check passed: ${out}"
[[ ${out} == *"//tools:repo_shape_test fails at"* \
  && ${out} == *"//tools:format_test fails at"* ]] \
  || fail "a failing tree check did not refuse with all its failures: ${out}"
[[ $(wc -l <"${TREE_LOG}") == 1 \
  && $(cat "${TREE_LOG}") == *repo_shape_test* ]] \
  || fail "the whole tree ran after a tree check failed: $(cat "${TREE_LOG}")"
# The gate shows what a reader needs, not a line per test: all of Bazel's output
# is in the log file it names.
rm -f "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "the Fixes-test range was refused: ${out}"
log=$(sed -n "s/^history gate: Bazel's whole output is in //p" <<<"${out}")
[[ -s ${log} ]] && grep -q 'PASSED in' "${log}" \
  && ! grep -q 'PASSED in' <<<"${out}" \
  || fail "the output is not short, or the log is missing: ${out}"
rm -f "${log}"
git checkout -q split_after

# Every refusal that needs no test run is printed in one run, before BEFORE and
# AFTER start: a bad subject, a lowered baseline and a code commit with no test.
git checkout -q -b three_problems "${base}"
git commit -q --allow-empty -m "no co-author"
change "lower the baseline" sed -i 's/90.00/89.00/' dcfs/coverage_baseline.txt
change "change behaviour" sed -i 's/return 1/return 2/' lib.py
rm -f "${root}/log" "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  && fail "a range with three problems passed: ${out}"
for want in "missing Co-Authored-By trailer" "gated_files_tool refused" \
  "with no test of its own"; do
  [[ ${out} == *"${want}"* ]] || fail "no '${want}' in the refusals: ${out}"
done
[[ ! -e ${root}/log && ! -e ${TREE_LOG} ]] \
  || fail "BEFORE or AFTER ran after the cheap checks refused"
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
rm -f "${root}/log" "${TREE_LOG}" "${TREE_LOG}.tagged"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${dbase}" HEAD 2>&1) \
  && fail "a range with three deferred problems passed: ${out}"
for want in "weakens_tool refused" "must name no-remote-exec or a need" \
  "changes dcfs/x.cc"; do
  [[ ${out} == *"${want}"* ]] || fail "no '${want}' in the refusals: ${out}"
done
[[ ! -e ${root}/log && ! -e ${TREE_LOG} && ! -e ${TREE_LOG}.tagged ]] \
  || fail "a stage ran after the cheap checks refused"
# A refused BEFORE ends the gate before AFTER, and still says what it took.
git checkout -q split_after
echo 3 >"${root}/stub_exit"
rm -f "${TREE_LOG}"
out=$(HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) || true
rm "${root}/stub_exit"
[[ ${out} == *"history gate: time: BEFORE "* \
  && ${out} == *"history gate: time: total "* ]] \
  && ! grep -q every_test "${TREE_LOG}" \
  || fail "a refused BEFORE: ${out}"

# One line per stage, `history gate: time: STAGE SECONDS s`, and the count of
# the tests run against served from Bazel's cache for BEFORE and each part of
# AFTER; the tests that ran (not cached) for over 300 s, slowest first.
echo "//x:a_test //x:b_test" >"${root}/stub_ran"
out=$(STUB_EXECUTED="1 out of 8 tests: 8 tests pass." \
  TREE_PASSED="//x:r_test //x:r2_test //x:c_test,cached //x:b_test" \
  FAKE_NRE="//x:b_test" \
  FAKE_LINES="//x:slow_a   PASSED in 412.3s
//x:cached_c   (cached) PASSED in 800.0s
//x:slow_b   PASSED in 900.5s
//x:fast_d   PASSED in 299.9s" \
  HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD 2>&1) \
  || fail "a range with slow tests was refused: ${out}"
rm "${root}/stub_ran"
# The wrapper's wait for admission is inside the tool builds' time, and the gate
# cannot see it, so the line says so.
for stage in "tools built \(with any wait for admission\)" "range checks" \
  BEFORE "AFTER remote part" "AFTER local part" "tree checks" total; do
  [[ ${out} =~ history\ gate:\ time:\ ${stage}\ [0-9]+\ s ]] \
    || fail "no time line for ${stage}: ${out}"
done
for want in "tests: BEFORE: 1 run, 7 served from Bazel's cache" \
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

# The named run of a BEFORE test is split too, and either part may have
# nothing: a test tagged no-remote-exec only leaves the remote part empty
# (Bazel's exit 4), and the range is judged. A BEFORE test that neither part
# reports PASSED is refused, whatever the exits.
git checkout -q own_after
echo //x:a_test >"${root}/stub_ran"
FAKE_NRE=//x:a_test HISTORY_GATE_TOOLS="${stub}" expect 0 PASSED \
  "${base}" HEAD
FAKE_NRE=//x:a_test FAKE_VERDICTS="//x:a_test=none" \
  HISTORY_GATE_TOOLS="${stub}" expect 1 "//x:a_test, a test BEFORE ran" \
  "${base}" HEAD
NAMED_TARGET=//x:a_test NAMED_STATUS=4 HISTORY_GATE_TOOLS="${stub}" expect 1 \
  "//x:a_test, a test BEFORE ran" "${base}" HEAD
# The whole-tree remote part with nothing to run stays no verdict (above), and
# so does a bare exit 1 of the named run: a status for that run alone.
NAMED_TARGET=//x:a_test NAMED_STATUS=1 HISTORY_GATE_TOOLS="${stub}" expect 2 \
  "no verdict" "${base}" HEAD
rm "${root}/stub_ran"

# A refusal collected before a step that gives no verdict is not lost: the
# gate exits 2 and says what it had found.
mkdir "${root}/stub_crash"
ln -s "${tools}/gated_files_tool" "${stub}/test_first_tool" \
  "${root}/stub_crash/"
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
git checkout -q own_after
branch=$(git symbolic-ref HEAD)
touch "${root}/stub_hang"
mkfifo "${root}/stub_fifo"
HISTORY_GATE_TOOLS="${stub}" "${gate}" "${base}" HEAD >"${root}/hang.out" 2>&1 &
gatepid=$!
read -r stubpid <"${root}/stub_fifo"
kill -TERM "${gatepid}"
status=0
wait "${gatepid}" || status=$?
rm -f "${root}/stub_hang" "${root}/stub_fifo"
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
change "change behaviour" sed -i 's/return 1/return 2/' lib.py
main_at=$(git rev-parse main)
export HISTORY_GATE_TOOLS="${stub}"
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
