# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of tlc.bzl's resource classes.

Unit tests of the tags and of the class table, and analysis tests of what a
`tlc_test` target passes to its runner and of an unknown class failing.
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts", "unittest")
load("//formal:tlc_classes.bzl", "TLC_CLASS_OF_LOOP_TARGET")
load("//third_party/tlaplus:tlc.bzl", "TLC_CLASSES", "tlc_tags", "tlc_test")

def _tags_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        ["cpu:1", "resources:memory:700"],
        tlc_tags("small", None),
    )
    asserts.equals(
        env,
        ["cpu:3", "resources:memory:1300"],
        tlc_tags("default", None),
    )
    asserts.equals(
        env,
        ["cpu:4", "resources:memory:3500"],
        tlc_tags("largest", None),
    )

    # The override changes the cpu tag and not the memory tag.
    asserts.equals(
        env,
        ["cpu:1", "resources:memory:1300"],
        tlc_tags("default", 1),
    )
    return unittest.end(env)

_tags_test = unittest.make(_tags_impl)

def _classes_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        ["default", "largest", "small"],
        sorted(TLC_CLASSES.keys()),
    )
    asserts.equals(env, (1, "512m", 700), TLC_CLASSES["small"])
    asserts.equals(env, (3, "1g", 1300), TLC_CLASSES["default"])
    asserts.equals(env, (4, "3g", 3500), TLC_CLASSES["largest"])
    for name, resources in TLC_CLASS_OF_LOOP_TARGET.items():
        asserts.true(
            env,
            resources in TLC_CLASSES,
            "%s: unknown class %s" % (name, resources),
        )
    return unittest.end(env)

_classes_test = unittest.make(_classes_impl)

def _settings_impl(ctx):
    env = analysistest.begin(ctx)

    # The options file of tools/tlc_test_runner.h.
    options = [
        line
        for action in analysistest.target_actions(env)
        if action.mnemonic == "FileWrite" and
           action.outputs.to_list()[0].basename.endswith(".options")
        for line in action.content.splitlines()
    ]

    # Where Bazel puts the pinned JDK and jar is not this test's business.
    asserts.equals(
        env,
        ["java", "jar"],
        [line.split("=")[0] for line in options[:2]],
    )
    asserts.equals(env, ctx.attr.options, options[2:])
    return analysistest.end(env)

_settings_test = analysistest.make(
    _settings_impl,
    attrs = {"options": attr.string_list(mandatory = True)},
)

def _unknown_class_impl(ctx):
    env = analysistest.begin(ctx)
    asserts.expect_failure(env, "resources must be one of")
    return analysistest.end(env)

_unknown_class_test = analysistest.make(
    _unknown_class_impl,
    expect_failure = True,
)

def tlc_classes_test(name):
    """Declares the tests and their fixture tlc_test targets.

    Args:
      name: the name of the test_suite that lists them.
    """
    # The fixtures are manual and never run: each analysis test below reads
    # one (target_under_test), and the unknown class's fails the analysis
    # on purpose. manual_run_by.txt records it.
    fixture_args = {
        "spec": "testdata/fixture.tla",
        "config": "testdata/fixture.cfg",
        "tags": ["manual"],
    }
    testdata = native.package_name() + "/testdata/"
    inputs = [
        "spec=" + testdata + "fixture.tla",
        "config=" + testdata + "fixture.cfg",
    ]

    # Every attribute reaches the runner: a check whose option is lost would
    # pass whatever TLC did.
    checks = {
        "srcs": ["testdata/fixture.tla"],
        "coverage": "testdata/fixture.cfg",
        "expect_distinct_states": 42,
        "expect_output": ["one line", "a=b"],
        "expect_violation": "Invariant Inv is violated",
        "tlc_args": ["-coverage", "1"],
    }
    check_options = [
        "srcs=" + testdata + "fixture.tla",
        "tlc_args=-coverage",
        "tlc_args=1",
        "expect_output=one line",
        "expect_output=a=b",
        "expect_violation=Invariant Inv is violated",
        "expect_distinct_states=42",
        "coverage=" + testdata + "fixture.cfg",
    ]
    tests = []
    for label, resources, workers, attributes, options in [
        ("small", "small", None, checks, ["workers=1", "xmx=512m"] + check_options),
        ("default", "default", None, {}, ["workers=3", "xmx=1g"]),
        (
            "largest",
            "largest",
            None,
            {"expect_deadlock": True},
            ["workers=4", "xmx=3g", "expect_deadlock=true"],
        ),
        ("override", "default", 1, {}, ["workers=1", "xmx=1g"]),
    ]:
        tlc_test(
            name = "%s_%s_fixture" % (name, label),
            resources = resources,
            workers = workers,
            **(fixture_args | attributes)
        )
        _settings_test(
            name = "%s_%s_test" % (name, label),
            target_under_test = ":%s_%s_fixture" % (name, label),
            options = inputs + options,
            size = "small",
        )
        tests.append(":%s_%s_test" % (name, label))
    tlc_test(
        name = name + "_unknown_fixture",
        resources = "huge",
        **fixture_args
    )
    _unknown_class_test(
        name = name + "_unknown_test",
        target_under_test = ":" + name + "_unknown_fixture",
        size = "small",
    )
    tests.append(":" + name + "_unknown_test")
    _tags_test(name = name + "_tags_test", size = "small")
    _classes_test(name = name + "_classes_test", size = "small")
    native.test_suite(
        name = name,
        tests = tests + [
            ":" + name + "_tags_test",
            ":" + name + "_classes_test",
        ],
    )
