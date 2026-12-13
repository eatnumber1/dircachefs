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
# TIP must descend from BASE with no merge commit between. Over BASE..TIP:
#   - BASE's .github/ci/commit_subjects.sh: every commit names its
#     co-author (a `Co-Authored-By:` trailer, N/A if none);
#   - //tools:gated_files_tool: the coverage baseline never drops (a raise
#     cites a run in a `Coverage-run:` line), and the files of
#     tools/gated_files.txt change only with a `Russ-approved:` line;
#   - //tools:weakens_tool: a commit that deletes a test case or changes an
#     expected value carries a `Weakens: REASON` trailer;
#   - test first, commit by commit: a commit that changes more than tests and
#     docs (*.md, docs/) is split into its tests on its parent's code and the
#     rest, and //tools:test_first_tool runs the pair (the tests fail on the
#     old code and pass on the new). A commit with no test is judged with the
#     tests-only commit right before it as the pair, if there is one, and is
#     refused otherwise (at once, before any Bazel run) unless it carries
#     `No-behaviour-change: REASON`, and then no test has to fail first:
#     test_first_tool --green_only runs, once, at the commit, the tests that
#     read its test files and its code, and they must pass; or
#     `Fixes-test: //pkg:target` (repeatable, comma lists allowed), naming
#     existing tests that must fail at its parent: they are the red stage,
#     and the green one is the same.
#     The red stage runs only the targets with the slice's own new or changed
#     cases or tests, or the named ones; no reader runs there for want of
#     evidence.
# Then, at TIP, the tree-wide checks (TREE_CHECKS) pass. The first refusal
# ends the gate: nothing after it is judged or run.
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
readonly WAIVER=No-behaviour-change
readonly FIXES=Fixes-test
# `Local-tests-deferred: REASON` (russ, 2026-12-11: "I am granting a gate
# exemption to work that moves tests off of local"): the commit is judged on
# the tests that run remotely; the tests tagged no-remote-exec are left out of
# its red and green stages, listed, with the command that runs them after it
# lands. It covers only that work (deferred_commit below).
readonly DEFERRED=Local-tests-deferred
# What a reason names: the tag, or a need of test/qemu/test_needs.txt (its
# vocabulary, spelled here because the list may not be in the tree yet).
readonly DEFERRED_NEEDS='no-remote-exec|smp|held_budgets|real_time|'\
'stable_timing|cpus_faster'
# The tree-wide checks: test_first_tool runs a test only for a commit whose
# files it depends on, and a docs or tools commit can break a test that reads
# the whole tree. All of //tools, with no size filter, and the checks that read
# the tree named, so they run even if TIP tags them manual. Not the PyPI lock
# check: its unpinned numpy moves with PyPI, not with the range.
# A refusal is a verdict too: they test as the judged runs do (see `judge`
# below), with the flags of tree_flags.
readonly TREE_CHECKS=(-- //tools/...
  -//tools/embeddings:requirements.test //tools:repo_shape_test
  //tools:format_test //tools:style_checks_test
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
# Puts the checkout back on the branch or commit it was on.
restore() {
  git checkout -q "${head#refs/heads/}" || echo "history gate: cannot put" \
    "${wt} back on ${head}" >&2
  rm -rf "${scratch}"
}
trap restore EXIT
git checkout -q --detach "${base}" || die "cannot check out ${base}"
# BASE's means of querying the test graph (graph_at): its Bazel gate and the
# packages its //tools:test_graph roots at.
mkdir "${scratch}/agents"
cp tools/agents/*.py "${scratch}/agents/" 2>/dev/null || true
roots_sed='/^TEST_ROOT_PACKAGES = \[/,/^\]/s/^ *"\(.*\)",$/\/\/\1:every_test/p'
mapfile -t roots < <(sed -n "${roots_sed}" tools/test_roots.bzl 2>/dev/null)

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
  "${tools}/${name}" "$@" --workspace="${wt}" 2> >(tee "${err}" >&2) \
    || status=$?
  wait $! 2>/dev/null || true # the tee, so that ${err} is whole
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
# //tools:no_remote_exec_accel_test keep the tags honest). The tree checks at
# TIP take the same flags (TREE_CHECKS).
# One flag: --bazel_flag is comma-separated and its last occurrence wins.
tree_flags=()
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

# The test graph of the code before a slice (test_first_tool's --test_graph
# and --test_list): the tools' own, built at BASE, for a slice that starts
# there; for one further up the range, where a commit of the range may have
# added the test the slice changes, the same queries as BASE's
# //tools:test_graph and //tools:test_list (`bazel query`, whose XML
# tools/test_graph.h reads), from BASE's roots through BASE's Bazel gate over
# PARENT's BUILD files. So a commit of the range cannot change how a later
# slice's graph is made, only the BUILD files it is made from.
graph=()
graph_at() {
  local parent=$1 dir="${scratch}/graph-$1" set
  graph=()
  [[ ${parent} == "${base}" ]] && return 0
  if [[ ! -d ${dir} ]]; then
    ((${#roots[@]} > 0)) && [[ -f ${scratch}/agents/bazel_gate.py ]] \
      || die "${base} has no test roots or Bazel gate to query a graph with"
    set="set(${roots[*]})"
    git checkout -q --detach "${parent}" || die "cannot check out ${parent}"
    mkdir "${dir}"
    python3 -I "${scratch}/agents/bazel_gate.py" bazel query --output=xml \
      --noimplicit_deps "filter('^//', deps(${set}))" >"${dir}/test_graph" \
      && python3 -I "${scratch}/agents/bazel_gate.py" bazel query \
        --output=label "tests(${set})" >"${dir}/test_list" \
      || die "cannot query the test graph at ${parent}"
  fi
  graph=(--test_graph="${dir}/test_graph" --test_list="${dir}/test_list")
}

# The test graph of a judged commit (test_first_tool's --last_test_graph and
# --last_test_list), through which it finds the tests of the code the commit
# changes, those the commit adds included; then the graph of PARENT (graph_at).
last_graph=()
graphs_at() {
  local commit=$1 parent=$2
  graph_at "${commit}"
  last_graph=("${graph[@]/#--test_/--last_test_}")
  graph_at "${parent}"
}

# A commit whose parent's tree carries the commit's own changes to `files`
# (the rest of stdin), with the commit's message.
commit_with() {
  local commit=$1 path mode type sha rest
  export GIT_INDEX_FILE="${scratch}/index"
  git read-tree "${commit}^" || die "cannot read ${commit}^"
  while IFS= read -r path; do
    rest=$(git ls-tree "${commit}" -- "${path}")
    if [[ -z ${rest} ]]; then
      git update-index --force-remove -- "${path}" || die "cannot drop ${path}"
    else
      read -r mode type sha _ <<<"${rest}"
      git update-index --add --cacheinfo "${mode},${sha},${path}" \
        || die "cannot add ${path}"
    fi
  done
  local tree
  tree=$(git write-tree) || die "cannot write the tree of ${commit}"
  unset GIT_INDEX_FILE
  git log -1 --format=%B "${commit}" | git commit-tree "${tree}" -p "${commit}^"
}

# Test first over the pair FIRST..LAST, or over COMMIT split as above.
judge_split() {
  local commit=$1 tests=$2 first last
  first=$(commit_with "${commit}" <<<"${tests}") || die "cannot split ${commit}"
  last=$(git log -1 --format=%B "${commit}" | git commit-tree \
    "${commit}^{tree}" -p "${first}") || die "cannot split ${commit}"
  graphs_at "${commit}" "$(git rev-parse "${commit}^")"
  run_tool test_first_tool "${judge[@]}" "${graph[@]}" "${last_graph[@]}" \
    --first="${first}" --last="${last}"
}

if ((${#commits[@]} > 0)); then
  first=${commits[0]}
  run_tool gated_files_tool --first="${first}" --last="${tip}" \
    || refuse "gated_files_tool refused ${base}..${tip}"
  run_tool weakens_tool --first="${first}" --last="${tip}" \
    || refuse "weakens_tool refused ${base}..${tip}"
fi

# Test first over a commit's own tests: split from its code, the tests must fail
# on its parent's code and pass on the commit's (COMMIT, its TESTS).
judge_own() {
  local commit=$1 tests=$2 short=${1:0:12} untested no_build
  untested="${short}: its tests do not fail before its change and pass after"
  # A BUILD file that changes a library beside the test refuses the split;
  # without the BUILD files, the tests of existing targets may still show
  # the red. Then the first try's verdict is not the commit's: it is printed
  # as a note, so that a commit that passes prints no REJECTED.
  no_build=$(grep -v '\(^\|/\)BUILD\.bazel$' <<<"${tests}" || true)
  if [[ -z ${no_build} || ${no_build} == "${tests}" ]]; then
    judge_split "${commit}" "${tests}" || refuse "${untested}"
  elif judge_split "${commit}" "${tests}" >"${scratch}/first_try"; then
    cat "${scratch}/first_try"
  else
    echo "test first: ${short}: note: not accepted with its BUILD files;" \
      "judged again without them"
    sed -e 's/^test-first: REJECTED$/test-first: not accepted/' \
      -e 's/^/  note: /' "${scratch}/first_try"
    judge_split "${commit}" "${no_build}" || refuse "${untested}"
  fi
  echo "test first: ${short}: ACCEPTED"
}

# Known limits of `Local-tests-deferred:`: any commit that touches test/qemu
# or third_party/linux and nothing under dcfs/ can carry it, so its honesty
# rests on the reason being read in history; and a commit whose own tests are
# all tagged gets no verdict (Bazel exits 4 when the filter drops them all).

# `Local-tests-deferred: REASON` covers only work that moves tests off this
# machine. It is refused unless the reason names no-remote-exec or a need as a
# whole word, the commit changes nothing under dcfs/, and it changes a path
# under test/qemu or third_party/linux. Its judged runs leave the tagged tests
# out, and the gate lists every tagged test among the test roots at the commit
# (a list it cannot read refuses the commit). $1 commit, $2 reason, $3 files.
deferred_commit() {
  local commit=$1 reason=$2 changed=$3 short=${1:0:12} dcfs word_re
  local tagged="${scratch}/tagged.out" flags
  dcfs=$(grep -m1 '^dcfs/' <<<"${changed}" || true)
  [[ -z ${dcfs} ]] \
    || refuse "${short}: ${DEFERRED}: covers only work that moves tests off" \
      "this machine, and this commit changes ${dcfs}"
  word_re="(^|[^A-Za-z0-9_-])(${DEFERRED_NEEDS})([^A-Za-z0-9_-]|$)"
  [[ ${reason} =~ ${word_re} ]] \
    || refuse "${short}: the reason of ${DEFERRED}: must name no-remote-exec" \
      "or a need (${DEFERRED_NEEDS//|/, }): '${reason}'"
  grep -Eq '^(test/qemu/|third_party/linux/)' <<<"${changed}" \
    || refuse "${short}: ${DEFERRED}: needs a change under test/qemu or" \
      "third_party/linux"
  [[ -f ${scratch}/agents/bazel_gate.py ]] && ((${#roots[@]} > 0)) \
    || refuse "${short}: ${DEFERRED}: ${base} has no Bazel gate or test roots" \
      "to read the tag no-remote-exec with"
  git checkout -q --detach "${commit}" || die "cannot check out ${commit}"
  python3 -I "${scratch}/agents/bazel_gate.py" bazel query --output=label \
    "attr(tags, 'no-remote-exec', tests(set(${roots[*]})))" >"${tagged}" \
    || refuse "${short}: ${DEFERRED}: the tests tagged no-remote-exec cannot" \
      "be read at the commit, so none is left out"
  flags=${judge_base[0]:---bazel_flag=}
  judge=("${flags}${judge_base[0]:+,}--test_tag_filters=-no-remote-exec")
  echo "test first: ${short}: ${DEFERRED}: ${reason}"
  echo "  not run for this commit (tagged no-remote-exec); run those this" \
    "change can affect on main after landing, a red one is fixed first:"
  sed 's/^/    /' "${tagged}"
  echo "    python3 -I tools/agents/bazel_gate.py bazel test" \
    "${tree_flags[*]} $(paste -sd' ' "${tagged}")"
}

previous_tests_only=""
for commit in "${commits[@]}"; do
  short=${commit:0:12}
  non_test=$(run_tool test_first_tool --non_test_files --first="${commit}")
  changed=$(git -c core.quotePath=false diff-tree --no-commit-id \
    --name-only -r --no-renames \
    "${commit}")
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
  judge=("${judge_base[@]}")
  [[ -z ${deferred} ]] \
    || deferred_commit "${commit}" "${deferred}" "${changed}"
  pair_first=${previous_tests_only}
  previous_tests_only=""
  if [[ -z ${behaviour} ]]; then
    [[ -n ${tests} ]] && previous_tests_only=${commit}
    echo "test first: ${short}: tests and docs only"
  elif [[ -n ${waived} && -n ${fixes} ]]; then
    refuse "${short}: carries both a ${WAIVER}: and a ${FIXES}: trailer; a" \
      "commit that changes no behaviour fixes no failing test"
  elif [[ -n ${waived} ]]; then
    # It changes no behaviour, so no test has to fail first: no stage runs at
    # its parent and no fallback; its tests run once, at the commit.
    parent=$(git rev-parse "${commit}^")
    graph_at "${commit}"
    last_graph=("${graph[@]/#--test_/--last_test_}")
    # Only a deleted file's readers come from the parent's graph (they are the
    # tests that still exist at the commit and read it before): with no
    # deletion the commit's own graph serves for both, and the parent's is not
    # queried. A renamed file is a deleted one: --no-renames, as test_first_tool
    # reads the diff.
    if [[ -n $(git diff --no-renames --diff-filter=D --name-only "${parent}" \
      "${commit}") ]]; then
      graph_at "${parent}"
    fi
    run_tool test_first_tool "${judge[@]}" "${graph[@]}" "${last_graph[@]}" \
      --first="${parent}" --last="${commit}" --green_only \
      || refuse "${short}: its ${WAIVER}: trailer says it changes no" \
        "behaviour, but the tests that read it fail"
    echo "test first: ${short}: waived by its ${WAIVER}: trailer, tests pass"
  elif [[ -n ${fixes} ]]; then
    # Both are judged when it has tests of its own too: they fail at its
    # parent as any commit's do, and so do the tests it names, which a commit
    # cannot edit to pass (test_first_tool refuses a name whose sources it
    # changes).
    [[ -z ${tests} ]] || judge_own "${commit}" "${tests}"
    # Its red stage is the tests it names, which exist and fail at its parent;
    # its green stage the readers and dependents at the commit, as a waived
    # commit's. The parent's graph finds the named tests.
    graphs_at "${commit}" "$(git rev-parse "${commit}^")"
    run_tool test_first_tool "${judge[@]}" "${graph[@]}" "${last_graph[@]}" \
      --first="$(git rev-parse "${commit}^")" --last="${commit}" \
      --green_only --fixes_test="${fixes}" \
      || refuse "${short}: a test its ${FIXES}: trailer names does not fail" \
        "before it, or a test that reads it fails after"
    echo "test first: ${short}: ACCEPTED by its ${FIXES}: trailer"
  elif [[ -n ${tests} ]]; then
    judge_own "${commit}" "${tests}"
  elif [[ -n ${pair_first} ]]; then
    graphs_at "${commit}" "$(git rev-parse "${pair_first}^")"
    run_tool test_first_tool "${judge[@]}" "${graph[@]}" "${last_graph[@]}" \
      --first="${pair_first}" \
      --last="${commit}" \
      || refuse "${short}: the tests of ${pair_first:0:12} before it do not" \
        "fail before it and pass after"
    echo "test first: ${short}: ACCEPTED with ${pair_first:0:12}"
  else
    files=$(paste -sd' ' <<<"${behaviour}")
    refuse "${short}: changes behaviour (${files}) with no test of its own:" \
      "add a test, a ${WAIVER} trailer, or name the failing test with" \
      "${FIXES}:"
  fi
done

# The tree-wide checks at TIP, in one Bazel run through BASE's Bazel gate.
# Bazel exits 3 when the build passed and a test failed
# (https://bazel.build/run/scripts#exit-codes), and names each failed test in
# its summary, `//x:y   FAILED in 1.2s`; any other failure is no verdict.
git checkout -q --detach "${tip}" || die "cannot check out ${tip}"
# A judged run's leftovers would be read in place of TIP's tree.
[[ -z $(git status --porcelain) ]] \
  || die "the checkout ${wt} is not clean at ${tip:0:12}"
[[ -f ${scratch}/agents/bazel_gate.py ]] \
  || die "${base} has no Bazel gate to run the tree-wide checks with"
status=0
python3 -I "${scratch}/agents/bazel_gate.py" bazel test "${tree_flags[@]}" \
  "${TREE_CHECKS[@]}" \
  2>&1 | tee "${scratch}/tree.out" >&2 || status=${PIPESTATUS[0]}
case ${status} in
  0) ;;
  3)
    mapfile -t failed < <(sed -En \
      's#^(//[^ ]+) +(FAILED|TIMEOUT)( .*)?$#\1#p' "${scratch}/tree.out")
    ((${#failed[@]} > 0)) || failed=("a test under //tools")
    refuse "${failed[0]} fails at ${tip:0:12}"
    ;;
  *)
    no_key "${scratch}/tree.out"
    die "//tools/... gave no verdict at ${tip:0:12} (bazel exit ${status})"
    ;;
esac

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
