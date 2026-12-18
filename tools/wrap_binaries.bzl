# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The linked test binaries that carry a `-Wl,--wrap`, for //tools:wrap_binds_tree_test (F1546).

`wrap_manifest(name, binaries)` writes `<name>.txt`: for each binary one
`binary<TAB>label<TAB>path` line and one `linkopt<TAB>label<TAB>flag` line
for each of its linkopts that mentions "wrap" (as the rule has them after
select() is resolved), one `generator<TAB>label<TAB>macro` line for the BUILD
macro that made it (generator_function), one `uncounted<TAB>label<TAB>reason`
line for each
binary whose wrappers do not count their firings (`uncounted`, label to
reason), and carries the executables as runfiles. The test
runs llvm-nm on them. An aspect reads the linkopts, since a rule cannot see
another rule's attributes.
"""

WrapOpts = provider(
    doc = "The linkopts of a target that mention wrap, and its macro.",
    fields = {
        "label": "string",
        "linkopts": "list of string",
        "generator": "string",
    },
)

def _aspect_impl(target, ctx):
    return [WrapOpts(
        label = "//%s:%s" % (ctx.label.package, ctx.label.name),
        linkopts = [
            opt
            for opt in getattr(ctx.rule.attr, "linkopts", [])
            if "wrap" in opt
        ],
        generator = ctx.rule.attr.generator_function,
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
        lines.append("generator\t%s\t%s\n" % (info.label, info.generator))
        for opt in info.linkopts:
            lines.append("linkopt\t%s\t%s\n" % (info.label, opt))
    labels = [
        "//%s:%s" % (binary.label.package, binary.label.name)
        for binary in ctx.attr.binaries
    ]
    for label, reason in ctx.attr.uncounted.items():
        if label not in labels:
            fail(("uncounted lists %s, which is not one of the binaries; " +
                  "fix: remove it from UNCOUNTED_WRAP_BINARIES, or add the " +
                  "label to WRAP_BINARIES (tools/BUILD.bazel)") % label)
        lines.append("uncounted\t%s\t%s\n" % (label, reason))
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
        "uncounted": attr.string_dict(),
    },
    doc = "Manifest and runfiles of the test binaries that wrap symbols.",
)
