# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of wrapped_qemu_cc_test.

One skylib unit test per refusal, each asserting the exact message
(dcfs/testonly/refusals.bzl); wrapper_calls.bzl passes it to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(":refusals.bzl", "wrappers_refusal")

def _wrappers_impl(ctx):
    env = unittest.begin(ctx)
    for wrappers in ["suite", "scenario", "off"]:
        asserts.equals(env, None, wrappers_refusal("w", wrappers))
    asserts.equals(
        env,
        "w: wrappers is suite, scenario or off: all; fix: set wrappers to " +
        "\"suite\", \"scenario\" or \"off\"; see " +
        "dcfs/testonly/wrapper_calls.bzl, " +
        "\"wrapped_qemu_cc_test: wrappers\"",
        wrappers_refusal("w", "all"),
    )
    return unittest.end(env)

_wrappers_test = unittest.make(_wrappers_impl)

def wrapper_refusals_test_suite(name):
    """Declares the small test of the refusal and a test_suite `name`."""
    test_name = name + "_wrappers"
    _wrappers_test(name = test_name, size = "small", timeout = "short")
    native.test_suite(name = name, tests = [test_name])
