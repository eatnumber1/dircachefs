# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The daemon that a guest boots, by the build that the invocation asks for.

A rule and no alias: `bazel coverage` names a guest's daemon by its label, and
the label of an alias is that of what it stands for.
"""

load("//test/qemu:refusals.bzl", "booted_daemon_refusal")
load("//tools:release_build.bzl", "ReleaseBuildInfo")

def _booted_daemon_impl(ctx):
    refusal = booted_daemon_refusal(
        ctx.label.name,
        ctx.attr.released,
        ReleaseBuildInfo in ctx.attr.binary,
    )
    if refusal:
        fail(refusal)
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = out,
        target_file = ctx.executable.binary,
        is_executable = True,
    )
    return [
        DefaultInfo(
            executable = out,
            files = depset([out]),
            runfiles = ctx.attr.binary[DefaultInfo].default_runfiles,
        ),
        coverage_common.instrumented_files_info(
            ctx,
            dependency_attributes = ["binary"],
        ),
    ]

booted_daemon = rule(
    implementation = _booted_daemon_impl,
    attrs = {
        "binary": attr.label(
            cfg = "target",
            executable = True,
            mandatory = True,
        ),
        "released": attr.bool(
            doc = "Whether `binary` must be built as the release is.",
            mandatory = True,
        ),
    },
    executable = True,
)
