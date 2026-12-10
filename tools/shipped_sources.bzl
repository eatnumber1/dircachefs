# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Collects the C and C++ source files of everything a binary is built from.

`shipped_sources(name, binaries)` writes `<name>.txt`, one source file per line
(its runfiles-relative path; external repositories are under `../`), and
carries the files as runfiles. The approved_settings check of
tools/repo_shape.py reads them for the settings a binary can read. The walk
follows the edges a C++ binary is built from, `deps` and
`implementation_deps`, the same edges as tools/first_party_objects.bzl, and
takes each target's `srcs`, `hdrs` and `textual_hdrs` that are source files
(a generated file is not read). No action runs: the files are only fetched.
"""

ShippedSourcesInfo = provider(
    doc = "Source files of a target and everything it depends on.",
    fields = {"sources": "depset of File"},
)

_EDGES = ["deps", "implementation_deps"]
_FILE_ATTRS = ["srcs", "hdrs", "textual_hdrs"]

def _aspect_impl(target, ctx):
    direct = []
    for attr in _FILE_ATTRS:
        for f in getattr(ctx.rule.files, attr, []):
            if f.is_source:
                direct.append(f)
    transitive = []
    for attr in _EDGES:
        for dep in getattr(ctx.rule.attr, attr, []):
            if ShippedSourcesInfo in dep:
                transitive.append(dep[ShippedSourcesInfo].sources)
    sources = depset(direct, transitive = transitive)
    return [ShippedSourcesInfo(sources = sources)]

_sources_aspect = aspect(
    implementation = _aspect_impl,
    attr_aspects = _EDGES,
)

def _shipped_sources_impl(ctx):
    sources = depset(transitive = [
        b[ShippedSourcesInfo].sources
        for b in ctx.attr.binaries
    ]).to_list()
    manifest = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.write(manifest, "".join([s.short_path + "\n" for s in sources]))
    return [DefaultInfo(
        files = depset([manifest]),
        runfiles = ctx.runfiles(files = sources + [manifest]),
    )]

shipped_sources = rule(
    implementation = _shipped_sources_impl,
    attrs = {
        "binaries": attr.label_list(
            aspects = [_sources_aspect],
            mandatory = True,
        ),
    },
    doc = "Manifest and runfiles of the sources `binaries` are built from.",
)
