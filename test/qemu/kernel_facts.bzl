# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""kernel_facts_test: bedrock's, for this repository's qemu_cc_test."""

load(
    "@bedrock//test/qemu:kernel_facts.bzl",
    bedrock_kernel_facts_test = "kernel_facts_test",
)
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

def kernel_facts_test(name, kernels = ["6_18", "latest"], **kwargs):
    """Declares a guest test that pins a kernel fact, on each kernel.

    Args:
        name: the test target's name.
        kernels: the kernel series that run this test.
        **kwargs: bedrock's, and those of this repository's qemu_cc_test.
    """
    bedrock_kernel_facts_test(name = name, kernels = kernels, macro = qemu_cc_test, **kwargs)
