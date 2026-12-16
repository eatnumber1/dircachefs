# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The linked test binaries that carry a `-Wl,--wrap`, for //tools:wrap_binds_tree_test (F1546).

`wrap_manifest(name, binaries)` writes `<name>.txt`: for each binary one
`binary<TAB>label<TAB>path` line and one `linkopt<TAB>label<TAB>flag` line
for each of its linkopts that mentions "wrap" (as the rule has them after
select() is resolved), and carries the executables as runfiles. The test
runs llvm-nm on them. An aspect reads the linkopts, since a rule cannot see
another rule's attributes.
"""

WrapOpts = provider(
    doc = "The linkopts of a target that mention wrap.",
    fields = {"label": "string", "linkopts": "list of string"},
)

def _aspect_impl(target, ctx):
    return [WrapOpts(
        label = "//%s:%s" % (ctx.label.package, ctx.label.name),
        linkopts = [
            opt
            for opt in getattr(ctx.rule.attr, "linkopts", [])
            if "wrap" in opt
        ],
    )]

_wrap_aspect = aspect(implementation = _aspect_impl)

def _wrap_manifest_impl(ctx):
    lines = []
    executables = []
    for binary in ctx.attr.binaries:
        info = binary[WrapOpts]
        executable = binary[DefaultInfo].files_to_run.executable
        executables.append(executable)
        lines.append("binary\t%s\t%s\n" % (info.label, executable.short_path))
        for opt in info.linkopts:
            lines.append("linkopt\t%s\t%s\n" % (info.label, opt))
    manifest = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.write(manifest, "".join(lines))
    return [DefaultInfo(
        files = depset([manifest]),
        runfiles = ctx.runfiles(files = executables + [manifest]),
    )]

wrap_manifest = rule(
    implementation = _wrap_manifest_impl,
    attrs = {
        "binaries": attr.label_list(aspects = [_wrap_aspect], mandatory = True),
    },
    doc = "Manifest and runfiles of the test binaries that wrap symbols.",
)
