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
#     cites a run in a `Coverage-run:` line); the tool's name outlives the
#     list of gated files it once checked (russ, 2026-12-13: "get rid of
#     it");
#   - //tools:weakens_tool: a commit that deletes a test case or changes an
#     expected value carries a `Weakens: REASON` trailer;
#   - BEFORE: each question runs the range's tests on the tip with one kind of
#     the range's code put back as the base has it; a test that fails or cannot
#     build there is red (russ, 2026-12-13: "I thought we were a TDD project.
#     What have you been doing if not tests first?"). What is code: product
#     code, and harness code, the helpers, runners and macros under test/ and
#     testonly/, formal/*.bzl and formal/trace_validate.sh. What is a test: a
#     test source (*_test.{cc,py,sh}, a *_test.bzl that loads skylib's test
#     framework by a load( statement, a guest test's own script, the formal/
#     known-bug and limitation specs and MC_*.cfg) or the data tests read
#     (testdata/; under test/ only, the expected-outcome lists and budgets by
#     suffix and name; third_party/pynfs/baseline.txt; the logs and .cfg files
#     of formal/trace_tests/) or a BUILD file. A guest script is a test's own
#     if a test names it (guest_script, e2e_script or a dict of scripts), or
#     only tests' scripts source it (idle.sh), in TIP's tree (BASE's for one
#     the range deletes): decided once for the range. A commit that changes
#     code needs a test that fails first or No-behaviour-change:.
#       product question, for an unwaived commit that changes product code: the
#         files of those commits are put back as BASE has them (a file the
#         range added is removed, one it deleted restored).
#       harness question, for an unwaived commit that changes harness code:
#         likewise, the harness files of those commits.
#     Nothing else differs from the tip: every test, data and BUILD file, every
#     doc, the other kind of code and every file of a commit that declares no
#     behaviour change is as the tip has it. AFTER proves the tip builds and
#     passes, so on that tree any failure of a target, to build or to run, is
#     for want of the code put back: a target that fails to build is red by
#     build (the first error is printed), one that fails is red by case. A
#     red by build proves less than a failing case, as a harness change's red
#     may be no more than its test needing the helper: it counts only for a
#     target that holds a case the range adds or changes (or is a test it
#     adds), else it is printed as not counted. A package that does not load
#     on the tree, or a target that does not analyse, is red by build too,
#     with the hint to land that macro or rule change first, by itself. A
#     failure that says nothing of the tree (the admission tool, a key, a
#     server) is no verdict. Each question needs one counted red (or a
#     Fixes-test: target failing), and a target that passed having run a case
#     of the range must be red in another question, or the range is refused.
#     A range with both kinds of commit asks both questions; a waiver, a
#     Fixes-test: (both questions for a commit with both kinds) and the
#     tests-only leniency apply to the question their commit calls for. In
#     the harness question the tests of a commit that changes only product code
#     run and need not fail. A file that a waived and an unwaived commit both
#     change refuses the range: land the waived commit first. The workspace
#     files (MODULE.bazel, .bazelrc, .bazelversion, WORKSPACE) are product code.
#     Known limit: a change in a BUILD file that alters a rule that is no test
#     (a variable such as MAIN_DEPS, a dep, copts) is never put back, so a
#     behaviour change made only there is judged by AFTER alone (F1506). A
#     refusal of the test-first rule lists each changed file with the side it
#     was counted on (test_first_tool --file_sides).
#     test_first_tool runs the tests the question judges there. Each test
#     target is judged by its own outcome, whatever happened to the others
#     (russ, 2026-12-12): a case that failed, or a build that failed, is red;
#     one that passed is judged by the cases its own test.xml says it ran (a
#     target that ran none the range adds or changes passes honestly, as a file
#     whose only change is a deleted case; the cases of a target a Starlark
#     test file of the range makes are unknown, the others' are read); one that
#     timed out, had no status or was not run is refused. The range is accepted
#     when no target is refused and at least one own target of the range is
#     red; when the code commits change test files of their own, each of those
#     must be red or pass honestly. A test file that only commits changing no
#     code (tests-only commits) touch is not required to fail, and runs here
#     and in AFTER all the same; a test that reads a file a code commit
#     changes, or a file a code commit also
#     changes, is required. A refusal prints each refused target's summary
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
# Known limit, which stacking widens (F1491): a red by build proves less than
# a failing case (the tip's code is put back, and any test that needs it fails
# to build); a target is judged by its own outcome.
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
# add one.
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
# A question that gave no verdict leaves Bazel's whole output of it where the
# gate's own log is, and says where, so that the next no-verdict is diagnosable
# from the log alone.
keep_raw_output() {
  local raw="${scratch}/before_bazel.out"
  [[ -n ${gate_log:-} && -s ${raw} ]] || return 0
  cat "${raw}" >>"${gate_log}"
  echo "history gate: Bazel's output of the question is in ${gate_log}" >&2
}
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
      keep_raw_output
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

# A commit on BASE whose tree is TIP's with each path on stdin put back as BASE
# has it (a path BASE lacks is removed): the tree one question runs its tests
# on, so that nothing differs from the tip but the code it asks about.
commit_reverting() {
  local path mode sha rest tree
  export GIT_INDEX_FILE="${scratch}/index"
  git read-tree "${tip}" || die "cannot read ${tip}"
  while IFS= read -r path; do
    [[ -n ${path} ]] || continue
    rest=$(git ls-tree "${base}" -- "${path}")
    if [[ -z ${rest} ]]; then
      git update-index --force-remove -- "${path}" || die "cannot drop ${path}"
    else
      read -r mode _ sha _ <<<"${rest}"
      git update-index --add --cacheinfo "${mode},${sha},${path}" \
        || die "cannot add ${path}"
    fi
  done
  tree=$(git write-tree) || die "cannot write the tree of the question"
  unset GIT_INDEX_FILE
  echo "${base}..${tip} with its code put back" \
    | git commit-tree "${tree}" -p "${base}"
}

# BEFORE: test_first_tool runs the range's tests on a tree that is the tip's
# with the files on stdin put back as BASE has them (FIRST, a commit on BASE
# with that tree) and they must fail, or fail to build, there; LAST is TIP's
# tree on FIRST, which the tool does not run (AFTER does). $1 the tests the
# question judges, $2 those of them that need not fail, $3 the tests a
# Fixes-test: names, $4 the files put back.
judge_split() {
  local tests=$1 only_files=$2 fixes=$3 revert=$4 uncounted=${5:-}
  local first last only required fixes_arg=() only_arg=() uncounted_arg=()
  [[ -z ${uncounted} ]] \
    || uncounted_arg=(--uncounted_files="$(sed '/^$/d' <<<"${uncounted}" \
      | sort -u | paste -sd,)")
  [[ -z ${fixes} ]] || fixes_arg=(--fixes_test="${fixes}")
  only=$(comm -12 <(sed '/^$/d' <<<"${tests}" | sort -u) \
    <(sed '/^$/d' <<<"${only_files}" | sort -u) | paste -sd,)
  [[ -z ${only} ]] || only_arg=(--tests_only_files="${only}")
  required=$(sed '/^$/d' <<<"${tests}" | sort -u | paste -sd,)
  first=$(commit_reverting <<<"${revert}") \
    || die "cannot split ${base}..${tip}"
  last=$(echo "${base}..${tip}" | git commit-tree "${tip}^{tree}" \
    -p "${first}") || die "cannot split ${base}..${tip}"
  local status=0 out="${scratch}/before_bazel.out"
  : >"${out}"
  run_tool test_first_tool "${judge[@]}" "${fixes_arg[@]}" "${only_arg[@]}" \
    "${uncounted_arg[@]}" --question_mode --required_files="${required}" \
    --bazel_log="${out}" --first="${first}" --last="${last}" \
    >"${scratch}/split.out" || status=$?
  cat "${scratch}/split.out"
  # Bazel's whole output of the run is kept with AFTER's.
  cat "${out}" >>"${gate_log}"
  return "${status}"
}

# The side each file of the range's commits is counted on (test_first_tool
# --file_sides), grouped by commit and side, for a refusal of the test-first
# rule: the author sees from the message alone why a commit is a code commit.
# Only test sources and test data are put on BASE (russ, 2026-12-13: "I thought
# we were a TDD project. What have you been doing if not tests first?"): a
# helper or harness under test/ or testonly/ is code.
sides_text() {
  local commit listed
  echo "the files of ${base:0:12}..${tip:0:12} by the side each is counted"
  echo "  on (test sources and test data are tests; product code and harness"
  echo "  code (helpers, runners and macros under test/ and testonly/) are"
  echo "  code, which needs a test that fails first or ${WAIVER}):"
  for commit in "${commits[@]}"; do
    listed=$(run_tool test_first_tool --file_sides --first="${commit}" \
      --tip="${tip}" --base="${base}" \
      | sort -t$'\t' -k1,1 -s \
      | awk -F'\t' '$1 != side { side = $1; print "      " side ":" }
        { print "        " $2 }' || true)
    echo "    ${commit:0:12}:"
    echo "${listed}"
  done
}

# How each target was red, from the tool's `red by case:` and `red by build:`
# lines: red by build proves less than a failing case (any name BASE lacks
# fails a build), so a reader should see which it was. $1 the question.
show_how_red() {
  local by_case by_build unchanged target counted_now
  by_case=$(sed -n 's/^red by case: //p' "${scratch}/split.out")
  by_build=$(sed -n 's/^red by build: //p' "${scratch}/split.out")
  unchanged=$(sed -n \
    's/^red by case, but only in cases the range does not change: //p' \
    "${scratch}/split.out")
  while read -r target; do
    [[ -z ${target} ]] || echo "history gate: BEFORE: red by case: ${target}"
  done <<<"${by_case}"
  while read -r target; do
    [[ -z ${target} ]] || echo "history gate: BEFORE: red by case, but only" \
      "in cases the range does not change: ${target}"
  done <<<"${unchanged}"
  while read -r target; do
    [[ -z ${target} ]] || echo "history gate: BEFORE: red by build: ${target}"
  done <<<"${by_build}"
  sed -n 's/^red by case (the target failed outside its cases): //p' \
    "${scratch}/split.out" | while read -r target; do
    echo "history gate: BEFORE: red by case (the target failed outside its" \
      "cases): ${target}"
  done
  sed -n 's/^red by build, but //p' "${scratch}/split.out" \
    | while read -r line; do
      echo "history gate: BEFORE: red by build, but ${line}"
    done
  sed -n 's/^passed with a case of the range: //p' "${scratch}/split.out" \
    | while read -r target; do
      echo "history gate: BEFORE: passed with a case of the range:" \
        "${target} ($1 question)"
    done
  # (The target ends at a space; "target:" before an error loses its colon.)
  counted_now=$(sed -n \
    's/^red by \(case\|build\)\( ([^)]*)\)\?: \(\/\/[^ ]*\).*/\3/p' \
    "${scratch}/split.out" | sed 's/:$//' | tee -a "${scratch}/counted.txt" \
    | grep -c . || true)
  if ((counted_now == 0)); then
    weak_questions+="${weak_questions:+, }$1"
    echo "history gate: BEFORE: ${1} question: accepted on red in unchanged" \
      "cases only (weak)"
  fi
  sed -n 's/^passed with a case of the range: //p' "${scratch}/split.out" \
    >>"${scratch}/passed_with_case.txt"
  sed -n 's/^case red: //p' "${scratch}/split.out" \
    >>"${scratch}/cases_red.txt"
  sed -n 's/^case did not fail: //p' "${scratch}/split.out" \
    >>"${scratch}/cases_not_failed.txt"
  echo "history gate: BEFORE: red by a failing case:" \
    "$(grep -c . <<<"${by_case}" || true), red by build only:" \
    "$(grep -c . <<<"${by_build}" || true) ($1 question)"
  if [[ $1 == harness && -n ${by_build} ]]; then
    echo "history gate: BEFORE: a harness change's red by build may be no" \
      "more than its test needing the helper the range adds"
  fi
  if [[ -n ${by_build} && -z ${by_case} ]] \
    && ! grep -q '^red by case (the target failed outside' \
      "${scratch}/split.out"; then
    echo "history gate: BEFORE: weak red ($1 question): stronger: land the" \
      "macro or rule change first, by itself, so the test can run and fail"
  fi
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

# The range's tests must fail, or fail to build, on the question's tree: the
# tip's with the question's kind of code put back as BASE has it. $1 the
# question (product or harness), then judge_split's arguments.
# A Fixes-test: of a commit that changes product and harness code goes to both
# questions; when it fails in only one, the commit is to split.
mixed_fix_hint() {
  local name
  for name in $(tr ',' ' ' <<<"$1"); do
    if tr ',' '\n' <<<"${fixes_mixed}" | grep -qxF "${name}"; then
      untested+=$'\n'"(the ${FIXES}: test ${name} names a commit that changes"
      untested+=" both product and harness code, and must fail in both"
      untested+=" questions: split the commit: put the half the test does not"
      untested+=" need in its own commit)"
      return 0
    fi
  done
}
judge_before() {
  local question=$1 tests=$2 only_files=$3 fixes=$4 revert=$5 uncounted=${6:-}
  local untested
  echo "history gate: BEFORE: ${question} question: the tip with the" \
    "$(grep -c . <<<"${revert}" || true) ${question} files of the range put" \
    "back as ${base:0:12} has them, $(grep -c . <<<"${tests}" || true) test" \
    "files judged"
  judge_split "${tests}" "${only_files}" "${fixes}" "${revert}" \
    "${uncounted}" || {
    if grep -q '^judged nothing' "${scratch}/split.out"; then
      untested="BEFORE (${question} question): nothing was judged on the tip"
      untested+=" with the ${question} code of ${base:0:12}..${tip:0:12} put"
      untested+=" back: $(sed -n 's/^rejected: //p' "${scratch}/split.out" \
        | paste -sd';')"
    elif grep -q 'no required target of the question is red' \
      "${scratch}/split.out"; then
      untested="BEFORE (${question} question): no test of the range fails for"
      untested+=" want of these files, put back as ${base:0:12} has them:"
      untested+=" $(paste -sd' ' <<<"${revert}"): add one, or put their"
      untested+=" change in a commit that declares ${WAIVER} if it changes none"
    else
      untested="BEFORE (${question} question): the tests of ${base}..${tip} do"
      untested+=" not fail on the tip with the ${question} code of"
      untested+=" ${base:0:12} put back (the tests the range adds or changes,"
      untested+=" and those a ${FIXES}: trailer names, must fail there)"
    fi
    mixed_fix_hint "${fixes}"
    collect "${untested}"$'\n'"$(sides_text)"
    show_verdicts
    return 0
  }
  # The targets BEFORE ran: AFTER has each pass at TIP.
  before_ran+=" $(sed -n 's/^ran: //p' "${scratch}/split.out" | tail -n1)"
  echo "history gate: BEFORE: ACCEPTED ${base:0:12}..${tip:0:12}" \
    "(${question} question)"
  show_how_red "${question}"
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

# BEFORE asks two questions (russ, 2026-12-13), each on the tip's tree with
# one kind of the range's code put back as BASE has it: product code for a
# commit that changes code outside the test area, harness code (helpers,
# runners, macros) for one that changes it. Nothing else differs from the tip,
# so a test that fails or cannot build there is red for want of that code. A
# range with both kinds asks both; a waiver, a Fixes-test: and the tests-only
# leniency apply to the question their commit calls for.
tests_i=""      # product question: the tests it judges
code_tests_i="" # ... of the unwaived product commits (they must be red)
tests_ii=""     # harness question: the same
code_tests_ii="" # ... of the unwaived harness commits
product_only=""  # the tests of unwaived product commits that change no harness
product_unw=""  # the product files of unwaived commits: put back by the
                # product question
harness_unw=""  # the harness files of unwaived commits: by the harness one
fixes_all=""
fixes_i=""
fixes_ii=""
fixes_free=""
fixes_mixed=""
unwaived_p=""
unwaived_p_commits=""
unwaived_h=""
unwaived_h_commits=""
declare -A waived_by=() unwaived_by=()
all_commits=0
deferred_commits=0
deferred_reasons=""
for commit in "${commits[@]}"; do
  short=${commit:0:12}
  status=0
  # The side of each file, decided once for the range on TIP's tree (a guest
  # script is a test's own if a test names it there).
  sides=$(run_tool test_first_tool --file_sides --first="${commit}" \
    --tip="${tip}" --base="${base}") || status=$?
  if ((status == 1)); then
    collect "${short}: test_first_tool would not list its files (see above)"
    continue
  fi
  ((status == 0)) || exit "${status}"
  side_paths() {
    awk -F'\t' -v want="$1" '$1 == want { print $2 }' <<<"${sides}"
  }
  changed=$(git -c core.quotePath=false diff-tree --no-commit-id \
    --name-only -r --no-renames "${commit}")
  # Evidence (a row, a capture, a ratchet list) is no test and no code.
  tests=$({
    side_paths "test source"
    side_paths "test data"
    side_paths "build file"
    side_paths "evidence"
  } | sed '/^$/d')
  real=$({
    side_paths "test source"
    side_paths "test data"
    side_paths "build file"
  } | sed '/^$/d')
  product=$(side_paths "product code")
  harness=$(side_paths "harness code")
  behaviour=$(sed '/^$/d' <<<"${product}"$'\n'"${harness}")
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
    # Evidence is no test: tests holds it too.
    deferred_commit "${commit}" "${deferred}" "${changed}" "${behaviour}$(
      grep -Ev "${EVIDENCE_RE}" <<<"${tests}" || true)"
  fi
  # A commit that says it changes no behaviour is no source of the range's
  # tests: its test update, failing on BASE because of what it renames, would
  # not be taken as the test an untested behaviour commit lacks. Its files are
  # at the tip in both questions, as everything else is.
  if [[ -z ${behaviour} || -z ${waived} ]]; then
    tests_i+="${real}"$'\n'
  fi
  # Who changes each product or harness file, by waiver: a file both a waived
  # and an unwaived commit change cannot be put back for the one only.
  while read -r file; do
    [[ -z ${file} ]] || if [[ -n ${waived} ]]; then
      waived_by[${file}]+="${short} "
    else
      unwaived_by[${file}]+="${short} "
    fi
  done <<<"${behaviour}"
  if [[ -n ${product} && -z ${waived} ]]; then
    product_unw+="${product}"$'\n'
    code_tests_i+="${real}"$'\n'
    [[ -n ${harness} ]] || product_only+="${real}"$'\n'
  fi
  if [[ -n ${harness} && -z ${waived} ]]; then
    harness_unw+="${harness}"$'\n'
    code_tests_ii+="${real}"$'\n'
  fi
  # The harness question's tests: those of commits that change no code, and of
  # the unwaived commits that change harness code.
  if [[ -z ${behaviour} ]] \
    || { [[ -n ${harness} && -z ${waived} ]]; }; then
    tests_ii+="${real}"$'\n'
  fi
  # A Fixes-test: goes to each question its commit calls for.
  if [[ -n ${fixes} ]]; then
    fixes_all+="${fixes_all:+,}${fixes}"
    [[ -z ${product} ]] || fixes_i+="${fixes_i:+,}${fixes}"
    [[ -z ${harness} ]] || fixes_ii+="${fixes_ii:+,}${fixes}"
    [[ -z ${product} || -z ${harness} ]] \
      || fixes_mixed+="${fixes_mixed:+,}${fixes}"
    [[ -n ${product}${harness} ]] || fixes_free+="${fixes_free:+,}${fixes}"
  fi
  [[ -n ${behaviour} ]] || continue
  if [[ -n ${waived} && -n ${fixes} ]]; then
    collect "${short}: carries both a ${WAIVER}: and a ${FIXES}: trailer; a" \
      "commit that changes no behaviour fixes no failing test"
    continue
  fi
  if [[ -z ${waived} && -n ${product} ]]; then
    unwaived_p+="${unwaived_p:+; }${short}: changes behaviour ("
    unwaived_p+="$(paste -sd' ' <<<"${product}"))"
    unwaived_p_commits+="${unwaived_p_commits:+, }${short}"
  fi
  if [[ -z ${waived} && -n ${harness} ]]; then
    unwaived_h+="${unwaived_h:+; }${short}: changes behaviour ("
    unwaived_h+="$(paste -sd' ' <<<"${harness}"))"
    unwaived_h_commits+="${unwaived_h_commits:+, }${short}"
  fi
done
for file in "${!unwaived_by[@]}"; do
  [[ -n ${waived_by[${file}]:-} ]] || continue
  collect "${file} is changed by ${waived_by[${file}]% } (${WAIVER}) and by" \
    "${unwaived_by[${file}]% } (not): the question puts back only the" \
    "files of commits that change behaviour, and cannot split a file between" \
    "them; land the ${WAIVER} commit first, as its own range"
done
# A Fixes-test: on a commit that changes no code belongs to a question that
# runs: the product one, else the harness one.
if [[ -n ${fixes_free} ]]; then
  if [[ -n ${unwaived_p} ]]; then
    fixes_i+="${fixes_i:+,}${fixes_free}"
  else
    fixes_ii+="${fixes_ii:+,}${fixes_free}"
  fi
fi
unwaived="${unwaived_p}${unwaived_h}"
uniq_csv() { tr ',' '\n' <<<"$1" | sed '/^$/d' | sort -u | paste -sd,; }
fixes_all=$(uniq_csv "${fixes_all}")
fixes_i=$(uniq_csv "${fixes_i}")
fixes_ii=$(uniq_csv "${fixes_ii}")
# The tests the range leaves in the tree, as TIP has them (one it deletes is
# absent): a test a commit adds and a later one removes is no test of the
# range.
differing=$(git -c core.quotePath=false diff --name-only --no-renames \
  "${base}" "${tip}" | sort)
still() { comm -12 <(sed '/^$/d' <<<"$1" | sort -u) <(echo "${differing}"); }
tests_i=$(still "${tests_i}")
code_tests_i=$(still "${code_tests_i}")
product_unw=$(still "${product_unw}")
harness_unw=$(still "${harness_unw}")
tests_ii=$(still "${tests_ii}")
code_tests_ii=$(still "${code_tests_ii}")
product_only=$(still "${product_only}")
only_of() {
  comm -23 <(sed '/^$/d' <<<"$1" | sort -u) <(sed '/^$/d' <<<"$2" | sort -u)
}
# What each question runs: the tests it judges, and those of them that need not
# fail (a commit of the other kind's, or a tests-only commit's). In the harness
# question the tests of a commit that changes only product code run too, and
# are lenient: they pass or fail for the product, which is at the tip.
tests_ii=$(sed '/^$/d' <<<"${tests_ii}"$'\n'"${product_only}" | sort -u)
tests_only_i=$(only_of "${tests_i}" "${code_tests_i}")
tests_only_ii=$(only_of "${tests_ii}" "${code_tests_ii}")
# A question is due when a code commit it calls for lacks the waiver. The range
# cannot pass it when those commits own no test file and no other commit of the
# question has one (a ratchet list or a row is evidence, no test), nor a
# Fixes-test: names one: refused here, not after BEFORE has run for minutes.
# When another commit has a test file, that test may be the range's red, and a
# note says whose are missing.
without_evidence() { grep -Ev "${EVIDENCE_RE}" <<<"$1" | sed '/^$/d' || true; }
refuse_untested() { # WHAT COMMITS FIXES OWN_TESTS RANGE_TESTS HINT
  [[ -n $1 && -z $3 && -z $(without_evidence "$4") ]] || return 0
  if [[ -z $(without_evidence "$5") ]]; then
    collect "$1 with no test of its own: add a test, a ${WAIVER}" \
      "trailer, or name the failing test with ${FIXES}: Two ways out: a test" \
      "in that commit that fails on BASE, or a ${WAIVER} trailer if it" \
      "changes no behaviour$6"$'\n'"$(sides_text)"
  else
    echo "history gate: note: $2: the code commits own no test file; the" \
      "range's red comes from the tests of its other commits"
  fi
}
refuse_untested "${unwaived_p}" "${unwaived_p_commits}" "${fixes_i}" \
  "${code_tests_i}" "${tests_i}" ""
hint=" (a helper or harness file under test/ or testonly/ is code, not a"
hint+=" test: only *_test.* sources and test data are)"
refuse_untested "${unwaived_h}" "${unwaived_h_commits}" "${fixes_ii}" \
  "${code_tests_ii}" "$(only_of "${tests_ii}" "${product_only}")" "${hint}"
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
: >"${scratch}/counted.txt"
weak_questions=""
: >"${scratch}/passed_with_case.txt"
: >"${scratch}/cases_red.txt"
: >"${scratch}/cases_not_failed.txt"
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
# The tests BEFORE ran that the range removes: no target at TIP.
removed_after=()
# Whether the first argument is one of the rest.
member_of() {
  local want=$1 item
  shift
  for item; do
    [[ ${item} == "${want}" ]] && return 0
  done
  return 1
}
# Whether a Weakens: trailer of the range names the test TARGET: its name (the
# part after the colon) as a whole word, so `a_test` is not named by `a_test_b`.
named_by_weakens() {
  local name=${1##*:}
  git log --format="%(trailers:key=Weakens,valueonly,unfold)" \
    "${base}..${tip}" | grep -qwF -- "${name}"
}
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
      local removed="" refused="" kept=()
      if [[ ${named} == named ]]; then
        for target in "$@"; do
          if grep -F "Skipping '${target}'" "${scratch}/${name}.out" \
            | grep -q "no such"; then
            # A test the range deletes has nothing to pass at TIP (a renamed
            # one runs under its new name in the whole-tree part): the range
            # must say so, a Weakens: trailer naming it, whole word, by its
            # label or its name. The rest of the list runs again without it.
            if ! named_by_weakens "${target}"; then
              fail_after "AFTER: ${target}, a test BEFORE ran, is removed by" \
                "the range with no Weakens: trailer naming it"
            elif ! member_of "${target}" \
              "${removed_after[@]+"${removed_after[@]}"}"; then
              removed_after+=("${target}")
              echo "history gate: AFTER: ${target}, a test BEFORE ran, is" \
                "removed by the range: its removal is judged by the weakens" \
                "check" >&2
            fi
            removed=1
            continue
          fi
          kept+=("${target}")
          if grep -qF "Target ${target} is incompatible" \
            "${scratch}/${name}.out"; then
            fail_after "AFTER: ${target}, a test BEFORE ran, is incompatible" \
              "with the configuration at ${tip:0:12}: run it under its own" \
              "config"
            refused=1
          fi
        done
      fi
      if [[ -n ${refused} ]]; then
        :
      elif [[ -n ${removed} ]]; then
        ((${#kept[@]} == 0)) \
          || after_run "${name}" "${flags}" "${named}" "${mode}" "${kept[@]}"
      else
        die "the tests gave no verdict at ${tip:0:12} (bazel exit 1)"
      fi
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
if [[ -n ${unwaived_p}${unwaived_h} ]]; then
  stage_start=${SECONDS}
  # Each question holds everything at TIP except the kind of code it asks
  # about: the product question the harness, the harness question the product,
  # and both the files of commits that declare no behaviour change.
  # (A file an unwaived commit of the kind asked about also changes stays at
  # BASE: its change is the one to show.)
  [[ -z ${unwaived_p} ]] || judge_before product "${tests_i}" \
    "${tests_only_i}" "${fixes_i}" "${product_unw}"
  if [[ -n ${unwaived_h} ]]; then
    # (A product commit's tests, run here, count in the product question.)
    judge_before harness "${tests_ii}" "${tests_only_ii}" "${fixes_ii}" \
      "${harness_unw}" "${product_only}"
  fi
  # A changed case that failed in no question is refused here, once both
  # questions ran: it must fail in some question.
  if ((${#refusals[@]} == 0)); then
    while read -r name; do
      [[ -z ${name} ]] \
        || grep -qxF "${name}" "${scratch}/cases_red.txt" \
        || collect "BEFORE: ${name} did not fail at the first commit in any" \
          "target that ran it, though the range adds or changes it (it must" \
          "fail there)"
    done < <(sort -u "${scratch}/cases_not_failed.txt")
  fi
  # A required target that passed having run a case of the range must be
  # red, counted, in some question: else nothing shows its case failing.
  if ((${#refusals[@]} == 0)); then
    while read -r target; do
      [[ -z ${target} ]] \
        || grep -qxF "${target}" "${scratch}/counted.txt" \
        || collect "BEFORE: ${target} passed having run a case of the range" \
          "in every question that ran it, and was red in none: make the" \
          "case fail without the range's code, or, if it tests nothing the" \
          "range changes, put its edit in a tests-only commit"
    done < <(sort -u "${scratch}/passed_with_case.txt")
    if ((${#refusals[@]} == 0)); then
      if [[ -n ${weak_questions} ]]; then
        echo "history gate: BEFORE: combined verdict: the ${weak_questions}" \
          "question accepted on red in unchanged cases only (weak); no" \
          "target passed with a case of the range in all"
      else
        echo "history gate: BEFORE: combined verdict: every question has a" \
          "counted red, and no target passed with a case of the range in all"
      fi
    fi
  fi
  stage_time BEFORE $((SECONDS - stage_start))
  tests_line BEFORE "${scratch}/test_first_tool.err"
  ((${#refusals[@]} == 0)) || flush_refusals
else
  echo "history gate: BEFORE: not run (no code commit lacks a ${WAIVER}:" \
    "trailer)"
fi

at_tip
before_targets=$(tr ' ' '\n' <<<"${before_ran}" | sed '/^$/d' | sort -u)
if [[ -n ${before_targets} ]]; then
  own=()
  fixed=()
  for target in ${before_targets}; do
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
    member_of "${target}" "${removed_after[@]+"${removed_after[@]}"}" && continue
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
