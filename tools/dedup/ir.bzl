# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Optimized LLVM IR of our C++, one Bazel action per source file.

`ir_modules_here()` (at the end of a BUILD file) applies `ir_aspect` to each
production cc_library and cc_binary of the package; the aspect compiles every
.cc file with the build's own flags (tools/style_checks.bzl `compile_flags`:
the toolchain's, --copt, the rule's copts, includes and defines) and, after
them, `-S -emit-llvm -O2 -g0 -fdiscard-value-names` and the flags that turn
the sanitizers off, which win over the same flags earlier in the line. So the IR is cached per file and rebuilt only for a
file whose source, headers, flags or toolchain changed.

`ir_dups_report(name, modules)` links the IR of all those files (llvm-link),
runs llvm-sim on the module and prints the report (ir_report.py).

Bazel's documentation behind the API used here:
- aspects: https://bazel.build/extending/aspects
- `ctx.actions.run` (executable, tools, inputs, outputs):
  https://bazel.build/rules/lib/builtins/actions#run
- `use_cc_toolchain()` and `find_cpp_toolchain(ctx)` (rules_cc,
  cc/find_cc_toolchain.bzl): the aspect declares the C++ toolchain type in
  `toolchains` and looks the toolchain up from `ctx`, as
  tools/style_checks.bzl does.
"""

load("@rules_cc//cc:find_cc_toolchain.bzl", "find_cpp_toolchain", "use_cc_toolchain")
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("//tools:style_checks.bzl", "compile_flags")

IrInfo = provider(
    doc = "The IR of the sources of a target.",
    fields = {
        "modules": "depset of struct(source = path of the .cc, ir = File)",
    },
)

_KINDS = ("cc_library", "cc_binary")

# The flags after the build's own. -O2: the optimization the shipped binary
# gets, whatever the compilation mode of this build. No sanitizer and no
# sanitizer define (-DADDRESS_SANITIZER of --config=asan): the IR is data for
# the report, which means the same under every build, and the instrumented
# modules of a sanitizer build each carry an asan.module_ctor comdat that
# llvm-link refuses to link ("use of undefined comdat").
_IR_FLAGS = [
    "-S",
    "-emit-llvm",
    "-O2",
    "-g0",
    "-fdiscard-value-names",
    "-fno-sanitize=all",
    "-UADDRESS_SANITIZER",
]

_RUNTIME = ["@dcfs_llvm//:runtime_libs"]

def _aspect_impl(target, ctx):
    if ctx.rule.kind not in _KINDS:
        return [IrInfo(modules = depset())]
    cc_toolchain = find_cpp_toolchain(ctx)
    feature_configuration = cc_common.configure_features(
        ctx = ctx,
        cc_toolchain = cc_toolchain,
        requested_features = ctx.features,
        unsupported_features = ctx.disabled_features + [
            "layering_check",
            "module_maps",
            "parse_headers",
        ],
    )
    hdrs = getattr(ctx.rule.files, "hdrs", [])  # a cc_binary has none
    inputs = depset(
        ctx.rule.files.srcs + hdrs,
        transitive = [
            target[CcInfo].compilation_context.headers,
            cc_toolchain.all_files,
        ],
    )
    flags = compile_flags(ctx, target, cc_toolchain, feature_configuration)

    # Every binary has a `main`, and llvm-link refuses two definitions of a
    # symbol: a binary's sources name it after the binary.
    if ctx.rule.kind == "cc_binary":
        flags = flags + ["-Dmain=main_" + ctx.label.name]
    modules = []
    for source in ctx.rule.files.srcs:
        if source.extension != "cc":
            continue
        ir = ctx.actions.declare_file(
            "_ir/%s/%s.ll" % (ctx.label.name, source.short_path),
        )
        raw = ctx.actions.declare_file(
            "_ir/%s/%s.raw.ll" % (ctx.label.name, source.short_path),
        )
        ctx.actions.run(
            outputs = [raw],
            inputs = inputs,
            tools = [ctx.file._clang] + ctx.files._runtime,
            executable = ctx.file._clang,
            arguments = [ctx.actions.args()
                .add_all(flags)
                .add_all(_IR_FLAGS)
                .add(source)
                .add("-o")
                .add(raw)],
            mnemonic = "IrCompile",
            progress_message = "IR of %s" % source.short_path,
        )

        # Local functions get the file in their name: see ir_localize.py.
        ctx.actions.run(
            outputs = [ir],
            inputs = [raw],
            executable = ctx.executable._localize,
            arguments = [ctx.actions.args()
                .add("--source", source.short_path)
                .add("--in", raw)
                .add("--out", ir)],
            mnemonic = "IrLocalize",
            progress_message = "localize %s" % source.short_path,
        )
        modules.append(struct(source = source.short_path, ir = ir))
    return [IrInfo(modules = depset(modules))]

ir_aspect = aspect(
    implementation = _aspect_impl,
    attrs = {
        "_clang": attr.label(
            default = "@dcfs_llvm//:bin/clang",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_localize": attr.label(
            default = "//tools/dedup:ir_localize",
            executable = True,
            cfg = "exec",
        ),
        "_runtime": attr.label_list(
            default = _RUNTIME,
            allow_files = True,
            cfg = "exec",
        ),
    },
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _modules_impl(ctx):
    modules = depset(transitive = [t[IrInfo].modules for t in ctx.attr.targets])
    return [
        IrInfo(modules = modules),
        DefaultInfo(files = depset([m.ir for m in modules.to_list()])),
    ]

ir_modules = rule(
    implementation = _modules_impl,
    attrs = {
        "targets": attr.label_list(
            aspects = [ir_aspect],
            mandatory = True,
            providers = [CcInfo],
        ),
    },
    doc = "The IR of the sources of each of `targets`.",
)

def ir_modules_here(name = "ir_modules"):
    """ir_modules over every production target declared above this call.

    Put it last in a BUILD file. Production code is what is not `testonly`
    (tests, test helpers and the mocks of the fault-injection variants are),
    and what has no `target_compatible_with` (Bazel refuses a target that
    depends on one incompatible with the configuration). A package whose
    production code is `testonly` (//bench) lists its targets in `ir_modules`
    itself.

    `native.existing_rules()` returns the rules declared so far in the
    package, as dicts of their attributes:
    https://bazel.build/rules/lib/toplevel/native#existing_rules
    """
    targets = []
    for r in native.existing_rules().values():
        if r["kind"] not in _KINDS or r.get("target_compatible_with"):
            continue
        if r.get("testonly"):
            continue
        targets.append(":" + r["name"])
    ir_modules(
        name = name,
        targets = sorted(targets),
        visibility = ["//tools/dedup:__pkg__"],
    )

def _report_impl(ctx):
    # A source that two targets list is compiled once per target, with that
    # target's flags: the first target in label order stands for it.
    chosen = {}
    every = depset(transitive = [t[IrInfo].modules for t in ctx.attr.modules])
    for m in every.to_list():
        if m.source not in chosen or m.ir.path < chosen[m.source].path:
            chosen[m.source] = m.ir
    sources = sorted(chosen)
    irs = [chosen[s] for s in sources]

    # --internalize and every other llvm-link flag are left at their default:
    # the link is only to put the functions in one module.
    merged = ctx.actions.declare_file(ctx.label.name + ".merged.ll")
    ctx.actions.run(
        outputs = [merged],
        inputs = irs,
        tools = [ctx.file._link] + ctx.files._runtime,
        executable = ctx.file._link,
        arguments = [ctx.actions.args()
            .add("-S")
            .add("-o")
            .add(merged)
            .add_all(irs)],
        mnemonic = "IrLink",
        progress_message = "llvm-link %d modules" % len(irs),
    )
    sim = ctx.actions.declare_file(ctx.label.name + ".sim.json")
    ctx.actions.run(
        outputs = [sim],
        inputs = [merged],
        tools = [ctx.file._sim] + ctx.files._runtime,
        executable = ctx.file._sim,
        arguments = [ctx.actions.args().add(merged).add("-o").add(sim)],
        mnemonic = "IrSim",
        progress_message = "llvm-sim %s" % merged.short_path,
    )
    report = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.run(
        outputs = [report],
        inputs = irs + [merged, sim],
        executable = ctx.executable._report,
        arguments = [ctx.actions.args()
            .add("--merged", merged)
            .add("--sim", sim)
            .add("--out", report)
            .add_all(
                ["%s=%s" % (s, i.path) for s, i in zip(sources, irs)],
                before_each = "--ir",
            )],
        mnemonic = "IrReport",
        progress_message = "report of %s" % ctx.label,
    )
    return [DefaultInfo(files = depset([report]))]

ir_dups_report = rule(
    implementation = _report_impl,
    attrs = {
        "modules": attr.label_list(mandatory = True, providers = [IrInfo]),
        "_link": attr.label(
            default = "@dcfs_llvm//:bin/llvm-link",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_report": attr.label(
            default = "//tools/dedup:ir_report",
            executable = True,
            cfg = "exec",
        ),
        "_runtime": attr.label_list(
            default = _RUNTIME,
            allow_files = True,
            cfg = "exec",
        ),
        "_sim": attr.label(
            default = "@dcfs_llvm//:bin/llvm-sim",
            allow_single_file = True,
            cfg = "exec",
        ),
    },
    doc = "The report of duplicate function groups over `modules`.",
)
