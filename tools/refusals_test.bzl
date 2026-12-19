# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of wrap_manifest and style_findings_here.

One skylib unit test per refusal, each asserting the exact message
(tools/refusals.bzl); the .bzl files of tools/ pass it to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    ":refusals.bzl",
    "style_build_refusal",
    "style_constraint_refusal",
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

def _style_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "t: target_compatible_with (\"@@platforms//os:linux\",) holds in no " +
        "build; fix: write it " +
        "as a select() over //conditions:default, //test/qemu:asan_build " +
        "or //test/qemu:ubsan_build; see tools/style_checks.bzl, " +
        "\"_build_of: compatible\"",
        style_constraint_refusal(
            "t",
            "(\"@@platforms//os:linux\",)",
        ),
    )
    asserts.equals(
        env,
        "t: target_compatible_with select() holds in no build " +
        "style_findings knows (plain, asan, ubsan); fix: make an arm of " +
        "the select one of those builds: //conditions:default, " +
        "//test/qemu:asan_build or //test/qemu:ubsan_build; see " +
        "tools/style_checks.bzl, " +
        "\"_build_of: compatible\"",
        style_build_refusal("t", "select()"),
    )
    return unittest.end(env)

_style_test = unittest.make(_style_impl)

_TESTS = {
    "wrap": _wrap_test,
    "style": _style_test,
}

def tools_refusals_test_suite(name):
    """Declares one small test per refusal and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small", timeout = "short")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
