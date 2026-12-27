# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The files of another module, where a test reads them by their own names.

`module_tree(name, srcs)` puts each file of `srcs` into the runfiles of what
has it as data at its path in its own repository: bedrock's syscalls.h is
bedrock/syscalls.h there, as in an #include. Without it the path would name the
repository (../bedrock+/bedrock/syscalls.h). `NAME.txt` lists the paths.
"""

def _module_tree_impl(ctx):
    files = {
        f.short_path.split("/", 2)[2]: f
        for f in ctx.files.srcs
    }
    listing = ctx.actions.declare_file(ctx.label.name + ".txt")
    ctx.actions.write(listing, "".join([path + "\n" for path in sorted(files)]))
    return [DefaultInfo(
        files = depset([listing]),
        runfiles = ctx.runfiles(files = [listing], symlinks = files),
    )]

module_tree = rule(
    implementation = _module_tree_impl,
    attrs = {
        "srcs": attr.label_list(
            allow_files = True,
            doc = "Source files of one other module.",
            mandatory = True,
        ),
    },
    doc = "Files of another module at their paths in it, and the list of them.",
)
