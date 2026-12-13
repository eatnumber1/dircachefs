#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host-side test of run-qemu.sh's cost report and I/O verdict: CPU time is
# context, never a verdict (docs/rules/style/load-agnostic-tests.md and
# docs/rules/style/deciding-measures.md). A fake qemu prints canned serial logs
# (nothing here needs root or a kernel); the real guest/strace_lib.sh compares
# I/O.
#
# Usage: run_qemu_cost_test.sh <run-qemu.sh> <strace_lib.sh> <cpu_budgets.txt> <io_budgets.txt>
set -eu

RUN_QEMU=$1
BUDGET_LIB=$2
REAL_CPU_BUDGETS=$3
REAL_IO_BUDGETS=$4
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

fail() {
  echo "FAIL: $*" >&2
  exit 1
}

mkdir "$WORK/bin" "$WORK/out"
# The host's own CPU pressure must not decide the diagnostic: every run reads
# this file, whose counter does not move, unless a test points
# DCFS_PRESSURE_FILE elsewhere.
printf 'some avg10=0.00 avg60=0.00 avg300=0.00 total=0\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=0\n' >"$WORK/quiet-psi"
cat >"$WORK/bin/qemu" <<'E'
#!/bin/sh
if [ "${1:-}" = --version ]; then
	echo "fake qemu 0"
	exit 0
fi
# A run on a loaded host: the host's pressure counter moves while the guest runs.
[ -f "$(dirname "$0")/../psi.after" ] && cp "$(dirname "$0")/../psi.after" "$(dirname "$0")/../psi"
cat "$(dirname "$0")/../canned"
exit 0
E
for t in mke2fs mkfs-xfs mkfs-btrfs; do
  printf '#!/bin/sh\nexit 0\n' >"$WORK/bin/$t"
done
# A fake taskset (fake_taskset.cc), named by DCFS_TASKSET in run(), records the
# pinning run-qemu.sh asks for and runs the command: what it ASKS for is the
# test, whatever cores the host's scheduler allows (an executor's cpuset may
# be 4-6 and refuse 0,2).
cp "$FAKE_TASKSET" "$WORK/bin/taskset"
export TASKSET_ARGS="$WORK/taskset.args"
chmod +x "$WORK"/bin/*
# kvm stands for /dev/kvm (DCFS_KVM_DEVICE in run()): run-qemu.sh holds a run
# to its budgets only under KVM, which the host of this test need not have.
for f in kernel initrd qboot.rom mke2fs.conf kvm; do
  : >"$WORK/$f"
done

cat >"$WORK/cpu_budgets.txt" <<'EOT'
# a comment
//t:x cpu_us 400000
//t:zero cpu_us 0
//t:both cpu_us 400000
EOT

cat >"$WORK/io_budgets.txt" <<'EOT'
# a comment
//t:io daemon_steps 40
//t:io daemon_transactions 6
//t:io daemon_durable_transactions 3
//t:io daemon_backing_calls 20
//t:io daemon_requests_LOOKUP 12
//t:io reads 50   # a block-level kind: reported, never compared
//t:io dcfs_write_bytes 0
//t:both daemon_steps 50
//t:y daemon_steps 5
EOT

# canned COST-LINE [COST-DAEMON-LINE]: a guest that passed, with the COST line
# given ("" for none) and the daemon's counts line if one is.
canned() {
  {
    echo "TEST first PASS"
    [ -z "$1" ] || echo "$1"
    [ -z "${2:-}" ] || echo "$2"
    echo "MEM total=268435456 min_avail=200000000 peak_used=50000000 peak_shmem=1000000"
    echo "DCFS-TEST-EXIT=0"
  } >"$WORK/canned"
}

# The budget files run() holds a target to: these tests' own, set below, or the
# checked-in ones for the one section that holds the real lines.
CPU_FILE="$WORK/cpu_budgets.txt"
IO_FILE="$WORK/io_budgets.txt"

# run TARGET [ENV=VALUE... [-- run-qemu.sh flags]]: run-qemu.sh --unit on the
# canned log as the target TARGET, budgets given; sets RC.
run() {
  r_target=$1
  shift
  RC=0
  rm -f "$WORK/out/serial.log" "$TASKSET_ARGS"
  env -u DCFS_NOISY -u DCFS_FORCE_TCG -u DCFS_PIN_NON_SMT DCFS_KVM_DEVICE="$WORK/kvm" DCFS_PRESSURE_FILE="$WORK/quiet-psi" DCFS_TASKSET="$WORK/bin/taskset" TEST_TARGET="$r_target" "$@" TEST_TMPDIR="$WORK" TEST_UNDECLARED_OUTPUTS_DIR="$WORK/out" \
    sh "$RUN_QEMU" --unit --qemu "$WORK/bin/qemu" --qboot "$WORK/qboot.rom" \
    --mke2fs "$WORK/bin/mke2fs" --mke2fs-conf "$WORK/mke2fs.conf" \
    --mkfs-xfs "$WORK/bin/mkfs-xfs" --mkfs-btrfs "$WORK/bin/mkfs-btrfs" \
    --budget-lib "$BUDGET_LIB" --cpu-budgets "$CPU_FILE" --io-budgets "$IO_FILE" \
    --cmdline "${CMDLINE:-}" "$WORK/kernel" "$WORK/initrd" >"$WORK/stdout" 2>&1 || RC=$?
}

# CPU time is context even without the load-starved mark; I/O still fits.
# docs/rules/style/{load-agnostic-tests,deciding-measures}.md forbid a CPU gate.
canned "COST cpu_us=99000000" "COST-DAEMON daemon_steps=50"
run //t:both
[ "$RC" -eq 0 ] || fail "CPU context over budget failed with I/O within budget: $(cat "$WORK/stdout")"
grep -q "dcfs CPU 99.000 s (context: budget 0.400 s)" "$WORK/stdout" ||
  fail "CPU context does not include the number and budget: $(cat "$WORK/stdout")"
if grep -q "load-starved" "$WORK/stdout"; then
  fail "the quiet run was marked load-starved"
fi
echo "PASS: CPU far over budget is context on a non-starved run with I/O within budget"

# At budget, at the former tolerance, and one microsecond past it: all context.
for cpu in 400000:0.400 800000:0.800 800001:0.800; do
  canned "COST cpu_us=${cpu%%:*}"
  run //t:x
  [ "$RC" -eq 0 ] || fail "CPU ${cpu%%:*} failed: $(cat "$WORK/stdout")"
  grep -q "dcfs CPU ${cpu#*:} s (context: budget 0.400 s)" "$WORK/stdout" ||
    fail "the CPU report does not name both numbers: $(cat "$WORK/stdout")"
done
echo "PASS: CPU budget and former tolerance boundaries all report context"

# A zero CPU budget is context too, not a requirement that the daemon not run.
canned "COST cpu_us=1"
run //t:zero
[ "$RC" -eq 0 ] || fail "CPU against a zero budget failed"
grep -q "dcfs CPU 0.000 s (context: budget 0.000 s)" "$WORK/stdout" || fail "no zero CPU budget context"
echo "PASS: a zero CPU budget is context"

# A target with no budget line is not gated, and says so.
canned "COST cpu_us=99000000"
run //t:unlisted
[ "$RC" -eq 0 ] || fail "a target without a budget failed: $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: cost: dcfs CPU 99.000 s (context: no line for //t:unlisted in cpu_budgets.txt)" "$WORK/stdout" ||
  fail "no note that the target has no budget: $(cat "$WORK/stdout")"
echo "PASS: a target without a budget line is reported, not gated"

# A target with a budget whose guest printed no COST line fails: the budget
# would otherwise pass without anything having been measured.
canned ""
run //t:x
[ "$RC" -ne 0 ] || fail "a run with a budget and no COST line passed"
grep -q "== RESULT: FAIL (no COST line" "$WORK/stdout" || fail "no FAIL verdict for the missing COST line: $(cat "$WORK/stdout")"
run //t:io
[ "$RC" -ne 0 ] || fail "an I/O-budgeted run with no COST line passed"
grep -q "== RESULT: FAIL (no COST line" "$WORK/stdout" || fail "no missing COST verdict for I/O"
canned ""
run //t:unlisted
[ "$RC" -eq 0 ] || fail "a run with no budget and no COST line failed: $(cat "$WORK/stdout")"
echo "PASS: a missing COST line fails a budgeted target only"

# A COST line that lacks the budgeted count fails too.
canned "COST io_ops=5"
run //t:x
[ "$RC" -ne 0 ] || fail "a COST line without cpu_us passed a CPU budget"
grep -q "//t:x cpu_us: no such count" "$WORK/stdout" || fail "no message for the missing count: $(cat "$WORK/stdout")"
echo "PASS: a COST line without the budgeted count fails"

# CPU context includes the budget on non-plain builds too.
canned "COST cpu_us=9999999"
run //t:x DCFS_NOISY=1; [ "$RC" -eq 0 ] || fail "a noisy run was held to the budget: $(cat "$WORK/stdout")"
grep -q "dcfs CPU 10.000 s (context: budget 0.400 s)" "$WORK/stdout" || fail "no CPU context for the noisy run: $(cat "$WORK/stdout")"
run //t:x DCFS_FORCE_TCG=1; [ "$RC" -eq 0 ] || fail "a TCG run was held to the budget: $(cat "$WORK/stdout")"
grep -q "dcfs CPU 10.000 s (context: budget 0.400 s)" "$WORK/stdout" || fail "no CPU context for the TCG run: $(cat "$WORK/stdout")"
for flagged in "dcfs_sanitizer=asan:asan build" "dcfs_sanitizer=ubsan:ubsan build" "dcfs_cov=/dev/vdz:coverage build"; do
  CMDLINE="${flagged%%:*}"; run //t:x
  [ "$RC" -eq 0 ] || fail "a run with ${flagged%%:*} was held to the budget: $(cat "$WORK/stdout")"
  grep -q "dcfs CPU 10.000 s (context: budget 0.400 s)" "$WORK/stdout" ||
    fail "no CPU context for ${flagged%%:*}: $(cat "$WORK/stdout")"
done
echo "PASS: noisy, TCG and sanitizer runs report their CPU and are not held to the budget"
# Nor is such a run failed for a missing COST line: it is not held at all.
canned ""; CMDLINE="dcfs_sanitizer=asan"; run //t:x; CMDLINE=
[ "$RC" -eq 0 ] || fail "an unheld run failed on a missing COST line"

# The console ends its lines with a carriage return: the last count of the COST
# line and of the COST-DAEMON line has one in the serial log, and must not be
# printed or compared with it.
{
  echo "TEST first PASS"
  printf 'COST cpu_us=400000 %s\r\n' "reads=50 writes=7 sectors_read=400 sectors_written=900 flushes=30 dcfs_reads=752 dcfs_writes=10 dcfs_read_bytes=4096 dcfs_write_bytes=0"
  printf 'COST-DAEMON daemon_steps=40 daemon_transactions=6 daemon_durable_transactions=3 daemon_backing_calls=20 daemon_requests_LOOKUP=12\r\n'
  echo "MEM total=268435456 min_avail=200000000 peak_used=50000000 peak_shmem=1000000"
  echo "DCFS-TEST-EXIT=0"
} >"$WORK/canned"
run //t:io
[ "$RC" -eq 0 ] || fail "a COST line that ends with a carriage return failed: $(cat "$WORK/stdout")"
if grep '^run-qemu.sh: cost:' "$WORK/stdout" | grep -q "$(printf '\r')"; then fail "the carriage return reached the cost line: $(grep '^run-qemu.sh: cost:' "$WORK/stdout" | cat -A)"; fi
grep -q "20 backing calls (within the budgets in io_budgets.txt)" "$WORK/stdout" || fail "the last count of the line is not read: $(cat "$WORK/stdout")"
echo "PASS: the carriage return the console adds to the COST and COST-DAEMON lines is dropped"

# --- I/O (guest/io_budgets.txt): the daemon's own counts are held ---------------
#
# The COST line's block-level counts (reads, writes, sectors, flushes and what
# the daemon's cgroup caused: they move with what the kernel had cached and had
# written back) are reported and held to nothing; the COST-DAEMON line's counts
# (the checked daemon's counters, and the VFS meter's per-file rows) are exact
# ceilings.

BLOCK_OK="reads=50 writes=7 sectors_read=400 sectors_written=900 flushes=30 dcfs_reads=752 dcfs_writes=10 dcfs_read_bytes=4096 dcfs_write_bytes=0"
DAEMON_OK="COST-DAEMON daemon_steps=40 daemon_transactions=6 daemon_durable_transactions=3 daemon_backing_calls=20 daemon_requests_LOOKUP=12"
canned "COST cpu_us=400000 $BLOCK_OK" "$DAEMON_OK"
run //t:io
[ "$RC" -eq 0 ] || fail "a run at its budgets failed: $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: cost: disk I/O (reported, not held) 50 reads, 7 writes, 400 sectors read, 900 sectors written, 30 flushes; dcfs caused 752 reads (4096 bytes), 10 writes (0 bytes)$" "$WORK/stdout" ||
  fail "the cost line does not say the block-level I/O, reported: $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: cost: daemon 40 SQLite steps, 6 transactions (3 durable), 20 backing calls (within the budgets in io_budgets.txt)" "$WORK/stdout" ||
  fail "the cost line does not say what the daemon did and the budget: $(cat "$WORK/stdout")"
echo "PASS: a run at its budgets passes, and says what the daemon did and what the disks saw"

# One over, in each daemon count that has a budget: fails, naming both numbers.
for over in daemon_steps:41 daemon_transactions:7 daemon_durable_transactions:4 daemon_backing_calls:21 daemon_requests_LOOKUP:13; do
  canned "COST cpu_us=400000 $BLOCK_OK" "$(echo "$DAEMON_OK" | sed "s/\(^\| \)${over%%:*}=[0-9]*/\1${over%%:*}=${over#*:}/")"
  run //t:io
  [ "$RC" -ne 0 ] || fail "${over%%:*} one past its budget passed: $(cat "$WORK/stdout")"
  grep -q "== RESULT: FAIL (over its cost budget" "$WORK/stdout" || fail "no FAIL verdict for ${over%%:*}: $(cat "$WORK/stdout")"
  grep -q "^//t:io ${over%%:*}: count rose from [0-9]* to ${over#*:}; raising a budget is a deliberate edit of io_budgets.txt whose commit says why" "$WORK/stdout" ||
    fail "the failure for ${over%%:*} does not name the counts: $(cat "$WORK/stdout")"
done
echo "PASS: a daemon count one past its budget fails, naming both numbers"

# A block-level count far past an old budget for it does not fail: //t:io still
# has `reads 50` and `dcfs_write_bytes 0` lines, and the guest's disks and its
# cgroup's bios counted a hundred times as much. The kinds are reported.
canned "COST cpu_us=400000 reads=5000 writes=700 sectors_read=40000 sectors_written=90000 flushes=3000 dcfs_reads=75200 dcfs_writes=1000 dcfs_read_bytes=409600 dcfs_write_bytes=409600 dcfs_vfs_reads=1 dcfs_vfs_write_bytes=1" "$DAEMON_OK"
run //t:io
[ "$RC" -eq 0 ] || fail "block-level counts past their old budgets failed: $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: cost: disk I/O (reported, not held) 5000 reads, 700 writes" "$WORK/stdout" ||
  fail "the block-level counts are not reported: $(cat "$WORK/stdout")"
echo "PASS: block-level counts are reported and never fail a budget"

# A count with no line in the file is not held (daemon_requests_READ has none).
canned "COST cpu_us=400000 $BLOCK_OK" "$DAEMON_OK daemon_requests_READ=40960000"
run //t:io
[ "$RC" -eq 0 ] || fail "a daemon count without a budget line failed: $(cat "$WORK/stdout")"
echo "PASS: only the kinds that have a line are held"

# CPU is context even when a daemon count fails, and both are reported.
canned "COST cpu_us=800001 $BLOCK_OK" "COST-DAEMON daemon_steps=51"
run //t:both
[ "$RC" -ne 0 ] || fail "a daemon count over budget passed beside CPU context"
grep -q "dcfs CPU 0.800 s (context: budget 0.400 s)" "$WORK/stdout" && grep -q "^//t:both daemon_steps: count rose" "$WORK/stdout" ||
  fail "CPU context and the daemon-count failure are not reported: $(cat "$WORK/stdout")"
if grep -q "^//t:both cpu_us: count rose" "$WORK/stdout"; then fail "CPU comparison still failed"; fi
echo "PASS: CPU context and a daemon-count failure are both reported"

# A guest with no COST-DAEMON line fails a target with daemon budgets: nothing
# was measured.
canned "COST cpu_us=400000 $BLOCK_OK"
run //t:io
[ "$RC" -ne 0 ] || fail "a COST line without daemon counts passed its daemon budgets"
grep -q "//t:io daemon_steps: no such count" "$WORK/stdout" || fail "no message for the missing daemon counts: $(cat "$WORK/stdout")"
echo "PASS: a run without the budgeted daemon counts fails"

# A CPU-only target reports context; a daemon-budget-only target holds just those.
canned "COST cpu_us=400000 reads=999999"
run //t:zero
[ "$RC" -eq 0 ] || fail "//t:zero (a CPU budget of 0, none for I/O) failed 400000 CPU"
grep -q "dcfs CPU 0.400 s (context: budget 0.000 s)" "$WORK/stdout" || fail "no CPU-only context"
canned "COST cpu_us=99999999" "COST-DAEMON daemon_steps=5"
run //t:y
[ "$RC" -eq 0 ] || fail "a target with only a daemon budget was held to CPU: $(cat "$WORK/stdout")"
grep -q "no line for //t:y in cpu_budgets.txt" "$WORK/stdout" || fail "no note that //t:y has no CPU budget: $(cat "$WORK/stdout")"
echo "PASS: CPU-only targets report context and daemon-budget-only targets hold the daemon counts"

# I/O exemptions stay (a noisy kernel, TCG and the sanitizers are not the build
# the counts were measured on).
canned "COST cpu_us=1 reads=99999" "COST-DAEMON daemon_steps=99999"
run //t:io DCFS_NOISY=1
[ "$RC" -eq 0 ] || fail "a noisy run was held to the daemon budgets: $(cat "$WORK/stdout")"
grep -q "daemon 99999 SQLite steps.*not held to the budgets: noisy kernel" "$WORK/stdout" || fail "no reason for the noisy run's daemon counts: $(cat "$WORK/stdout")"
echo "PASS: a noisy run is still exempt from the budgets"

# A target whose budget says the daemon did work, and whose guest counted none,
# did not count; one with no such budget may have none (a test that declares a
# disk and never mounts it).
canned "COST cpu_us=1 reads=0 writes=0 sectors_read=0 sectors_written=0 flushes=0" "COST-DAEMON daemon_steps=0 daemon_transactions=0 daemon_durable_transactions=0 daemon_backing_calls=0 daemon_requests_LOOKUP=0"
run //t:io
[ "$RC" -ne 0 ] || fail "a COST-DAEMON line of zeros for a target that works passed"
grep -q "== RESULT: FAIL (no daemon work counted" "$WORK/stdout" || fail "no FAIL verdict for the uncounted work: $(cat "$WORK/stdout")"
run //t:unlisted
[ "$RC" -eq 0 ] || fail "a COST line of zeros for a target that has no I/O budget failed: $(cat "$WORK/stdout")"
# The harness's own test on a value that is not a number prints `[: Illegal
# number:` (5.19): every end-to-end test would print it, so none may.
if grep -q '\[:' "$WORK/stdout"; then
  fail "run-qemu.sh's own test printed a [: error: $(cat "$WORK/stdout")"
fi
echo "PASS: a target with a daemon_steps budget whose guest counted none fails"

# --- the load-starvation flag (the host's CPU pressure over the run's wall time) ---
#
# A fake clock makes the run last 10 s (its first reading is the start, its
# second the end), and the host's pressure file (DCFS_PRESSURE_FILE:
# /proc/pressure/cpu, or a container's cgroup's cpu.pressure) says the host had
# a task waiting for a CPU for the given microseconds while it ran (the fake
# qemu moves the counter). The fake clock is the pressure probe, and the real
# one answers the rest.
CLOCK_ENV="DCFS_PRESSURE_PROBE=$FAKE_CLOCK FAKE_CLOCK_PROBE=$DCFS_PRESSURE_PROBE FAKE_CLOCK_FILE=$WORK/clock"
pressure_file() { # TOTAL_US: a /proc/pressure/cpu with that total
  printf 'some avg10=0.00 avg60=0.00 avg300=0.00 total=%s\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=0\n' "$1"
}
# run_loaded BEFORE_US AFTER_US [TARGET]: the run lasted 10 s and the counter
# moved so; TARGET (default //t:unlisted) is the target under test.
run_loaded() {
  printf '1000\n1010\n' >"$WORK/clock"
  pressure_file "$1" >"$WORK/psi"
  pressure_file "$2" >"$WORK/psi.after"
  run "${3:-//t:unlisted}" DCFS_PRESSURE_FILE="$WORK/psi" $CLOCK_ENV
  rm -f "$WORK/psi.after"
}

canned "COST cpu_us=1"
run_loaded 5000000 8000000
[ "$RC" -eq 0 ] || fail "a starved run failed (the flag is a diagnostic): $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: time: guest wall 10.0 s, .*host CPU pressure 3.0 s (30% of the wall)" "$WORK/stdout" ||
  fail "the time line does not say the pressure: $(cat "$WORK/stdout")"
grep -q "^run-qemu.sh: load-starved: " "$WORK/stdout" || fail "no load-starved line at 30%: $(cat "$WORK/stdout")"
grep -q "^== RESULT: PASS .*\[load-starved\] ==" "$WORK/stdout" || fail "the verdict does not say load-starved: $(cat "$WORK/stdout")"
echo "PASS: a run that lost 30% of its wall time to a loaded host says so in the time line and the verdict"

# The threshold is 20%: 19% is not starved, 20% is.
run_loaded 0 1900000
grep -q "(19% of the wall)" "$WORK/stdout" || fail "19% not reported: $(cat "$WORK/stdout")"
if grep -q "load-starved" "$WORK/stdout"; then fail "19% was flagged: $(cat "$WORK/stdout")"; fi
run_loaded 0 2000000
grep -q "^== RESULT: PASS .*\[load-starved\] ==" "$WORK/stdout" || fail "20% was not flagged: $(cat "$WORK/stdout")"
echo "PASS: the flag starts at 20% of the wall time"

# The pressure threshold changes only the diagnostic, not CPU context or I/O.
canned "COST cpu_us=800001"
run_loaded 0 3000000 //t:x
[ "$RC" -eq 0 ] || fail "a load-starved run was held to its CPU budget: $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: cost: dcfs CPU 0.800 s (context: budget 0.400 s)" "$WORK/stdout" ||
  fail "the starved run lacks CPU context: $(cat "$WORK/stdout")"
run_loaded 0 1900000 //t:x
[ "$RC" -eq 0 ] || fail "a run below the starvation threshold failed on CPU time"
grep -q "dcfs CPU 0.800 s (context: budget 0.400 s)" "$WORK/stdout" || fail "no CPU context below threshold"
canned "COST cpu_us=400000 $BLOCK_OK" "$(echo "$DAEMON_OK" | sed 's/daemon_steps=40/daemon_steps=42/')"
run_loaded 0 3000000 //t:io
[ "$RC" -ne 0 ] || fail "a load-starved run was not held to its daemon budgets: $(cat "$WORK/stdout")"
grep -q "^//t:io daemon_steps: count rose from 40 to 42" "$WORK/stdout" || fail "the daemon-count failure is not reported: $(cat "$WORK/stdout")"
echo "PASS: CPU is context above and below the pressure threshold; I/O stays held"

canned "COST cpu_us=1"
# A failing run is tagged too, and so is one that has no MEM line (a guest that
# was killed by the time limit says nothing about itself).
printf 'TEST first FAIL (x)\nDCFS-TEST-EXIT=1\n' >"$WORK/canned"
run_loaded 0 9000000
[ "$RC" -ne 0 ] || fail "a failing guest passed"
grep -q "no MEM line" "$WORK/stdout" || fail "the guest without a MEM line was not reported: $(cat "$WORK/stdout")"
grep -q "^== RESULT: FAIL (see .*) \[load-starved\] ==" "$WORK/stdout" || fail "a starved failing run is not tagged: $(cat "$WORK/stdout")"
echo "PASS: a failing run, and one with no MEM line, carries the flag too"

# A host without pressure information has no flag and says so.
canned "COST cpu_us=1"
printf '1000\n1010\n' >"$WORK/clock"
run //t:unlisted DCFS_PRESSURE_FILE="$WORK/no-such-file" $CLOCK_ENV
[ "$RC" -eq 0 ] || fail "a host without pressure information failed the run: $(cat "$WORK/stdout")"
grep -q "host CPU pressure not available" "$WORK/stdout" || fail "no note that the pressure is not available: $(cat "$WORK/stdout")"
if grep -q "load-starved" "$WORK/stdout"; then fail "a run was flagged without pressure information"; fi
echo "PASS: without pressure information there is no flag, and the time line says so"

# --- CPU affinity (non-SMT pinning) -------------------------------------------
#
# Off by default: QEMU runs unpinned unless DCFS_PIN_NON_SMT=1 is set.
canned "COST cpu_us=400000"
run //t:x
[ "$RC" -eq 0 ] || fail "a default unpinned run failed: $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: CPU affinity: unpinned" "$WORK/out/serial.log" ||
  fail "default run not logged as unpinned: $(cat "$WORK/out/serial.log")"

# DCFS_PIN_NON_SMT=0 is unpinned.
run //t:x DCFS_PIN_NON_SMT=0
[ "$RC" -eq 0 ] || fail "an unpinned run with DCFS_PIN_NON_SMT=0 failed: $(cat "$WORK/stdout")"
grep -q "run-qemu.sh: CPU affinity: unpinned" "$WORK/out/serial.log" ||
  fail "affinity not logged as unpinned with DCFS_PIN_NON_SMT=0: $(cat "$WORK/out/serial.log")"
# DCFS_PIN_NON_SMT=1 pins QEMU to one logical CPU per physical core.
run //t:x DCFS_PIN_NON_SMT=1
[ "$RC" -eq 0 ] || fail "a pinned run failed: $(cat "$WORK/stdout")"
cores=$(sed -n 's/^.* cores (\(.*\))$/\1/p' "$WORK/out/serial.log")
[ "$(cat "$TASKSET_ARGS")" = "-c $cores" ] ||
  fail "taskset was asked for '$(cat "$TASKSET_ARGS")', the log names '$cores'"

# Synthetic sysfs parsing with DCFS_PIN_NON_SMT=1: thread siblings 0-1 and 2-3 yield 0,2.
for i in 0 1 2 3; do
  d="$WORK/fake_cpu/cpu$i/topology"
  mkdir -p "$d"
  printf '%s-%s\n' $((i / 2 * 2)) $((i / 2 * 2 + 1)) >"$d/thread_siblings_list"
done
run //t:x DCFS_PIN_NON_SMT=1 DCFS_CPU_SYSFS="$WORK/fake_cpu"
[ "$RC" -eq 0 ] || fail "a synthetic sysfs run failed: $(cat "$WORK/stdout")"
[ "$(cat "$TASKSET_ARGS")" = "-c 0,2" ] ||
  fail "taskset was asked for '$(cat "$TASKSET_ARGS")', not '-c 0,2'"
echo "PASS: non-SMT pinning is off by default, enabled by DCFS_PIN_NON_SMT=1"

# The checked-in budgets: every line is OP KIND MAX with a number, the kind a
# COST field, and no target twice (a second line would be ignored by the awk
# that reads the first match last).
awk '
	/^#/ || /^$/ { next }
	NF != 3 || $3 !~ /^[0-9]+$/ { print FILENAME ":" FNR ": not OP KIND MAX: " $0; bad = 1 }
	$2 != "cpu_us" { print FILENAME ":" FNR ": " $2 " is not cpu_us"; bad = 1 }
	($1 SUBSEP $2) in seen { print FILENAME ":" FNR ": " $1 " " $2 " twice"; bad = 1 }
	{ seen[$1 SUBSEP $2] = 1 }
	END { exit bad }' "$REAL_CPU_BUDGETS" || fail "cpu_budgets.txt is malformed"
echo "PASS: the checked-in CPU budgets are well formed"
awk '
	/^#/ || /^$/ { next }
	NF < 3 || $3 !~ /^[0-9]+$/ { print FILENAME ":" FNR ": not OP KIND MAX: " $0; bad = 1 }
	$2 !~ /^(daemon_steps|daemon_transactions|daemon_durable_transactions|daemon_backing_calls|daemon_requests_[A-Z_]+|daemon_vfs_(read|write)_(calls|bytes)\.[^ ]+)$/ { print FILENAME ":" FNR ": " $2 " is not a daemon count (the block-level kinds are reported, never budgeted)"; bad = 1 }
	$2 ~ /^daemon_requests_(BATCH_)?FORGET$/ { print FILENAME ":" FNR ": " $2 " is the kernel'"'"'s grouping, not the daemon'"'"'s work"; bad = 1 }
	($1 SUBSEP $2) in seen { print FILENAME ":" FNR ": " $1 " " $2 " twice"; bad = 1 }
	{ seen[$1 SUBSEP $2] = 1 }
	END { exit bad }' "$REAL_IO_BUDGETS" || fail "io_budgets.txt is malformed"
echo "PASS: the checked-in I/O budgets are well formed"
echo "PASS: all checks passed"
