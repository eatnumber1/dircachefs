#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of .github/ci/commit_subjects.sh: canned subjects and messages,
# one accepted and one rejected per rule that is left.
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

# A string of N ASCII letters: N columns.
filler() {
  printf "%${1}s" '' | tr ' ' x
}

accepts "$(filler 72)"
accepts "Fix the thing"
rejects "$(filler 73)"

# An empty range (no commits) passes.
printf '' | "${script}" --stdin

# A list with one bad subject among good ones fails and names only it.
if out=$(printf '%s\n' "26.8: fine" "$(filler 73)" "plan: fine" |
  "${script}" --stdin 2>&1); then
  echo "FAIL: a mixed list passed" >&2
  exit 1
fi
[[ "${out}" == *" $(filler 73)"* && "${out}" != *"26.8"* ]] || {
  echo "FAIL: wrong subject named: ${out}" >&2
  exit 1
}

# --stdin-log carries a hash per subject, and the failure names the hash
# of the offending commit and only that one.
if out=$(printf '%s\t%s\n' abc1234 "26.8: fine" def5678 "$(filler 73)" 0a1b2c3 "plan: fine" |
  "${script}" --stdin-log 2>&1); then
  echo "FAIL: a bad subject in a log passed" >&2
  exit 1
fi
[[ "${out}" == *"def5678"* && "${out}" == *"$(filler 73)"* &&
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

# A 72-column subject passes, a 73-column one fails and is named.
accepts_message "26.13: $(filler 65)" "Plain body.

Co-Authored-By: N/A"
rejects_message "26.13: $(filler 66)" "Plain body.

Co-Authored-By: N/A" \
  "subject is 73 columns (max 72): abc1234 26.13: $(filler 66)"

# A 73-column body line fails and is named by its number; the same
# width is fine at 72.
accepts_message "26.13: short" "Para one.
$(filler 72)

Co-Authored-By: N/A"
rejects_message "26.13: short" "Para one.
$(filler 73)

Co-Authored-By: N/A" \
  "body line 2 is 73 columns (max 72): abc1234 $(filler 73)"

# Exempt body lines: a URL, a quote, an indented block, a tab block.
accepts_message "26.13: short" "See https://example.com/$(filler 80) for it.
> quoted $(filler 80)
Example:

    $(filler 90)
	$(filler 90)

Co-Authored-By: N/A"

# A known trailer key that starts a line outside the final trailer block is
# refused, naming the key: the gate reads these keys from the last paragraph
# only (git interpret-trailers --parse), so one elsewhere would be ignored.
for key in No-behaviour-change Weakens Russ-approved Fixes-test \
  Local-tests-deferred; do
  rejects_message "26.13: short" "Did the work.

${key}: a value

More text.

Co-Authored-By: N/A" \
    "${key}: starts a line outside the final trailer block; move it into"\
" the last paragraph: abc1234 26.13: short"
  accepts_message "26.13: short" "Did the work.

More text.

${key}: a value
Co-Authored-By: N/A"
done
# git accepts a space before the colon, `Key : value`: a stray one is refused,
# and a stray `Key: v` is not hidden by one in the final block.
rejects_message "26.13: short" "Did the work.

Weakens : a value

Co-Authored-By: N/A" \
  "Weakens: starts a line outside the final trailer block"
rejects_message "26.13: short" "Did the work.

Fixes-test: //a:b

More text.

Fixes-test : //c:d
Co-Authored-By: N/A" \
  "Fixes-test: starts a line outside the final trailer block"
accepts_message "26.13: short" "Did the work.

More text.

Weakens : a value
Co-Authored-By: N/A"
# Case does not matter to git, so it does not to the check.
rejects_message "26.13: short" "Did the work.

weakens: a value

Co-Authored-By: N/A" \
  "starts a line outside the final trailer block"
# Co-Authored-By is one of the keys.
rejects_message "26.13: short" "Did the work.

Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>

Reviewed-By: someone
Co-Authored-By: N/A" \
  "Co-Authored-By: starts a line outside the final trailer block"
# A key inside a line, or an indented one, is prose.
accepts_message "26.13: short" "Names the Weakens: trailer mid-line, and
  Fixes-test: //a:b indented.

Co-Authored-By: N/A"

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
# Every commit names its co-author: a human commit with no trailer is
# refused, and N/A is the value for no co-author.
rejects_message "26.13: short" "Did the work." \
  "missing Co-Authored-By trailer in the final trailer block:"\
" abc1234 26.13: short"
accepts_message "26.13: short" "Did the work.

Co-Authored-By: N/A"
accepts_message "26.13: short" "Did the work.

Co-Authored-By: Jane Doe <jane@example.invalid>"
# A value that is neither N/A nor Name <address> is refused and named.
rejects_message "26.13: short" "Did the work.

Co-Authored-By: Jane Doe" \
  "malformed Co-Authored-By value: abc1234 26.13: short"
rejects_message "26.13: short" "Did the work.

Co-Authored-By: N/A (human)" \
  "malformed Co-Authored-By value: abc1234 26.13: short"
rejects_message "26.13: short" "Did the work.

Co-Authored-By: <jane@example.invalid>" \
  "malformed Co-Authored-By value: abc1234 26.13: short"
rejects_message "26.13: short" "Did the work.

Co-Authored-By: Jane Doe <jane@example.invalid>
Co-Authored-By: Jane Doe <" \
  "malformed Co-Authored-By value: abc1234 26.13: short"
# Git matches the key without regard to case, so the check does too, and
# judges every line that matches.
accepts_message "26.13: short" "Did the work.

Co-authored-by: N/A"
rejects_message "26.13: short" "Did the work.

Co-Authored-By: N/A
co-authored-by: junk" \
  "malformed Co-Authored-By value: abc1234 26.13: short"
# A trailer under a bad spelling is refused on an agent commit too.
rejects_message "agents: short" "Did the work.

Co-Authored-By: Claude Haiku 5.5" \
  "malformed Co-Authored-By value: abc1234 agents: short"
# Subject-only input (--stdin, --stdin-log) carries no body, so the
# trailer is judged only on messages.
printf '%s\n' "26.13: short" | "${script}" --stdin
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
# A git that fails: false(1) under git's name, so no script is written.
ln -s "$(type -P false)" "${fake_bin}/git"
PATH="${fake_bin}:${PATH}" rejects_message "agents: short" "Did the work.

Co-Authored-By: Claude Haiku 5.5 <noreply@anthropic.com>" \
  "git interpret-trailers failed: abc1234 agents: short"
echo "PASS"
