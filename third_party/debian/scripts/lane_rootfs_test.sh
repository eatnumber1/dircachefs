#!/bin/sh
# SPDX-License-Identifier: MIT
# Host-side checks of @debian_lane//:flat, listed with GNU tar (a test tool
# only); docs/plan/notes/rootfs-design-2026-10-28.md says why.
#   files <flat.tar> <path>...  every path exists, resolved through the
#                               tar's symlinks; `a|b` lists alternatives
#   links <flat.tar>            every symlink and hard link stays inside
#                               the tar (absolute targets read from its
#                               root); first self-checks on tars made here
set -eu
export LC_ALL=C

# Reads `tar -tvf` on stdin. Prints one problem per line for the check
# named by $1 ("links" or "files"); the file arguments of "files" follow.
check() {
	mode=$1
	shift
	awk -v mode="$mode" -v paths="$*" '
	# GNU tar -tv: <type+mode> <owner/group> <size> <date> <time> <name>,
	# then " -> <target>" (symlink) or " link to <target>" (hard link).
	{
		line = $0
		type = substr(line, 1, 1)
		if (!sub(/^[^ ]+ +[^ ]+ +[^ ]+ +[^ ]+ +[^ ]+ /, "", line)) {
			print "unparsable tar listing line: " $0
			next
		}
		target = ""
		if (type == "l" && (i = index(line, " -> "))) {
			target = substr(line, i + 4)
			line = substr(line, 1, i - 1)
		} else if (type == "h" && (i = index(line, " link to "))) {
			target = substr(line, i + 9)
			line = substr(line, 1, i - 1)
		}
		name = norm(line)
		if (name == "") next
		kind[name] = type
		dest[name] = target
		order[++n] = name
		# Every ancestor directory exists even without its own entry.
		while ((j = rindex(name, "/")) > 0) {
			name = substr(name, 1, j - 1)
			if (!(name in kind)) kind[name] = "d"
		}
	}

	function rindex(s, c,    k) {
		for (k = length(s); k > 0; k--)
			if (substr(s, k, 1) == c) return k
		return 0
	}

	# "./a//b/" -> "a/b"; "." -> "".
	function norm(p,    parts, m, k, out) {
		m = split(p, parts, "/")
		out = ""
		for (k = 1; k <= m; k++) {
			if (parts[k] == "" || parts[k] == ".") continue
			out = (out == "") ? parts[k] : out "/" parts[k]
		}
		return out
	}

	# Resolves path (relative to the root; a leading / also means the root)
	# through the tar symlinks. Sets rpath to the result and returns "ok",
	# "escape" (a .. above the root) or "loop". The last component is
	# followed only if follow_last is 1.
	function resolve(path, follow_last,    stack, depth, rest, m, k, comp, cur, hops, t, tn, tp, q) {
		depth = 0
		rest[1] = ""
		m = split(path, rest, "/")
		k = 1
		hops = 0
		while (k <= m) {
			comp = rest[k++]
			if (comp == "" || comp == ".") continue
			if (comp == "..") {
				if (depth == 0) return "escape"
				depth--
				continue
			}
			stack[++depth] = comp
			cur = stack[1]
			for (q = 2; q <= depth; q++) cur = cur "/" stack[q]
			if ((cur in kind) && kind[cur] == "l" && (k <= m || follow_last)) {
				if (++hops > 40) return "loop"
				t = dest[cur]
				if (substr(t, 1, 1) == "/") depth = 0
				else depth--
				# Splice the target in front of the unread components.
				tn = split(t, tp, "/")
				for (q = m; q >= k; q--) rest[q + tn] = rest[q]
				for (q = 1; q <= tn; q++) rest[k - 1 + q] = tp[q]
				m += tn
			}
		}
		cur = ""
		for (q = 1; q <= depth; q++) cur = (cur == "") ? stack[q] : cur "/" stack[q]
		rpath = cur
		return "ok"
	}

	function parent(p,    j) {
		j = rindex(p, "/")
		return j > 0 ? substr(p, 1, j - 1) : ""
	}

	END {
		if (mode == "files") {
			np = split(paths, want, " ")
			for (i = 1; i <= np; i++) {
				na = split(want[i], alt, "|")
				found = 0
				for (a = 1; a <= na && !found; a++) {
					if (resolve(alt[a], 1) == "ok" && (rpath in kind)) found = 1
				}
				if (!found) print "missing from the tar: " want[i]
			}
		} else {
			for (i = 1; i <= n; i++) {
				name = order[i]
				if (kind[name] == "l") {
					t = dest[name]
					# Resolve the target as a path from the link directory
					# (or the root for an absolute target).
					p = (substr(t, 1, 1) == "/") ? t : parent(name) "/" t
					if (substr(t, 1, 1) != "/" && parent(name) == "") p = t
					r = resolve(p, 0)
					if (r != "ok") print "symlink " name " -> " t ": " r
				} else if (kind[name] == "h") {
					t = norm(dest[name])
					if (substr(dest[name], 1, 1) == "/") print "hard link " name " -> " dest[name] ": absolute"
					else if (resolve(dest[name], 0) != "ok") print "hard link " name " -> " dest[name] ": escape"
					else if (!(t in kind)) print "hard link " name " -> " dest[name] ": not a member"
				}
			}
		}
	}'
}

mode=$1
tarfile=$2
shift 2

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# The listing goes to a file: in a pipeline the status would be awk's, and a
# missing or corrupt tar would look like a tar with nothing wrong in it.
list() {
	tar -tvf "$1" >"$WORK/list" || {
		echo "tar -tvf $1 failed" >&2
		exit 1
	}
}

case $mode in
files)
	list "$tarfile"
	problems=$(check files "$@" <"$WORK/list")
	;;
links)
	# Self-check: a clean tree passes, each kind of escape fails.
	mkdir -p "$WORK/ok/a/b"
	ln -s ../b "$WORK/ok/a/up"
	ln -s /usr/bin/x "$WORK/ok/a/abs"
	ln -s /proc/self/mounts "$WORK/ok/a/dangling"
	: >"$WORK/ok/a/b/f"
	ln "$WORK/ok/a/b/f" "$WORK/ok/a/hard"
	tar -C "$WORK/ok" -cf "$WORK/ok.tar" .
	list "$WORK/ok.tar"
	if [ -n "$(check links <"$WORK/list")" ]; then
		echo "self-check: a tar whose links stay inside was rejected:" >&2
		check links <"$WORK/list" >&2
		exit 1
	fi
	for target in ../../etc/passwd ../../../x /../etc/passwd b/../../../x; do
		rm -rf "$WORK/bad"
		mkdir -p "$WORK/bad/a"
		ln -s "$target" "$WORK/bad/a/esc"
		tar -C "$WORK/bad" -cf "$WORK/bad.tar" .
		list "$WORK/bad.tar"
		if [ -z "$(check links <"$WORK/list")" ]; then
			echo "self-check: symlink to $target escapes the root but" \
				"was accepted" >&2
			exit 1
		fi
	done
	# A file that is not a tar must fail, not pass with an empty listing.
	echo "not a tar" >"$WORK/junk.tar"
	if (list "$WORK/junk.tar") 2>/dev/null; then
		echo "self-check: a file that is not a tar was accepted" >&2
		exit 1
	fi
	list "$tarfile"
	problems=$(check links <"$WORK/list")
	;;
*)
	echo "usage: $0 files|links <flat.tar> [<path>...]" >&2
	exit 2
	;;
esac

if [ -n "$problems" ]; then
	echo "$problems" >&2
	exit 1
fi
echo "lane_rootfs_test.sh $mode: ok"
