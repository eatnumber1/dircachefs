# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Backing-syscall traces of one operation (step 26.3), for the guest scripts
# that compare them with goldens (guest/syscall_traces.sh). Sourced after
# lib.sh; strace_reduce, strace_backing, strace_counts and strace_compare
# are plain functions of their input, so //test/qemu:strace_lib_test runs
# them on the host over canned strace output.
#
# Observe reality, not dcfs's own accounting (russ): strace is attached to
# the running daemon, the operation runs, and the daemon's syscalls are
# reduced to one line each:
#
#     name(kind)            or     name(kind) !ERRNO   when it failed
#
# where kind says where the syscall's path (the quoted path, else the fd
# strace -y decorates) lies:
#
#     backing   under the source directory ($SRC), or "/": strace -y cannot
#               name a descriptor of an object opened by handle
#               (open_by_handle_at gives a disconnected dentry, which
#               /proc/self/fd shows as "/"), and dcfs never opens "/"
#     cache     under the cache database's directory
#     procfd    /proc/<pid>/fd/N or /proc/self/fd/N: how dcfs reaches a
#               backing object through a descriptor, so a backing call
#     proc      other /proc
#     fuse      /dev/fuse
#     log       write to descriptor 2: the daemon's own log (--v=2 makes it
#               log every SQLite statement, which strace_op counts)
#     other     anything else: a finding, goldens never contain one
#     sanitizer under DCFS_SANITIZER=ubsan only: the one sequence UBSan's
#               vptr check makes the first time it sees a (static type,
#               dynamic type) pair, a probe that the vtable prefix is
#               readable (compiler-rt's IsAccessibleMemoryRange): pipe2,
#               fcntl F_GETFL, fcntl F_SETFL O_NONBLOCK, write of 16 bytes,
#               close, close, all on that pipe. Only that exact sequence,
#               only under UBSan; any other pipe use stays "other", and
#               goldens never contain "sanitizer" (strace_backing leaves it
#               out); strace_counts counts it.
#
# The golden holds the backing, procfd and other lines in strace's order
# (one thread, so the order of completion). The per-kind counts of the whole
# trace (strace_counts) are what step 26.4 ratchets.

# The syscalls whose first argument is a descriptor and that name no path.
STRACE_FD_ONLY='poll|read|write|readv|writev|pread64|pwrite64|close|fsync|fdatasync|fstat|fstatfs|ioctl|getdents64|getdents|copy_file_range|fallocate|ftruncate|fchmod|fchown|flistxattr|fgetxattr|fsetxattr|fremovexattr|lseek|syncfs|fcntl|flock|sendfile|splice|fadvise64|readahead|dup|dup2|dup3|mmap|msync'

# What strace traces: path syscalls, descriptor syscalls, the fstat family,
# and the calls that are not covered by those classes.
STRACE_TRACE='%file,%desc,%fstat,%fstatfs,ioctl,getdents64,copy_file_range,fallocate,fsync,fdatasync,syncfs'

# strace_reduce SRC CACHEDIR: strace -f -y -qq output on stdin; one
# name(kind)[ !ERRNO] line per syscall on stdout, every kind.
# $DCFS_SANITIZER (the guest's init sets it from the kernel command line; ""
# for a plain build) turns on the "sanitizer" kind when it is "ubsan".
strace_reduce() {
  awk -v src="$1" -v cache="$2" -v san="${DCFS_SANITIZER:-}" -v fdonly="^($STRACE_FD_ONLY)\$" '
	function under(p, dir) {
		return p == dir || substr(p, 1, length(dir) + 1) == dir "/"
	}
	function classify(p) {
		if (under(p, src)) return "backing"
		if (p == "/") return "backing"
		if (under(p, cache)) return "cache"
		if (p ~ /^\/proc\/(self|[0-9]+)\/fd(\/|$)/) return "procfd"
		if (p ~ /^\/proc(\/|$)/) return "proc"
		if (p == "/dev/fuse") return "fuse"
		return "other"
	}
	# The UBSan vptr probe (see the header): a state machine that holds the
	# lines of a probe in progress and prints them as "sanitizer" when the
	# sequence completes exactly, as their own kind (other) otherwise.
	function probe_step(name, line, err,    head) {
		if (stage == 0) {
			if (name == "pipe2" && err == "" &&
			    match(line, /^pipe2\(\[[0-9]+<pipe:\[[0-9]+\]>, [0-9]+<pipe:\[[0-9]+\]>\], 0\) += 0$/)) {
				head = line
				sub(/^pipe2\(\[/, "", head)
				pr = head; sub(/<.*/, "", pr)
				sub(/^[0-9]+<pipe:\[[0-9]+\]>, /, "", head)
				pw = head; sub(/<.*/, "", pw)
				stage = 1
				return 1
			}
			return 0
		}
		if (err != "") return 0
		if (stage == 1 && name == "fcntl" && index(line, "fcntl(" pw "<pipe:[") == 1 && line ~ /, F_GETFL\) +=/) { stage = 2; return 1 }
		if (stage == 2 && name == "fcntl" && index(line, "fcntl(" pw "<pipe:[") == 1 && line ~ /, F_SETFL, O_WRONLY\|O_NONBLOCK\) += 0$/) { stage = 3; return 1 }
		if (stage == 3 && name == "write" && index(line, "write(" pw "<pipe:[") == 1 && line ~ /, 16\) += 16$/) { stage = 4; return 1 }
		if (stage == 4 && name == "close" && index(line, "close(" pr "<pipe:[") == 1 && line ~ /\) += 0$/) { stage = 5; return 1 }
		if (stage == 5 && name == "close" && index(line, "close(" pw "<pipe:[") == 1 && line ~ /\) += 0$/) { stage = 6; return 1 }
		return 0
	}
	function emit(name, line, kind, err) {
		out = name "(" kind ")" err
		if (san == "ubsan") {
			if (probe_step(name, line, err)) {
				held[++nheld] = out
				heldsan[nheld] = name "(sanitizer)"
				if (stage == 6) {
					for (i = 1; i <= nheld; i++) print heldsan[i]
					nheld = 0
					stage = 0
				}
				return
			}
			# Not the next line of a probe: what was held was no probe.
			if (nheld > 0) {
				for (i = 1; i <= nheld; i++) print held[i]
				nheld = 0
				stage = 0
				# The line itself may start another.
				if (probe_step(name, line, err)) {
					held[++nheld] = out
					heldsan[nheld] = name "(sanitizer)"
					return
				}
			}
		}
		print out
	}
	END {
		for (i = 1; i <= nheld; i++) print held[i]
	}
	{
		line = $0
		sub(/^\[pid +[0-9]+\] /, "", line)
		sub(/^[0-9]+ +/, "", line)
		if (match(line, /^[a-z_0-9]+\(/) == 0) next
		name = substr(line, 1, RLENGTH - 1)
		# The first argument, if it is a decorated descriptor (not
		# AT_FDCWD, whose decoration is the working directory).
		fdpath = ""
		if (match(line, /^[a-z_0-9]+\([0-9]+<[^>]*>/)) {
			head = substr(line, 1, RLENGTH)
			fdpath = substr(head, index(head, "<") + 1)
			fdpath = substr(fdpath, 1, length(fdpath) - 1)
		} else if (match(line, /^poll\(\[\{fd=[0-9]+<[^>]*>/)) {
			# poll of one descriptor (the drain of /dev/fuse at an interruption point).
			head = substr(line, 1, RLENGTH)
			fdpath = substr(head, index(head, "<") + 1)
			fdpath = substr(fdpath, 1, length(fdpath) - 1)
		}
		# Anonymous memory (the allocator, sanitizer shadow memory) is no file.
		if (name == "mmap" && fdpath == "") next
		quoted = ""
		if (match(line, /"([^"\\]|\\.)*"/))
			quoted = substr(line, RSTART + 1, RLENGTH - 2)
		path = ""
		if (name ~ fdonly) {
			path = fdpath
		} else if (substr(quoted, 1, 1) == "/") {
			path = quoted
		} else {
			path = fdpath
		}
		kind = (path == "") ? "other" : classify(path)
		if (name ~ /^(write|writev)$/ && line ~ /^[a-z_0-9]+\(2</) kind = "log"
		err = ""
		if (match(line, / = -1 E[A-Z0-9]+/)) {
			err = substr(line, RSTART + 6, RLENGTH - 6)
			err = " !" err
		}
		emit(name, line, kind, err)
	}'
}

# strace_backing: strace_reduce output on stdin; the lines of the golden.
strace_backing() {
  grep -E '^[a-z_0-9]+\((backing|procfd|other)\)'
}

# strace_counts: strace_reduce output on stdin; "kind count" per kind, in a
# fixed order (zero counts included), then "sync N": the fsync, fdatasync and
# syncfs calls of any kind. These are what step 26.4 ratchets.
strace_counts() {
  awk '
	{
		k = $1; sub(/^[^(]*\(/, "", k); sub(/\).*/, "", k); n[k]++
		if ($1 ~ /^(fsync|fdatasync|syncfs)\(/) sync++
	}
	END {
		split("backing procfd other cache proc fuse log sanitizer", kinds, " ")
		for (i = 1; i <= 8; i++) print kinds[i], n[kinds[i]] + 0
		print "sync", sync + 0
	}'
}

# strace_compare GOLDEN ACTUAL: 0 when identical; else prints the unified
# diff (golden first) and returns 1.
strace_compare() {
  if command diff -u "$1" "$2" >/tmp/strace-compare.diff 2>&1; then
    rm -f /tmp/strace-compare.diff
    return 0
  fi
  cat /tmp/strace-compare.diff
  rm -f /tmp/strace-compare.diff
  return 1
}

STRACE_DIR=/tmp/strace

# counter_value NAME: the testonly daemon's cost counter NAME ("steps":
# every SQLite statement step; "transactions": the outermost transactions;
# "request.LOOKUP", ...) as it last wrote it to $STRACE_COUNTERS (its
# $DCFS_COUNTERS_FILE: dcfs/testonly/cost_counter.h, step 26.4b); 0 if it
# has none.
counter_value() {
  awk -v k="$1" '$1 == k { v = $2 } END { print v + 0 }' "$STRACE_COUNTERS" 2>/dev/null || echo 0
}

# strace_op NAME COMMAND...: with the daemon (DAEMON_PID, SRC and DB set)
# quiesced, attaches strace to it, runs COMMAND, waits for the daemon to go
# idle again, detaches, and writes $STRACE_DIR/NAME.{raw,all,trace,counts}.
# Returns COMMAND's exit status (1 if strace never attached). The command's
# own output goes to $STRACE_DIR/NAME.out.
strace_op() {
  so_name=$1
  shift
  mkdir -p "$STRACE_DIR"
  quiesce_daemon "$DAEMON_PID"
  rm -f "$STRACE_DIR/$so_name.raw"
  if [ -n "${STRACE_COUNTERS:-}" ]; then
    so_stmts=$(counter_value steps)
    so_txns=$(counter_value transactions)
  fi
  strace -f -y -qq -e "trace=$STRACE_TRACE" -o "$STRACE_DIR/$so_name.raw" \
    -p "$DAEMON_PID" 2>"$STRACE_DIR/$so_name.err" &
  so_pid=$!
  so_n=0
  while [ "$so_n" -lt 100 ]; do
    so_tracer=$(awk '/^TracerPid:/ {print $2}' "/proc/$DAEMON_PID/status")
    [ "$so_tracer" = "$so_pid" ] && break
    sleep 0.1
    so_n=$((so_n + 1))
  done
  if [ "$so_tracer" != "$so_pid" ]; then
    kill "$so_pid" 2>/dev/null || true
    wait "$so_pid" 2>/dev/null || true
    echo "strace_op $so_name: strace did not attach: $(cat "$STRACE_DIR/$so_name.err")"
    return 1
  fi
  if "$@" >"$STRACE_DIR/$so_name.out" 2>&1; then
    so_rc=0
  else
    so_rc=$?
  fi
  quiesce_daemon "$DAEMON_PID"
  kill -TERM "$so_pid" 2>/dev/null || true
  wait "$so_pid" 2>/dev/null || true
  strace_reduce "$SRC" "$(dirname "$DB")" <"$STRACE_DIR/$so_name.raw" >"$STRACE_DIR/$so_name.all"
  strace_backing <"$STRACE_DIR/$so_name.all" >"$STRACE_DIR/$so_name.trace"
  strace_counts <"$STRACE_DIR/$so_name.all" >"$STRACE_DIR/$so_name.counts"
  if [ -n "${STRACE_COUNTERS:-}" ]; then
    echo "sql_stmts $(($(counter_value steps) - so_stmts))" >>"$STRACE_DIR/$so_name.counts"
    echo "sql_txns $(($(counter_value transactions) - so_txns))" >>"$STRACE_DIR/$so_name.counts"
  fi
  return "$so_rc"
}

# strace_golden CHECK NAME: compares NAME's reduced trace with the golden on
# stdin (a heredoc; empty for "no backing syscall"); reports TEST CHECK PASS,
# or FAIL with the diff and the counts.
strace_golden() {
  sg_check=$1
  sg_name=$2
  cat >"$STRACE_DIR/$sg_name.golden"
  if sg_diff=$(strace_compare "$STRACE_DIR/$sg_name.golden" "$STRACE_DIR/$sg_name.trace"); then
    pass "$sg_check"
  else
    fail "$sg_check" "backing syscalls differ from the golden (- golden, + observed); counts: $(tr '\n' ' ' <"$STRACE_DIR/$sg_name.counts")"
    echo "$sg_diff"
    echo "--- full trace of $sg_name ---"
    cat "$STRACE_DIR/$sg_name.all"
    echo "--- strace output of $sg_name ---"
    cat "$STRACE_DIR/$sg_name.raw"
  fi
}

# --- budgets (step 26.4) -----------------------------------------------------
#
# guest/syscall_budgets.txt: one "OP KIND MAX" per line (# comments), OP a
# strace_op name and KIND a line of its .counts (backing, procfd, sync,
# sql_stmts, sql_txns). A count above its budget fails; below it passes
# (lowering a budget is an edit too, but nothing fails for an improvement).

# Interim headroom (russ, 2026-10-18: "Count something
# deterministic. But until that's done, add a small headroom right now"): the
# disk-request counts of io_budgets.txt move with writeback and readahead
# timing, so with the host's load (CI counted 753 for a budget of 752). Those
# kinds may exceed their budget by this percentage, rounded up, and by at
# least 1; flushes, the byte counts and every other count stay exact. It is
# removed when the I/O budgets move to the VFS meter's counts.
COST_DISK_COUNT_HEADROOM_PCT=2
COST_DISK_COUNT_HEADROOM_KINDS="reads writes sectors_read sectors_written dcfs_reads dcfs_writes"

# strace_budget_compare BUDGETS COUNTS OP [NAME [TOLERANCE]]: 0 when every
# budgeted count of OP in the COUNTS file is within its budget; else prints one
# line per violation and returns 1. An OP with no budget line, or a budgeted
# kind the counts lack, is a violation. NAME is the budgets file's name in the
# message (syscall_budgets.txt by default). TOLERANCE (step 26.17; 0 by
# default, an exact count) is the percentage of a budget a count may exceed it
# by: CPU time is deterministic to a few percent, not exact. The kinds in
# COST_DISK_COUNT_HEADROOM_KINDS also get the headroom above.
strace_budget_compare() {
  awk -v op="$3" -v file="${4:-syscall_budgets.txt}" -v tol="${5:-0}" \
    -v hp="$COST_DISK_COUNT_HEADROOM_PCT" \
    -v hk="$COST_DISK_COUNT_HEADROOM_KINDS" '
  FNR == NR {
    if ($1 == op && $1 !~ /^#/) { want[$2] = $3; n++ }
    next
  }
  { got[$1] = $2 }
  END {
    bad = 0
    nh = split(hk, hkinds, " ")
    for (i = 1; i <= nh; i++) headroom[hkinds[i]] = 1
    if (n == 0) {
      print op ": no budget line in the budgets file"
      exit 1
    }
    for (k in want) {
      if (!(k in got)) {
        print op " " k ": no such count in this trace"
        bad = 1
        continue
      }
      slack = 0
      if (k in headroom) {
        slack = int((want[k] * hp + 99) / 100)
        if (slack < 1) slack = 1
      }
      if (got[k] * 100 > want[k] * (100 + tol) + slack * 100) {
        past = (tol > 0) ? ", past the " tol "% tolerance" : ""
        if (k in headroom) past = past ", past the " hp "% headroom (at least 1)"
        print op " " k ": count rose from " want[k] " to " got[k] past "; raising a budget is a deliberate edit of " file " whose commit says why"
        bad = 1
      }
    }
    exit bad
  }' "$1" "$2"
}

# --- CPU budgets --------------------------------------------------------------
#
# guest/cpu_budgets.txt has the same format (OP cpu_us MAX) for a whole test (OP
# its Bazel label). run-qemu.sh prints the guest's CPU time beside it as context
# and never compares the two (docs/rules/style/load-agnostic-tests.md,
# docs/rules/style/deciding-measures.md). CPU time is not a count: on a quiet
# host the same test's daemon CPU varies by 2% (a test of seconds) to 18% (50
# ms), but when other guests share the host's cores (the hyperthreads of the
# same core slow each other down) the same work takes up to 1.7 times the CPU:
# wall time and CPU time stretch together, and only the counts (which have no
# tolerance) hold. The tolerance, a doubling, now only sizes the hang guard
# below (test/qemu/README.md, "Budgets in three parts", has the measurements).
COST_CPU_TOLERANCE_PCT=100

# Wall time is left as the hang guard: a test's `timeout` (and the allowance
# run-qemu.sh gives the guest from it) must be long enough for the work its
# budgets allow, on a host that is slow and shared. The allowance a target
# needs is COST_WALL_FACTOR times the CPU its budget allows (with the tolerance)
# plus every read and write its I/O budgets allow at COST_IO_LATENCY_MS plus
# every flush at COST_FLUSH_LATENCY_MS: 2 ms is a busy disk's average request, 20
# ms a flush on one that is also writing for someone else; the factor is the
# most wall time stretched against CPU time in the measurements (2.6 times for
# fault_ace_b_test with 8 busy loops beside it), rounded up to 3.
COST_IO_LATENCY_MS=2
COST_FLUSH_LATENCY_MS=20
COST_WALL_FACTOR=3

# cost_wall_allowance CPU_BUDGETS IO_BUDGETS TARGET: that many whole seconds
# (rounded up; 0 for a target with no budget lines).
cost_wall_allowance() {
  awk -v t="$3" -v tol="$COST_CPU_TOLERANCE_PCT" -v io="$COST_IO_LATENCY_MS" -v fl="$COST_FLUSH_LATENCY_MS" -v factor="$COST_WALL_FACTOR" '
		$1 != t { next }
		$2 == "cpu_us" { ms += $3 / 1000 * (100 + tol) / 100 }
		$2 == "reads" || $2 == "writes" { ms += $3 * io }
		$2 == "flushes" { ms += $3 * fl }
		END { s = ms * factor / 1000; printf "%d\n", (s == int(s)) ? s : int(s) + 1 }' "$1" "$2"
}

# budget_unheld_reason CMDLINE: why a run with this kernel command line is not
# held to the I/O budgets nor asked for a COST line (empty if it is). The
# budgets are for the plain build on KVM and the quiet kernel; the others count
# differently (the noisy run's spontaneous writeback changes the I/O counts;
# TCG, a sanitizer or the coverage counters change the timing). run-qemu.sh
# passes the line it boots with, a guest script its /proc/cmdline.
budget_unheld_reason() {
  case " $1 " in
  *" dcfs_accel=tcg "*) echo "TCG" ;;
  *" dcfs_noisy=1 "*) echo "noisy kernel" ;;
  *" dcfs_sanitizer=asan "*) echo "asan build" ;;
  *" dcfs_sanitizer=ubsan "*) echo "ubsan build" ;;
  *" dcfs_cov="*) echo "coverage build" ;;
  esac
}

# strace_budget CHECK NAME: the budget check of NAME's counts, reported as
# TEST CHECK PASS/FAIL. The budgets file is $STRACE_BUDGETS.
strace_budget() {
  echo "  counts $2: $(tr '\n' ' ' <"$STRACE_DIR/$2.counts")"
  if sb_out=$(strace_budget_compare "$STRACE_BUDGETS" "$STRACE_DIR/$2.counts" "$2"); then
    pass "$1"
  else
    fail "$1" "$sb_out"
  fi
}
