# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of tlc_test, and its choice of a timeout.

One skylib unit test per refusal, each asserting the exact message
(third_party/tlaplus/refusals.bzl); tlc.bzl passes that message to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    "//third_party/tlaplus:refusals.bzl",
    "tlc_order_refusal",
    "tlc_outcomes_refusal",
    "tlc_resources_refusal",
)
load("//third_party/tlaplus:tlc.bzl", "tlc_timeout")

def _outcomes_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, tlc_outcomes_refusal("t", False, ""))
    asserts.equals(env, None, tlc_outcomes_refusal("t", True, ""))
    asserts.equals(env, None, tlc_outcomes_refusal("t", False, "Invariant"))
    asserts.equals(
        env,
        "tlc_test t: expect_deadlock and expect_violation are two " +
        "different outcomes; fix: say one: drop expect_deadlock, or drop " +
        "expect_violation; see third_party/tlaplus/tlc.bzl, " +
        "\"tlc_test: expect_deadlock\"",
        tlc_outcomes_refusal("t", True, "Invariant"),
    )
    return unittest.end(env)

_outcomes_test = unittest.make(_outcomes_impl)

def _resources_impl(ctx):
    env = unittest.begin(ctx)
    classes = {"small": 1, "default": 2}
    asserts.equals(env, None, tlc_resources_refusal("t", "small", classes))
    asserts.equals(
        env,
        "tlc_test t: resources must be one of [\"default\", \"small\"], " +
        "got \"huge\"; fix: set resources to one of [\"default\", " +
        "\"small\"]; see third_party/tlaplus/tlc.bzl, " +
        "\"tlc_test: resources\"",
        tlc_resources_refusal("t", "huge", classes),
    )
    return unittest.end(env)

_resources_test = unittest.make(_resources_impl)

def _order_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, tlc_order_refusal("t", False))
    asserts.equals(
        env,
        "tlc_test t is declared after the tlc_runs suite, which would " +
        "leave it out of the spec checks; fix: declare it before the " +
        "tlc_runs suite in its BUILD file; see " +
        "third_party/tlaplus/tlc.bzl, \"tlc_test: name\"",
        tlc_order_refusal("t", True),
    )
    return unittest.end(env)

_order_test = unittest.make(_order_impl)

def _temporal_timeout_impl(ctx):
    env = unittest.begin(ctx)
    temporal = "Temporal properties were violated"
    asserts.equals(env, "moderate", tlc_timeout("short", temporal))
    asserts.equals(env, "long", tlc_timeout("long", temporal))
    asserts.equals(env, "short", tlc_timeout("short", "Invariant I is violated"))
    asserts.equals(env, "short", tlc_timeout("short", ""))
    return unittest.end(env)

_temporal_timeout_test = unittest.make(_temporal_timeout_impl)

_TESTS = {
    "outcomes": _outcomes_test,
    "resources": _resources_test,
    "order": _order_test,
    "temporal_timeout": _temporal_timeout_test,
}

def tlc_refusals_test_suite(name):
    """Declares one small test per refusal and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small", timeout = "short")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
