# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Judging a run of crux-llvm, and a source with a planted break."""

load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

def _plant_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name + ".cc")
    ctx.actions.expand_template(
        template = ctx.file.src,
        output = out,
        substitutions = ctx.attr.substitutions,
    )
    return [DefaultInfo(files = depset([out]))]

# `src` with each key of `substitutions` replaced by its value. A key that is
# not in `src` plants nothing, and the canary of it is red.
plant_source = rule(
    implementation = _plant_impl,
    attrs = {
        "src": attr.label(allow_single_file = True),
        "substitutions": attr.string_dict(),
    },
)

def _verdict_test_impl(ctx):
    program = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = program,
        target_file = ctx.executable._judge,
        is_executable = True,
    )
    return [DefaultInfo(
        executable = program,
        runfiles = ctx.runfiles(files = ctx.files.data).merge(
            ctx.attr._judge[DefaultInfo].default_runfiles,
        ),
    )]

# Every verdict runs the one program: a cc_test of each would link it again,
# 3,000 times.
_verdict_test = rule(
    implementation = _verdict_test_impl,
    test = True,
    attrs = {
        "data": attr.label_list(allow_files = True),
        "_judge": attr.label(
            default = "//bedrock/proof:verdict_keep",
            executable = True,
            cfg = "target",
        ),
    },
)

def verdict_test(name, run, args):
    """Judges the output of the crux_run of `run` (verdict_main's arguments)."""
    _verdict_test(
        name = name,
        size = "small",
        timeout = "short",
        args = [args[0], "$(rootpath :%s_crux.txt)" % run] + args[1:],
        data = [":" + run + "_crux.txt"],
        # crux_run may take minutes: the gate runs such a test beside the guest
        # tests, not ahead of them (tools/history_gate_main.cc).
        tags = ["slow-build"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
