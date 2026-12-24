# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The bitcode of a library and what it needs, for crux-llvm.

`bitcode(dep, overrides)` builds `dep` and everything under it in a
configuration whose compile actions write LLVM bitcode in place of objects
(`-emit-llvm`, -O2, no jump tables, no SimplifyCFG speculation: the flags the
proofs are measured with; see
docs/plan/notes/parser-proof-third-party-2026-12-24.md),
then links their objects with llvm-link into one module, and over it the
objects of each of `overrides` (llvm-link --override), which replace what is
defined earlier. Nothing outside these targets is built with those flags.
"""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

_FLAGS = [
    "-emit-llvm",
    "-O2",
    "-fno-jump-tables",
    "-mllvm",
    "-phi-node-folding-threshold=0",
    "-mllvm",
    "-two-entry-phi-node-folding-threshold=0",
    "-mllvm",
    "-speculate-one-expensive-inst=false",
]

def _transition_impl(settings, _attr):
    copt = settings["//command_line_option:copt"]
    return {"//command_line_option:copt": copt + _FLAGS}

_bitcode_transition = transition(
    implementation = _transition_impl,
    inputs = ["//command_line_option:copt"],
    outputs = ["//command_line_option:copt"],
)

def _objects(info, only_owner = None):
    objects = []
    for input in info[CcInfo].linking_context.linker_inputs.to_list():
        if only_owner != None and input.owner != only_owner:
            continue
        for library in input.libraries:
            objects.extend(
                library.pic_objects if library.pic_objects else library.objects,
            )
    return objects

def _bitcode_impl(ctx):
    objects = _objects(ctx.attr.dep[0])
    overrides = []
    for override in ctx.attr.overrides:
        overrides.extend(_objects(override, override.label))
    out = ctx.actions.declare_file(ctx.label.name + ".bc")
    args = ctx.actions.args()
    args.add("-o", out)
    args.add_all(objects)
    args.add_all(overrides, before_each = "--override")
    ctx.actions.run(
        executable = ctx.executable._llvm_link,
        arguments = [args],
        inputs = objects + overrides,
        outputs = [out],
        tools = [ctx.attr._lib[DefaultInfo].files],
        mnemonic = "BitcodeLink",
    )
    return [DefaultInfo(files = depset([out]))]

bitcode = rule(
    implementation = _bitcode_impl,
    attrs = {
        "dep": attr.label(providers = [CcInfo], cfg = _bitcode_transition),
        "overrides": attr.label_list(
            providers = [CcInfo],
            cfg = _bitcode_transition,
        ),
        "_llvm_link": attr.label(
            default = "@dcfs_llvm//:bin/llvm-link",
            executable = True,
            cfg = "exec",
            allow_single_file = True,
        ),
        "_lib": attr.label(default = "@dcfs_llvm//:lib", cfg = "exec"),
        "_allowlist_function_transition": attr.label(
            default = (
                "@bazel_tools//tools/allowlists/function_transition_allowlist"
            ),
        ),
    },
)
