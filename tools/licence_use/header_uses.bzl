# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What the sources of some targets use of the headers under the LGPL.

`header_uses(name, targets)` runs //tools/licence_use:header_uses, with the
build's flags, over each first-party C++ source of `targets` and of everything
they are built from. It finds the headers by the notice at their top, so no
header is named here. Its outputs are the rows of header_uses.h and
`<name>.txt`, which lists their files. //tools/licence_use:tree_test judges the
rows.
"""

load(
    "@rules_cc//cc:find_cc_toolchain.bzl",
    "find_cpp_toolchain",
    "use_cc_toolchain",
)
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("@bedrock//tools:style_checks.bzl", "compile_flags")

HeaderUsesInfo = provider(
    doc = "How a target and everything it is built from is compiled.",
    fields = {
        "compilations": "depset of struct(source, name, flags, inputs)",
    },
)

_EDGES = ["deps", "implementation_deps", "actual"]

def _aspect_impl(target, ctx):
    built_from = []
    for edge in _EDGES:
        found = getattr(ctx.rule.attr, edge, None) or []
        built_from += found if type(found) == "list" else [found]
    is_ours = not target.label.repo_name and CcInfo in target
    return [HeaderUsesInfo(compilations = depset(
        _compilations(target, ctx) if is_ours else [],
        transitive = [
            t[HeaderUsesInfo].compilations
            for t in built_from
            if type(t) == "Target" and HeaderUsesInfo in t
        ],
    ))]

def _compilations(target, ctx):
    sources = [
        s
        for s in getattr(ctx.rule.files, "srcs", [])
        if s.extension not in ("h", "o", "a", "so")
    ]
    if not sources:
        return []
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
    flags = compile_flags(ctx, target, cc_toolchain, feature_configuration)
    inputs = depset(
        ctx.rule.files.srcs + getattr(ctx.rule.files, "hdrs", []),
        transitive = [
            target[CcInfo].compilation_context.headers,
            cc_toolchain.all_files,
        ],
    )
    compilations = []
    for source in sources:
        if source.extension != "cc":
            fail(("%s is no .cc file, which is all that " +
                  "tools/licence_use/header_uses.bzl has flags for") %
                 source.short_path)
        compilations.append(struct(
            source = source,
            name = "%s/%s" % (target.label.name, source.short_path),
            flags = tuple(flags),
            inputs = inputs,
        ))
    return compilations

_header_uses_aspect = aspect(
    implementation = _aspect_impl,
    attr_aspects = _EDGES,
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _header_uses_impl(ctx):
    # A target of two of `targets` is in the depset once.
    compilations = depset(transitive = [
        t[HeaderUsesInfo].compilations
        for t in ctx.attr.targets
    ]).to_list()
    rows = []
    for compilation in compilations:
        out = ctx.actions.declare_file(
            "_%s/%s.rows" % (ctx.label.name, compilation.name),
        )
        ctx.actions.run(
            executable = ctx.executable._tool,
            arguments = [ctx.actions.args()
                .add(out)
                .add(ctx.file._clang)
                .add(compilation.source)
                .add_all(compilation.flags)],
            inputs = depset(
                [ctx.file._clang],
                transitive = [compilation.inputs],
            ),
            outputs = [out],
            mnemonic = "HeaderUses",
            progress_message = "Reading the uses of LGPL headers in " +
                               compilation.source.short_path,
        )
        rows.append(out)
    manifest = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.write(manifest, "".join([r.short_path + "\n" for r in rows]))
    return [DefaultInfo(
        files = depset([manifest]),
        runfiles = ctx.runfiles([manifest] + rows),
    )]

header_uses = rule(
    implementation = _header_uses_impl,
    attrs = {
        "targets": attr.label_list(
            aspects = [_header_uses_aspect],
            mandatory = True,
        ),
        "_clang": attr.label(
            default = "@dcfs_llvm//:bin/clang",
            allow_single_file = True,
            cfg = "exec",
        ),
        # In the target configuration: in the exec one Clang's libraries would
        # be built a second time.
        "_tool": attr.label(
            default = "//tools/licence_use:header_uses",
            executable = True,
            cfg = "target",
        ),
    },
    doc = "The rows of header_uses.h for what `targets` are built from. " +
          "testonly, as the tool is.",
)
