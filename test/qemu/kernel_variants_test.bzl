# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins kernel_variants.bzl: which variants a test gets, and the table checks.

One skylib unit test for each rule of the plan and for each refusal of the
tables, each asserting the exact result.
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    "//test/qemu:kernel_variants.bzl",
    "DEFAULT_KERNEL_TAG",
    "OFF_TAG",
    "PUSH_TAG",
    "VARIANT_KERNELS",
    "facts_variant_tags",
    "kernel_series",
    "kernel_variant_plan",
)
load(
    "//test/qemu:refusals.bzl",
    "kernel_missing_refusal",
    "kernel_series_refusal",
    "kernel_tables_refusal",
)

_SEE = "; see test/qemu/kernel_variants.bzl"

def _tables(package, rules, push, not_on):
    return kernel_tables_refusal(
        package,
        rules,
        push,
        not_on,
        VARIANT_KERNELS,
        PUSH_TAG,
    )

def _missing(package, rules, not_on):
    return kernel_missing_refusal(
        package,
        rules,
        not_on,
        VARIANT_KERNELS,
        DEFAULT_KERNEL_TAG,
        OFF_TAG,
    )

def _plan_impl(ctx):
    env = unittest.begin(ctx)
    plan = kernel_variant_plan("//p:t", "t", ["e2e"], {}, {})
    asserts.equals(env, ["t_6_12", "t_latest"], [v["name"] for v in plan])
    asserts.equals(
        env,
        ["//test/env:kernel_6_12", "//test/env:kernel_latest"],
        [v["kernel"] for v in plan],
    )
    asserts.equals(env, ["e2e", "dcfs-kernel-6-12", "manual"], plan[0]["tags"])
    asserts.equals(env, ["e2e", "dcfs-kernel-7-3", "manual"], plan[1]["tags"])
    asserts.equals(
        env,
        ["6.12.122", "7.3.9"],
        [v["release"] for v in plan],
    )
    return unittest.end(env)

def _push_impl(ctx):
    env = unittest.begin(ctx)

    # Every variant is manual; the push set's carry the push tag as well.
    push = {"//p:t": {"6_12": "why"}}
    plan = kernel_variant_plan("//p:t", "t", [], push, {})
    asserts.equals(
        env,
        ["dcfs-kernel-6-12", "dcfs-kernel-push", "manual"],
        plan[0]["tags"],
    )
    asserts.equals(env, ["dcfs-kernel-7-3", "manual"], plan[1]["tags"])

    # The push set's keep the sanitizer and coverage builds.
    asserts.equals(env, [False, True], [v["plain_only"] for v in plan])

    # A test that is manual already is not tagged twice.
    plan = kernel_variant_plan("//p:t", "t", ["manual"], {}, {})
    # Only the night runs it, and so its variants (the history gate reads the
    # tag).
    asserts.equals(
        env,
        ["manual", "dcfs-kernel-6-12", "dcfs-night-only"],
        plan[0]["tags"],
    )
    return unittest.end(env)

def _facts_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, [], facts_variant_tags("6_18"))
    asserts.equals(
        env,
        ["dcfs-kernel-6-12", "dcfs-kernel-push", "manual"],
        facts_variant_tags("6_12"),
    )
    asserts.equals(
        env,
        ["dcfs-kernel-7-3", "dcfs-kernel-push", "manual"],
        facts_variant_tags("latest"),
    )
    return unittest.end(env)

def _not_on_impl(ctx):
    env = unittest.begin(ctx)
    not_on = {"//p:t": {"6_12": "why"}}
    plan = kernel_variant_plan("//p:t", "t", [], {}, not_on)
    asserts.equals(env, ["t_latest"], [v["name"] for v in plan])
    other = kernel_variant_plan("//p:u", "u", [], {}, not_on)
    asserts.equals(env, 2, len(other))
    return unittest.end(env)

def _tables_impl(ctx):
    env = unittest.begin(ctx)
    names = {
        "t": [],
        "t_6_12": ["dcfs-kernel-push", "manual"],
        "t_latest": ["manual"],
    }
    asserts.equals(
        env,
        None,
        _tables(
            "p",
            names,
            {"//p:t": {"6_12": "why"}},
            {"//p:t": {"latest": "why"}, "//q:u": {"6_12": "why"}},
        ),
    )
    asserts.equals(
        env,
        "PUSH names //p:x, which is not a test declared in package p" +
        "; fix: name a declared test, or delete the entry" + _SEE,
        _tables("p", names, {"//p:x": {"6_12": "why"}}, {}),
    )
    asserts.equals(
        env,
        "PUSH has //p:t on latest, but t_latest lacks the tag " +
        "dcfs-kernel-push; fix: declare the variant from the PUSH table, so " +
        "that it carries the tag CI selects it by" + _SEE,
        _tables("p", names, {"//p:t": {"latest": "why"}}, {}),
    )
    asserts.equals(
        env,
        "PUSH has //p:t on 6_12, but t_6_12 is tagged llvm_static_analyzer, " +
        "which ci_test_driver never runs by another tag; fix: remove the " +
        "entry" + _SEE,
        _tables(
            "p",
            dict(names, t_6_12 = ["dcfs-kernel-push", "llvm_static_analyzer"]),
            {"//p:t": {"6_12": "why"}},
            {},
        ),
    )
    asserts.equals(
        env,
        "NOT_ON names kernel 6_18 of //p:t, which is not a variant kernel " +
        "(6_12, latest); fix: use one of them, or delete the entry" + _SEE,
        _tables("p", names, {}, {"//p:t": {"6_18": "why"}}),
    )
    asserts.equals(
        env,
        "//p:t is on kernel 6_12 in PUSH and in NOT_ON" +
        "; fix: delete one of the entries" + _SEE,
        _tables(
            "p",
            names,
            {"//p:t": {"6_12": "why"}},
            {"//p:t": {"6_12": "why"}},
        ),
    )
    asserts.equals(
        env,
        "PUSH gives //p:t on 6_12 no reason; fix: say in the entry why the " +
        "test is on that kernel in every push" + _SEE,
        _tables("p", names, {"//p:t": {"6_12": ""}}, {}),
    )
    asserts.equals(
        env,
        "NOT_ON gives //p:t on 6_12 no reason; fix: name the kernel and " +
        "the change behind it, or the reason the test cannot run there" + _SEE,
        _tables("p", names, {}, {"//p:t": {"6_12": ""}}),
    )
    asserts.equals(
        env,
        "PUSH has //p:t on 6_12, but the package declares no t_6_12" +
        "; fix: remove the entry, or declare the test with the default " +
        "kernel and no kernel_series" + _SEE,
        _tables("p", {"t": []}, {"//p:t": {"6_12": "why"}}, {}),
    )
    return unittest.end(env)

def _series_impl(ctx):
    env = unittest.begin(ctx)

    # On the default kernel a test is tagged with it and has its variants.
    series = kernel_series("t", "//test/env:kernel", ["e2e"], None, "p")
    asserts.equals(env, ["e2e", "dcfs-kernel-6-18"], series["tags"])
    asserts.equals(env, ["t_6_12", "t_latest"], [v["name"] for v in series["variants"]])

    # An opt-out has a reason, and no variants.
    series = kernel_series("t", "//test/env:kernel", [], "no dcfs", "p")
    asserts.equals(env, ["dcfs-kernel-6-18", "dcfs-kernel-series-off"], series["tags"])
    asserts.equals(env, [], series["variants"])

    # A test on another kernel is no test of the default's.
    series = kernel_series("t", "//test/env:kernel_no_nfs", ["x"], None, "p")
    asserts.equals(env, ["x"], series["tags"])
    asserts.equals(env, [], series["variants"])

    # A test on a flavour of the default kernel has its variants on that
    # flavour of each series.
    series = kernel_series("t", "//test/env:kernel_shrinker", ["x"], None, "p")
    asserts.equals(env, ["x", "dcfs-kernel-6-18"], series["tags"])
    asserts.equals(
        env,
        ["//test/env:kernel_6_12_shrinker", "//test/env:kernel_latest_shrinker"],
        [v["kernel"] for v in series["variants"]],
    )
    return unittest.end(env)

def _off_reason_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, kernel_series_refusal("t", None))
    asserts.equals(env, None, kernel_series_refusal("t", "xfstests: costly"))
    asserts.equals(
        env,
        "t: kernel_series is empty; fix: give the reason the test has no " +
        "variants on the other kernels, or delete kernel_series" + _SEE,
        kernel_series_refusal("t", ""),
    )
    asserts.equals(
        env,
        "t: kernel_series is False; fix: give the reason the test has no " +
        "variants on the other kernels, or delete kernel_series" + _SEE,
        kernel_series_refusal("t", False),
    )
    return unittest.end(env)

def _missing_impl(ctx):
    env = unittest.begin(ctx)
    both = {"t": ["dcfs-kernel-6-18"], "t_6_12": [], "t_latest": []}
    asserts.equals(env, None, _missing("p", both, {}))
    off = {"t": ["dcfs-kernel-6-18", "dcfs-kernel-series-off"]}
    asserts.equals(env, None, _missing("p", off, {}))
    asserts.equals(
        env,
        "//p:t is on the default kernel only: it has no t_latest, no " +
        "opt-out and no NOT_ON entry; fix: declare it by a macro that " +
        "makes its variants, or give kernel_series the reason it has none" +
        _SEE,
        _missing(
            "p",
            {"t": ["dcfs-kernel-6-18"], "t_6_12": []},
            {},
        ),
    )
    asserts.equals(
        env,
        None,
        _missing(
            "p",
            {"t": ["dcfs-kernel-6-18"], "t_6_12": []},
            {"//p:t": {"latest": "why"}},
        ),
    )
    return unittest.end(env)

_plan_test = unittest.make(_plan_impl)
_series_test = unittest.make(_series_impl)
_off_reason_test = unittest.make(_off_reason_impl)
_missing_test = unittest.make(_missing_impl)
_push_test = unittest.make(_push_impl)
_facts_test = unittest.make(_facts_impl)
_not_on_test = unittest.make(_not_on_impl)
_tables_test = unittest.make(_tables_impl)

_TESTS = {
    "plan": _plan_test,
    "series": _series_test,
    "off_reason": _off_reason_test,
    "missing": _missing_test,
    "push": _push_test,
    "facts": _facts_test,
    "not_on": _not_on_test,
    "tables": _tables_test,
}

def kernel_variants_test_suite(name):
    """Declares one small test per rule and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small", timeout = "short")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
