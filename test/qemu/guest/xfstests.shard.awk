# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The ids of stdin that are in shard `n` of `k` (n is 1..k), run by
# guest/xfstests.sh as: awk -v n=N -v k=K -v by=SET -f xfstests.shard.awk
#
# A test's shard is its name's hash h mod k, plus one: h starts at 0 and takes
# h = (31 * h + byte) mod 2^32 over the bytes of the id (Java's
# String.hashCode; the arithmetic stays below 2^53, so awk's doubles are
# exact). It depends on nothing but the name, so adding or removing a test
# moves no other test, and a shard's budgets and history stay with its tests.
# test/qemu/xfstests_script_test.cc pins values of it and checks that.
#
# An id with a byte outside 32 to 126 is refused, not hashed wrong: awk's idea
# of a character depends on the locale, and the ids of the group list are
# ASCII. A refusal prints nothing and exits 1, so that no shorter shard is
# taken for the whole one.
#
# by=slow keeps the slow set's file order instead: the lines at positions
# n, n + k, n + 2k, ... The slow lists are in cost order and pair a heavy test
# with a light one at k = ceil(count / 2).
#
# -v notrun=FILE -v good=FILE (the normal set only): a test that FILE lists as
# "not run" for a reason one of good's expressions matches
# (xfstests.<fstype>.notrun, xfstests.skipped_reasons) is left out; with
# -v only=1 those tests are the only ones kept. Sharding is by name either
# way, so the two kinds of guest move no test between shards. A reason listed
# for each environment, `qemu: R1 || uml: R2`, is judged by the guest's own:
# the machine's /proc/cpuinfo (-v cpuinfo=FILE names another) says User Mode
# Linux or not, as the gate of xfstests_lib.sh reads it.
#
# -v heavy=ID,ID (not with only=1): those tests are in no shard; -v one=ID is
# the guest of one of them, which is all it keeps (n and k are not read). In
# the slow set the others keep their positions, so a shard's pairing of the
# test at n with the one at n + k stays what the file's order made it. An ID
# that is not heavy, or not on stdin, is refused as a bad id is: a guest that
# ran nothing must not pass.
BEGIN {
	for (i = 32; i < 127; i++) ord[sprintf("%c", i)] = i
	if (only != 1) {
		heavies = split(heavy, id, ",")
		for (i = 1; i <= heavies; i++) is_heavy[id[i]] = 1
	}
	if (by != "slow" && good != "" && notrun != "") {
		env = "qemu: "
		if (cpuinfo == "") cpuinfo = "/proc/cpuinfo"
		while ((getline line < cpuinfo) > 0)
			if (line ~ /User Mode Linux/) env = "uml: "
		close(cpuinfo)
		while ((getline line < good) > 0)
			if (line !~ /^[ \t]*(#|$)/) pattern[++patterns] = line
		while ((getline line < notrun) > 0) {
			if (line ~ /^[ \t]*(#|$)/) continue
			reason = line
			sub(/^[^ ]+ /, "", reason)
			if (reason ~ /^(qemu|uml): /) {
				reason = " || " reason " || "
				j = index(reason, " || " env)
				if (j) {
					reason = substr(reason, j + 4 + length(env))
					sub(/ \|\| .*/, "", reason)
				} else reason = ""
			}
			for (i = 1; i <= patterns; i++)
				if (reason ~ pattern[i]) {
					sub(/ .*/, "", line)
					skipped[line] = 1
					break
				}
		}
	}
}
by != "slow" && good != "" && ($1 in skipped) != (only == 1) { next }
one != "" { if ($1 == one && ($1 in is_heavy)) keep[++kept] = $0; next }
$1 in is_heavy { next }
{
	h = NR - 1
	if (by != "slow") {
		h = 0
		for (i = 1; i <= length($1); i++) {
			c = substr($1, i, 1)
			if (!(c in ord)) {
				print "xfstests.shard.awk: not an ASCII id: " $1 > "/dev/stderr"
				bad = 1
				exit 1
			}
			h = (h * 31 + ord[c]) % 4294967296
		}
	}
	if (h % k == n - 1) keep[++kept] = $0
}
END {
	if (!bad && one != "" && !kept) {
		print "xfstests.shard.awk: not a heavy test here: " one > "/dev/stderr"
		exit 1
	}
	if (!bad) for (i = 1; i <= kept; i++) print keep[i]
}
