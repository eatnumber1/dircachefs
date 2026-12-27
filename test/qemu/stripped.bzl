# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A program of a guest image without its debug sections (row F2007).

The guest has no symbolizer: a sanitizer report names module and offset, and
the host symbolizes it against the binary the build made (docs/testing.md,
"Sanitizers"). The copy a guest image holds is staged by this rule, so that
the debug sections, which no guest reads, are not unpacked into its RAM.
.symtab, the build ID and the coverage sections stay.
"""

def stripped(name, src, out, **kwargs):
    """Declares `out`, the program `src` less its .debug_* sections.

    Args:
        name: the rule's name.
        src: the label of the program.
        out: the file name of the result (its path is what an installing
            script may match on).
        **kwargs: for the genrule (visibility, tags).
    """
    native.genrule(
        name = name,
        testonly = 1,
        srcs = [src],
        outs = [out],
        cmd = "$(location @dcfs_llvm//:bin/llvm-strip) --strip-debug -o $@ $<",
        tools = [
            "@dcfs_llvm//:bin/llvm-strip",
            "@dcfs_llvm//:llvm-strip",
        ],
        **kwargs
    )

# For a rule that forwards a program (guest_daemon, sanitized): the tool.
STRIP_ATTRS = {
    "_strip": attr.label(
        default = "@dcfs_llvm//:bin/llvm-strip",
        allow_single_file = True,
        cfg = "exec",
        executable = True,
    ),
    # The program, which _strip starts, and its libraries.
    "_strip_files": attr.label(
        default = "@dcfs_llvm//:llvm-strip",
        cfg = "exec",
    ),
}

def stripped_files(ctx, files):
    """The `files` of a forwarded program less their .debug_* sections.

    Args:
        ctx: the rule's context, which has STRIP_ATTRS.
        files: the depset of the program's files.

    Returns:
        The list of the stripped files, in a directory named for the rule.
    """
    result = []
    for f in files.to_list():
        out = ctx.actions.declare_file(ctx.label.name + ".stripped/" + f.basename)
        ctx.actions.run(
            executable = ctx.executable._strip,
            arguments = ["--strip-debug", "-o", out.path, f.path],
            inputs = [f],
            outputs = [out],
            tools = [ctx.attr._strip_files[DefaultInfo].files],
            mnemonic = "GuestStrip",
        )
        result.append(out)
    return result
