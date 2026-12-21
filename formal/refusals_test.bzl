# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of tla_trace_test and the access-time matrix.

One skylib unit test per refusal, each asserting the exact message
(formal/refusals.bzl); the macros and rules pass that message to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    ":refusals.bzl",
    "atime_property_refusal",
    "atime_result_refusal",
    "tla_trace_cut_list_refusal",
    "tla_trace_guest_script_refusal",
    "tla_trace_timeout_refusal",
    "tla_trace_uml_refusal",
)

def _guest_script_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, tla_trace_guest_script_refusal("t", True, ""))
    asserts.equals(env, None, tla_trace_guest_script_refusal("t", False, "a.sh"))
    asserts.equals(
        env,
        "tla_trace_test(t): guest_script is required unless unit = True; " +
        "fix: set guest_script to the guest/*.sh script to run, or set " +
        "unit = True; see formal/trace.bzl, " +
        "\"tla_trace_test: guest_script\"",
        tla_trace_guest_script_refusal("t", False, ""),
    )
    return unittest.end(env)

_guest_script_test = unittest.make(_guest_script_impl)

def _timeout_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, tla_trace_timeout_refusal("t", False))
    asserts.equals(
        env,
        "tla_trace_test(t): timeout is not a test's to set; fix: delete " +
        "the timeout attribute: its class is the entry of the test's label " +
        "in GUEST_LIMITS, test/qemu/guest_limits.bzl; see " +
        "test/qemu/README.md, " +
        "\"Guest timeout\"",
        tla_trace_timeout_refusal("t", True),
    )
    return unittest.end(env)

_timeout_test = unittest.make(_timeout_impl)

def _cut_list_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        None,
        tla_trace_cut_list_refusal("t", True, "s", False),
    )
    asserts.equals(
        env,
        None,
        tla_trace_cut_list_refusal("t", False, "", True),
    )
    together = (
        "tla_trace_test(t): cut_list and cut_list_suite go together; fix: " +
        "set both (the list and the suite whose lines in it are the run's " +
        "cuts) or neither; see formal/trace.bzl, " +
        "\"tla_trace_test: cut_list\""
    )
    asserts.equals(
        env,
        together,
        tla_trace_cut_list_refusal("t", True, "", False),
    )
    asserts.equals(
        env,
        together,
        tla_trace_cut_list_refusal("t", False, "s", False),
    )
    asserts.equals(
        env,
        "tla_trace_test(t): allow_cuts beside a cut list; fix: delete " +
        "allow_cuts: a cut list allows the categories it lists; see " +
        "formal/trace.bzl, \"tla_trace_test: cut_list\"",
        tla_trace_cut_list_refusal("t", True, "s", True),
    )
    return unittest.end(env)

_cut_list_test = unittest.make(_cut_list_impl)

def _uml_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, tla_trace_uml_refusal("t", True, False))
    asserts.equals(env, None, tla_trace_uml_refusal("t", False, True))
    asserts.equals(
        env,
        "tla_trace_test(t): uml = True with unit = True; fix: drop uml, " +
        "or run a guest script: the UML guest boots the traced " +
        "initramfs (//test/qemu:initramfs_traced) and not a " +
        "qemu_cc_test's; see formal/trace.bzl, \"tla_trace_test: uml\"",
        tla_trace_uml_refusal("t", True, True),
    )
    return unittest.end(env)

_uml_test = unittest.make(_uml_impl)

def _atime_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, atime_property_refusal("a", "P", ["P", "Q"]))
    asserts.equals(
        env,
        "a: the recorded result lists X as violated, which is no property " +
        "of atime_matrix.tla; fix: regenerate formal/atime_results.bzl " +
        "from the model as the header of formal/atime_matrix.bzl says, so " +
        "every property named is one of PROPERTIES; see " +
        "formal/atime_matrix.bzl, \"atime_run: result\"",
        atime_property_refusal("a", "X", ["P", "Q"]),
    )
    asserts.equals(env, None, atime_result_refusal("a", {"a": 1}))
    asserts.equals(
        env,
        "a: no recorded result in formal/atime_results.bzl; fix: run the " +
        "pair as a survey and regenerate formal/atime_results.bzl as the " +
        "header of formal/atime_matrix.bzl says; see " +
        "formal/atime_matrix.bzl, \"atime_matrix: results\"",
        atime_result_refusal("a", {"b": 1}),
    )
    return unittest.end(env)

_atime_test = unittest.make(_atime_impl)

_TESTS = {
    "guest_script": _guest_script_test,
    "timeout": _timeout_test,
    "cut_list": _cut_list_test,
    "uml": _uml_test,
    "atime": _atime_test,
}

def formal_refusals_test_suite(name):
    """Declares one small test per refusal and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small", timeout = "short")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
