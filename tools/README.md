<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# tools

## stage

`//tools:stage` is a launcher that runs a test as CI's sandbox does. The
remote executors give a test real files it may write, as root, in a short
path; CI's `processwrapper-sandbox` gives it absolute symlinks to read-only
files, as the runner user (1001), in a path about as long as a `#!` line
allows. A test that is green on an executor can be red in CI for any of those,
and the push is the only place that showed it. Run as root, the launcher builds
that tree from hard links of the executor's own files (no data copied), makes
the test's temporary and output directories the runner's, and runs the test as
user 1001 in the tree; run as anyone else it runs the test as it is, so it is
harmless in CI itself. A test that fails under it should change what it
assumes, not the launcher: write to `TEST_TMPDIR` and not to the runfiles,
open a runfile by the path the runfiles give it and not by its real path, and
keep paths short enough for `#!` lines. Any test runs so with
`bazel test --run_under=//tools:stage TARGET`; `//tools:stage_parity_test`
always does, and fails when the tree is not CI's.
