# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A test binary built with `-c opt`, whatever the invocation.

`bazel test` builds with -O2 but with the asserts (.bazelrc), and a count of
those instructions is not of what users run. `optimized_binary` forwards a
binary built in the configuration of `--compilation_mode=opt` (its whole
dependency graph: the transition is on this rule), so a plain `bazel test` gets
the code without asserts. Not the release's LTO and profile
(tools/release_build.bzl): with them a count would also move because a changed
function no longer matches the recorded profile. Used by
`qemu_cc_test(optimized = True)` (the instruction counts).
"""

def _opt_impl(_settings, _attr):
    return {"//command_line_option:compilation_mode": "opt"}

_opt = transition(
    implementation = _opt_impl,
    inputs = [],
    outputs = ["//command_line_option:compilation_mode"],
)

def _optimized_binary_impl(ctx):
    binary = ctx.attr.binary[DefaultInfo].files.to_list()[0]
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.run_shell(
        inputs = [binary],
        outputs = [out],
        command = "cp -f \"$1\" \"$2\"",
        arguments = [binary.path, out.path],
        mnemonic = "CopyOptimizedBinary",
    )
    return [DefaultInfo(files = depset([out]), executable = out)]

optimized_binary = rule(
    implementation = _optimized_binary_impl,
    cfg = _opt,
    attrs = {"binary": attr.label(mandatory = True)},
)
