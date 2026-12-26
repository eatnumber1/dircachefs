# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The fsstress/fsx test's checks (step 11.2b), sourced by guest/stress.sh
# after lib.sh and by test/qemu/stress_checks_test.sh on the host, which feeds
# them trees and logs it has damaged on purpose to prove they reject.
#
# TESTUTIL names tools/base/testutil (default /bin/testutil).

# stress_digest DIR: what the comparison covers, as lines of text: testutil's
# names-dump (every name, sorted, with its type, mode, link count, owner,
# size, symlink target, device numbers and xattrs, in hex), every object's
# mtime and ctime (seconds), and the md5 of every regular file's whole
# contents (reading changes only atime).
#
# What it leaves out: the names that dcfs hides in an NFS source, which names-
# dump would show if dcfs did; atime; directory sizes; st_blocks; inode
# numbers and generations; the records of names that are absent (an absent
# name shows only through a listing that lacks it, and through ENOENT on
# lookups the run made itself); extended attributes of a file nobody listed
# (it lists every name's).
stress_digest() {
	"${TESTUTIL:-/bin/testutil}" names-dump "$1" meta
	# One stat and one md5sum per batch of names, not per name: a fork and an
	# exec cost several milliseconds in an emulated guest, and a run's tree
	# has thousands of names. NUL separators take a name with a newline
	# whole.
	(cd "$1" && find . ! -name '.dcfs-removed-*' -print0 | sort -z |
		xargs -0 -r stat -c '%n mtime=%Y ctime=%Z') || echo "stat walk failed: $?"
	(cd "$1" && find . -type f ! -name '.dcfs-removed-*' -print0 | sort -z |
		xargs -0 -r md5sum) || echo "md5 walk failed: $?"
}

# stress_same_tree NAME A B: the check NAME passes if the trees A (seen
# through dcfs) and B (the backing filesystem's own) digest the same
# (stress_digest), and fails, showing the first differences, if not. An empty
# tree fails too: a run that made nothing proves nothing.
stress_same_tree() {
	# The two trees digest at once, on a vCPU each: reading a tree and
	# hashing its files (488 MiB at the end of a random run, 24 s of an
	# emulated guest's time) is nearly all of a comparison.
	stress_digest "$2" >"${TMPDIR:-/tmp}/stress-a.txt" &
	sst_pid=$!
	stress_digest "$3" >"${TMPDIR:-/tmp}/stress-b.txt"
	wait "$sst_pid"
	sst_a=$(cat "${TMPDIR:-/tmp}/stress-a.txt")
	sst_b=$(cat "${TMPDIR:-/tmp}/stress-b.txt")
	if [ -z "$sst_a" ] || [ "$(printf '%s\n' "$sst_a" | wc -l)" -lt 3 ]; then
		fail "$1" "$2 is empty: the run made nothing to compare"
	elif [ "$sst_a" = "$sst_b" ]; then
		pass "$1"
	else
		fail "$1" "$2 differs from $3 (first differences below)"
		command diff "${TMPDIR:-/tmp}/stress-a.txt" "${TMPDIR:-/tmp}/stress-b.txt" | head -20
	fi
}

# fsx_verdict NAME LOG OPS: the check NAME passes if fsx's log LOG says it
# completed all OPS operations ("All OPS operations completed A-OK!"); a
# crash, a "mapped read: BAD DATA" or a short run does not say it.
fsx_verdict() {
	if grep -q "^All $3 operations completed A-OK!\$" "$2"; then
		pass "$1"
	else
		fail "$1" "fsx did not report all $3 operations completed A-OK; its log ends:"
		tail -15 "$2"
	fi
}

# fsx_disabled LOG: the features fsx turned off ("... <feature>, disabling!"
# lines of its output), one per line, sorted: "<feature>".
fsx_disabled() {
	sed -n 's/^.*: \(.*\), disabling!$/\1/p' "$1" | sort -u
}

# fsx_disabled_verdict NAME LOG EXPECTED: the check NAME passes if the set of
# features fsx disabled (fsx_disabled) is exactly the lines of file EXPECTED:
# a feature that stops working shows as a new line, one that starts working
# as a missing one (and the day dcfs supports it, the expectation moves).
fsx_disabled_verdict() {
	fsx_disabled "$2" >"${TMPDIR:-/tmp}/fsx-disabled.txt"
	if command diff "$3" "${TMPDIR:-/tmp}/fsx-disabled.txt" >"${TMPDIR:-/tmp}/fsx-disabled.diff"; then
		pass "$1"
	else
		fail "$1" "the features fsx disabled are not the expected ones (< expected, > actual)"
		cat "${TMPDIR:-/tmp}/fsx-disabled.diff"
	fi
}

# fsstress_results LOG: from fsstress -v's log, one line "OP ERRNO COUNT" per
# operation and errno (0: it succeeded), sorted. The operation lines are
# "<pid>/<opno>: <op> <args> <errno>" (creat: "... <errno> <errno of the
# attribute call>"; some print "error <errno>"; copyrange and splice print
# no number when they succeed; aread, awrite, uring_read and uring_write print
# "(res=<result>)" before a last number that is not the operation's: a
# negative result is minus the errno). Left out: lines that did not run an
# operation ("<op> - no filename", "... add id=", "... del entry:", "... source
# entry:", "<op> - ... zero size"), since the run does not choose them.
fsstress_results() {
	awk '
		$1 !~ /^[0-9]+\/[0-9]+:$/ { next }
		/ - / || /id=[0-9-]+,parent=/ || /entry: id=/ { next }
		{
			op = $2; sub(/\(.*$/, "", op)
			if (match($0, /res=-?[0-9]+/)) e = (e = -substr($0, RSTART+4)) > 0 ? e : 0
			else if ($0 ~ / error [0-9]+$/) e = $NF
			else if (op == "creat" && $(NF - 1) ~ /^-?[0-9]+$/) e = $(NF - 1)
			else if ($NF ~ /^-?[0-9]+$/) e = $NF
			else e = 0
			n[op " " e]++
		}
		END { for (k in n) print k, n[k] }
	' "$1" | sort
}

# fsstress_verdict NAME LOG MIN: the check NAME passes if, in LOG, each of
# creat, mkdir, link, symlink, rename, unlink and write succeeded at least
# MIN times (a run whose operations all fail proves nothing: fsstress itself
# exits 0 whatever the operations returned), each of aread and awrite (libaio)
# and one of uring_read and uring_write (io_uring) succeeded at least once
# (fsstress quietly drops the io_uring operations when io_uring_queue_init
# fails), and nothing failed with EIO (5).
fsstress_verdict() {
	fsstress_results "$2" | awk -v min="$3" '
		{ sub(/^uring_.*/,"uring",$1); if ($2==0) ok[$1]+=$3; if ($2==5) eio+=$3 }
		END {
			split("creat mkdir link symlink rename unlink write " \
				"aread awrite uring", n)
			for (i = 1; i < 11; i++) if (ok[n[i]] < (i > 7 ? 1 : min)) low = low " " n[i]
			if (low != "") { print "too few successes:" low; bad = 1 }
			if (eio > 0) { print eio " operations failed with EIO"; bad = 1 }
			exit bad
		}
	' >"${TMPDIR:-/tmp}/fsstress-verdict.txt"
	if [ $? -eq 0 ]; then
		pass "$1"
	else
		fail "$1" "$(tr '\n' ';' <"${TMPDIR:-/tmp}/fsstress-verdict.txt") want at least $3 successes of each"
	fi
}

# stress_seed: a number from the kernel's random pool, for the random mode.
stress_seed() {
	printf '%d\n' "0x$(cut -c1-7 /proc/sys/kernel/random/uuid)"
}
