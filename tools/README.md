<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# tools

## stage

`//tools:stage` is a launcher that runs a test as CI's sandbox does. The
remote executors give a test real files it may write, as root, in a short
path; CI's `processwrapper-sandbox` gives it absolute symlinks to read-only
built files, in directories the runner user (1001) owns and may write, as that
user, in a path about as long as a `#!` line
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
always does, and fails when the tree is not CI's. The launcher is stricter
than CI in one thing, on purpose: a source file among the runfiles is
read-only too, where CI links it to the checkout's own writable file; a test
that writes through to a source file is changing the tree it was given.

Every remote test runs under the launcher (`.bazelrc`, `--run_under`), so its
bytes are in every remote test's cache key: a launcher that changed runs all
of them again. It is therefore linked without the code it does not use and
without symbols, and stays the same when a wrapper it does not call is added
to `//dcfs:syscalls`. A `RET_CHECK`, `ASSIGN_OR_RETURN` or `RETURN_IF_ERROR`
puts its line number into the binary, so code the launcher uses keeps them
out of files that change often (`dcfs/poll_timeout.cc`). A change to what the
launcher does use still runs every test: land such changes together.

A launcher that stages says so on standard error, flushed, one line at each
step, so that a run that stops has a last line in its log, each with the
milliseconds since it began. The lines say that it begins to stage (a
`+0 ms:` line with the runfiles), what it staged as it starts the test (files,
links, copies, symlinks, bytes), that the test ended with its wait status, and
that the staged tree is removed or stays. The times are printed and decide
nothing. A launcher that does not stage (not root, as under `bazel run`) says
nothing: it only passes the test through.

The test and what it starts are in the launcher's process group, as in CI's
sandbox, so Bazel's signals (a timeout's SIGTERM, then SIGKILL) reach them all.
The tree is removed after the test itself has ended, and a process it started
may be alive then, as the user's own, with the right to change the directories
it owns. So the removal never follows a path: it opens each directory by
descriptor, relative to its parent, without following a symlink, and descends
only into a directory on the root's device that the root's owner or the staged
user owns; one that is not is left as it is and reported.
