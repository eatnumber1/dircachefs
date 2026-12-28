# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The manual tests of a package, as a suite of their own.

A test tagged `manual` is in no test_suite that a wildcard expands, so the
query over each package's `every_test` (a suite with no `tests`) never sees
it. A suite that lists tests by name does include them, so this
makes one of the package's tests of every kind (a qemu_test's sh_test, a
trace test, a cc_test, a py_test) that carry the tag. Tagged manual itself, no
wildcard runs it: //tools:test_graph has it as a root, for the checks of
test/qemu/test_needs.txt and //tools:cache_trust_test.

A genquery's scope takes labels, not package patterns, so no query finds the
manual tests of a package by itself: every package in TEST_ROOT_PACKAGES calls
this last in its BUILD.bazel, and //tools:test_needs_test fails on a package
that does not or that declares a target after the call.
"""

load(
    "@bedrock//test/qemu:kernel_variants.bzl",
    "DEFAULT_KERNEL_TAG",
    "KERNEL_TAGS",
    "OFF_TAG",
    "PUSH_TAG",
    "VARIANT_KERNELS",
)
load(
    "@bedrock//test/qemu:refusals.bzl",
    "kernel_missing_refusal",
    "kernel_tables_refusal",
)
load("//test/qemu:kernel_variants.bzl", "NOT_ON", "PUSH")
load(
    "//test/qemu:refusals.bzl",
    "not_daily_names_refusal",
    "not_daily_reason_refusal",
)

def _on_other_kernel(tags):
    # Whether a test is a variant on a series kernel: CI selects those by their
    # kernel's tag (ci_test_driver --tag=T --include-manual), no suite does,
    # so that losing the tag shows in tools:manual_tests_accounted_test.
    return [tag for tag in tags if tag in KERNEL_TAGS.values()]

def all_suites_suite(name, visibility):
    """A manual test_suite of the test_suites declared above this call.

    It is the scope of the genquery that reads what each suite holds
    (//tools:qemu_suites), as a genquery's scope takes labels, not package
    patterns. Manual, so that `bazel test //...` does not expand it: it
    would run every test the suites hold. Put it after the last test_suite
    of a BUILD file.

    Args:
        name: the suite's name.
        visibility: its visibility.
    """
    suites = [
        ":" + rule["name"]
        for rule in native.existing_rules().values()
        if rule["kind"] == "test_suite"
    ]
    native.test_suite(
        name = name,
        tags = ["manual"],
        tests = sorted(suites),
        visibility = visibility,
    )

def manual_guest_tests_suite(name, visibility):
    """A manual test_suite of the manual tests declared above this call.

    Put it last in a BUILD file: it reads the targets of the package so far.

    Args:
        name: the suite's name.
        visibility: its visibility.
    """
    tests = []
    rules = native.existing_rules()
    tags_of = {name: rule.get("tags", []) for name, rule in rules.items()}
    refusal = kernel_tables_refusal(
        native.package_name(),
        tags_of,
        PUSH,
        NOT_ON,
        VARIANT_KERNELS,
        PUSH_TAG,
    )
    if refusal:
        fail(refusal)
    refusal = kernel_missing_refusal(
        native.package_name(),
        tags_of,
        NOT_ON,
        VARIANT_KERNELS,
        DEFAULT_KERNEL_TAG,
        OFF_TAG,
    )
    if refusal:
        fail(refusal)
    for rule in rules.values():
        is_test = rule["kind"].endswith("_test")
        if is_test and "manual" in rule.get("tags", []):
            tests.append(":" + rule["name"])
    native.test_suite(
        name = name,
        tags = ["manual"],
        tests = sorted(tests),
        visibility = visibility,
    )

def postsubmit_tests_suite(name):
    """A manual test_suite of the manual tests tagged `postsubmit`.

    The tag only takes a test out of a landing's run; this suite is what
    runs them, beside the daily suites (row F1525), so a test tagged
    `postsubmit` joins the run without a list. Put it just above the
    manual_guest_tests_suite call: it reads the targets of the package so
    far.

    Args:
        name: the suite's name.
    """
    tests = []
    for rule in native.existing_rules().values():
        tags = rule.get("tags", [])
        is_test = rule["kind"].endswith("_test")
        postsubmit = "manual" in tags and "postsubmit" in tags
        if is_test and postsubmit and not _on_other_kernel(tags):
            tests.append(":" + rule["name"])
    native.test_suite(
        name = name,
        tags = ["manual"],
        tests = sorted(tests),
    )

def kernel_push_tests_suite(name, visibility):
    """A manual test_suite of the kernel variants of the push set.

    The history gate runs it (//:presubmit), and CI selects the same tests by
    the tag. Put it just above the manual_guest_tests_suite call: it reads the
    targets of the package so far.

    Args:
        name: the suite's name.
        visibility: its visibility.
    """
    native.test_suite(
        name = name,
        tags = ["manual"],
        tests = sorted([
            ":" + rule["name"]
            for rule in native.existing_rules().values()
            if rule["kind"].endswith("_test") and
               PUSH_TAG in rule.get("tags", [])
        ]),
        visibility = visibility,
    )

def daily_manual_tests_suite(name, not_daily, suites = [], visibility = None):
    """A manual test_suite of the manual tests that are to run once a day.

    A manual test runs in no gate; the ones a landing must be followed by
    are tagged `postsubmit` (postsubmit_tests_suite runs those), and the rest
    ran nowhere (row F1525: three of them were red for weeks, unseen). This
    is the rest, less `not_daily`:
    one label for a daily run. A variant on a series kernel is in neither
    this suite nor the postsubmit one: CI selects it by its kernel's tag.
    Put it just above the manual_guest_tests_suite call: it reads the
    targets of the package so far.

    Args:
        name: the suite's name.
        not_daily: a dict from the name of a manual test of this package
            that the daily run leaves out to the reason: a test that fails
            when run alone by design, a fixture, a benchmark. A name that
            is not a manual, non-postsubmit test here is a load-time error,
            so the list cannot go stale; so is an empty reason
            (not_daily_reason_refusal).
        suites: labels of other test_suites that the daily suite holds, such
            as the package's postsubmit_tests_suite.
        visibility: its visibility, for the suite of another package.
    """
    tests = []
    left = dict(not_daily)
    for rule in native.existing_rules().values():
        tags = rule.get("tags", [])
        if not rule["kind"].endswith("_test") or "manual" not in tags:
            continue
        if "postsubmit" in tags or _on_other_kernel(tags):
            continue
        if rule["name"] in left:
            if not left.pop(rule["name"]):
                fail(not_daily_reason_refusal(name, rule["name"]))
            continue
        tests.append(":" + rule["name"])
    refusal = not_daily_names_refusal(name, left.keys())
    if refusal:
        fail(refusal)
    native.test_suite(
        name = name,
        tags = ["manual"],
        tests = sorted(tests) + suites,
        visibility = visibility,
    )
