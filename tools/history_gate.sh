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
# TIP must descend from BASE with no merge commit between. Over BASE..TIP,
# once, not once per commit:
#   - BASE's .github/ci/commit_subjects.sh: every commit names its
#     co-author (a `Co-Authored-By:` trailer, N/A if none);
#   - //tools:gated_files_tool: the coverage baseline never drops (a raise
#     cites a run in a `Coverage-run:` line); the tool's name outlives the
#     list of gated files it once checked (russ, 2026-12-13: "get rid of
#     it");
#   - //tools:weakens_tool: a commit that deletes a test case or changes an
#     expected value carries a `Weakens: REASON` trailer;
#   - the conditions of `Local-tests-deferred:` (below);
#   - the named checks of AFTER_EXTRA, at TIP, right after the cheap checks:
#     they need no build of the product, and one that fails refuses the
#     range, with all their failures, before the whole tree runs;
#   - AFTER: at TIP, `bazel test --keep_going` of the test roots
#     (tools/test_roots.bzl): every test passes, and a result Bazel serves
#     from its cache counts (russ, 2026-12-12: "Also, cached passes count").
#     The gate is only as green as main (russ, 2026-12-12: "I'll take your
#     recommendation."): a test that fails intermittently on main is a red
#     test on main and is fixed first.
# Whether each behaviour change has a test that fails without it is not the
# gate's to judge (russ, 2026-12-14, asked "What should happen to the
# test-first proof?", chose "Delete it now": "Remove the test-first proof
# outright (thousands of lines and its tests). Test-first becomes a review
# question: one reader checks that each behaviour change has a test that fails
# without it. Running every test on the tip and the weakening check stay.").
# Every refusal that needs no test run is found in one pass and printed
# together (the commit messages, the two tools above, the deferred range's
# conditions): if there is one, the gate stops there, before AFTER. AFTER
# keeps going and prints every test that failed. A gate with no verdict (exit
# 2) ends at once.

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
# the two tools, so that no Bazel runs.
#
# Exit status: 0 passed, 1 refused, 2 no verdict (the gate could not run).

set -euo pipefail

# The files that are no code and no test: docs, the rows of the plan and the
# ratchet lists. A deferred commit that changes only these needs no change
# under test/qemu.
readonly NO_CODE_RE='(\.md$|^docs/|^tools/repo_shape_[a-z_]+\.txt$)'
# `Local-tests-deferred: REASON` (russ, 2026-12-11: "I am granting a gate
# exemption to work that moves tests off of local"): AFTER leaves
# out the tests tagged no-remote-exec (not the named tree checks, all tagged)
# and list them with the command that runs them after landing. For a stack
# (russ, 2026-12-12: "Every commit in the stack needs the trailer") only if
# EVERY commit carries it, each meeting deferred_commit's refusals below; a
# docs- or rows-only commit needs just a reason naming a need (my reading).
readonly DEFERRED=Local-tests-deferred
# What a reason names: the tag, or a need of test/qemu/test_needs.txt (its
# vocabulary, spelled here because the list may not be in the tree yet).
readonly DEFERRED_NEEDS='no-remote-exec|smp|real_time|'\
'stable_timing|cpus_faster'
# What the gate runs at TIP before the whole tree, and not again: the checks
# that read the whole tree, named so that they run even if TIP tags them
# manual, and without the tag filter of a deferred range (they are all tagged
# no-remote-exec). The roots leave out the PyPI lock check, whose unpinned
# numpy moves with PyPI, not with the range. A refusal is a verdict too: they
# test with the flags of tree_flags.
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
# The gate's AFTER runs take the landing lane of tools/agents/bazel_gate.py:
# they wait for another landing, never for a test run's units. The tool builds
# and the cheap checks before the line `export DCFS_BAZEL_GATE_LANDING=1` are
# ordinary wrapper commands with no landing lock, so a cheap refusal never waits
# for one.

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
# The process a run started in the background (run_tool, after_run) and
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
# BIN/tools/NAME ARGS "$@"`, BIN in the worktree's output base. AFTER's `bazel
# test` of TIP runs in that same output base, which may rebuild the tools
# there; so each binary and its runfiles are copied out (cp -L follows the
# runfiles' symlinks) and the script is pointed at the copy.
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
  for tool in weakens_tool gated_files_tool; do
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
    *) die "${name} gave no verdict (exit ${status})" ;;
  esac
}

# The tests run on BuildBuddy (.bazelrc's --config=remote), or here with
# --local, which adds no flag. A guest test emulated remotely (TCG) is a
# verdict, except for a test unfit for emulation: it carries the
# no-remote-exec tag, which runs it on this machine, with KVM
# (//tools:no_remote_exec_budgets_test and //tools:no_remote_exec_accel_test
# keep the tags honest).
tree_flags=()
# `--test_tag_filters=-no-remote-exec` while a deferred range is judged: AFTER's
# run of the test roots takes it, the named tree checks do not (they are all
# tagged no-remote-exec).
filter_flags=()
[[ -n ${local_run} ]] || tree_flags=(--config=remote)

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

# A deferred range leaves the tests tagged no-remote-exec out of AFTER and
# lists them, with the command that runs them after it lands. $1 reasons.
defer_range() {
  local tagged="${scratch}/tagged.out"
  git checkout -q --detach "${tip}" || die "cannot check out ${tip}"
  read_roots
  if ! python3 -I "${scratch}/agents/bazel_gate.py" bazel query \
    --output=label "attr(tags, 'no-remote-exec', tests(set(${roots[*]})))" \
    >"${tagged}"; then
    collect "${DEFERRED}: the tests tagged no-remote-exec cannot" \
      "be read at the commit, so none is left out"
    return 0
  fi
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

# Whether every commit carries `Local-tests-deferred:`, and its reason.
all_commits=0
deferred_commits=0
deferred_reasons=""
for commit in "${commits[@]}"; do
  changed=$(git -c core.quotePath=false diff-tree --no-commit-id \
    --name-only -r --no-renames "${commit}")
  deferred=$(git log -1 \
    --format="%(trailers:key=${DEFERRED},valueonly,unfold)" "${commit}" \
    | sed '/^$/d')
  all_commits=$((all_commits + 1))
  if [[ -n ${deferred} ]]; then
    deferred_commits=$((deferred_commits + 1))
    deferred_reasons+="${deferred_reasons:+; }${deferred}"
    deferred_commit "${commit}" "${deferred}" "${changed}" \
      "$(grep -Ev "${NO_CODE_RE}" <<<"${changed}" || true)"
  fi
done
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
export DCFS_BAZEL_GATE_LANDING=1
# Bazel's output is long (an action line each): all of it goes to a log file
# the gate names, and only what a reader needs to find a refusal is shown (the
# errors, the tests that did not pass, the counts).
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

# AFTER: at TIP, every test of the tree's test roots passes; a result Bazel
# serves from its cache is a pass (russ, 2026-12-12: "Also, cached passes
# count"). Bazel exits 3 when a test failed and names it in its summary,
# `//x:y FAILED in 1.2s`; any other failure is no verdict. Every run keeps
# going, so one attempt caches every pass and names every failure. A summary
# line this cannot read can only refuse, never pass.
at_tip() {
  git checkout -q --detach "${tip}" || die "cannot check out ${tip}"
  # A judged run's leftovers would be read in place of TIP's tree.
  [[ -z $(git status --porcelain) ]] \
    || die "the checkout ${wt} is not clean at ${tip:0:12}"
  read_roots
}
SHOWN_RE='^(ERROR|FAIL|Executed|INFO: Build)|^//[^ ]+ +(FAILED|TIMEOUT|FLAKY'
SHOWN_RE+='|NO STATUS|SKIPPED|INCOMPLETE)|(Missing API key|is incompatible)'
SHOWN_RE+='|^INFO: Streaming build results to: '
failures=()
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
# FLAGS is `filtered` (a deferred range's tag filter) or `plain`. MODE is
# `whole` (the flags as given, the landing lane), `remote` (only the tests that
# run on BuildBuddy: weight 0 to the wrapper, so no lock), `local` (only the
# no-remote-exec tests, which Bazel exits 4 for when there are none: nothing to
# run) or `checks` (the named tree checks, not timed as a part).
# The last lines of TARGET's log in Bazel's output OUT (--test_output=errors
# prints each attempt between a "Test output for" line and a rule of = signs),
# shown so a red that does not come back can still be read.
log_tail() {
  local target=$1 out=$2
  awk -v t="${target}" '
    index($0, "==================== Test output for " t ":") == 1 \
      || index($0, "==================== Test output for " t " (") == 1 {
      inside = 1; n = 0; total = 0; next }
    inside && /^=+$/ { inside = 0; next }
    inside { lines[n++ % 20] = $0; total = n }
    END {
      if (!total) exit
      print "history gate: the last lines of the log of " t ":"
      for (i = (total > 20 ? total - 20 : 0); i < total; i++)
        print "  " lines[i % 20]
    }' "${out}" >&2
}
after_run() {
  local name=$1 flags=$2 mode=$3 status=0 target link started=${SECONDS}
  shift 3
  local use=("${tree_flags[@]}")
  case ${mode} in
    remote) use+=(--test_tag_filters=-no-remote-exec) ;;
    local) use+=(--test_tag_filters=no-remote-exec) ;;
    *) [[ ${flags} == plain ]] || use+=("${filter_flags[@]}") ;;
  esac
  # --test_summary=short on every run: a lane's user.bazelrc says terse, which
  # prints no line for a passing test, and the gate reads PASSED lines. It also
  # says -info, which drops a failing test's log (an INFO event, "From
  # Testing") and the BuildBuddy link: +info keeps both in the whole output.
  (
    python3 -I "${scratch}/agents/bazel_gate.py" bazel test --keep_going \
      --test_summary=short --test_output=errors \
      --ui_event_filters=+info,+error,+warning "${use[@]}" -- "$@" \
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
      link=$(sed -En \
        's#^INFO: Streaming build results to: (https://[^ ]+)$#\1#p' \
        "${scratch}/${name}.out" | tail -n 1)
      for target in "${failed[@]}"; do
        failures+=("AFTER: ${target} fails at ${tip:0:12}${link:+ (${link})}")
        log_tail "${target}" "${scratch}/${name}.out"
      done
      ;;
    4)
      # No test was left by a filter: nothing to run in the local part. The
      # whole-tree roots always hold tests in the remote part.
      if [[ ${mode} != local ]]; then
        no_key "${scratch}/${name}.out"
        die "the tests gave no verdict at ${tip:0:12} (bazel exit 4)"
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
  local name=$1 flags=$2
  shift 2
  after_run "${name}" "${flags}" "${first_mode}" "$@"
  [[ -z ${split} ]] \
    || after_run "${name}_local" "${flags}" local "$@"
}
# What the stages took, and the tests of each part that ran for long: a report
# only, which no verdict reads.
report_times() {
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
# so: they run at TIP first (a comment-block or line-length refusal should not
# wait for the tests), and one that fails refuses the range, with all their
# failures, before the whole tree runs.
at_tip
after_run checks plain checks "${AFTER_EXTRA[@]}"
stage_time "tree checks" "${secs_checks}"
((${#failures[@]} == 0)) || refuse_failures

after_parts roots filtered "${roots[@]}" \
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
