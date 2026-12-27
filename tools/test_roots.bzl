# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The packages that hold tests: the scope of //tools:test_graph.

A genquery's scope takes labels, not package patterns, so each package with
tests defines `every_test`, a test_suite with no `tests` that holds all of the
package's tests, and the scope is those suites. //tools:test_scope_test fails
when a package defines tests and is not listed here.
"""

TEST_ROOT_PACKAGES = [
    "dcfs",
    "dcfs/testonly",
    "examples/loopback",
    "formal",
    "formal/spec_check",
    "fusewire",
    "fusewire/testonly",
    "man",
    "test/qemu",
    "third_party/abseil_tips",
    "third_party/debian",
    "third_party/e2fsprogs",
    "third_party/google_styleguide",
    "third_party/linux",
    "third_party/linux_uapi",
    "third_party/llvm",
    "third_party/ltp",
    "third_party/pynfs",
    "third_party/pynfs/testonly",
    "third_party/sqlite_src",
    "third_party/tcl",
    "third_party/tlaplus",
    "tools",
    "tools/agents",
    "tools/base",
    "tools/badges",
    "tools/ci_workflow",
    "tools/dedup",
    "tools/diff_coverage",
    "tools/fuse_extract",
    "tools/kernel_proof",
    "tools/licence_use",
    "tools/parser_proof",
    "tools/mutation",
    "tools/release",
    "tools/repo_shape",
    "tools/sbom",
    "tools/sqlite_proof",
    "tools/style",
    "tools/warnings",
]

TEST_ROOTS = ["//%s:every_test" % package for package in TEST_ROOT_PACKAGES]

# The suites of each package's manual guest tests, roots of //tools:test_graph
# too.
MANUAL_TEST_ROOTS = ["//%s:every_manual_test" % package for package in TEST_ROOT_PACKAGES]

# The suites of the manual tests that the daily run names (row F1525), roots
# too: //tools:manual_tests_accounted_test reads what they hold.
DAILY_TEST_ROOTS = [
    "//test/qemu:daily_manual_tests",
    "//formal:daily_manual_tests",
]
