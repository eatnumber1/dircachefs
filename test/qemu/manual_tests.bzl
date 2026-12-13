# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The manual tests of a package, as a suite of their own.

A test tagged `manual` is in no test_suite that a wildcard expands, so the
genquery of //tools:test_graph, whose scope is each package's `every_test`,
never sees it. A suite that lists tests by name does include them, so this
makes one of the package's tests of every kind (a qemu_test's sh_test, a
trace test, a cc_test, a py_test) that carry the tag. Tagged manual itself, no
wildcard runs it: //tools:manual_test_graph reads it, for the checks of
test/qemu/test_needs.txt and //tools:cache_trust_test.

A genquery's scope takes labels, not package patterns, so no query finds the
manual tests of a package by itself: every package in TEST_ROOT_PACKAGES calls
this last in its BUILD.bazel, and //tools:test_needs_test fails on a package
that does not or that declares a target after the call.
"""

def manual_guest_tests_suite(name, visibility):
    """A manual test_suite of the manual tests declared above this call.

    Put it last in a BUILD file: it reads the targets of the package so far.

    Args:
        name: the suite's name.
        visibility: its visibility.
    """
    tests = []
    for rule in native.existing_rules().values():
        is_test = rule["kind"].endswith("_test")
        if is_test and "manual" in rule.get("tags", []):
            tests.append(":" + rule["name"])
    native.test_suite(
        name = name,
        tags = ["manual"],
        tests = sorted(tests),
        visibility = visibility,
    )
