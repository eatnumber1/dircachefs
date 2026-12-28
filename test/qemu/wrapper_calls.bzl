# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""wrapped_qemu_cc_test: bedrock's, for this repository's qemu_cc_test."""

load(
    "@bedrock//test/qemu:wrapper_calls.bzl",
    bedrock_wrapped_qemu_cc_test = "wrapped_qemu_cc_test",
)
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

def wrapped_qemu_cc_test(name, **kwargs):
    """Declares a guest test with link-time wrappers.

    Args:
        name: the test target's name.
        **kwargs: bedrock's, and those of this repository's qemu_cc_test.
    """
    bedrock_wrapped_qemu_cc_test(name = name, macro = qemu_cc_test, **kwargs)
