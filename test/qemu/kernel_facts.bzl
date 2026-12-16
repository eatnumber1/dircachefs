# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""kernel_facts_test: a guest test that pins a kernel fact, on each kernel.

The kernel facts are where one kernel series may differ from another, so each
runs on every series we build (F1338 S8; plan-2026-12-15.md): `NAME` on the
default kernel and `NAME_6_12` on the 6.12. A test with a row of a need that a
series lacks (6.18's fuse_io_uring) has no variant there: it names the kernels
it runs on, and tools:test_needs_test refuses a variant on a kernel that lacks
a need, and a missing variant on one that has them all.
"""

load("//test/env:kernel.bzl", "DEFAULT_KERNEL", "kernel_label")
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

# The kernels of the series we build: each kernel facts test runs on these,
# unless it names its own.
SERIES = ["6_18", "6_12", "latest"]

def kernel_facts_test(name, size, kernels = SERIES, **kwargs):
    """Declares `name` and its variants on the other kernels of `kernels`.

    Args:
      name: of the test on the default kernel; a variant is `name_KERNEL`.
      size: of every test, as qemu_cc_test's.
      kernels: the names of the kernels (//test/env:kernel.bzl's list) it runs
        on; the default kernel's is `name` itself.
      **kwargs: the arguments of qemu_cc_test.
    """
    for kernel in kernels:
        qemu_cc_test(
            name = name if kernel == DEFAULT_KERNEL else name + "_" + kernel,
            kernel = kernel_label(kernel),
            size = size,
            **kwargs
        )

# The filesystems the kernel facts are run on, one suite each.
_FILESYSTEMS = ["btrfs", "xfs", "ext4"]

def _filesystem_of(test):
    """The filesystem in the name of the test: ext4 for a name with none."""
    for fstype in _FILESYSTEMS:
        if fstype in test:
            return fstype
    return "ext4"

def kernel_facts_suites():
    """A manual test_suite `kernel_facts_suite_FS` of each filesystem's facts.

    Holds every manual test of this package whose name starts with
    `kernel_facts_` (on every kernel), by the filesystem its name says, ext4
    for one that names none (the fuse and failslab facts). The weekly job
    names the suites, so that a new kernel facts test or variant is in it with
    no edit of the workflow. Put it last but one in a BUILD file: it reads the
    targets declared so far.
    """
    tests = {fstype: [] for fstype in _FILESYSTEMS}
    for rule in native.existing_rules().values():
        name = rule["name"]
        is_test = rule["kind"].endswith("_test")
        if not (is_test and "manual" in rule.get("tags", [])):
            continue
        if name.startswith("kernel_facts_"):
            tests[_filesystem_of(name)].append(":" + name)
    for fstype, labels in tests.items():
        native.test_suite(
            name = "kernel_facts_suite_" + fstype,
            tags = ["manual"],
            tests = sorted(labels),
        )
