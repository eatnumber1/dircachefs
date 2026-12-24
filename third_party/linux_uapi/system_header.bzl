# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A header that is not ours, offered to the targets that depend on it as a
system header (-isystem), so that the compiler's warnings of ours do not
reach it. `cc_library`'s `includes` would add the directory as -I, and a
generated header's source directory does not exist (-Wmissing-include-dirs)."""

load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

def _system_header_impl(ctx):
    header = ctx.file.hdr
    suffix = "/" + ctx.attr.include_as
    if not header.path.endswith(suffix):
        fail("%s does not end in %s" % (header.path, suffix))
    directory = header.path[:-len(suffix)]
    return [
        DefaultInfo(files = depset([header])),
        CcInfo(compilation_context = cc_common.create_compilation_context(
            headers = depset([header]),
            system_includes = depset([directory]),
        )),
    ]

system_header = rule(
    implementation = _system_header_impl,
    attrs = {
        "hdr": attr.label(
            allow_single_file = [".h"],
            mandatory = True,
            doc = "The header, a file of the build's output tree.",
        ),
        "include_as": attr.string(
            mandatory = True,
            doc = "The name a source includes it by, e.g. linux/fuse.h.",
        ),
    },
    provides = [CcInfo],
    doc = "A header found by -isystem, in the directory that `include_as` " +
          "is relative to.",
)
