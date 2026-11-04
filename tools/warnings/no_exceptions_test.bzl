# SPDX-License-Identifier: MIT
"""Compile the fixture with its actual cc_library command and expect rejection.

Like bazel-skylib's lib/unittest.bzl, _action_retrieving_aspect_impl, an
aspect retrieves target.actions. Unlike an analysis-only flag assertion,
this executes the compiler, so a later -fexceptions cannot fool the check.
Only output paths change; no exception flag is injected by the test.
"""

_CompileInfo = provider(fields = ["actions"])

def _compile_aspect_impl(target, ctx):
    return [_CompileInfo(actions = [a for a in target.actions if a.mnemonic == "CppCompile"])]

_compile_aspect = aspect(implementation = _compile_aspect_impl)

def _no_exceptions_test_impl(ctx):
    actions = ctx.attr.target_under_test[_CompileInfo].actions
    if not actions:
        fail("expected fixture compile actions")
    checks = ["#!/bin/sh\nset -eu\n"]
    runfiles = []
    for i, action in enumerate(actions):
        output_paths = [f.path for f in action.outputs.to_list()]
        diagnostic = ctx.actions.declare_file("%s.%s.diagnostic" % (ctx.label.name, i))
        status = ctx.actions.declare_file("%s.%s.status" % (ctx.label.name, i))
        ctx.actions.run_shell(
            inputs = action.inputs,
            outputs = [diagnostic, status],
            env = action.env,
            arguments = [diagnostic.path, status.path] + [
                "/dev/null" if arg in output_paths else arg
                for arg in action.argv
            ],
            command = 'diagnostic=$1; status=$2; shift 2; "$@" > "$diagnostic" 2>&1; echo $? > "$status"',
            mnemonic = "ExceptionsCompile",
        )
        runfiles += [diagnostic, status]
        checks.append("""cat '{diagnostic}'
echo "fixture compiler exit: $(cat '{status}') (expected 1)"
test "$(cat '{status}')" = 1
grep -Fq "cannot use 'throw' with exceptions disabled" '{diagnostic}'
""".format(diagnostic = diagnostic.short_path, status = status.short_path))
    script = ctx.actions.declare_file(ctx.label.name + ".sh")
    ctx.actions.write(
        script,
        "".join(checks),
        is_executable = True,
    )
    return [DefaultInfo(executable = script, runfiles = ctx.runfiles(files = runfiles))]

no_exceptions_test = rule(
    implementation = _no_exceptions_test_impl,
    test = True,
    attrs = {"target_under_test": attr.label(mandatory = True, aspects = [_compile_aspect])},
)

no_exceptions_exec_test = rule(
    implementation = _no_exceptions_test_impl,
    test = True,
    attrs = {"target_under_test": attr.label(mandatory = True, aspects = [_compile_aspect], cfg = "exec")},
)
