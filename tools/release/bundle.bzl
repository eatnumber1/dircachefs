# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The files a dcfs release publishes, in one directory (tools/release)."""

def _opt_impl(settings, attr):
    return {"//command_line_option:compilation_mode": "opt"}

# The shipped binary is built optimized whatever `-c` says. Only that: a
# sanitizer or coverage flag of the command line would still reach it, so the
# bundle and its test are incompatible with those builds
# (BANNED_SYMBOLS_COMPATIBLE, as the tests of the shipped binary).
_opt = transition(
    implementation = _opt_impl,
    inputs = [],
    outputs = ["//command_line_option:compilation_mode"],
)

def _bundle_impl(ctx):
    binary = ctx.attr.binary[0][DefaultInfo].files.to_list()[0]
    stripped = ctx.actions.declare_file(ctx.label.name + ".dcfs.stripped")
    ctx.actions.run(
        executable = ctx.executable._strip,
        arguments = ["-o", stripped.path, binary.path],
        inputs = depset([binary], transitive = [ctx.attr._runtime_libs.files]),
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
    ctx.actions.run_shell(
        tools = [ctx.executable._assemble],
        # The directory is laid out by the tool, then SHA256SUMS lists its
        # files in byte order of their names (the C locale) with sha256sum(1).
        command = """
set -eu
assemble="$1"
shift
"$assemble" "$@"
cd "$DIRECTORY"
LC_ALL=C sha256sum -- * > SHA256SUMS.new
mv SHA256SUMS.new SHA256SUMS
""",
        env = {"DIRECTORY": out.path},
        arguments = [ctx.executable._assemble.path] + [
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
        "binary": attr.label(cfg = _opt, mandatory = True, executable = False),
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
        "_runtime_libs": attr.label(default = "@dcfs_llvm//:runtime_libs", cfg = "exec"),
        "_strip": attr.label(
            default = "@dcfs_llvm//:bin/llvm-strip",
            cfg = "exec",
            executable = True,
            allow_single_file = True,
        ),
    },
    # The transition makes `binary` a list; Bazel needs this to allow it.
)
