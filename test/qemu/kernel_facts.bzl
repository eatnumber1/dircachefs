# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""kernel_facts_test: a guest test that pins a kernel fact, on each kernel.

The kernel facts are where one kernel series may differ from another, so each
runs on every series we build (F1338 S8; plan-2026-12-15.md): `NAME` on the
default kernel and `NAME_6_12` on the 6.12. A test with a row of a need that a
series lacks (6.18's fuse_io_uring) has no variant there: it names the kernels
it runs on, and tools:test_needs_test refuses a variant on a kernel that lacks
a need, and a missing variant on one that has them all.

They run in the default gate (russ, 2026-12-21: "Yes, move the whole family"):
the kernels are pinned tarballs, so a result changes only when the test, its
helper or a kernel does, and the gate serves a cached pass until then.
"""

load("//test/env:kernel.bzl", "DEFAULT_KERNEL", "kernel_label")
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")
load("//test/qemu:refusals.bzl", "kernel_skips_refusal")

# The kernels of the series we build: each kernel facts test runs on these,
# unless it names its own.
SERIES = ["6_18", "6_12", "latest"]

def kernel_facts_test(
        name,
        size,
        kernels = SERIES,
        expected_skips_by_kernel = {},
        **kwargs):
    """Declares `name` and its variants on the other kernels of `kernels`.

    Args:
      name: of the test on the default kernel; a variant is `name_KERNEL`.
      size: of every test, as qemu_cc_test's.
      kernels: the names of the kernels (//test/env:kernel.bzl's list) it runs
        on; the default kernel's is `name` itself.
      expected_skips_by_kernel: the expected_skips of the variant on a kernel
        (as qemu_cc_test's), for a case that skips on one kernel only.
      **kwargs: the arguments of qemu_cc_test.
    """
    refusal = kernel_skips_refusal(
        name,
        kwargs.get("expected_skips", {}),
        expected_skips_by_kernel,
        kernels,
    )
    if refusal:
        fail(refusal)
    for kernel in kernels:
        args = dict(kwargs)
        args["expected_skips"] = dict(
            kwargs.get("expected_skips", {}),
            **expected_skips_by_kernel.get(kernel, {})
        )
        qemu_cc_test(
            name = name if kernel == DEFAULT_KERNEL else name + "_" + kernel,
            kernel = kernel_label(kernel),
            size = size,
            **args
        )
