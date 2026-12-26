# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Judging a run of crux-llvm, and a source with a planted break."""

load("@rules_cc//cc:defs.bzl", "cc_test")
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

def verdict_test(name, run, args):
    """Judges the output of the crux_run of `run` (verdict_main's arguments)."""
    cc_test(
        name = name,
        size = "small",
        timeout = "short",
        args = [args[0], "$(rootpath :%s_crux.txt)" % run] + args[1:],
        data = [":" + run + "_crux.txt"],
        deps = ["//bedrock/proof:verdict_main_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
