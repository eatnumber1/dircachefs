# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests of tlc.bzl's resource classes.

Unit tests of what a run claims and of the class table, and analysis tests of
what a `tlc_test` target passes to TLC and to its runner and of an unknown
class failing.
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts", "unittest")
load("//formal:tlc_classes.bzl", "TLC_CLASS_OF_LOOP_TARGET")
load(
    "//third_party/tlaplus:tlc.bzl",
    "TLC_CLASSES",
    "TLC_RESOURCE_SETS",
    "tlc_exec_properties",
    "tlc_test",
)

def _asks(cpus, memory):
    """What the action asks an executor for: nothing of it is the test's."""
    return {
        "tlc.EstimatedCPU": cpus,
        "tlc.EstimatedComputeUnits": cpus,
        "tlc.EstimatedMemory": memory,
    }

def _claims_impl(ctx):
    env = unittest.begin(ctx)

    # A run claims a CPU for each worker, whatever its class: two runs of 16 at
    # once on a machine of 4 CPUs would each take twice their time.
    asserts.equals(env, {
        ("small", 1): {"cpu": 1, "memory": 700},
        ("small", 3): {"cpu": 3, "memory": 700},
        ("default", 1): {"cpu": 1, "memory": 1300},
        ("default", 3): {"cpu": 3, "memory": 1300},
        ("default", 4): {"cpu": 4, "memory": 1300},
        ("default", 16): {"cpu": 16, "memory": 1300},
        ("largest", 1): {"cpu": 1, "memory": 3500},
        ("largest", 4): {"cpu": 4, "memory": 3500},
        ("largest", 16): {"cpu": 16, "memory": 3500},
    }, {
        claim: resource_set("linux", 0)
        for claim, resource_set in TLC_RESOURCE_SETS.items()
    })

    asserts.equals(env, {}, tlc_exec_properties("small", None))
    asserts.equals(env, {}, tlc_exec_properties("default", 1))
    asserts.equals(
        env,
        _asks("3", "1300MB"),
        tlc_exec_properties("default", None),
    )
    asserts.equals(
        env,
        _asks("16", "3500MB"),
        tlc_exec_properties("largest", 16),
    )
    return unittest.end(env)

_claims_test = unittest.make(_claims_impl)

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

    asserts.equals(env, "tlc_output", options[0].split("=")[0])
    asserts.equals(env, ctx.attr.options, options[1:])

    # Where Bazel puts the pinned JDK and jar, and what it is built for, are
    # not this test's business.
    [tlc] = [
        action
        for action in analysistest.target_actions(env)
        if action.mnemonic == "Tlc"
    ]
    asserts.equals(env, ctx.attr.command, [
        _class_path_name(word)
        for word in tlc.argv[1:]
        if not word.startswith("--output=") and "/bin/java" not in word and
           not word.endswith("/tlc_run")
    ])

    # A model runs again when one of these changes, and only then: were a
    # program or library of ours among them, each change of it would run every
    # model.
    asserts.equals(env, sorted(ctx.attr.inputs + [
        "external/%s/file/tla2tools.jar",
        "third_party/tlaplus/tlc_patches",
        "third_party/tlaplus/tlc_run",
    ]), sorted({
        _source_name(f): None
        for f in tlc.inputs.to_list()
        if "remotejdk21_linux" not in f.path
    }.keys()))
    return analysistest.end(env)

def _class_path_name(word):
    """`word`, or TLC's class path without the directories of its two parts:
    the mended classes must come before the jar that has them too."""
    if not word.startswith("{root}/"):
        return word
    return ":".join([
        "{root}/%s/" + part.split("/")[-1]
        for part in word.split(":")
    ])

def _source_name(file):
    """The path of `file` without the configuration it was built in, or the
    pinned jar's without its repository's name."""
    if file.basename == "tla2tools.jar":
        return "external/%s/file/tla2tools.jar"
    return file.short_path

_settings_test = analysistest.make(
    _settings_impl,
    attrs = {
        "command": attr.string_list(mandatory = True),
        "inputs": attr.string_list(mandatory = True),
        "options": attr.string_list(mandatory = True),
    },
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
    inputs = [testdata + "fixture.tla", testdata + "fixture.cfg"]

    # Every attribute reaches TLC or the runner: a check whose option is lost would
    # pass whatever TLC did.
    checks = {
        "srcs": ["testdata/other.tla"],
        "coverage": "testdata/fixture.cfg",
        "expect_distinct_states": 42,
        "expect_output": ["one line", "a=b"],
        "expect_violation": "Invariant Inv is violated",
        "tlc_args": ["-coverage", "1"],
    }
    check_options = [
        "expect_output=one line",
        "expect_output=a=b",
        "expect_violation=Invariant Inv is violated",
        "expect_distinct_states=42",
        "coverage=" + testdata + "fixture.cfg",
    ]
    tests = []
    for label, resources, workers, attributes, options, srcs, used, xmx in [
        (
            "small",
            "small",
            None,
            checks,
            check_options,
            [testdata + "other.tla"],
            1,
            "512m",
        ),
        ("default", "default", None, {}, [], [], 3, "1g"),
        (
            "largest",
            "largest",
            None,
            {"expect_deadlock": True},
            ["expect_deadlock=true"],
            [],
            4,
            "3g",
        ),
        ("override", "default", 1, {}, [], [], 1, "1g"),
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
            options = options,
            inputs = inputs + srcs,
            command = [
                "-Xmx32m",
                "-XX:+UseSerialGC",
                "-XX:TieredStopAtLevel=1",
                "-cp",
                "TlcRun",
                "--workers=%d" % used,
                "--seconds=300",
            ] + ["--input=" + path for path in inputs + srcs] + [
                "--",
                "-XX:+UseParallelGC",
                "-XX:ParallelGCThreads={workers}",
                "-Xmx" + xmx,
                "-Xss4m",
                "-Djava.io.tmpdir={tmp}",
                "-cp",
                "{root}/%s/tlc_patches:{root}/%s/tla2tools.jar",
                "tlc2.TLC",
                "-workers",
                "{workers}",
                "-fp",
                "0",
                "-seed",
                "0",
                "-cleanup",
                "-metadir",
                "states",
                "-config",
                "fixture.cfg",
            ] + attributes.get("tlc_args", []) + ["fixture"],
            size = "small",
            timeout = "short",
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
        timeout = "short",
    )
    tests.append(":" + name + "_unknown_test")
    _claims_test(
        name = name + "_claims_test",
        size = "small",
        timeout = "short",
    )
    _classes_test(
        name = name + "_classes_test",
        size = "small",
        timeout = "short",
    )
    native.test_suite(
        name = name,
        tests = tests + [
            ":" + name + "_claims_test",
            ":" + name + "_classes_test",
        ],
    )
