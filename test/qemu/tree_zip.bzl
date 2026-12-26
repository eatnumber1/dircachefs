# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""tree_zip: files of one repository, zipped under their own paths.

qemu_cc_test's `data` takes one file a label, so a tree of files goes into a
guest as one archive, which the guest's busybox unpacks (unzip). The same files
make the same bytes: the zipper writes a fixed time and the order given.
"""

def _entry(file):
    """The zipper's argument for `file`: its path in its repository=its path."""
    path = file.short_path
    if path.startswith("../"):
        path = path.split("/", 2)[2]
    return "%s=%s" % (path, file.path)

def _tree_zip_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name + ".zip")
    args = ctx.actions.args()
    args.add("cC", out)
    args.add_all(ctx.files.srcs, map_each = _entry)
    ctx.actions.run(
        outputs = [out],
        inputs = ctx.files.srcs,
        executable = ctx.executable._zipper,
        arguments = [args],
        mnemonic = "TreeZip",
        progress_message = "Zipping %{label}",
    )
    return [DefaultInfo(files = depset([out]))]

tree_zip = rule(
    implementation = _tree_zip_impl,
    doc = "Writes `<name>.zip` of `srcs`, each at its path in its repository.",
    attrs = {
        "srcs": attr.label_list(allow_files = True, mandatory = True),
        "_zipper": attr.label(
            default = "@bazel_tools//tools/zip:zipper",
            cfg = "exec",
            executable = True,
        ),
    },
)
