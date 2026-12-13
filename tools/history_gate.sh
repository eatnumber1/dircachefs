#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The history gate (docs/plan/notes/rule-mechanization/README.md, plan item
# 1): the protections of AGENTS.md that compare a change with main, which no
# hermetic Bazel test can see.
#
#   tools/history_gate.sh [--local] BASE TIP
#   tools/history_gate.sh --pushed BEFORE TIP        (CI, a push)
#   tools/history_gate.sh --pull-request BEFORE TIP  (CI, a pull request)
#
# Bazel runs on BuildBuddy (.bazelrc's --config=remote) unless --local says
# to run it all here: a runner without a BuildBuddy key (GitHub's) has KVM
# for the guest tests instead (russ, 2026-12-11). Run remotely with no key,
# the gate says so (no verdict, exit 2).
#
# CI's modes pick BASE. A pull request, a new branch (an all-zero BEFORE) or a
# BEFORE the clone lacks is judged from where TIP left origin/main (`git
# merge-base`), so that every commit it adds is judged; a push whose BEFORE is
# no ancestor of TIP rewrote the branch and is refused, since main only
# fast-forwards (AGENTS.md).
#
# TIP must descend from BASE with no merge commit between. Over BASE..TIP
# (russ, 2026-12-12: "I want to change how the gate works. A full stack should
# be tests-first, not each commit"), once, not once per commit:
#   - BASE's .github/ci/commit_subjects.sh: every commit names its
#     co-author (a `Co-Authored-By:` trailer, N/A if none);
#   - //tools:gated_files_tool: the coverage baseline never drops (a raise
#     cites a run in a `Coverage-run:` line), and the files of
#     tools/gated_files.txt change only with a `Russ-approved:` line;
#   - //tools:weakens_tool: a commit that deletes a test case or changes an
#     expected value carries a `Weakens: REASON` trailer;
#   - BEFORE: the test files the range adds or changes (and one it deletes is
#     absent), as TIP has them, are put on BASE's code, and
#     //tools:test_first_tool runs the tests they own there. Each test target
#     is judged by its own outcome, whatever happened to the others (russ,
#     2026-12-12): a case that failed, or a build that failed (below), is
#     red; one that passed
#     is judged by the cases its own test.xml says it ran (a target that ran
#     none the range adds or changes passes honestly, as a file whose only
#     change is a deleted case); one that timed out, had no status or was not
#     run is refused. A build failure is red for a target only when its
#     summary line says FAILED TO BUILD and an error names a changed file the
#     target itself reads, its label or its lines of a BUILD file; another
#     target's error never makes it red, a flaky, skipped or missing line is
#     refused. The range is accepted when no target is refused and at least
#     one own target of the range is red; when the code commits change test
#     files of their own, each of those must be red or pass honestly. A test
#     file that only commits changing no code (tests-only commits) touch is
#     not required to fail, and runs here and in AFTER all the same; a test
#     that reads a file a code commit changes, or a file a code commit also
#     changes, is required. A refusal prints each refused target's summary
#     line of Bazel's output, which is kept, with AFTER's, in the log file the
#     gate names.
#     It runs unless EVERY code commit (one that changes more than tests and
#     docs: *.md, docs/) carries `No-behaviour-change: REASON`. A range
#     with a code commit that lacks it and no test and no
#     `Fixes-test:
#     //pkg:target` (repeatable, comma lists allowed, any commit of the
#     range) is refused at once, before any Bazel run, naming each such
#     commit and the files that make it code (a ratchet list or a row is
#     evidence, no test); when another commit has a test file, that test may
#     be the range's red, and a note names the code commits with none. The
#     named existing tests run on BASE with the range's own, and each must
#     fail. The commits may come in any order, and none need build or pass
#     alone;
#   - the named checks of AFTER_EXTRA, at TIP, right after the cheap checks
#     and before BEFORE: they need no build of the product, and one that
#     fails refuses the range, with all their failures, before BEFORE starts;
#   - AFTER: at TIP, `bazel test --keep_going` of the targets BEFORE ran and
#     the test roots (tools/test_roots.bzl): every test passes, and a result
#     Bazel serves from its cache counts (russ, 2026-12-12: "Also, cached
#     passes count"), except for a test a
#     Fixes-test: names, which runs uncached at TIP. A test BEFORE ran that is
#     skipped, has no status or is not reported is no pass. The gate is
#     only as green as main (russ, 2026-12-12: "I'll take your
#     recommendation."): a test that fails intermittently on main is a red
#     test on main and is fixed first.
# Known limits, which stacking widens (F1491): a build failure on BASE is
# accepted as red for a target when its error names a file of the range or the
# target, and under a stack any API change of the range makes its users' test
# files red without a case failing; the BUILD-file retry can turn a refusal
# into an acceptance when dropping the BUILD file makes the test fail to
# compile. A target is judged by its own outcome, so one that did not build
# no longer refuses the ones that did; the error is not tied to one target.
# Every refusal that needs no test run is found in one pass and printed
# together (the commit messages, the two tools above, the deferred range's
# conditions, the code with no test): if there is one, the gate stops there,
# before BEFORE and AFTER. A refused BEFORE ends the gate before AFTER, which
# is the expensive part; AFTER keeps going and prints every test that failed.
# A gate with no verdict (exit 2) ends at once.
#
# AFTER's whole-tree run is two Bazel invocations (russ, 2026-12-12, the
# design note of that date, section 7): the tests that run on BuildBuddy
# (--test_tag_filters=-no-remote-exec), a remote run that runs nothing here:
# the wrapper (tools/agents/bazel_gate.py) gives it weight 0 and a landing
# command of weight 0 takes no lock, with the landing variable left set; and
# then the no-remote-exec tests alone, which run here and take a landing
# lock. With --local, or for a deferred range (which leaves those tests out),
# there is one invocation. Each stage prints `history gate: time: STAGE N s`;
# the times are a report: no verdict reads them, and nothing here waits on a
# clock.
#
# It runs in the checkout it is started in (a lane, or CI's checkout): no new
# clone or worktree (AGENTS.md), and that checkout's Bazel output base stays
# warm. The checkout must be clean; the gate checks out other commits there and
# puts HEAD back when it ends, so it runs from a copy of itself (bash reads a
# script as it runs). The tools are built at BASE, not TIP, so a change cannot
# loosen its own checker. A pass is recorded as
# GIT_COMMON_DIR/dcfs-history-gate/passed/BASE..TIP (full ids), and with
# `--record-in REPO` in REPO's too: tools/githooks/reference-transaction reads
# it in the main checkout before main moves. The self-check
# (//tools:history_gate_test) sets HISTORY_GATE_TOOLS to a directory holding
# the three tools, so that no Bazel runs.
#
# Exit status: 0 passed, 1 refused, 2 no verdict (the gate could not run).

set -euo pipefail

readonly DOCS_RE='(\.md$|^docs/)'
# What test_first_tool accepts beside tests (test_first.cc, IsEvidence).
EVIDENCE_RE='^(docs/plan/followups/'
EVIDENCE_RE+='|docs/plan/notes/[^/]+/captures/'
EVIDENCE_RE+='|tools/repo_shape_[a-z_]+\.txt$)'
readonly EVIDENCE_RE
readonly WAIVER=No-behaviour-change
readonly FIXES=Fixes-test
# `Local-tests-deferred: REASON` (russ, 2026-12-11: "I am granting a gate
# exemption to work that moves tests off of local"): BEFORE and AFTER leave
# out the tests tagged no-remote-exec (not the named tree checks, all tagged)
# and list them with the command that runs them after landing. For a stack
# (russ, 2026-12-12: "Every commit in the stack needs the trailer") only if
# EVERY commit carries it, each meeting deferred_commit's refusals below; a
# docs- or rows-only commit needs just a reason naming a need (my reading).
readonly DEFERRED=Local-tests-deferred
# What a reason names: the tag, or a need of test/qemu/test_needs.txt (its
# vocabulary, spelled here because the list may not be in the tree yet).
readonly DEFERRED_NEEDS='no-remote-exec|smp|held_budgets|real_time|'\
'stable_timing|cpus_faster'
# What the gate runs at TIP before BEFORE, and not again: the checks that read
# the whole tree, named so that they run even if TIP tags them
# manual, and without the tag filter of a deferred range (they are all tagged
# no-remote-exec). The roots leave out the PyPI lock check, whose unpinned
# numpy moves with PyPI, not with the range. A refusal is a verdict too: they
# test as the judged runs do (see `judge` below), with the flags of tree_flags.
readonly AFTER_EXTRA=(//tools:repo_shape_test //tools:format_test
  //tools:style_checks_test
  //tools:repo_shape_self_check_test //tools:gpl_link_test
  //tools:google_stubs_current_test //tools:test_scope_test
  //tools:totw_citations_test //tools:raw_syscalls_test)

# The refusals of the stages that need no test run: collected, and printed
# together by flush_refusals. A gate with no verdict still says what it had
# found.
refusals=()
collect() { refusals+=("$*"); }
die() {
  local refusal
  echo "history gate: $*" >&2
  for refusal in "${refusals[@]}"; do
    echo "history gate: also refused: ${refusal}" >&2
  done
  exit 2
}
# Wall time, for the report of each stage (the exec below keeps the start).
HISTORY_GATE_T0=${HISTORY_GATE_T0:-$(date +%s)}
export HISTORY_GATE_T0
stage_time() { echo "history gate: time: $1 $2 s"; }
# The split commits are never on a branch: who made them does not matter, and
# a CI runner has no identity of its own (git-commit-tree(1), "COMMIT
# INFORMATION").
export GIT_AUTHOR_NAME="history gate" GIT_AUTHOR_EMAIL=history-gate@localhost
export GIT_COMMITTER_NAME="history gate"
export GIT_COMMITTER_EMAIL=history-gate@localhost
# Bazelisk runs a checkout's tools/bazel in place of Bazel unless told not to
# (Bazelisk's README, BAZELISK_SKIP_WRAPPER), and a commit in the range could
# add one. Its .bazelrc and .bazelversion, which also shape the query, are
# gated files (tools/gated_files.txt).
export BAZELISK_SKIP_WRAPPER=1
# The gate's judged runs (BEFORE and AFTER, from the line "judge=" below) take
# the landing lane of tools/agents/bazel_gate.py: they wait for another
# landing, never for a test run's units. The tool builds and the cheap checks
# before that line are ordinary wrapper commands with no landing lock, so a
# cheap refusal never waits for one.

usage="usage: tools/history_gate.sh [--local] [--record-in REPO]"
usage+=" [--pushed|--pull-request] BASE TIP"
if [[ -z ${HISTORY_GATE_COPY:-} ]]; then
  copy=$(mktemp)
  cp "$0" "${copy}"
  HISTORY_GATE_COPY=${copy} exec bash "${copy}" "$@"
fi
rm -f "${HISTORY_GATE_COPY}"
record_in=""
local_run=""
while [[ ${1-} == --local || ${1-} == --record-in ]]; do
  if [[ $1 == --local ]]; then
    local_run=--local
    shift
    continue
  fi
  (($# > 1)) || die "${usage}"
  [[ -z ${HISTORY_GATE_TOOLS:-} ]] \
    || die "HISTORY_GATE_TOOLS judges with tools it did not build: no record"
  record_in=$(git -C "$2" rev-parse --path-format=absolute --git-common-dir) \
    || die "no repository at $2"
  record_in_arg=$2
  shift 2
done
mode=""
if [[ ${1-} == --pushed || ${1-} == --pull-request ]]; then
  mode=$1
  shift
fi
(($# == 2)) || die "${usage}"
tip=$(git rev-parse --verify --quiet "$2^{commit}") || die "no commit $2"
refuse() { echo "history gate: REFUSED: $*" >&2; exit 1; }
if [[ ${mode} == --pushed ]]; then
  # A push to main: BEFORE is main's old tip. Main is never created again,
  # and a BEFORE that is gone or no ancestor means the push rewrote it.
  [[ ! $1 =~ ^0*$ ]] || refuse "the push created main (BEFORE is all zeros)"
  git rev-parse --verify --quiet "$1^{commit}" >/dev/null \
    || refuse "the push rewrote main ($1 is gone)"
  git merge-base --is-ancestor "$1" "${tip}" \
    || refuse "the push rewrote main ($1 is no ancestor of $2)"
elif [[ ${mode} == --pull-request ]]; then
  # What the branch adds to main, wherever main is now.
  before=$(git merge-base origin/main "${tip}") \
    || die "no common ancestor of origin/main and $2"
  set -- "${before}" "${tip}"
fi
base=$(git rev-parse --verify --quiet "$1^{commit}") || die "no commit $1"
# BASE's gate judges, not the copy that was started, which may be TIP's own.
if [[ ${HISTORY_GATE_AT_BASE:-} != "${base}" ]]; then
  copy=$(mktemp)
  git show "${base}:tools/history_gate.sh" >"${copy}" \
    || die "${base} has no tools/history_gate.sh to judge with"
  HISTORY_GATE_AT_BASE=${base} HISTORY_GATE_COPY=${copy} exec bash "${copy}" \
    ${local_run:+--local} ${record_in:+--record-in "${record_in_arg}"} \
    "${base}" "${tip}"
fi
git merge-base --is-ancestor "${base}" "${tip}" \
  || refuse "$2 does not descend from $1"
if [[ -n $(git rev-list --min-parents=2 "${base}..${tip}") ]]; then
  echo "history gate: REFUSED: ${base}..${tip} has a merge commit;" \
    "rebase on main (AGENTS.md)" >&2
  exit 1
fi
# Commit messages (every commit has a Co-Authored-By trailer, russ,
# 2026-12-10): BASE's checker judges the range, as its tools/ do. It reads
# the messages from git, so it runs in this checkout's repository.
subjects=$(mktemp)
git show "${base}:.github/ci/commit_subjects.sh" >"${subjects}" \
  || die "${base} has no .github/ci/commit_subjects.sh to judge with"
if ! bash "${subjects}" "${base}..${tip}"; then
  collect "${base}..${tip} has a commit that fails" \
    ".github/ci/commit_subjects.sh"
fi
rm -f "${subjects}"
mapfile -t commits < <(git rev-list --reverse "${base}..${tip}")
common=$(git rev-parse --path-format=absolute --git-common-dir)
wt=$(git rev-parse --show-toplevel) || die "no work tree here"
cd "${wt}"
[[ -z $(git status --porcelain) ]] || die "the checkout ${wt} is not clean"
head=$(git symbolic-ref -q HEAD || git rev-parse HEAD)
scratch=$(mktemp -d)
# The process a judged run started in the background (run_tool, after_run) and
# its descendants: a SIGTERM or SIGINT ends them, by the PIDs held, before the
# checkout is put back, or the tool's own last `git checkout` would move it
# again after the restore. Bash runs a trap only between foreground commands,
# so each such run is a background child that is waited for.
running=""
kill_tree() {
  local pid=$1 child
  for child in $(ps -o pid= --ppid "${pid}" 2>/dev/null); do
    kill_tree "${child}"
  done
  kill "${pid}" 2>/dev/null || true
}
on_signal() {
  trap '' TERM INT
  if [[ -n ${running} ]]; then
    kill_tree "${running}"
    wait "${running}" 2>/dev/null || true
  fi
  exit 143
}
trap on_signal TERM INT
# Puts the checkout back on the branch or commit it was on.
restore() {
  git checkout -q "${head#refs/heads/}" || echo "history gate: cannot put" \
    "${wt} back on ${head}" >&2
  rm -rf "${scratch}"
}
trap restore EXIT
git checkout -q --detach "${base}" || die "cannot check out ${base}"
# BASE's Bazel gate, through which the gate queries and runs the tests at TIP,
# and how to read the test roots (read_roots).
mkdir "${scratch}/agents"
cp tools/agents/*.py "${scratch}/agents/" 2>/dev/null || true
roots_sed='/^TEST_ROOT_PACKAGES = \[$/,/^\]$/'
roots_sed+='s/^[[:space:]]*"\(.*\)",[[:space:]]*$/\/\/\1:every_test/p'

# The tools: HISTORY_GATE_TOOLS's, or built at BASE through the gate. `bazel
# run --script_path=FILE` writes a script that runs the target with its
# arguments and runfiles, without Bazel's lock (`bazel help run --long`): with
# Bazel 9.2.0 it is `cd BIN/tools/NAME.runfiles/_main && exec env ...
# BIN/tools/NAME ARGS "$@"`, BIN in the worktree's output base. test_first_tool
# then runs `bazel test` of each judged commit in that same output base, which
# may rebuild the tools there; so each binary and its runfiles are copied out
# (cp -L follows the runfiles' symlinks) and the script is pointed at the copy.
# A script of another shape is no verdict.
build_tool() {
  local tool=$1 script="${scratch}/${1}.bazel" bin remote=()
  # Built remotely unless --local: the wrapper admits a remote run that only
  # builds without a unit, and Bazel still downloads the binary the script
  # names (seen for //tools:gated_files_tool in a lane that had never built
  # it).
  [[ -n ${local_run} ]] || remote=(--config=remote)
  python3 -I tools/agents/bazel_gate.py bazel run "${remote[@]}" \
    --script_path="${script}" "//tools:${tool}" >&2 \
    || die "cannot build //tools:${tool} at ${base}"
  bin=$(sed -n "s#^cd \(/.*\)/tools/${tool}\.runfiles/_main .*#\1#p" \
    "${script}")
  [[ -n ${bin} && -x ${bin}/tools/${tool} ]] \
    || die "cannot read the script bazel wrote for //tools:${tool}"
  mkdir -p "${tools}/bin/tools"
  cp -L "${bin}/tools/${tool}" "${tools}/bin/tools/" \
    && cp -RL "${bin}/tools/${tool}.runfiles" "${tools}/bin/tools/" \
    || die "cannot copy //tools:${tool} out of ${bin}"
  sed "s#${bin}/#${tools}/bin/#g" "${script}" >"${tools}/${tool}"
  chmod +x "${tools}/${tool}"
  ! grep -qF "${bin}/tools/" "${tools}/${tool}" \
    || die "the script for //tools:${tool} still runs it from ${bin}"
}
tools="${HISTORY_GATE_TOOLS:-}"
stage_start=${SECONDS}
if [[ -z ${tools} ]]; then
  tools="${scratch}/tools"
  for tool in test_first_tool weakens_tool gated_files_tool; do
    build_tool "${tool}"
  done
fi
stage_time "tools built (with any wait for admission)" \
  $((SECONDS - stage_start))
range_start=${SECONDS}

# A remote run on a machine with no BuildBuddy key fails every action with
# "PERMISSION_DENIED: Missing API key" in Bazel's output (CI run 48782633172):
# say what to do, instead of "no verdict".
no_key() {
  [[ -z ${local_run} ]] && grep -qF "Missing API key" "$1" \
    && die "no BuildBuddy key: run with --local"
  return 0
}

# Runs one tool; exit 3 is its refusal, any other failure is no verdict.
run_tool() {
  local name=$1 status=0 err="${scratch}/${1}.err"
  shift
  # The tool's messages go to a file and are shown when it ends: a tee in a
  # process substitution would be the tool's child, not the gate's, and
  # ${err} could be read before it is whole.
  "${tools}/${name}" "$@" --workspace="${wt}" 2>"${err}" &
  running=$!
  wait "${running}" || status=$?
  running=""
  cat "${err}" >&2
  # Bazel's exit 1 for a failed build can read as a refusal (3): with no key,
  # the tool's refusal is no verdict either.
  ((status == 0)) || no_key "${err}"
  case ${status} in
    0) return 0 ;;
    3) return 1 ;;
    *)
      die "${name} gave no verdict (exit ${status})"
      ;;
  esac
}

# A judged run's Bazel builds and tests on BuildBuddy (.bazelrc's
# --config=remote), or here with --local, which adds no flag. A guest test
# emulated remotely (TCG) is a verdict, except for a test unfit for
# emulation: it carries the no-remote-exec tag, which runs it on this
# machine, with KVM (//tools:no_remote_exec_budgets_test and
# //tools:no_remote_exec_accel_test keep the tags honest). AFTER takes the same
# flags (tree_flags).
# One flag: --bazel_flag is comma-separated and its last occurrence wins.
tree_flags=()
# `--test_tag_filters=-no-remote-exec` while a deferred range is judged: AFTER's
# runs of the range's own tests and the test roots take it, the named tree
# checks do not (they are all tagged no-remote-exec).
filter_flags=()
judge=()
if [[ -z ${local_run} ]]; then
  judge_flags=--config=remote
  # test_first_tool reads the cases a test ran from its test.xml: a result a
  # cache served downloads it too. The regex has no comma.
  judge_flags+=,--remote_download_regex='.*/test\.xml$'
  judge=("--bazel_flag=${judge_flags}")
  tree_flags=(--config=remote)
fi
judge_base=("${judge[@]}")

# A commit on BASE whose tree carries TIP's version of each path on stdin (a
# path TIP lacks is absent): BASE's code with the range's tests.
commit_with() {
  local path mode sha rest tree
  export GIT_INDEX_FILE="${scratch}/index"
  git read-tree "${base}" || die "cannot read ${base}"
  while IFS= read -r path; do
    [[ -n ${path} ]] || continue
    rest=$(git ls-tree "${tip}" -- "${path}")
    if [[ -z ${rest} ]]; then
      git update-index --force-remove -- "${path}" || die "cannot drop ${path}"
    else
      read -r mode _ sha _ <<<"${rest}"
      git update-index --add --cacheinfo "${mode},${sha},${path}" \
        || die "cannot add ${path}"
    fi
  done
  tree=$(git write-tree) || die "cannot write the tree of the tests"
  unset GIT_INDEX_FILE
  echo "the tests of ${base}..${tip} on ${base}" \
    | git commit-tree "${tree}" -p "${base}"
}

# BEFORE: test_first_tool runs the range's tests on BASE's code (FIRST, from
# the tests on stdin) and they must fail there; LAST is TIP's tree on FIRST,
# which the tool does not run (AFTER does).
judge_split() {
  local tests=$1 first last only
  local fixes_arg=() only_arg=()
  [[ -z ${fixes_all} ]] || fixes_arg=(--fixes_test="${fixes_all}")
  # The files only commits that change no code touch: their tests run but
  # need not each fail (the range needs one red test).
  only=$(comm -12 <(sed '/^$/d' <<<"${tests}" | sort -u) \
    <(sed '/^$/d' <<<"${tests_only}" | sort -u) | paste -sd,)
  [[ -z ${only} ]] || only_arg=(--tests_only_files="${only}")
  first=$(commit_with <<<"${tests}") || die "cannot split ${base}..${tip}"
  last=$(echo "${base}..${tip}" | git commit-tree "${tip}^{tree}" \
    -p "${first}") || die "cannot split ${base}..${tip}"
  local status=0 out="${scratch}/before_bazel.out"
  : >"${out}"
  run_tool test_first_tool "${judge[@]}" "${fixes_arg[@]}" "${only_arg[@]}" \
    --bazel_log="${out}" --first="${first}" --last="${last}" \
    >"${scratch}/split.out" || status=$?
  cat "${scratch}/split.out"
  # Bazel's whole output of the run is kept with AFTER's.
  cat "${out}" >>"${gate_log}"
  return "${status}"
}

# What each target the tool refused did in the BEFORE run, by Bazel's summary
# line for it (`//x:y  FAILED TO BUILD`), from the last run's output.
show_verdicts() {
  local target line
  while read -r target; do
    line=$(awk -v t="${target}" '$1 == t { print; exit }' \
      "${scratch}/before_bazel.out")
    echo "history gate: BEFORE: ${target}: ${line:-no summary line (not run)}" \
      >&2
  done < <(sed -n 's#^rejected: \(//[^ ]*\) .*#\1#p' \
    "${scratch}/split.out" | sort -u)
}

# The range's own tests must fail on BASE's code. A BUILD file that changes a
# library beside the test refuses the split; without the BUILD files, the tests
# of existing targets may still show the red. Then the first try's verdict is
# not the range's: it is printed as a note, so that a range that passes prints
# no REJECTED. (A BUILD file that loads a symbol a .bzl file of the range adds
# cannot load on BASE's code: that is a build failure naming the BUILD file,
# which the tool judges as it judges any, not a verdict of its own.)
judge_before() {
  local tests=$1 untested no_build
  untested="BEFORE: the tests of ${base}..${tip} do not fail on the code of"
  untested+=" ${base:0:12} (the tests the range adds or changes, and those a"
  untested+=" ${FIXES}: trailer names, must fail there)"
  no_build=$(grep -v '\(^\|/\)BUILD\.bazel$' <<<"${tests}" || true)
  if [[ -z ${no_build} || ${no_build} == "${tests}" ]]; then
    judge_split "${tests}" || {
      collect "${untested}"
      show_verdicts
      return 0
    }
  elif judge_split "${tests}" >"${scratch}/first_try"; then
    cat "${scratch}/first_try"
  else
    echo "history gate: BEFORE: note: not accepted with its BUILD files;" \
      "judged again without them"
    sed -e 's/^test-first: REJECTED$/test-first: not accepted/' \
      -e 's/^/  note: /' "${scratch}/first_try"
    judge_split "${no_build}" || {
      collect "${untested}"
      show_verdicts
      return 0
    }
  fi
  # The targets BEFORE ran: AFTER has each pass at TIP.
  before_ran=$(sed -n 's/^ran: //p' "${scratch}/split.out" | tail -n1)
  echo "history gate: BEFORE: ACCEPTED ${base:0:12}..${tip:0:12}"
}

# Known limits of `Local-tests-deferred:`: any commit that touches test/qemu
# or third_party/linux and nothing under dcfs/ can carry it, so its honesty
# rests on the reason being read in history; and a range whose own tests are
# all tagged gets no verdict (Bazel exits 4 when the filter drops them all).

# `Local-tests-deferred: REASON` covers only work that moves tests off this
# machine. It is refused unless the reason names no-remote-exec or a need as a
# whole word, the commit changes nothing under dcfs/, and, if it changes code
# or tests ($4 not empty), it changes a path under test/qemu or
# third_party/linux. A docs- or rows-only commit needs only the trailer with
# such a reason. $1 commit, $2 reason, $3 files, $4 its code and test files.
deferred_commit() {
  local commit=$1 reason=$2 changed=$3 short=${1:0:12} dcfs word_re
  dcfs=$(grep -m1 '^dcfs/' <<<"${changed}" || true)
  if [[ -n ${dcfs} ]]; then
    collect "${short}: ${DEFERRED}: covers only work that moves tests off" \
      "this machine, and this commit changes ${dcfs}"
    return 0
  fi
  word_re="(^|[^A-Za-z0-9_-])(${DEFERRED_NEEDS})([^A-Za-z0-9_-]|$)"
  if [[ ! ${reason} =~ ${word_re} ]]; then
    collect "${short}: the reason of ${DEFERRED}: must name no-remote-exec" \
      "or a need (${DEFERRED_NEEDS//|/, }): '${reason}'"
    return 0
  fi
  if [[ -n ${4} ]] && ! grep -Eq '^(test/qemu/|third_party/linux/)' \
    <<<"${changed}"; then
    collect "${short}: ${DEFERRED}: needs a change under test/qemu or" \
      "third_party/linux"
  fi
  return 0
}

# The test roots of the tree checked out, as Bazel targets.
read_roots() {
  mapfile -t roots < <(sed -n "${roots_sed}" tools/test_roots.bzl 2>/dev/null)
  ((${#roots[@]} > 0)) \
    || die "${tip:0:12} has no test roots (tools/test_roots.bzl)"
  [[ -f ${scratch}/agents/bazel_gate.py ]] \
    || die "${base} has no Bazel gate to run the tests with"
}

# A deferred range leaves the tests tagged no-remote-exec out of both runs and
# lists them, with the command that runs them after it lands. $1 reasons.
defer_range() {
  local tagged="${scratch}/tagged.out" flags
  git checkout -q --detach "${tip}" || die "cannot check out ${tip}"
  read_roots
  if ! python3 -I "${scratch}/agents/bazel_gate.py" bazel query \
    --output=label "attr(tags, 'no-remote-exec', tests(set(${roots[*]})))" \
    >"${tagged}"; then
    collect "${DEFERRED}: the tests tagged no-remote-exec cannot" \
      "be read at the commit, so none is left out"
    return 0
  fi
  flags=${judge_base[0]:---bazel_flag=}
  judge_base=("${flags}${judge_base[0]:+,}--test_tag_filters=-no-remote-exec")
  filter_flags=(--test_tag_filters=-no-remote-exec)
  echo "history gate: ${DEFERRED}: $1"
  echo "  not run for this range (tagged no-remote-exec); run those this" \
    "change can affect on main after landing, a red one is fixed first:"
  sed 's/^/    /' "${tagged}"
  echo "    python3 -I tools/agents/bazel_gate.py bazel test" \
    "${tree_flags[*]} $(paste -sd' ' "${tagged}")"
}

if ((${#commits[@]} > 0)); then
  first=${commits[0]}
  run_tool gated_files_tool --first="${first}" --last="${tip}" \
    || collect "gated_files_tool refused ${base}..${tip}"
  run_tool weakens_tool --first="${first}" --last="${tip}" \
    || collect "weakens_tool refused ${base}..${tip}"
fi

# What each commit says, and what the range's tests are (russ, 2026-12-12: "I
# want to change how the gate works. A full stack should be tests-first, not
# each commit"): the tests of every commit, those a `Fixes-test:` trailer
# names, whether a code commit lacks `No-behaviour-change:`, and whether every
# commit carries `Local-tests-deferred:`. The tests come from the commits
# that are not waived code commits.
range_tests=""
code_tests=""
fixes_all=""
unwaived=""
unwaived_commits=""
all_commits=0
deferred_commits=0
deferred_reasons=""
for commit in "${commits[@]}"; do
  short=${commit:0:12}
  status=0
  non_test=$(run_tool test_first_tool --non_test_files --first="${commit}") \
    || status=$?
  if ((status == 1)); then
    collect "${short}: test_first_tool would not list its files (see above)"
    continue
  fi
  ((status == 0)) || exit "${status}"
  changed=$(git -c core.quotePath=false diff-tree --no-commit-id \
    --name-only -r --no-renames "${commit}")
  tests=$(comm -23 <(sort <<<"${changed}") <(sort <<<"${non_test}") \
    | sed '/^$/d')
  behaviour=$(grep -Ev "${DOCS_RE}" <<<"${non_test}" || true)
  waived=$(git log -1 --format="%(trailers:key=${WAIVER},valueonly)" \
    "${commit}")
  fixes=$(git log -1 --format="%(trailers:key=${FIXES},valueonly,unfold)" \
    "${commit}" | sed '/^$/d' | paste -sd, | tr -d ' ')
  deferred=$(git log -1 \
    --format="%(trailers:key=${DEFERRED},valueonly,unfold)" "${commit}" \
    | sed '/^$/d')
  all_commits=$((all_commits + 1))
  if [[ -n ${deferred} ]]; then
    deferred_commits=$((deferred_commits + 1))
    deferred_reasons+="${deferred_reasons:+; }${deferred}"
    # Evidence (a row, a capture, a ratchet list) is no test: tests holds it
    # too, since the tool lists it as neither a test nor code.
    deferred_commit "${commit}" "${deferred}" "${changed}" "${behaviour}$(
      grep -Ev "${EVIDENCE_RE}" <<<"${tests}" || true)"
  fi
  # A commit that says it changes no behaviour is no source of the range's
  # tests: its test update, failing on BASE because of what it renames, would
  # not be taken as the test an untested behaviour commit lacks. (Only the
  # range's test files are put on BASE: its code, docs and a waived commit's
  # code are not, so a test can fail on BASE for what they would have given.)
  [[ -n ${behaviour} && -n ${waived} ]] || range_tests+="${tests}"$'\n'
  # The tests of a code commit that does not say it changes no behaviour: a
  # file only the others change is no test the code must have failed.
  [[ -z ${behaviour} || -n ${waived} ]] || code_tests+="${tests}"$'\n'
  [[ -z ${fixes} ]] || fixes_all+="${fixes_all:+,}${fixes}"
  [[ -n ${behaviour} ]] || continue
  if [[ -n ${waived} && -n ${fixes} ]]; then
    collect "${short}: carries both a ${WAIVER}: and a ${FIXES}: trailer; a" \
      "commit that changes no behaviour fixes no failing test"
    continue
  fi
  if [[ -z ${waived} ]]; then
    unwaived+="${unwaived:+; }${short}: changes behaviour ("
    unwaived+="$(paste -sd' ' <<<"${behaviour}"))"
    unwaived_commits+="${unwaived_commits:+, }${short}"
  fi
done
# The tests the range leaves in the tree, as TIP has them (one it deletes is
# absent): a test a commit adds and a later one removes is no test of the
# range.
fixes_all=$(tr ',' '\n' <<<"${fixes_all}" | sed '/^$/d' | sort -u | paste -sd,)
differing=$(git -c core.quotePath=false diff --name-only --no-renames \
  "${base}" "${tip}" | sort)
range_tests=$(comm -12 <(sed '/^$/d' <<<"${range_tests}" | sort -u) \
  <(echo "${differing}"))
code_tests=$(comm -12 <(sed '/^$/d' <<<"${code_tests}" | sort -u) \
  <(echo "${differing}"))
tests_only=$(comm -23 <(sed '/^$/d' <<<"${range_tests}" | sort -u) \
  <(sed '/^$/d' <<<"${code_tests}" | sort -u))
# BEFORE is due when a code commit lacks the waiver. The range cannot pass it
# when its unwaived code commits own no test file and no other commit has one
# (a ratchet list or a row is evidence, no test), nor a Fixes-test: names one:
# refused here, not after BEFORE has run for minutes. When another commit has
# a test file, that test may be the range's red, and a note says whose are
# missing.
without_evidence() { grep -Ev "${EVIDENCE_RE}" <<<"$1" | sed '/^$/d' || true; }
if [[ -n ${unwaived} && -z ${fixes_all} \
  && -z $(without_evidence "${code_tests}") ]]; then
  if [[ -z $(without_evidence "${range_tests}") ]]; then
    collect "${unwaived} with no test of its own: add a test, a ${WAIVER}" \
      "trailer, or name the failing test with ${FIXES}: Two ways out: a test" \
      "in that commit that fails on BASE, or a ${WAIVER} trailer if it" \
      "changes no behaviour"
  else
    echo "history gate: note: ${unwaived_commits}: the code commits own no" \
      "test file; the range's red comes from the tests of its other commits"
  fi
fi
# A refused range reads no tags: it is refused whatever they say.
if ((all_commits > 0 && all_commits == deferred_commits)) \
  && ((${#refusals[@]} == 0)); then
  defer_range "${deferred_reasons}"
fi
stage_time "range checks" $((SECONDS - range_start))
# Every refusal that needs no test run, together, before the expensive stages.
flush_refusals() {
  local last=$((${#refusals[@]} - 1)) n
  for ((n = 0; n < last; n++)); do
    echo "history gate: REFUSED: ${refusals[n]}" >&2
  done
  stage_time total $(($(date +%s) - HISTORY_GATE_T0))
  refuse "${refusals[last]}"
}
((${#refusals[@]} == 0)) || flush_refusals
judge=("${judge_base[@]}")
export DCFS_BAZEL_GATE_LANDING=1
before_ran=""
# Bazel's output is long (an action line each): all of BEFORE's and AFTER's
# goes to a log file the gate names, and only what a reader needs to find a
# refusal is shown (the errors, the tests that did not pass, the counts).
gate_log=$(mktemp "${TMPDIR:-/tmp}/history_gate.XXXXXX")
echo "history gate: Bazel's whole output is in ${gate_log}"

# The Bazel summary line of the tests a run executed (`Executed 11 out of 1453
# tests: ...`) as `RUN TOTAL`, from the files given, summed; the rest of TOTAL
# was served from Bazel's cache, or skipped. Nothing when no file has one.
executed_counts() {
  local file line found="" run=0 total=0
  for file; do
    [[ -f ${file} ]] || continue
    line=$(grep -E '^Executed [0-9]+ out of [0-9]+ tests?' "${file}" \
      | tail -n1 || true)
    if [[ ${line} =~ ^Executed\ ([0-9]+)\ out\ of\ ([0-9]+) ]]; then
      run=$((run + BASH_REMATCH[1]))
      total=$((total + BASH_REMATCH[2]))
      found=1
    fi
  done
  [[ -z ${found} ]] || echo "${run} ${total}"
}
# `history gate: tests: STAGE: N run, M served from Bazel's cache`, from the
# files given.
tests_line() {
  local stage=$1 counts run total
  shift
  counts=$(executed_counts "$@")
  [[ -n ${counts} ]] || return 0
  read -r run total <<<"${counts}"
  echo "history gate: tests: ${stage}: ${run} run, $((total - run)) served" \
    "from Bazel's cache"
}

# AFTER: at TIP, every test of the tree's test roots passes, and so does each
# test BEFORE ran (a root leaves out the manual tests and skips incompatible
# ones, so they are named); a result Bazel serves from its cache is a pass
# (russ, 2026-12-12: "Also, cached passes count"), except a test a Fixes-test:
# names, which runs uncached (gate design: "Fixes-test targets run uncached in
# AFTER"). Bazel exits 3 when a test failed and names it in its summary, `//x:y
# FAILED in 1.2s`; any other failure is no verdict. Every run keeps going, so
# one attempt caches every pass and names every failure. A summary line this
# cannot read can only refuse, never pass.
at_tip() {
  git checkout -q --detach "${tip}" || die "cannot check out ${tip}"
  # A judged run's leftovers would be read in place of TIP's tree.
  [[ -z $(git status --porcelain) ]] \
    || die "the checkout ${wt} is not clean at ${tip:0:12}"
  read_roots
}
SHOWN_RE='^(ERROR|FAIL|Executed|INFO: Build)|^//[^ ]+ +(FAILED|TIMEOUT|FLAKY'
SHOWN_RE+='|NO STATUS|SKIPPED|INCOMPLETE)|(Missing API key|is incompatible)'
failures=()
fail_after() { failures+=("$*"); }
# Where the whole-tree run goes (the header): `remote` and `local` are the two
# invocations; with --local there is one, and a deferred range leaves the
# no-remote-exec tests out, so its one is the remote part.
if [[ -n ${local_run} ]]; then
  first_mode=whole
  split=""
elif ((${#filter_flags[@]} > 0)); then
  first_mode=remote
  split=""
else
  first_mode=remote
  split=1
fi
# The stage each run belongs to, for the times and counts: the output files of
# its runs, and its seconds.
outs_remote=()
outs_local=()
secs_remote=0
secs_local=0
secs_checks=0
ran_remote=""
ran_local=""
# Runs `bazel test` of the targets after the flags NAME's, output in NAME.out:
# FLAGS is `filtered` (a deferred range's tag filter), `plain`, or `fresh`
# (filtered, and never served from the cache). With `named`, a target that is
# no target at TIP or is incompatible there is a refusal with its reason (Bazel
# exits 1 on it), not no verdict. MODE is `whole` (the flags as given, the
# landing lane), `remote` (only the tests that run on BuildBuddy: weight 0 to
# the wrapper, so no lock), `local`
# (only the no-remote-exec tests, which Bazel exits 4 for when there are none:
# nothing to run) or `checks` (the named tree checks, not timed as a part).
after_run() {
  local name=$1 flags=$2 named=$3 mode=$4 status=0 target started=${SECONDS}
  shift 4
  local use=("${tree_flags[@]}")
  case ${mode} in
    remote) use+=(--test_tag_filters=-no-remote-exec) ;;
    local) use+=(--test_tag_filters=no-remote-exec) ;;
    *) [[ ${flags} == plain ]] || use+=("${filter_flags[@]}") ;;
  esac
  [[ ${flags} != fresh ]] || use+=(--nocache_test_results)
  # --test_summary=short on every run: a lane's user.bazelrc says terse, which
  # prints no line for a passing test, and the gate reads PASSED lines. Until
  # the wrapper counts the flag as free (tools/agents/bazel_gate.py,
  # FREE_VALUE_FLAGS) the remote part is weighed as a local run and takes a
  # landing lock.
  (
    python3 -I "${scratch}/agents/bazel_gate.py" bazel test --keep_going \
      --test_summary=short "${use[@]}" -- "$@" \
      2>&1 | tee "${scratch}/${name}.out" | tee -a "${gate_log}" \
      | { grep --line-buffered -E "${SHOWN_RE}" || :; } >&2
    exit "${PIPESTATUS[0]}"
  ) &
  running=$!
  wait "${running}" || status=$?
  running=""
  case ${mode} in
    remote)
      secs_remote=$((secs_remote + SECONDS - started))
      outs_remote+=("${scratch}/${name}.out")
      ran_remote=1
      ;;
    checks) secs_checks=$((secs_checks + SECONDS - started)) ;;
    *)
      secs_local=$((secs_local + SECONDS - started))
      outs_local+=("${scratch}/${name}.out")
      ran_local=1
      ;;
  esac
  case ${status} in
    0) ;;
    3)
      mapfile -t failed < <(sed -En \
        's#^(//[^ ]+) +(FAILED|TIMEOUT)( .*)?$#\1#p' "${scratch}/${name}.out")
      ((${#failed[@]} > 0)) || failed=("a test of the tree")
      for target in "${failed[@]}"; do
        failures+=("AFTER: ${target} fails at ${tip:0:12}")
      done
      ;;
    4)
      # No test was left by a filter: nothing to run in this part. That holds
      # for the local part, and for either part of a named run (the test BEFORE
      # ran may be tagged no-remote-exec only, or not at all); the check that
      # each named test is reported PASSED in one of the parts guards it. The
      # whole-tree roots always hold tests in the remote part.
      if [[ ${mode} != local && ( ${named} != named \
        || ${mode} != remote ) ]]; then
        no_key "${scratch}/${name}.out"
        die "the tests gave no verdict at ${tip:0:12} (bazel exit 4)"
      fi
      ;;
    1)
      no_key "${scratch}/${name}.out"
      local found=""
      if [[ ${named} == named ]]; then
        for target in "$@"; do
          if grep -F "Skipping '${target}'" "${scratch}/${name}.out" \
            | grep -q "no such"; then
            fail_after "AFTER: ${target}, a test BEFORE ran, is no target at" \
              "${tip:0:12} (removed or renamed by the range)"
            found=1
          elif grep -qF "Target ${target} is incompatible" \
            "${scratch}/${name}.out"; then
            fail_after "AFTER: ${target}, a test BEFORE ran, is incompatible" \
              "with the configuration at ${tip:0:12}: run it under its own" \
              "config"
            found=1
          fi
        done
      fi
      [[ -n ${found} ]] \
        || die "the tests gave no verdict at ${tip:0:12} (bazel exit 1)"
      ;;
    *)
      no_key "${scratch}/${name}.out"
      die "the tests gave no verdict at ${tip:0:12} (bazel exit ${status})"
      ;;
  esac
}
# The same targets as one run, or as the two parts of the split: NAME.out and,
# for the local part, NAME_local.out.
after_parts() {
  local name=$1 flags=$2 named=$3
  shift 3
  after_run "${name}" "${flags}" "${named}" "${first_mode}" "$@"
  [[ -z ${split} ]] \
    || after_run "${name}_local" "${flags}" "${named}" local "$@"
}
# Whether the output of NAME's run (both parts) reports TARGET passed, run or
# served from the cache.
reported_passed() {
  local file
  for file in "${scratch}/$1.out" "${scratch}/$1_local.out"; do
    [[ -f ${file} ]] || continue
    # "(cached)", or "(3/4 cached)" for a sharded test, comes before PASSED.
    sed -E 's#^(//[^ ]+) +\(([0-9]+/[0-9]+ )?cached\)#\1#' "${file}" \
      | awk -v t="$2" '$1 == t && $2 == "PASSED" { ok = 1 }
        END { exit !ok }' && return 0
  done
  return 1
}
# What the stages took, and the tests of each part that ran for long: a report
# only, which no verdict reads.
report_times() {
  # (The count is of the whole-tree run: the tests BEFORE ran are in it too.)
  if [[ -n ${ran_remote} ]]; then
    stage_time "AFTER remote part" "${secs_remote}"
    tests_line "AFTER remote part" "${scratch}/roots.out"
  fi
  if [[ -n ${ran_local} ]]; then
    stage_time "AFTER local part" "${secs_local}"
    if [[ -n ${split} ]]; then
      tests_line "AFTER local part" "${scratch}/roots_local.out"
    else
      tests_line "AFTER local part" "${scratch}/roots.out"
    fi
  fi
  slow_tests() {
    local file
    for file; do
      sed -En 's#^(//[^ ]+) +[A-Z]+ +(.* )?in ([0-9.]+)s *$#\3 \1#p' "${file}"
    done | sort -gr | awk '!seen[$2]++ && $1 > 300 {
      print "history gate: slow: " $2 " " $1 " s" }'
  }
  slow_tests "${outs_remote[@]}" "${outs_local[@]}"
}
# A refusal of AFTER: every failure so far, once, after what the stages took.
refuse_failures() {
  report_times
  mapfile -t refusals < <(printf '%s\n' "${failures[@]}" | awk '!seen[$0]++')
  flush_refusals
}
# The named tree checks need no build of the product, and they take a minute or
# so: they run at TIP before BEFORE (a comment-block or line-length refusal
# should not wait for the tests), and one that fails refuses the range, with
# all their failures, before BEFORE starts.
at_tip
after_run checks plain unnamed checks "${AFTER_EXTRA[@]}"
stage_time "tree checks" "${secs_checks}"
((${#failures[@]} == 0)) || refuse_failures

# BEFORE: unless every code commit says it changes no behaviour, the tests the
# range adds or changes (and those Fixes-test: names), as TIP has them, run on
# BASE's code, and they must fail there. The order of the commits does not
# matter, and none need build or pass alone.
if [[ -n ${unwaived} ]]; then
  stage_start=${SECONDS}
  judge_before "${range_tests}"
  stage_time BEFORE $((SECONDS - stage_start))
  tests_line BEFORE "${scratch}/test_first_tool.err"
  ((${#refusals[@]} == 0)) || flush_refusals
else
  echo "history gate: BEFORE: not run (no code commit lacks a ${WAIVER}:" \
    "trailer)"
fi

at_tip
if [[ -n ${before_ran} ]]; then
  own=()
  fixed=()
  for target in ${before_ran}; do
    # A deferred range leaves the tagged tests out of both runs.
    if ((${#filter_flags[@]} > 0)) && grep -qxF "${target}" \
      "${scratch}/tagged.out"; then
      continue
    fi
    if [[ ,${fixes_all}, == *",${target},"* ]]; then
      fixed+=("${target}")
    else
      own+=("${target}")
    fi
  done
  # A test a Fixes-test: names runs at TIP whatever the cache holds: an earlier
  # run of the same tree would otherwise refuse every rerun.
  ((${#fixed[@]} == 0)) || after_run fixed fresh named whole "${fixed[@]}"
  ((${#own[@]} == 0)) || after_parts own filtered named "${own[@]}"
  for target in "${fixed[@]}" "${own[@]}"; do
    name=own
    [[ ,${fixes_all}, != *",${target},"* ]] || name=fixed
    reported_passed "${name}" "${target}" && continue
    ((${#failures[@]} > 0)) && continue
    fail_after "AFTER: ${target}, a test BEFORE ran, was not reported" \
      "PASSED at ${tip:0:12} (skipped, no status, not run or failed)"
  done
fi
after_parts roots filtered unnamed "${roots[@]}" \
  -//tools/embeddings:requirements.test
report_times
((${#failures[@]} == 0)) || refuse_failures
# Bazel's last line says how many of the tests it ran (`Executed 11 out of
# 1453 tests: ...`): the rest were served from its cache, or skipped.
counts=$(executed_counts "${scratch}/roots.out" "${scratch}/roots_local.out")
if [[ -n ${counts} ]]; then
  read -r run total <<<"${counts}"
  echo "history gate: AFTER: PASSED ${total} tests," \
    "${run} run, $((total - run)) served from Bazel's cache"
else
  echo "history gate: AFTER: PASSED (Bazel gave no count of the tests it ran)"
fi
stage_time total $(($(date +%s) - HISTORY_GATE_T0))

if [[ -n ${HISTORY_GATE_TOOLS:-} ]]; then
  echo "history gate: PASSED ${base}..${tip} (HISTORY_GATE_TOOLS: not recorded)"
  exit 0
fi
for repo in "${common}" ${record_in:+"${record_in}"}; do
  mkdir -p "${repo}/dcfs-history-gate/passed"
  echo "passed $(date -u +%FT%TZ)" \
    >"${repo}/dcfs-history-gate/passed/${base}..${tip}"
done
echo "history gate: PASSED ${base}..${tip}"
