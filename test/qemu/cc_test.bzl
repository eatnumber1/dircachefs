# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""cc_test: host C++ test, with the descriptor-leak census listener linked."""

load("@rules_cc//cc:defs.bzl", rules_cc_test = "cc_test")
load("//test/qemu:labels.bzl", "own")

def cc_test(name, deps = [], **kwargs):
    """Declares a host C++ test with the descriptor-leak census linked.

    Args:
        name: the test target's name.
        deps: dependencies of the test binary; the census listener is appended.
        **kwargs: the rest of rules_cc's cc_test.
    """
    rules_cc_test(
        name = name,
        deps = deps + [own("@bedrock//bedrock/testonly:fd_census_listener")],
        **kwargs
    )
