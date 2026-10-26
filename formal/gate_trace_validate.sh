#!/bin/bash
# SPDX-License-Identifier: MIT
# Trace validation of the Bazel gate (formal/README.md, "Trace validation of
# the gate"): TLC checks each DIR/NAME.jsonl, a test's trace written by
# tools/agents/bazel_gate.py, against formal/GateTrace.tla.
#   gate_trace_validate.sh --java JAVA --cp CLASSPATH --spec-dir DIR
#       --traces DIR --actions FILE [--cfg CFG] [--expect-reject NAME ERE]
# CFG replaces GateTrace.cfg (a known bug as the model). With --expect-reject
# the trace NAME must be rejected, by an event or an invariant matching ERE;
# without, every trace must be valid and FILE (the map of actions) complete.
set -euo pipefail

java=""
cp=""
spec_dir=""
traces=""
actions=""
cfg=""
reject_trace=""
reject_ere=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --java) java="$2"; shift 2 ;;
    --cp) cp="$2"; shift 2 ;;
    --spec-dir) spec_dir="$2"; shift 2 ;;
    --traces) traces="$2"; shift 2 ;;
    --actions) actions="$2"; shift 2 ;;
    --cfg) cfg="$2"; shift 2 ;;
    --expect-reject) reject_trace="$2"; reject_ere="$3"; shift 3 ;;
    *) echo "gate_trace_validate.sh: unknown argument $1" >&2; exit 2 ;;
  esac
done

work="${TEST_TMPDIR:?}/gate_trace"
rm -rf "$work"
mkdir -p "$work/tlc" "$work/tmp"
cp "$spec_dir/GateTrace.tla" "$spec_dir/gate.tla" "$work/tlc/"
cp "${cfg:-$spec_dir/GateTrace.cfg}" "$work/tlc/GateTrace.cfg"

valid=0
invalid=0
errors=0
rejected_as_expected=0
: >"$work/coverage"

# check_trace FILE NAME: runs TLC on one trace and counts the outcome. TLC
# reports the depth of its search: one more than the number of events it
# could match, so all of them if the trace is valid.
check_trace() {
  local f="$1" name="$2"
  local events out tlc_status depth bad
  events="$(wc -l <"$f")"
  out="$work/tlc/$name.out"
  tlc_status=0
  (
    cd "$work/tlc"
    DCFS_TRACE="$f" "$java" -XX:+UseParallelGC -XX:TieredStopAtLevel=1 \
      -Xmx1g -Xss16m -Djava.io.tmpdir="$work/tmp" -cp "$cp" tlc2.TLC \
      -deadlock -workers 1 -coverage 60 -cleanup \
      -metadir "$work/tlc/states-$name" -config GateTrace.cfg GateTrace
  ) >"$out" 2>&1 || tlc_status=$?
  depth="$(sed -n \
    's/^The depth of the complete state graph search is \([0-9]*\)\..*/\1/p' \
    "$out")"
  if [[ "$tlc_status" -eq 12 ]]; then
    # An invariant of the model is false in a state of the trace.
    bad="$(grep -m1 '^Error: Invariant .* is violated' "$out" || true)"
    if [[ "$name" == "$reject_trace" ]]; then
      echo "gate_trace_validate.sh: rejected: $name: $bad"
      if grep -Eq -- "$reject_ere" <<<"$bad"; then
        rejected_as_expected=1
      fi
      return
    fi
    invalid=$((invalid + 1))
    echo "gate_trace_validate.sh: INVALID: $name: $bad"
    return
  fi
  if [[ "$tlc_status" -ne 0 || -z "$depth" ]]; then
    errors=$((errors + 1))
    grep -v '^\(Loading\|Parsing\|Semantic\)' "$out" | tail -n 40
    echo "gate_trace_validate.sh: ERROR: TLC failed on $name" \
      "(exit status $tlc_status)"
    return
  fi
  sed -n 's/^<\(T_[A-Za-z0-9]*\) line .*>: \([0-9]*\):[0-9]*$/\1 \2/p' \
    "$out" >>"$work/coverage"
  if [[ "$depth" -eq $((events + 1)) ]]; then
    if [[ "$name" == "$reject_trace" ]]; then
      echo "gate_trace_validate.sh: FAIL: $name is valid; a rejection" \
        "was expected"
      invalid=$((invalid + 1))
      return
    fi
    valid=$((valid + 1))
    echo "gate_trace_validate.sh: valid: $name ($events events)"
    return
  fi
  bad="$(sed -n "${depth}p" "$f")"
  local why="the model explains $((depth - 1)) of $events events;"
  why="$why the first it cannot (event $depth):"
  if [[ "$name" == "$reject_trace" ]]; then
    echo "gate_trace_validate.sh: rejected: $name: $why"
    echo "  $bad"
    if grep -Eq -- "$reject_ere" <<<"$bad"; then
      rejected_as_expected=1
    fi
    return
  fi
  invalid=$((invalid + 1))
  echo "gate_trace_validate.sh: INVALID: $name: $why"
  echo "  $bad"
  if [[ "$depth" -ge 2 ]]; then
    echo "  after: $(sed -n "$((depth - 1))p" "$f")"
  fi
}

shopt -s nullglob
for f in "$traces"/*.jsonl; do
  [[ -s "$f" ]] || continue
  check_trace "$f" "$(basename "$f" .jsonl)"
done

echo "gate_trace_validate.sh: action coverage (over the valid traces):"
awk '{ n[$1] += $2 } END { for (a in n) printf "  %-20s %d\n", a, n[a] }' \
  "$work/coverage" | sort
echo "gate_trace_validate.sh: $valid valid, $invalid invalid," \
  "$errors TLC errors"

if [[ -n "$reject_trace" ]]; then
  if [[ "$rejected_as_expected" -eq 1 && "$errors" -eq 0 ]]; then
    echo "gate_trace_validate.sh: PASS: $reject_trace was rejected as" \
      "expected"
    exit 0
  fi
  echo "gate_trace_validate.sh: FAIL: expected $reject_trace to be" \
    "rejected at: $reject_ere"
  exit 1
fi

# The map of actions (FILE: `ModelAction T_Action`, or `ModelAction -` and
# the reason it has no event): it names every action of gate.tla and every
# T_ action of GateTrace.tla, and some trace takes every T_ action it names.
status=0
model_actions="$(awk '/^(Step|Outside)\(s\) ==/ { on = 1; next }
                      /^[A-Za-z]/ { on = 0 }
                      on { print }' "$spec_dir/gate.tla" |
  grep -o '[A-Z][A-Za-z]*(s)' | sed 's/(s)//' | sort -u)"
trace_actions="$(grep -o '^T_[A-Za-z]* ==' "$spec_dir/GateTrace.tla" |
  sed 's/ ==//' | sort -u)"
mapped_model="$(grep -v '^#' "$actions" | awk 'NF { print $1 }' | sort -u)"
mapped_trace="$(grep -v '^#' "$actions" | awk '$2 ~ /^T_/ { print $2 }' |
  sort -u)"
for a in $model_actions; do
  if ! grep -qx "$a" <<<"$mapped_model"; then
    echo "gate_trace_validate.sh: FAIL: $a of gate.tla is not in $actions"
    status=1
  fi
done
for a in $trace_actions; do
  if ! grep -qx "$a" <<<"$mapped_trace"; then
    echo "gate_trace_validate.sh: FAIL: $a of GateTrace.tla is not in" \
      "$actions"
    status=1
  fi
done
while read -r model trace reason; do
  [[ -z "$model" || "$model" == \#* ]] && continue
  if [[ "$trace" == "-" && -z "$reason" ]]; then
    echo "gate_trace_validate.sh: FAIL: $model has no event and no reason"
    status=1
  fi
  [[ "$trace" == T_* ]] || continue
  taken="$(awk -v a="$trace" '$1 == a { n += $2 } END { print n + 0 }' \
    "$work/coverage")"
  if [[ "$taken" -eq 0 ]]; then
    echo "gate_trace_validate.sh: FAIL: no event of any trace took" \
      "$trace ($model)"
    status=1
  fi
done <"$actions"

if [[ "$invalid" -ne 0 || "$errors" -ne 0 || "$valid" -eq 0 ||
  "$status" -ne 0 ]]; then
  echo "gate_trace_validate.sh: FAIL"
  exit 1
fi
echo "gate_trace_validate.sh: PASS"
