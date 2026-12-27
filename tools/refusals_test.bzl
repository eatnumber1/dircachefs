# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of wrap_manifest.

One skylib unit test per refusal, each asserting the exact message
(tools/refusals.bzl); the .bzl files of tools/ pass it to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    ":refusals.bzl",
    "wrap_uncounted_refusal",
)

def _wrap_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, wrap_uncounted_refusal("//a:b", ["//a:b"]))
    asserts.equals(
        env,
        "uncounted lists //a:c, which is not one of the binaries; fix: " +
        "remove it from UNCOUNTED_WRAP_BINARIES, or add the label to " +
        "WRAP_BINARIES (tools/BUILD.bazel); see tools/wrap_binaries.bzl",
        wrap_uncounted_refusal("//a:c", ["//a:b"]),
    )
    return unittest.end(env)

_wrap_test = unittest.make(_wrap_impl)

_TESTS = {
    "wrap": _wrap_test,
}

def tools_refusals_test_suite(name):
    """Declares one small test per refusal and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small", timeout = "short")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
