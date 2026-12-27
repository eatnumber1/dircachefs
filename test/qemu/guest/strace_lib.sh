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
#               /proc/self/fd shows as "/"), and dcfs never opens "/". Also
#               any other descriptor whose path is absolute and not the
#               cache's, /proc's or /dev's: dcfs reads SOURCE through a
#               clone of its mount, which no mount table reaches, so
#               /proc/self/fd shows its objects from the clone's root
#               (fs/d_path.c:__prepend_path, Linux v6.18)
#     cache     under the cache database's directory
#     procfd    /proc/<pid>/fd/N or /proc/self/fd/N: how dcfs reaches a
#               backing object through a descriptor, so a backing call
#     proc      other /proc
#     fuse      /dev/fuse
#     diskstat  a read of /sys/devices/.../stat, a disk's I/O counters, by
#               which dcfs knows whether the disks were used (dcfs/
#               disk_counters.h): from memory, never from a disk. How many
#               depends on the time that passes, so neither the goldens nor
#               strace_counts have it; //dcfs:spinup_monitor_test holds when dcfs looks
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
STRACE_FD_ONLY='poll|read|write|readv|writev|pread64|pwrite64|pwritev2|close|fsync|fdatasync|fstat|fstatfs|ioctl|getdents64|getdents|copy_file_range|fallocate|ftruncate|fchmod|fchown|flistxattr|fgetxattr|fsetxattr|fremovexattr|lseek|syncfs|fcntl|flock|sendfile|splice|fadvise64|readahead|dup|dup2|dup3|mmap|msync'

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
		quoted = match(line, /"([^"\\]|\\.)*"/) ? \
			substr(line, RSTART + 1, RLENGTH - 2) : ""
		# A descriptor of the clone shows a path from its root (see the header).
		if (name !~ fdonly && substr(quoted, 1, 1) == "/")
			kind = classify(quoted)
		else if (fdpath ~ /^\// && fdpath !~ /^\/(proc|dev)(\/|$)/ &&
		    !under(fdpath, cache))
			kind = "backing"
		else
			kind = (fdpath == "") ? "other" : classify(fdpath)
		if (name ~ /^(write|writev)$/ && line ~ /^[a-z_0-9]+\(2</) kind = "log"
		if (name fdpath ~ /^pread64\/sys\/devices\/.*\/stat$/) kind = "diskstat"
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

# strace_op NAME COMMAND...: with the daemon (DAEMON_PID, SRC, DB and
# STRACE_COUNTERS set)
# at rest, attaches strace to it, runs COMMAND, waits for the daemon to settle
# (handles released, STRACE_NODES lookups), detaches, and writes
# $STRACE_DIR/NAME.{raw,all,trace,counts}.
# The counts sql_stmts and sql_txns are the testonly daemon's cost counters
# "steps" (every SQLite statement step) and "transactions" (the outermost
# ones: dcfs/testonly/cost_counter.h, step 26.4b); a file without them ends the
# script. Returns COMMAND's exit status (1 if strace never attached). The command's
# own output goes to $STRACE_DIR/NAME.out.
strace_op() {
  so_name=$1
  shift
  mkdir -p "$STRACE_DIR"
  rm -f "$STRACE_DIR/$so_name.raw"
  # Every handle opened before is released: an earlier command's RELEASE
  # must not land in this op's window.
  wait_ok waithandles "$STRACE_COUNTERS" /dev/null -- "$DAEMON_PID"
  cp "$STRACE_COUNTERS" "$STRACE_DIR/$so_name.before"
  so_stmts=$(testutil count "$STRACE_COUNTERS" steps) || exit 1
  so_txns=$(testutil count "$STRACE_COUNTERS" transactions) || exit 1
  strace -f -y -e "trace=$STRACE_TRACE" -o "$STRACE_DIR/$so_name.raw" \
    -p "$DAEMON_PID" 2>"$STRACE_DIR/$so_name.err" &
  so_pid=$!
  # strace says "attached" once every thread is under ptrace, and exits
  # without saying it when it cannot attach.
  if ! testutil waitline "$STRACE_DIR/$so_name.err" attached "$so_pid"; then
    kill "$so_pid" 2>/dev/null || true; wait "$so_pid" 2>/dev/null || true
    echo "strace_op $so_name: strace did not attach: $(cat "$STRACE_DIR/$so_name.err")"
    return 1
  fi
  if "$@" >"$STRACE_DIR/$so_name.out" 2>&1; then
    so_rc=0
  else
    so_rc=$?
  fi
  # The RELEASEs of the handles COMMAND opened come after its closes, and
  # the FORGETs of a drop_caches or an unlink after them: STRACE_NODES, when
  # set, is the dcfs inodes the daemon holds a lookup for once they land.
  wait_ok waithandles "$STRACE_COUNTERS" "$STRACE_DIR/$so_name.before" \
    ${STRACE_NODES:+"$STRACE_NODES"} -- "$DAEMON_PID"
  kill -TERM "$so_pid" 2>/dev/null || true
  wait "$so_pid" 2>/dev/null || true
  strace_reduce "$SRC" "$(dirname "$DB")" <"$STRACE_DIR/$so_name.raw" >"$STRACE_DIR/$so_name.all"
  strace_backing <"$STRACE_DIR/$so_name.all" >"$STRACE_DIR/$so_name.trace"
  strace_counts <"$STRACE_DIR/$so_name.all" >"$STRACE_DIR/$so_name.counts"
  so_stmts_end=$(testutil count "$STRACE_COUNTERS" steps) || exit 1
  so_txns_end=$(testutil count "$STRACE_COUNTERS" transactions) || exit 1
  printf 'sql_stmts %d\nsql_txns %d\n' $((so_stmts_end - so_stmts)) \
    $((so_txns_end - so_txns)) >>"$STRACE_DIR/$so_name.counts"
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

# strace_budget_compare BUDGETS COUNTS OP [NAME [TOLERANCE]]: 0 when every
# budgeted count of OP in the COUNTS file is within its budget; else prints one
# line per violation and returns 1. An OP with no budget line, or a budgeted
# kind the counts lack, is a violation. NAME is the budgets file's name in the
# message (syscall_budgets.txt by default). TOLERANCE (step 26.17; 0 by
# default, an exact count) is the percentage of a budget a count may exceed it
# by: CPU time is deterministic to a few percent, not exact.
# Plain build only (russ, 2026-12-20): under DCFS_SANITIZER or
# DCFS_COVERAGE (guest/init) it returns 0 without comparing.
strace_budget_compare() {
  awk -v op="$3" -v file="${4:-syscall_budgets.txt}" -v tol="${5:-0}" '
  FNR == NR {
    if ($1 == op && $1 !~ /^#/) { want[$2] = $3; n++ }
    next
  }
  { got[$1] = $2 }
  END {
    bad = 0; if (ENVIRON["DCFS_SANITIZER"] ENVIRON["DCFS_COVERAGE"]) exit 0
    if (n == 0) {
      print op ": no budget line in the budgets file"
      exit 1
    }
    for (k in want) {
      if (!(k in got) || got[k] !~ /^[0-9]+$/) {
        shown = (k in got) ? " " got[k] : ""
        print op " " k ": no such count (not measured)" shown
        bad = 1; continue
      }
      if (got[k] * 100 > want[k] * (100 + tol)) {
        past = (tol > 0) ? ", past the " tol "% tolerance" : ""
        print op " " k ": count rose from " want[k] " to " got[k] past "; raising a budget is a deliberate edit of " file " whose commit says why"
        bad = 1
      }
    }
    exit bad
  }' "$1" "$2"
}

# --- CPU time -----------------------------------------------------------------
#
# run-qemu.sh prints the guest's CPU time and holds it to nothing
# (docs/rules/style/load-agnostic-tests.md,
# docs/rules/style/deciding-measures.md). CPU time is not a count: on a quiet
# host the same test's daemon CPU varies by 2% (a test of seconds) to 18% (50
# ms), but when other guests share the host's cores (the hyperthreads of the
# same core slow each other down) the same work takes up to 1.7 times the CPU:
# wall time and CPU time stretch together, and only the counts (which have no
# tolerance) hold (test/qemu/README.md, "Budgets in three parts", has the
# measurements).

# strace_budget CHECK NAME [OP]: the budget check of NAME's counts, reported as
# TEST CHECK PASS/FAIL, against the rows of OP (NAME by default) of the
# budgets file, $STRACE_BUDGETS.
strace_budget() {
  echo "  counts $2: $(tr '\n' ' ' <"$STRACE_DIR/$2.counts")"
  # The daemon's request counters that moved since strace_op's .before
  # reading name the requests a count rose by.
  echo "  requests $2: $(command diff "$STRACE_DIR/$2.before" \
    "$STRACE_COUNTERS" | grep -o 'request[.][A-Z_]*' | tr '\n' ' ')"
  sb_out=$(strace_budget_compare "$STRACE_BUDGETS" \
    "$STRACE_DIR/$2.counts" "${3:-$2}") && pass "$1" || fail "$1" "$sb_out"
}
