# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The files a dcfs release publishes, in one directory (tools/release)."""

def _bundle_impl(ctx):
    binary = ctx.file.binary
    stripped = ctx.actions.declare_file(ctx.label.name + ".dcfs.stripped")
    ctx.actions.run(
        executable = ctx.executable._strip,
        arguments = ["-o", stripped.path, binary.path],
        inputs = depset([binary], transitive = [ctx.attr._strip_files.files]),
        outputs = [stripped],
        mnemonic = "StripDcfs",
        progress_message = "Stripping %s" % binary.short_path,
    )
    sboms = ctx.files.sboms
    sbom_dir = sboms[0].dirname
    texts = ctx.attr.texts
    text_files = []
    text_args = []
    for name, target in texts.items():
        f = target.files.to_list()[0]
        text_files.append(f)
        text_args.append("%s=%s" % (name, f.path))
    out = ctx.actions.declare_directory(ctx.label.name)
    ctx.actions.run(
        executable = ctx.executable._assemble,
        arguments = [
            "--out_dir=" + out.path,
            "--binary=" + stripped.path,
            "--linked_deps=" + ctx.file.linked_deps.path,
            "--man=" + ctx.file.man.path,
            "--sbom_dir=" + sbom_dir,
            "--components=" + ctx.file.components.path,
            "--head=" + ctx.file.head.path,
            "--licenses=" + ctx.file.licenses.path,
            "--texts=" + ",".join(text_args),
        ],
        inputs = [
            stripped,
            ctx.file.linked_deps,
            ctx.file.man,
            ctx.file.components,
            ctx.file.head,
            ctx.file.licenses,
        ] + sboms + text_files,
        outputs = [out],
        mnemonic = "DcfsReleaseBundle",
        progress_message = "Assembling the release bundle",
    )
    return [DefaultInfo(files = depset([out]))]

release_bundle = rule(
    implementation = _bundle_impl,
    attrs = {
        "binary": attr.label(allow_single_file = True, mandatory = True),
        "components": attr.label(allow_single_file = True, mandatory = True),
        "head": attr.label(allow_single_file = True, mandatory = True),
        "licenses": attr.label(allow_single_file = True, mandatory = True),
        "linked_deps": attr.label(allow_single_file = True, mandatory = True),
        "man": attr.label(allow_single_file = True, mandatory = True),
        "sboms": attr.label_list(allow_files = True, mandatory = True),
        "texts": attr.string_keyed_label_dict(allow_files = True, mandatory = True),
        "_assemble": attr.label(
            default = "//tools/release:bundle_main",
            cfg = "exec",
            executable = True,
        ),
        "_strip": attr.label(
            default = "@dcfs_llvm//:bin/llvm-strip",
            cfg = "exec",
            executable = True,
            allow_single_file = True,
        ),
        # The program, which _strip starts, and its libraries.
        "_strip_files": attr.label(default = "@dcfs_llvm//:llvm-strip", cfg = "exec"),
    },
)
