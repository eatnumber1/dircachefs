#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Print, one line per fetched .deb (transitive packages included), the file
# name and sha256 that MODULE.bazel.lock records for rules_distroless's apt
# extension: `<file name> <sha256>`, sorted. third_party/debian/debs.lock is
# this script's output, checked in so a pin change shows up as a reviewable
# diff; version_check.sh compares it.
#
# Usage: lock_debs.sh <MODULE.bazel.lock> [<dependency set>]
#
# Without a dependency set, every .deb in the lock. With one (the
# `dependency_set` of an apt.install), only the .deb files of that set: the
# packages it names (the set's entries in the extension's recorded
# lock_content) and everything reachable through the `depends_on` of the
# deb_import repo specs. Two sets that resolve the same package share one
# .deb, so a set's list is its closure, not what only it fetches.
#
# The lock is pretty-printed JSON and every deb_import repo spec reads
#   "target_name": "...",
#   "urls": [
#     "https://snapshot.debian.org/archive/debian/<timestamp>/pool/.../<file>.deb"
#   ],
#   "sha256": "<hex>",
#   "mergedusr": false,
#   "depends_on": [
#     "/bookworm/<package>:amd64=<version>",
#   ],
# in that order, so a line-based awk is enough (no JSON tool on the host).
# A depends_on entry and a target_name name the same package once every
# character but letters, digits and dots is a dash ("1:2.5-4+b1" and
# "1-2.5-4-b1"); that is how the two are matched.
set -eu

awk -v want_set="${2:-}" '
	function norm(s) {
		sub(/^\//, "", s)
		gsub(/[^A-Za-z0-9.]/, "-", s)
		return s
	}
	/"repoRuleId": ".*deb_import\.bzl%deb_import"/ { in_deb = 1; next }
	in_deb && /"target_name": "/ {
		name = $0
		sub(/^.*"target_name": "/, "", name)
		sub(/".*$/, "", name)
		key = norm(name)
		next
	}
	in_deb && /"urls": \[/ { want_url = 1; next }
	in_deb && want_url {
		url = $0
		sub(/^[[:space:]]*"/, "", url)
		sub(/".*$/, "", url)
		n = split(url, parts, "/")
		file[key] = parts[n]
		want_url = 0
		next
	}
	in_deb && /"sha256": "/ {
		sum = $0
		sub(/^.*"sha256": "/, "", sum)
		sub(/".*$/, "", sum)
		sha[key] = sum
		next
	}
	in_deb && /"depends_on": \[\]/ { in_deb = 0; next }
	in_deb && /"depends_on": \[/ { in_deps = 1; next }
	in_deb && in_deps {
		if ($0 ~ /\]/) { in_deps = 0; in_deb = 0; next }
		dep = $0
		sub(/^[[:space:]]*"/, "", dep)
		sub(/".*$/, "", dep)
		deps[key] = deps[key] " " norm(dep)
		next
	}
	# The recorded lock_content (one line of escaped JSON) holds every set
	# once, under "dependency_sets"; the first is enough.
	want_set != "" && !seen_content && /"lock_content": "/ {
		seen_content = 1
		c = $0
		gsub(/\\n|\\t/, "\n", c)
		m = split(c, lines, "\n")
		depth = 0
		for (i = 1; i <= m; i++) {
			l = lines[i]
			if (!in_set && l ~ ("^[[:space:]]*\\\\\"" want_set "\\\\\": \\{")) in_set = 1
			if (in_set) {
				if (l ~ /\\"\/[^"]*:amd64\\": \\"/) {
					e = l
					sub(/^[^"]*\\"/, "", e)
					pkg = e; sub(/\\".*$/, "", pkg)
					ver = e; sub(/^[^:]*:amd64\\": \\"/, "", ver); sub(/\\".*$/, "", ver)
					todo[++nt] = norm(pkg "=" ver)
				}
				o = gsub(/\{/, "{", l); k = gsub(/\}/, "}", l)
				depth += o - k
				if (depth <= 0) break
			}
		}
	}
	END {
		if (want_set == "") {
			for (k in file) print file[k], sha[k]
			exit
		}
		if (nt == 0) { print "lock_debs.sh: no packages for set " want_set > "/dev/stderr"; exit 1 }
		for (i = 1; i <= nt; i++) {
			k = todo[i]
			if (k in seen) continue
			if (!(k in file)) {
				# A name in depends_on or lock_content with no deb_import
				# (a virtual package): nothing to fetch.
				continue
			}
			seen[k] = 1
			nd = split(deps[k], d, " ")
			for (j = 1; j <= nd; j++) todo[++nt] = d[j]
		}
		for (k in seen) print file[k], sha[k]
	}
' "$1" | LC_ALL=C sort
