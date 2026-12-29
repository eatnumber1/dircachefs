# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""wrapped_qemu_cc_test and wrapped_cc_test: bedrock's, with our macros."""

load(
    "@bedrock//test/qemu:wrapper_calls.bzl",
    bedrock_wrapped_cc_test = "wrapped_cc_test",
    bedrock_wrapped_qemu_cc_test = "wrapped_qemu_cc_test",
)
load("//test/qemu:labels.bzl", "own")
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

def wrapped_qemu_cc_test(name, **kwargs):
    """Declares a guest test with link-time wrappers.

    Args:
        name: the test target's name.
        **kwargs: bedrock's, and those of this repository's qemu_cc_test.
    """
    bedrock_wrapped_qemu_cc_test(name = name, macro = qemu_cc_test, **kwargs)

def wrapped_cc_test(name, deps = [], **kwargs):
    """Declares a host test with link-time wrappers and the census listener.

    Args:
        name: the test target's name.
        deps: dependencies of the test binary; the census listener is appended.
        **kwargs: the rest of bedrock's wrapped_cc_test.
    """
    bedrock_wrapped_cc_test(
        name = name,
        deps = deps + [own("@bedrock//bedrock/testonly:fd_census_listener")],
        **kwargs
    )
