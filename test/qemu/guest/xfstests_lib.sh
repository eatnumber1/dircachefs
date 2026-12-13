# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The xfstests wrapper's gate and list functions (step 17.1), sourced by
# guest/xfstests.sh after lib.sh and by test/qemu/xfstests_gate_test.sh on the
# host, which feeds them canned results and lists to prove they reject.
#
# A results file has one "generic/NNN <status> <seconds> [<reason>]" line per
# test run, status being pass, fail or notrun; the reason of a "not
# run" test is the first line of its .notrun file, cut to 100 characters with
# every run of digits replaced by N (xfstests_reason), so that a size or a
# pid in the text does not change it.
#
# The lists, one "generic/NNN <reason>" line per test (blank lines and lines
# starting with "#" are ignored):
#   xfstests.<fstype>.expected_failures  tests that fail through dcfs, why
#   xfstests.<fstype>.notrun             tests that are "not run", with the
#                                        reason xfstests gives (generated from
#                                        a run: test/qemu/README.md, "xfstests")
#   xfstests.excluded, xfstests.<fstype>.excluded
#                                        tests that are not run at all, why
# The group list is xfstests' tests/generic/group.list ("NNN group group..."
# per test).

# xfstests_reason TEXT: the first line of TEXT in the form the results and the
# notrun lists keep it.
xfstests_reason() {
	printf '%s\n' "$1" | head -n 1 | sed 's/[0-9][0-9]*/N/g; s/[ \t][ \t]*/ /g' | cut -c1-100
}

# xfstests_list_ids FILE: ids in file order, preserving slow cost pairings.
xfstests_list_ids() {
	awk '/^[ \t]*(#|$)/ { next } { print $1 }' "$1"
}

# xfstests_group_ids GROUPLIST: "generic/NNN" for each line of the group list
# (or the line's first field when it has a directory already), sorted.
xfstests_group_ids() {
	awk '/^[ \t]*(#|$)/ { next }
		{ if ($1 ~ /\//) print $1; else print "generic/" $1 }' "$1" | sort
}

# xfstests_select GROUPLIST GROUP EXCLUDED: the ids of the tests in group
# GROUP (a word on their group-list line) that EXCLUDED does not list.
xfstests_select() {
	awk -v group="$2" '
		FILENAME == ARGV[1] { if ($0 !~ /^[ \t]*(#|$)/) excluded[$1] = 1; next }
		/^[ \t]*(#|$)/ { next }
		{
			for (i = 2; i <= NF; i++) if ($i == group) {
				id = ($1 ~ /\//) ? $1 : "generic/" $1
				if (!(id in excluded)) print id
				break
			}
		}' "$3" "$1" | sort
}

# xfstests_lists_valid EXPECTED EXCLUDED GROUPLIST NOTRUN SELECTED: the
# xfstests-lists check on the list files (EXCLUDED is the global and the
# file system's lists in one file; SELECTED is the file of the ids that run).
# Every entry has a reason and names a test of the group list, none appears
# twice in its file, no test is in two of the three lists, and every expected
# failure and every "not run" test is one that runs (a stale entry names a
# test that was excluded, or is gone), and no reason of a not-run test has a
# `qemu: ` or `uml: ` prefix on some alternatives and not on all (the gate
# splits a reason by them, and a mixed one has no meaning).
xfstests_lists_valid() {
	xl_problems=$(awk '
		FILENAME == ARGV[1] { known[($1 ~ /\//) ? $1 : "generic/" $1] = 1; next }
		FILENAME == ARGV[5] { if ($0 !~ /^[ \t]*(#|$)/) selected[$1] = 1; next }
		/^[ \t]*(#|$)/ { next }
		{
			which = (FILENAME == ARGV[2]) ? 1 : (FILENAME == ARGV[3]) ? 2 : 3
			if (NF < 2) printf "no reason: %s; ", $1
			if (($1, which) in seen) printf "listed twice: %s; ", $1
			seen[$1, which] = 1
			if (!($1 in known)) printf "not a test in the group list: %s; ", $1
			if (which == 3) {
				r = $0; a = gsub(/ \|\| /, "&", r) + 1
				p = gsub(/ \|\| (qemu|uml): /, "&", r) + ($2 ~ /^(qemu|uml):$/)
				if (p && p != a) printf "mixed reasons: %s; ", $1
			}
			if (which == 1) expected[$1] = 1
			else if (which == 2) excluded[$1] = 1
			else notrun[$1] = 1
		}
		END {
			for (id in expected) {
				if (id in excluded) printf "both expected to fail and excluded: %s; ", id
				if (id in notrun) printf "both expected to fail and not run: %s; ", id
				if (!(id in selected) && !(id in excluded)) printf "expected to fail but not run by this set: %s; ", id
			}
			for (id in notrun) {
				if (id in excluded) printf "both not run and excluded: %s; ", id
				if (!(id in selected) && !(id in excluded)) printf "listed as not run but not run by this set: %s; ", id
			}
		}' "$3" "$1" "$2" "$4" "$5" 2>&1) || xl_problems="awk failed: $xl_problems"
	if [ -z "$xl_problems" ]; then
		pass xfstests-lists
	else
		fail xfstests-lists "$xl_problems"
		return 1
	fi
}

# xfstests_gate RESULTS EXPECTED SHARD NOTRUN CPUINFO: the
# xfstests-expected-failures check. SHARD is the file of this guest's test ids,
# CPUINFO the machine's /proc/cpuinfo, which says whether it is a User-Mode
# Linux guest (arch/um's show_cpuinfo prints `vendor_id : User Mode Linux`; no
# x86 kernel does). It fails on:
#   - a failing test the expected-failure list does not name;
#   - a listed test that passed or did not run;
#   - a test that is "not run" and not on the notrun list, or on it with
#     another reason (a reason that differs between the QEMU and UML guests
#     is listed once for each, `qemu: R1 || uml: R2`, and only the reason of
#     the machine's own environment is accepted; a line is split only when
#     it starts with such a prefix, otherwise it is one reason, as ever;
#     xfstests turns a broken probe of O_DIRECT, fallocate,
#     xattrs, ACLs, SEEK_HOLE, statx, ... into "not run", so a test that used
#     to pass must not slip into it unseen), and a listed "not run" test that
#     now ran;
#   - a test with no result;
#   - awk itself failing: anything it writes to its standard error, or a
#     non-zero status, is a problem named as such (an awk that fails says
#     nothing on the standard output, which would read as a clean run);
#     (Not a floor on how many tests ran, russ 2026-12-11: these lists
#     are exact in both directions, so a broken runtime that reports a test as
#     "not run" is rejected by name, and a shard of tests all "not run" as
#     listed is a shard of such tests.)
# Prints the verdict (pass or fail, from lib.sh) and returns non-zero when it
# failed.
xfstests_gate() {
	xg_problems=$(awk -v d=" || " -v e="qemu: " -v p="^(qemu|uml): " '
		function rest(from,   r, i) {
			r = $from
			for (i = from + 1; i <= NF; i++) r = r " " $i
			return r
		}
		function ok(l, r) { return l ~ p ? index(d l d, d e r d) : l == r }
		FILENAME == ARGV[2] { if ($0 !~ /^[ \t]*(#|$)/) listed[$1] = 1; next }
		FILENAME == ARGV[3] { if ($0 !~ /^[ \t]*(#|$)/) { shard[++n] = $1 } next }
		FILENAME == ARGV[4] { if ($0 !~ /^[ \t]*(#|$)/) notrun[$1] = rest(2); next }
		FILENAME == ARGV[5] { if (/User Mode Linux/) e = "uml: "; next }
		{ status[$1] = $2; reason[$1] = rest(4); total++ }
		END {
			if (total == 0) { print "no results"; exit }
			for (i = 1; i <= n; i++) {
				id = shard[i]
				s = (id in status) ? status[id] : "missing"
				if (s == "missing") printf "no result: %s; ", id
				else if (s == "fail" && !(id in listed))
					printf "unexpected failure: %s (%s); ", id, s
				else if (s == "pass" && (id in listed))
					printf "listed as failing but passed: %s; ", id
				else if (s == "notrun" && (id in listed))
					printf "listed as failing but did not run: %s; ", id
				else if (s == "notrun" && !(id in notrun))
					printf "unexpected not run: %s (%s); ", id, reason[id]
				else if (s == "notrun" && !ok(notrun[id], reason[id]))
					printf "not-run reason changed: %s (was \"%s\", now \"%s\"); ", id, notrun[id], reason[id]
				if ((s == "pass" || s == "fail") && (id in notrun))
					printf "listed as not run but ran: %s (%s); ", id, s
			}
		}' "$1" "$2" "$3" "$4" "$5" 2>&1) || xg_problems="awk failed: $xg_problems"
	if [ -z "$xg_problems" ]; then
		pass xfstests-expected-failures
	else
		fail xfstests-expected-failures "$xg_problems"
		return 1
	fi
}
