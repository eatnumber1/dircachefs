#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Plan step 26.13: commit subjects. The plan-step and prefix rules are
# dropped (russ, 2026-12-10: the old process is gone).
#
# Also (docs/style.md 7, "Commit subject" and "Commit body"): a subject and
# every body line are at most 72 columns, except a body line that is indented
# (starts with a space or a tab), quoted with `>`, contains a URL, or is a
# `Co-Authored-By:` or `Claude-Session:` line. Every commit has a
# `Co-Authored-By:` line in its final trailer block, as
# `git interpret-trailers --parse` reads it (russ, 2026-12-10). Its
# value is `N/A` (no co-author) or `Name <address>`, one line per
# co-author. No known trailer key (No-behaviour-change, Weakens,
# Russ-approved, Fixes-test, Local-tests-deferred, Co-Authored-By) starts a
# line outside that
# block: the gate reads them there only (russ, 2026-12-11). Columns are
# bytes (LC_ALL=C), which is the same as columns while names and messages
# are ASCII.
#
# Usage: commit_subjects.sh RANGE   (e.g. "$BEFORE..$GITHUB_SHA"; an empty
#                                    or all-zero base checks the tip only)
#        commit_subjects.sh --stdin (one subject per line; the self-check
#                                    //tools:commit_subjects_test uses it)
#        commit_subjects.sh --stdin-log (one `HASH<TAB>SUBJECT` per line, as
#                                    `git log --format='%h%x09%s'` prints)
#        commit_subjects.sh --stdin-messages (NUL-terminated messages, each
#                                    `HASH<TAB>SUBJECT`, a newline and the
#                                    body, as `git log -z --format='%h%x09%B'`
#                                    prints; RANGE reads these from git)
# Merge commits are skipped. Exit status 1 names every offending commit by
# hash and subject.
set -euo pipefail

readonly MAX_COLUMNS=72
# The trailer keys the history gate (tools/history_gate.sh) and this check
# read.
readonly TRAILER_KEYS=(No-behaviour-change Weakens Russ-approved Fixes-test
  Local-tests-deferred Co-Authored-By)
# A co-author's `Name <address>`: a name (no angle brackets, not
# blank at either end) and an address without spaces or brackets.
readonly COAUTHOR_RE='^[^[:space:]<>]([^<>]*[^[:space:]<>])?'\
' <[^[:space:]<>]+@[^[:space:]<>]+>$'

# Checks the columns of one commit: HASH, SUBJECT and BODY (the lines
# after the subject, possibly empty). Prints each problem and returns 1
# if there is one.
check_commit() {
  local hash=$1 subject=$2 body=$3
  local LC_ALL=C line number=0 bad=0
  if ((${#subject} > MAX_COLUMNS)); then
    echo "subject is ${#subject} columns (max ${MAX_COLUMNS}):" \
      "${hash} ${subject}" >&2
    bad=1
  fi
  while IFS= read -r line; do
    number=$((number + 1))
    case "${line}" in
      ' '* | $'\t'* | '>'* | *'http://'* | *'https://'* | \
        [Cc][Oo]-[Aa]uthored-[Bb]y:* | Claude-Session:*) continue ;;
    esac
    if ((${#line} > MAX_COLUMNS)); then
      echo "body line ${number} is ${#line} columns" \
        "(max ${MAX_COLUMNS}): ${hash} ${line}" >&2
      bad=1
    fi
  done <<<"${body}"
  return "${bad}"
}

# Checks the Co-Authored-By trailers of one commit, as git's own reading
# of its final trailer block (git-interpret-trailers(1)): a
# Co-Authored-By line counts only there. Every commit needs one, and
# each value is N/A or `Name <address>`. Prints each problem and returns
# 1 if there is one.
check_trailers() {
  local hash=$1 subject=$2 body=$3
  local LC_ALL=C trailers value bad=0 found=0
  if ! trailers=$(printf '%s\n%s\n' "${subject}" "${body}" \
    | git interpret-trailers --parse --no-divider); then
    echo "git interpret-trailers failed: ${hash} ${subject}" >&2
    return 1
  fi
  check_trailer_keys "${hash}" "${subject}" "${body}" "${trailers}" || bad=1
  while IFS= read -r line; do
    case "${line,,}" in
      co-authored-by:*) ;;
      *) continue ;;
    esac
    found=1
    value=${line#*:}
    value=${value#"${value%%[![:space:]]*}"}
    if [[ "${value}" == "N/A" ]] ||
      [[ "${value}" =~ ${COAUTHOR_RE} ]]; then
      continue
    fi
    echo "malformed Co-Authored-By value: ${hash} ${subject}" \
      "(want N/A or Name <address>): ${value}" >&2
    bad=1
  done <<<"${trailers}"
  if ((!found)); then
    echo "missing Co-Authored-By trailer in the final trailer block:" \
      "${hash} ${subject}" >&2
    bad=1
  fi
  return "${bad}"
}

# Checks that no known trailer key starts a line outside the final trailer
# block of one commit: the history gate reads these keys from that block only
# (`git log --format=%(trailers)`), so a `Weakens:` or `Fixes-test:` in an
# earlier paragraph would be ignored, not obeyed. A key counts where a line
# starts with it, in any case, as git reads it; the lines of the final block
# are `trailers`, git's own reading of it. Prints each problem and returns 1
# if there is one.
check_trailer_keys() {
  local hash=$1 subject=$2 body=$3 trailers=$4
  local LC_ALL=C key total inside bad=0
  for key in "${TRAILER_KEYS[@]}"; do
    # git accepts a space before the colon (`Key : value`) too.
    total=$(grep -ciE "^${key}[[:space:]]*:" <<<"${body}" || true)
    inside=$(grep -ciE "^${key}[[:space:]]*:" <<<"${trailers}" || true)
    if ((total > inside)); then
      echo "${key}: starts a line outside the final trailer block; move it" \
        "into the last paragraph: ${hash} ${subject}" >&2
      bad=1
    fi
  done
  return "${bad}"
}

# Subject lines only, `HASH<TAB>SUBJECT` (HASH is `-` where the input has none).
check_lines() {
  local bad=0 hash subject
  while IFS=$'\t' read -r hash subject; do
    check_commit "${hash}" "${subject}" "" || bad=1
  done
  return "${bad}"
}

# NUL-terminated messages, `HASH<TAB>SUBJECT`, a newline, then the body.
check_messages() {
  local bad=0 record rest body
  local hash subject
  while IFS= read -r -d '' record || [[ -n "${record}" ]]; do
    hash=${record%%$'\t'*}
    rest=${record#*$'\t'}
    subject=${rest%%$'\n'*}
    body=""
    if [[ "${rest}" == *$'\n'* ]]; then
      body=${rest#*$'\n'}
    fi
    check_commit "${hash}" "${subject}" "${body}" || bad=1
    check_trailers "${hash}" "${subject}" "${body}" || bad=1
  done
  return "${bad}"
}

# The messages of RANGE (merge commits are skipped).
messages() {
  local range=$1
  case "${range}" in
    ..* | 0000000000000000000000000000000000000000..*)
      git log --no-merges -z --format='%h%x09%B' -n 1 "${range#*..}"
      ;;
    *) git log --no-merges -z --format='%h%x09%B' "${range}" ;;
  esac
}

main() {
  if [[ $# -ne 1 ]]; then
    echo "usage: $0 RANGE | --stdin | --stdin-log | --stdin-messages" >&2
    return 2
  fi
  case "$1" in
    --stdin) sed 's/^/-\t/' | check_lines ;;
    --stdin-log) check_lines ;;
    --stdin-messages) check_messages ;;
    *) messages "$1" | check_messages ;;
  esac
}

main "$@"
