# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The pjdfstest wrapper's helper, sourced by guest/pjdfstest.sh after lib.sh.
#
# A results file has one "<relative-.t-path>:<n>:ok" or "...:notok" line per
# TAP result, as run_suite writes it.

# tap_results REL: reads one .t file's TAP output on stdin and prints the
# "REL:<n>:ok" / "REL:<n>:notok" lines for its result lines; every other line
# (the "1..N" plan, diagnostics) is dropped.
tap_results() {
	awk -v rel="$1" '
		/^ok [0-9]+/     { print rel ":" $2 ":ok" }
		/^not ok [0-9]+/ { print rel ":" $3 ":notok" }
	'
}
