"""EXPERIMENT (klee-llvm22): the bitcode of a library and its deps.

`bitcode(dep, overrides)`: the compile actions of `dep`'s closure run under an
outgoing transition that adds -emit-llvm -O2 -fno-jump-tables (lane 113's
bitcode.bzl does the same with a global --copt), and llvm-link joins the
objects, the objects of `overrides` over them (llvm-link --override).
`cut(bc)`: llvm-extract of what main reaches, constant initialisers kept.
"""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

def _copts_impl(settings, attr):
    _ignore = attr
    return {"//command_line_option:copt": settings["//command_line_option:copt"] + ["-emit-llvm", "-O2", "-fno-jump-tables", "-fno-vectorize", "-fno-slp-vectorize"]}

_copts = transition(
    implementation = _copts_impl,
    inputs = ["//command_line_option:copt"],
    outputs = ["//command_line_option:copt"],
)

def _objects(info, only_owner = None):
    objects = []
    for input in info[CcInfo].linking_context.linker_inputs.to_list():
        if only_owner != None and input.owner != only_owner:
            continue
        for library in input.libraries:
            objects.extend(library.pic_objects if library.pic_objects else library.objects)
    return objects

def _bitcode_impl(ctx):
    objects = _objects(ctx.attr.dep[0])
    overrides = []
    if ctx.attr.overrides:
        overrides = _objects(ctx.attr.overrides[0], ctx.attr.overrides[0].label)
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
        "dep": attr.label(providers = [CcInfo], cfg = _copts),
        "overrides": attr.label(providers = [CcInfo], cfg = _copts),
        "_llvm_link": attr.label(
            default = "@dcfs_llvm//:bin/llvm-link",
            executable = True,
            cfg = "exec",
            allow_single_file = True,
        ),
        "_lib": attr.label(default = "@dcfs_llvm//:lib", cfg = "exec"),
        "_allowlist_function_transition": attr.label(
            default = "@bazel_tools//tools/allowlists/function_transition_allowlist",
        ),
    },
)

def cut(name, bc):
    native.genrule(
        name = name,
        srcs = [bc],
        outs = [name + ".bc", name + "_dropped.txt"],
        cmd = "$(location //tools/klee_port:ir_tool) cut $(location " + bc + ") $(location " + name + ".bc) 2> $(location " + name + "_dropped.txt)",
        tools = ["//tools/klee_port:ir_tool"],
    )
    native.genrule(
        name = name + "_tokens",
        srcs = [":" + name + ".bc"],
        outs = [name + "_tokens.txt"],
        cmd = "$(location //tools/klee_port:ir_tool) tokens $(location :" + name + ".bc) > $@",
        tools = ["//tools/klee_port:ir_tool"],
    )
    native.genrule(
        name = name + "_gate",
        srcs = [":" + name + ".bc"],
        outs = [name + "_gate.txt"],
        cmd = "$(location //tools/klee_port:ir_tool) gate $(location :" + name + ".bc) >&2 && echo passed > $@",
        tools = ["//tools/klee_port:ir_tool"],
    )
    native.genrule(
        name = name + "_gate_report",
        srcs = [":" + name + ".bc"],
        outs = [name + "_gate_report.txt"],
        cmd = "$(location //tools/klee_port:ir_tool) gate $(location :" + name + ".bc) > $@; echo exit=$$? >> $@",
        tools = ["//tools/klee_port:ir_tool"],
    )

def klee_run(name, cut_bc, extra = "", external = "none", max_time = 0):
    """KLEE on `cut_bc`: the log has the run's output and the directory listing."""
    native.genrule(
        name = name,
        srcs = [
            cut_bc,
            "//tools/klee_port:rt_intrinsic",
            "//tools/klee_port:rt_freestanding",
            "//tools/klee_port:rt_kleelibc",
        ],
        outs = [name + ".log"],
        cmd = ("(KLEE_RUNTIME_LIBRARY_PATH=$$(dirname $(location //tools/klee_port:rt_intrinsic)) " +
               "$(location //tools/klee_port:klee) --libc=klee --external-calls=" + external + " " +
               "--output-dir=$(@D)/" + name + "_out --max-memory=0 --max-time=" + str(max_time) + " " + extra +
               " $(location " + cut_bc + "); echo exit=$$?; ls $(@D)/" + name + "_out; head -n 12 $(@D)/" + name + "_out/*.err || true) > $@ 2>&1"),
        tags = ["manual"],
        tools = ["//tools/klee_port:klee"],
    )
