# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The catalogue of the helpers in our headers, one Bazel action a header.

`helpers_catalogue` applies an aspect to the C++ targets that each package's
style_findings_here() has listed, and to the libraries of ours that they depend
on, which finds those of our other modules (bedrock, fusewire, groundrules) too.
The rule parses each header of a cc_library with the flags of the build
(declared_helpers_main.cc), so a header is read again only when it, what it
includes or its flags change. The catalogue is a C++ library (catalogue.h), so
that the program that searches it is one file.
"""

load("@rules_cc//cc:cc_library.bzl", "cc_library")
load("@rules_cc//cc:find_cc_toolchain.bzl", "use_cc_toolchain")
load("//tools/dedup:functions.bzl", "compilation")

_HeadersInfo = provider(
    doc = "The headers of a target and of those it depends on.",
    fields = {"headers": "depset of struct: `file`; `path`, as an #include " +
                         "names it; `target`; `flags`, a tuple, and " +
                         "`inputs`, a depset, of the compiler"},
)

# The repositories whose headers are ours, by the name that Bazel has for them,
# and how a BUILD file here names them.
_OURS = {
    Label("//:MODULE.bazel").repo_name: "",
    Label("@bedrock//:MODULE.bazel").repo_name: "@bedrock",
    Label("@fusewire//:MODULE.bazel").repo_name: "@fusewire",
    Label("@groundrules//:MODULE.bazel").repo_name: "@groundrules",
}

_ALONG = ["targets", "deps", "implementation_deps"]

def _aspect_impl(target, ctx):
    below = []
    for name in _ALONG:
        of = getattr(ctx.rule.attr, name, None)
        if type(of) == "list":
            below += [t[_HeadersInfo].headers for t in of if _HeadersInfo in t]
    headers = []
    label = target.label
    if ctx.rule.kind == "cc_library" and label.repo_name in _OURS:
        files = [h for h in ctx.rule.files.hdrs if h.extension == "h"]
        compiled = compilation(target, ctx) if files else None
        for file in files:
            path = file.short_path
            if path.startswith("../"):
                path = path.removeprefix("../").partition("/")[2]
            headers.append(struct(
                file = file,
                flags = tuple(compiled.flags),
                inputs = compiled.inputs,
                path = path,
                target = "%s//%s:%s" % (_OURS[label.repo_name], label.package, label.name),
            ))
    return [_HeadersInfo(headers = depset(headers, transitive = below))]

_headers_aspect = aspect(
    implementation = _aspect_impl,
    attr_aspects = _ALONG,
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _catalogue_source_impl(ctx):
    files = []
    headers = depset(transitive = [t[_HeadersInfo].headers for t in ctx.attr.targets])
    for header in headers.to_list():
        out = ctx.actions.declare_file("_%s/%s/%s.txt" % (
            ctx.label.name,
            header.target.replace("@", "").replace("//", "/").replace(":", "/").removeprefix("/"),
            header.path,
        ))
        ctx.actions.run(
            outputs = [out],
            inputs = header.inputs,
            tools = [ctx.file._clang] + ctx.files._runtime,
            executable = ctx.executable._declared_helpers,
            arguments = [ctx.actions.args()
                .add(out)
                .add(header.path)
                .add(header.target)
                .add(ctx.file._clang)
                .add_all(header.flags)
                .add("-fsyntax-only")
                .add_all(["-x", "c++-header"])
                .add(header.file)],
            mnemonic = "DeclaredHelpers",
            progress_message = "helpers of %s" % header.path,
        )
        files.append(out)
    source = ctx.actions.declare_file(ctx.label.name + ".cc")
    ctx.actions.run(
        outputs = [source],
        inputs = files,
        executable = ctx.executable._catalogue_source,
        arguments = [ctx.actions.args().add(source).add_all(files)],
        mnemonic = "HelpersCatalogue",
        progress_message = "catalogue of helpers %s" % ctx.label,
    )
    return [DefaultInfo(files = depset([source]))]

_catalogue_source = rule(
    implementation = _catalogue_source_impl,
    attrs = {
        "targets": attr.label_list(
            aspects = [_headers_aspect],
            mandatory = True,
        ),
        "_catalogue_source": attr.label(
            default = "//tools/helpers:catalogue_source",
            executable = True,
            cfg = "exec",
        ),
        # The driver looks for its configuration and its headers beside this.
        "_clang": attr.label(
            default = "@dcfs_llvm//:bin/clang",
            allow_single_file = True,
            cfg = "exec",
        ),
        "_declared_helpers": attr.label(
            default = "//tools/helpers:declared_helpers",
            executable = True,
            cfg = "exec",
        ),
        "_runtime": attr.label_list(
            default = ["@dcfs_llvm//:clang"],
            allow_files = True,
            cfg = "exec",
        ),
    },
    doc = "The C++ source of catalogue.h for the helpers of `targets`.",
)

def helpers_catalogue(name, targets, **kwargs):
    """A cc_library that defines catalogue.h.

    Args:
      name: the library's name.
      targets: C++ targets, or the style_findings of a package.
      **kwargs: what both the library and the rule that writes its source take.
    """
    _catalogue_source(
        name = name + "_cc",
        targets = targets,
        **kwargs
    )
    cc_library(
        name = name,
        srcs = [name + "_cc"],
        hdrs = ["catalogue.h"],
        **kwargs
    )
