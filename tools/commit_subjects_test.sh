#!/bin/bash
# SPDX-License-Identifier: MIT
# Self-check of .github/ci/commit_subjects.sh (plan steps 26.1 and 26.13):
# canned subject lists, one accepted and one rejected per rule.
set -euo pipefail

script=$1

accepts() {
  if ! printf '%s\n' "$1" | "${script}" --stdin 2>/dev/null; then
    echo "FAIL: rejected a good subject: $1" >&2
    exit 1
  fi
}

rejects() {
  local out
  if out=$(printf '%s\n' "$1" | "${script}" --stdin 2>&1); then
    echo "FAIL: accepted a bad subject: $1" >&2
    exit 1
  fi
  if [[ "${out}" != *"$1"* ]]; then
    echo "FAIL: the failure does not name the subject: ${out}" >&2
    exit 1
  fi
}

accepts "26.13: tools: repository-shape tests"
accepts "5.3c: sbom: shipped entries"
accepts "24.1-24.3 (review N8, N9): stale claims fixed"
accepts "plan: 26.9 done"
accepts "style: C15 helpers"
accepts "warnings: -Weverything"
accepts "notes: measurements"
accepts "audits: Phase 6"
accepts "R2: M3 follow-up"
accepts "R12.4: a review fix"
accepts "3: phase three"
# A change a followups row owns, outside a plan step (docs/plan/followups/).
accepts "F605: dcfs/fuse: a fix the row owns"
# Words reserved for the prefix position precede the row or step label.
accepts "plan: F1012: a plan edit for the row"
accepts "process: F746: a process edit for the row"
accepts "notes: F966: notes for the row"
# Unreserved area words stay accepted after a row or step label.
accepts "F605: tools/repo_shape: a check under tools"
accepts "F1039: rules: regenerate the pages"
accepts "F1034: style: a style cleanup"
accepts "F1034: warnings: warning fix"
accepts "F1034: audits: audit fix"
accepts "3.2: style: formatting"

rejects "Fix the thing"
rejects "26.13 no colon"
rejects "wip: stuff"
rejects "tools: moment checklist context"
rejects "26.8:"
rejects "F: no row number"
rejects "Fx1: not a row"
rejects "F605 no colon"
rejects "F605:"
rejects "f605: lowercase"
rejects "Co-Authored-By: Claude Fable 5.1 <noreply@anthropic.com>"
# An area word reserved for the prefix position (plan:, process:, notes:,
# agents:) is refused after F<n>: (docs/rules/style/commit-subject.md).
rejects "F1012: plan: x"
rejects "F1000: plan: x"
rejects "F746: process: x"
rejects "F985: agents: x"
rejects "F1024: process: scope of a row"
rejects "F1034: notes: x"
# The rule scopes the order to a row's subject; a step label is not covered.
accepts "3.2: notes: x"
accepts "25.28f: notes: arm C on btrfs"
accepts "25.28g: plan: queue the merge"
accepts "1.1: agents: worker prompt"

# The refusal message for a reserved prefix word in area position names the
# suggested WORD: LABEL: ... form.
if out=$(printf '%s\n' "F1012: plan: x" | "${script}" --stdin 2>&1); then
  echo "FAIL: accepted F1012: plan: x" >&2
  exit 1
fi
[[ "${out}" == *"plan: F1012: ..."* ]] || {
  echo "FAIL: refusal does not suggest the plan: F1012: ... form: ${out}" >&2
  exit 1
}
# An empty range (no commits) passes.
printf '' | "${script}" --stdin

# A list with one bad subject among good ones fails and names only it.
if out=$(printf '%s\n' "26.8: fine" "oops" "plan: fine" |
  "${script}" --stdin 2>&1); then
  echo "FAIL: a mixed list passed" >&2
  exit 1
fi
[[ "${out}" == *"-> oops"* && "${out}" != *"-> 26.8"* ]] || {
  echo "FAIL: wrong subject named: ${out}" >&2
  exit 1
}

# --stdin-log carries a hash per subject, and the failure names the hash
# of the offending commit and only that one.
if out=$(printf '%s\t%s\n' abc1234 "26.8: fine" def5678 "N4: review finding" 0a1b2c3 "plan: fine" |
  "${script}" --stdin-log 2>&1); then
  echo "FAIL: a bad subject in a log passed" >&2
  exit 1
fi
[[ "${out}" == *"commit def5678"* && "${out}" == *"-> N4: review finding"* &&
  "${out}" != *abc1234* && "${out}" != *0a1b2c3* ]] || {
  echo "FAIL: wrong hash or subject named: ${out}" >&2
  exit 1
}
printf '%s\t%s\n' abc1234 "26.8: fine" | "${script}" --stdin-log

# --stdin-messages carries whole messages: `HASH<TAB>SUBJECT`, a newline,
# the body, each message NUL-terminated (as `git log -z --format='%h%x09%B'`).
message() {
  printf 'abc1234\t%s\n%s\n\0' "$1" "$2"
}

accepts_message() {
  if ! message "$1" "$2" | "${script}" --stdin-messages; then
    echo "FAIL: rejected a good message: $1" >&2
    exit 1
  fi
}

rejects_message() {
  local out
  if out=$(message "$1" "$2" | "${script}" --stdin-messages 2>&1); then
    echo "FAIL: accepted a bad message: $1" >&2
    exit 1
  fi
  if [[ "${out}" != *"$3"* ]]; then
    echo "FAIL: wrong failure for $1: ${out}" >&2
    exit 1
  fi
}

# A string of N ASCII letters: N columns.
filler() {
  printf "%${1}s" '' | tr ' ' x
}

# A 72-column subject passes, a 73-column one fails and is named.
accepts_message "26.13: $(filler 65)" "Plain body."
rejects_message "26.13: $(filler 66)" "Plain body." \
  "subject is 73 columns (max 72): abc1234 26.13: $(filler 66)"

# A 73-column body line fails and is named by its number; the same
# width is fine at 72.
accepts_message "26.13: short" "Para one.
$(filler 72)"
rejects_message "26.13: short" "Para one.
$(filler 73)" "body line 2 is 73 columns (max 72): abc1234 $(filler 73)"

# Exempt body lines: a URL, a quote, an indented block, a tab block.
accepts_message "26.13: short" "See https://example.com/$(filler 80) for it.
> quoted $(filler 80)
Example:

    $(filler 90)
	$(filler 90)"

# A missing Co-Authored-By trailer fails on an agent commit (a Claude-Session
# line or an agents: subject) and is fine once the trailer is there.
rejects_message "26.13: short" "Did the work.

Claude-Session: https://claude.ai/code/session_x" \
  "missing Co-Authored-By trailer in the final trailer block:"\
" abc1234 26.13: short"
accepts_message "26.13: short" "Did the work.

Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>
Claude-Session: https://claude.ai/code/session_x"
# Other trailers may share the final block, before or after Co-Authored-By
# (row F1364).
accepts_message "26.13: short" "Did the work.

Reported-By: Hamming
Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>
Reviewed-By: claude-opus-5-5 (dcfs-reviewer, MERGE)
Claude-Session: https://claude.ai/code/session_x"
# The Co-Authored-By trailer is in the final trailer block: one in an
# earlier paragraph does not count (row F1364).
rejects_message "26.13: short" "Did the work.

Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>

More text after it.

Claude-Session: https://claude.ai/code/session_x" \
  "missing Co-Authored-By trailer in the final trailer block:"\
" abc1234 26.13: short"
# git reads a paragraph that mixes prose and trailers as a trailer block only
# if one of the trailers is git-generated or configured
# (git-interpret-trailers(1)); neither of these is, so neither counts.
rejects_message "26.13: short" "Did the work.

See the log.
Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>
Claude-Session: https://claude.ai/code/session_x" \
  "missing Co-Authored-By trailer in the final trailer block:"\
" abc1234 26.13: short"
# Being a trailer exempts only Co-Authored-By and Claude-Session from 72
# columns.
rejects_message "26.13: short" "Did the work.

Reported-By: $(filler 61)
Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>" \
  "body line 3 is 74 columns (max 72)"
rejects_message "agents: short" "Did the work." \
  "missing Co-Authored-By trailer in the final trailer block:"\
" abc1234 agents: short"
accepts_message "agents: F985: an agent instruction edit" "Did the work.

Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>"
# A human commit with no session and no trailer passes.
accepts_message "26.13: short" "Did the work."
rejects_message "F1012: plan: x" "Plain body." \
  "reserved prefix word 'plan:' must precede 'F1012:' (use 'plan: F1012: ...')"
# A Co-Authored-By line right under the subject is in the title paragraph,
# no trailer block to git (git-interpret-trailers(1)).
rejects_message "agents: short" \
  "Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>" \
  "missing Co-Authored-By trailer in the final trailer block:"\
" abc1234 agents: short"
# A `---` line in a body does not end the message (--no-divider,
# git-interpret-trailers(1)), so the trailers after it still count.
accepts_message "agents: short" "Did the work.

---

Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>"
# A git that fails is reported as such, not as a missing trailer.
fake_bin="${TEST_TMPDIR}/fake-git-bin"
mkdir -p "${fake_bin}"
# No interpreter line: bash runs a file without one as a script of its own.
printf 'exit 1\n' >"${fake_bin}/git"
chmod +x "${fake_bin}/git"
if out=$(message "agents: short" "Did the work.

Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>" |
  PATH="${fake_bin}:${PATH}" "${script}" --stdin-messages 2>&1); then
  echo "FAIL: accepted a message though git failed" >&2
  exit 1
fi
if [[ "${out}" != *"git interpret-trailers failed: abc1234 agents: short"* ]]
then
  echo "FAIL: wrong failure when git fails: ${out}" >&2
  exit 1
fi
echo "PASS"
