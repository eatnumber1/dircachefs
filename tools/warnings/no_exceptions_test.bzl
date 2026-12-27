# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Compile the fixture with its actual cc_library command and expect rejection.

The fixture holds one finding and the diagnostic the compiler gives it is
named: no_exceptions_test expects `throw` refused with exceptions disabled,
and the same rule expects any other finding refused (.bazelrc's -Weverything
is on: warnings_on_test in BUILD.bazel).

Like bazel-skylib's lib/unittest.bzl, _action_retrieving_aspect_impl, an
aspect retrieves target.actions. Unlike an analysis-only flag assertion,
this executes the compiler, so a later -fexceptions cannot fool the check.
Only output paths change; no exception flag is injected by the test.
"""

load("@bazel_skylib//rules:diff_test.bzl", "diff_test")

_CompileInfo = provider(fields = ["actions"])

def _compile_aspect_impl(target, ctx):
    return [_CompileInfo(actions = [
        a
        for a in target.actions
        if a.mnemonic == "CppCompile"
    ])]

_compile_aspect = aspect(implementation = _compile_aspect_impl)

def _no_exceptions_test_impl(ctx):
    actions = ctx.attr.target_under_test[_CompileInfo].actions
    if not actions:
        fail("expected fixture compile actions")
    verdicts = []
    for i, action in enumerate(actions):
        output_paths = [f.path for f in action.outputs.to_list()]
        diagnostic = ctx.actions.declare_file(
            "%s.%s.diagnostic" % (ctx.label.name, i),
        )
        status = ctx.actions.declare_file("%s.%s.status" % (ctx.label.name, i))
        ctx.actions.run(
            inputs = action.inputs,
            outputs = [diagnostic, status],
            env = action.env,
            executable = ctx.executable._captured_run,
            arguments = [
                "--output=" + diagnostic.path,
                "--verdict=" + status.path,
                "--find=" + ctx.attr.text,
                "--",
            ] + [
                "/dev/null" if arg in output_paths else arg
                for arg in action.argv
            ],
            mnemonic = "ExceptionsCompile",
        )
        verdicts.append(status)
    report = ctx.actions.declare_file(ctx.label.name + ".actual")
    ctx.actions.run(
        inputs = verdicts,
        outputs = [report],
        executable = ctx.executable._captured_run,
        arguments = ["--output=" + report.path, "--", "/bin/cat"] +
                    [f.path for f in verdicts],
        mnemonic = "ExceptionsReport",
    )
    ctx.actions.write(
        ctx.outputs.expected,
        "status=1 found=true\n" * len(actions),
    )
    return [DefaultInfo(files = depset([report]))]

_CAPTURED_RUN = attr.label(
    default = "//tools:captured_run",
    executable = True,
    cfg = "exec",
)

_target_probe = rule(
    implementation = _no_exceptions_test_impl,
    outputs = {"expected": "%{name}.expected"},
    attrs = {
        "target_under_test": attr.label(
            mandatory = True,
            aspects = [_compile_aspect],
        ),
        "text": attr.string(mandatory = True),
        "_captured_run": _CAPTURED_RUN,
    },
)

_exec_probe = rule(
    implementation = _no_exceptions_test_impl,
    outputs = {"expected": "%{name}.expected"},
    attrs = {
        "target_under_test": attr.label(
            mandatory = True,
            aspects = [_compile_aspect],
            cfg = "exec",
        ),
        "text": attr.string(mandatory = True),
        "_captured_run": _CAPTURED_RUN,
    },
)

def no_exceptions_test(name, target_under_test, exec_configuration = False,
                       text = "cannot use 'throw' with exceptions disabled",
                       **kwargs):
    """Use skylib's diff_test runner rather than adding a shell test runner.

    Its file1/file2 contract is documented in rules/diff_test.bzl.
    """
    probe = _exec_probe if exec_configuration else _target_probe
    probe(
        name = name + "_probe",
        testonly = True,
        target_under_test = target_under_test,
        text = text,
    )
    diff_test(
        name = name,
        file1 = name + "_probe.expected",
        file2 = name + "_probe",
        failure_message = (
            "Expected compiler exit 1 and the diagnostic `%s`." % text
        ),
        **kwargs
    )
