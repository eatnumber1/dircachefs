# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The functions of our C++, one Bazel action per source file, and the report
of those that are nearly the same.

`defined_functions_here()` (at the end of a BUILD file) applies an aspect to
each production cc_library and cc_binary of the package. The aspect says how
the build compiles the .cc files (tools/style_checks.bzl `compile_flags`), and
the rule lists the functions of each (defined_functions_main.cc), so a file is
parsed again only when its source, headers or flags change.

`similar_functions_report` compares the functions of all those files
(similar_functions_main.cc).
"""

load("@rules_cc//cc:find_cc_toolchain.bzl", "find_cpp_toolchain", "use_cc_toolchain")
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("@bedrock//tools:style_checks.bzl", "compile_flags")

FunctionsInfo = provider(
    doc = "The functions of the sources of a target.",
    fields = {"files": "depset of File"},
)

_SourcesInfo = provider(
    doc = "How the .cc files of a target are compiled.",
    fields = {
        "flags": "list of string or File",
        "inputs": "depset of File",
        "sources": "list of File",
    },
)

_KINDS = ("cc_library", "cc_binary")

def compilation(target, ctx):
    """How the build compiles the sources and headers of `target`.

    Args:
      target: a C++ target.
      ctx: the context of an aspect that has the fragment "cpp" and the
        toolchain of use_cc_toolchain().

    Returns:
      A struct of `flags`, the compiler's, and `inputs`, a depset of what it
      reads.
    """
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
    return struct(flags = flags, inputs = inputs)

def _aspect_impl(target, ctx):
    if ctx.rule.kind not in _KINDS:
        return [_SourcesInfo(flags = [], inputs = depset(), sources = [])]
    compiled = compilation(target, ctx)
    return [_SourcesInfo(
        flags = compiled.flags,
        inputs = compiled.inputs,
        sources = [s for s in ctx.rule.files.srcs if s.extension == "cc"],
    )]

_sources_aspect = aspect(
    implementation = _aspect_impl,
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _functions_impl(ctx):
    files = []
    for target in ctx.attr.targets:
        info = target[_SourcesInfo]
        for source in info.sources:
            out = ctx.actions.declare_file(
                "_functions/%s/%s.txt" % (target.label.name, source.short_path),
            )
            ctx.actions.run(
                outputs = [out],
                inputs = info.inputs,
                tools = [ctx.file._clang] + ctx.files._runtime,
                executable = ctx.executable._defined_functions,
                arguments = [ctx.actions.args()
                    .add(out)
                    .add(ctx.file._clang)
                    .add_all(info.flags)
                    .add("-fsyntax-only")
                    .add(source)],
                mnemonic = "DefinedFunctions",
                progress_message = "functions of %s" % source.short_path,
            )
            files.append(out)
    return [
        FunctionsInfo(files = depset(files)),
        DefaultInfo(files = depset(files)),
    ]

defined_functions = rule(
    implementation = _functions_impl,
    attrs = {
        "targets": attr.label_list(
            aspects = [_sources_aspect],
            mandatory = True,
            providers = [CcInfo],
        ),
        # The driver looks for its configuration and its headers beside this.
        "_clang": attr.label(
            default = "@dcfs_llvm//:bin/clang",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_defined_functions": attr.label(
            default = "//tools/dedup:defined_functions",
            executable = True,
            cfg = "exec",
        ),
        "_runtime": attr.label_list(
            default = ["@dcfs_llvm//:clang"],
            allow_files = True,
            cfg = "exec",
        ),
    },
    doc = "The functions of the sources of each of `targets`.",
)

def defined_functions_here(name = "defined_functions"):
    """defined_functions over every production target declared above this call.

    Production code is what is not `testonly`, and what has no
    `target_compatible_with`: Bazel refuses a target that depends on one the
    configuration cannot build.
    """
    defined_functions(
        name = name,
        testonly = True,  # the program that reads the sources is
        # The report is built when asked for (//tools/dedup).
        tags = ["llvm_static_analyzer", "manual"],
        targets = sorted([
            ":" + r["name"]
            for r in native.existing_rules().values()
            if r["kind"] in _KINDS and not r.get("target_compatible_with") and
               not r.get("testonly")
        ]),
        visibility = ["//tools/dedup:__pkg__"],
    )

def _report_impl(ctx):
    files = depset(
        transitive = [t[FunctionsInfo].files for t in ctx.attr.functions],
    )
    report = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.run(
        outputs = [report],
        inputs = files,
        executable = ctx.executable._similar_functions,
        arguments = [ctx.actions.args()
            .add(report)
            .add(ctx.attr.fewest_tokens)
            .add(ctx.attr.least_percent)
            .add_all(files)],
        mnemonic = "SimilarFunctions",
        progress_message = "similar functions of %s" % ctx.label,
    )
    return [DefaultInfo(files = depset([report]))]

similar_functions_report = rule(
    implementation = _report_impl,
    attrs = {
        "fewest_tokens": attr.int(mandatory = True),
        "functions": attr.label_list(
            mandatory = True,
            providers = [FunctionsInfo],
        ),
        "least_percent": attr.int(mandatory = True),
        "_similar_functions": attr.label(
            default = "//tools/dedup:similar_functions",
            executable = True,
            cfg = "exec",
        ),
    },
    doc = "The report of the similar functions among `functions`.",
)
