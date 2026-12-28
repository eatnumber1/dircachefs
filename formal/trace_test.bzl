# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What the two halves of a tla_trace_test read (trace.bzl).

The recording must not read the model, or a change of the model boots the
guest; the test must not read the guest, or a change of dcfs that leaves the
traces as they were runs TLC on them again. No proof: what a target reads is
what Bazel's analysis makes of the rule, so this asks the analysis.
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts")

_RECORD = "TlaTraceRecord"

_Files = provider(fields = ["initramfs"])

def _files_impl(_target, ctx):
    return [_Files(initramfs = ctx.rule.file.initramfs)]

_files = aspect(implementation = _files_impl)

def _names(files, suffixes):
    return [f.basename for f in files if f.basename.endswith(suffixes)]

def _recordings(env):
    actions = analysistest.target_actions(env)
    return [a for a in actions if a.mnemonic == _RECORD]

def _split_impl(ctx):
    env = analysistest.begin(ctx)
    target = analysistest.target_under_test(env)
    recordings = _recordings(env)
    initramfs = target[_Files].initramfs
    asserts.equals(env, 1, len(recordings), "the actions that record")
    if recordings:
        reads = recordings[0].inputs.to_list()
        asserts.true(env, initramfs in reads, "the recording boots the image")
        asserts.equals(
            env,
            [],
            _names(reads, (".tla", ".jar")),
            "of the model, the recording reads",
        )
        asserts.equals(
            env,
            [],
            [f.basename for f in reads if "trace_validate" in f.basename],
            "of the check, the recording reads",
        )
    test_reads = target[DefaultInfo].default_runfiles.files.to_list()
    asserts.false(env, initramfs in test_reads, "the test reads the image")
    asserts.equals(
        env,
        [],
        _names(test_reads, (".serial.log",)),
        "of the whole log, the test reads",
    )
    asserts.true(
        env,
        "Trace.tla" in [f.basename for f in test_reads],
        "the test reads the model",
    )
    return analysistest.end(env)

_split_test = analysistest.make(
    _split_impl,
    extra_target_under_test_aspects = [_files],
)

def _in_test_impl(ctx):
    env = analysistest.begin(ctx)
    target = analysistest.target_under_test(env)
    recordings = _recordings(env)
    asserts.equals(env, 0, len(recordings), "the actions that record")
    test_reads = target[DefaultInfo].default_runfiles.files.to_list()
    asserts.true(
        env,
        target[_Files].initramfs in test_reads,
        "the test boots the image",
    )
    return analysistest.end(env)

_in_test_test = analysistest.make(
    _in_test_impl,
    config_settings = {str(Label("//formal:trace_guest_in_test")): True},
    extra_target_under_test_aspects = [_files],
)

def trace_halves_test_suite(name, qemu, uml):
    """Tests of a trace test whose guest is on QEMU, and of one on UML.

    Args:
      name: the suite's name.
      qemu: a tla_trace_test.
      uml: a tla_trace_test with `uml`.
    """
    tests = []
    for kind, target in [("qemu", qemu), ("uml", uml)]:
        for test, rule in [("split", _split_test), ("in_test", _in_test_test)]:
            tests.append("%s_%s_%s_test" % (name, kind, test))
            rule(
                name = tests[-1],
                size = "small",
                timeout = "short",
                target_under_test = target,
            )
    native.test_suite(name = name, tests = [":" + t for t in tests])
