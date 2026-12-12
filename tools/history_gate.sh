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
#     //tools:test_first_tool runs the tests they own there: they must fail.
#     It runs unless EVERY code commit (one that changes more than tests and
#     docs: *.md, docs/) carries `No-behaviour-change: REASON`. A range
#     with a code commit that lacks it and no test and no
#     `Fixes-test:
#     //pkg:target` (repeatable, comma lists allowed, any commit of the
#     range) is refused at once, before any Bazel run; the named existing
#     tests run on BASE with the range's own, and each must fail. The
#     commits may come in any order, and none need build or pass alone;
#   - AFTER: at TIP, `bazel test --keep_going` of the targets BEFORE ran,
#     the test roots (tools/test_roots.bzl) and the checks of AFTER_EXTRA:
#     every test passes, and a result Bazel serves from its cache counts
#     (russ, 2026-12-12: "Also, cached passes count"), except for a test a
#     Fixes-test: names, which runs uncached at TIP. A test BEFORE ran that is
#     skipped, has no status or is not reported is no pass. The gate is
#     only as green as main (russ, 2026-12-12: "I'll take your
#     recommendation."): a test that fails intermittently on main is a red
#     test on main and is fixed first.
# Known limits, which stacking widens (F1491): a build failure on BASE is
# accepted as red when its error names a file or target of the range, and
# under a stack any API change of the range makes its users' test files red
# without a case failing; the BUILD-file retry can turn a refusal into an
# acceptance when dropping the BUILD file makes the test fail to compile.
# The first refusal ends the gate: nothing after it is judged or run.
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
# What AFTER runs besides the test roots (and the range's own tests): the
# checks that read the whole tree, named so that they run even if TIP tags them
# manual, and without the tag filter of a deferred range (they are all tagged
# no-remote-exec). The roots leave out the PyPI lock check, whose unpinned
# numpy moves with PyPI, not with the range. A refusal is a verdict too: they
# test as the judged runs do (see `judge` below), with the flags of tree_flags.
readonly AFTER_EXTRA=(//tools:repo_shape_test //tools:format_test
  //tools:style_checks_test
  //tools:repo_shape_self_check_test //tools:gpl_link_test
  //tools:google_stubs_current_test //tools:test_scope_test
  //tools:totw_citations_test //tools:raw_syscalls_test)

die() { echo "history gate: $*" >&2; exit 2; }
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
# The gate's Bazel commands take the landing lane of
# tools/agents/bazel_gate.py: they wait for another landing, never for a
# test run's units.
export DCFS_BAZEL_GATE_LANDING=1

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
  rm -f "${subjects}"
  refuse "${base}..${tip} has a commit that fails" \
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
  local tool=$1 script="${scratch}/${1}.bazel" bin
  python3 -I tools/agents/bazel_gate.py bazel run \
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
if [[ -z ${tools} ]]; then
  tools="${scratch}/tools"
  for tool in test_first_tool weakens_tool gated_files_tool; do
    build_tool "${tool}"
  done
fi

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
  local tests=$1 first last
  local fixes_arg=()
  [[ -z ${fixes_all} ]] || fixes_arg=(--fixes_test="${fixes_all}")
  first=$(commit_with <<<"${tests}") || die "cannot split ${base}..${tip}"
  last=$(echo "${base}..${tip}" | git commit-tree "${tip}^{tree}" \
    -p "${first}") || die "cannot split ${base}..${tip}"
  local status=0
  run_tool test_first_tool "${judge[@]}" "${fixes_arg[@]}" \
    --first="${first}" --last="${last}" >"${scratch}/split.out" || status=$?
  cat "${scratch}/split.out"
  return "${status}"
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
    judge_split "${tests}" || refuse "${untested}"
  elif judge_split "${tests}" >"${scratch}/first_try"; then
    cat "${scratch}/first_try"
  else
    echo "history gate: BEFORE: note: not accepted with its BUILD files;" \
      "judged again without them"
    sed -e 's/^test-first: REJECTED$/test-first: not accepted/' \
      -e 's/^/  note: /' "${scratch}/first_try"
    judge_split "${no_build}" || refuse "${untested}"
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
  [[ -z ${dcfs} ]] \
    || refuse "${short}: ${DEFERRED}: covers only work that moves tests off" \
      "this machine, and this commit changes ${dcfs}"
  word_re="(^|[^A-Za-z0-9_-])(${DEFERRED_NEEDS})([^A-Za-z0-9_-]|$)"
  [[ ${reason} =~ ${word_re} ]] \
    || refuse "${short}: the reason of ${DEFERRED}: must name no-remote-exec" \
      "or a need (${DEFERRED_NEEDS//|/, }): '${reason}'"
  [[ -z ${4} ]] || grep -Eq '^(test/qemu/|third_party/linux/)' \
    <<<"${changed}" \
    || refuse "${short}: ${DEFERRED}: needs a change under test/qemu or" \
      "third_party/linux"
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
  python3 -I "${scratch}/agents/bazel_gate.py" bazel query --output=label \
    "attr(tags, 'no-remote-exec', tests(set(${roots[*]})))" >"${tagged}" \
    || refuse "${DEFERRED}: the tests tagged no-remote-exec cannot" \
      "be read at the commit, so none is left out"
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
    || refuse "gated_files_tool refused ${base}..${tip}"
  run_tool weakens_tool --first="${first}" --last="${tip}" \
    || refuse "weakens_tool refused ${base}..${tip}"
fi

# What each commit says, and what the range's tests are (russ, 2026-12-12: "I
# want to change how the gate works. A full stack should be tests-first, not
# each commit"): the tests of every commit, those a `Fixes-test:` trailer
# names, whether a code commit lacks `No-behaviour-change:`, and whether every
# commit carries `Local-tests-deferred:`. The tests come from the commits
# that are not waived code commits.
range_tests=""
fixes_all=""
unwaived=""
all_commits=0
deferred_commits=0
deferred_reasons=""
for commit in "${commits[@]}"; do
  short=${commit:0:12}
  status=0
  non_test=$(run_tool test_first_tool --non_test_files --first="${commit}") \
    || status=$?
  ((status != 1)) \
    || refuse "${short}: test_first_tool would not list its files (see above)"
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
  # stand in for the test an untested behaviour commit lacks.
  [[ -n ${behaviour} && -n ${waived} ]] || range_tests+="${tests}"$'\n'
  [[ -z ${fixes} ]] || fixes_all+="${fixes_all:+,}${fixes}"
  [[ -n ${behaviour} ]] || continue
  if [[ -n ${waived} && -n ${fixes} ]]; then
    refuse "${short}: carries both a ${WAIVER}: and a ${FIXES}: trailer; a" \
      "commit that changes no behaviour fixes no failing test"
  fi
  if [[ -z ${waived} && -z ${unwaived} ]]; then
    unwaived="${short}: changes behaviour ($(paste -sd' ' <<<"${behaviour}"))"
  fi
done
# The tests the range leaves in the tree, as TIP has them (one it deletes is
# absent): a test a commit adds and a later one removes is no test of the
# range.
fixes_all=$(tr ',' '\n' <<<"${fixes_all}" | sed '/^$/d' | sort -u | paste -sd,)
range_tests=$(comm -12 <(sed '/^$/d' <<<"${range_tests}" | sort -u) \
  <(git -c core.quotePath=false diff --name-only --no-renames "${base}" \
    "${tip}" | sort))
if ((all_commits > 0 && all_commits == deferred_commits)); then
  defer_range "${deferred_reasons}"
fi
judge=("${judge_base[@]}")
before_ran=""

# BEFORE: unless every code commit says it changes no behaviour, the tests the
# range adds or changes (and those Fixes-test: names), as TIP has them, run on
# BASE's code, and they must fail there. The order of the commits does not
# matter, and none need build or pass alone.
if [[ -n ${unwaived} ]]; then
  if [[ -z ${range_tests} && -z ${fixes_all} ]]; then
    refuse "${unwaived} with no test of its own: add a test, a ${WAIVER}" \
      "trailer, or name the failing test with ${FIXES}:"
  fi
  judge_before "${range_tests}"
else
  echo "history gate: BEFORE: not run (no code commit lacks a ${WAIVER}:" \
    "trailer)"
fi

# AFTER: at TIP, every test of the tree's test roots passes, and so does each
# test BEFORE ran (a root leaves out the manual tests and skips incompatible
# ones, so they are named); a result Bazel serves from its cache is a pass
# (russ, 2026-12-12: "Also, cached passes count"), except a test a Fixes-test:
# names, which runs uncached (gate design: "Fixes-test targets run uncached in
# AFTER"). Bazel exits 3 when a test failed and names it in its summary, `//x:y
# FAILED in 1.2s`; any other failure is no verdict. Every run keeps going, so
# one attempt caches every pass and names every failure. A summary line this
# cannot read can only refuse, never pass.
git checkout -q --detach "${tip}" || die "cannot check out ${tip}"
# A judged run's leftovers would be read in place of TIP's tree.
[[ -z $(git status --porcelain) ]] \
  || die "the checkout ${wt} is not clean at ${tip:0:12}"
read_roots
failures=()
fail_after() { failures+=("$*"); }
# Runs `bazel test` of the targets after the flags NAME's, output in NAME.out:
# FLAGS is `filtered` (a deferred range's tag filter), `plain`, or `fresh`
# (filtered, and never served from the cache). With `named`, a target that is
# no target at TIP or is incompatible there is a refusal with its reason (Bazel
# exits 1 on it), not no verdict.
after_run() {
  local name=$1 flags=$2 named=$3 status=0 target
  shift 3
  local use=("${tree_flags[@]}")
  [[ ${flags} == plain ]] || use+=("${filter_flags[@]}")
  [[ ${flags} != fresh ]] || use+=(--nocache_test_results)
  (python3 -I "${scratch}/agents/bazel_gate.py" bazel test --keep_going \
    --test_summary=short "${use[@]}" -- "$@" \
    2>&1 | tee "${scratch}/${name}.out" >&2
    exit "${PIPESTATUS[0]}") &
  running=$!
  wait "${running}" || status=$?
  running=""
  case ${status} in
    0) ;;
    3)
      mapfile -t failed < <(sed -En \
        's#^(//[^ ]+) +(FAILED|TIMEOUT)( .*)?$#\1#p' "${scratch}/${name}.out")
      ((${#failed[@]} > 0)) || failed=("a test of the tree")
      failures+=("AFTER: ${failed[0]} fails at ${tip:0:12}")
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
# Whether NAME.out reports TARGET passed, run or served from the cache.
reported_passed() {
  awk -v t="$2" '$1 == t && $2 == "PASSED" { ok = 1 }
    $1 == t && $2 == "(cached)" && $3 == "PASSED" { ok = 1 }
    END { exit !ok }' "${scratch}/$1.out"
}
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
  ((${#fixed[@]} == 0)) || after_run fixed fresh named "${fixed[@]}"
  ((${#own[@]} == 0)) || after_run own filtered named "${own[@]}"
  for target in "${fixed[@]}" "${own[@]}"; do
    name=own
    [[ ,${fixes_all}, != *",${target},"* ]] || name=fixed
    reported_passed "${name}" "${target}" && continue
    ((${#failures[@]} > 0)) && continue
    fail_after "AFTER: ${target}, a test BEFORE ran, was not reported" \
      "PASSED at ${tip:0:12} (skipped, no status, not run or failed)"
  done
fi
after_run roots filtered unnamed "${roots[@]}" \
  -//tools/embeddings:requirements.test
after_run checks plain unnamed "${AFTER_EXTRA[@]}"
if ((${#failures[@]} > 0)); then
  refuse "${failures[0]}"
fi
# Bazel's last line says how many of the tests it ran (`Executed 11 out of
# 1453 tests: ...`): the rest were served from its cache, or skipped.
summary=$(grep -E '^Executed [0-9]+ out of [0-9]+ tests?' \
  "${scratch}/roots.out" | tail -n1 || true)
if [[ ${summary} =~ ^Executed\ ([0-9]+)\ out\ of\ ([0-9]+) ]]; then
  echo "history gate: AFTER: PASSED ${BASH_REMATCH[2]} tests," \
    "${BASH_REMATCH[1]} run, $((BASH_REMATCH[2] - BASH_REMATCH[1])) served" \
    "from Bazel's cache"
else
  echo "history gate: AFTER: PASSED (Bazel gave no count of the tests it ran)"
fi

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
