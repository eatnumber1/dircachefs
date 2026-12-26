# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The dcfs daemon as a guest boots it: without its debug sections.

It is the invocation's own build, optimized with its asserts (.bazelrc: -O2 and
no -DNDEBUG; the sanitizers' configs end with -O1).
"""

load(":stripped.bzl", "STRIP_ATTRS", "stripped_files")

OPTIMIZE_FLAG = "-O2"

GuestDaemonInfo = provider(
    doc = "The copts of the configuration the forwarded daemon is built in.",
    fields = {"copts": "list of the --copt values"},
)

def _impl(ctx):
    binary = ctx.attr.binary
    return [
        DefaultInfo(
            files = depset(stripped_files(ctx, binary[DefaultInfo].files)),
        ),
        GuestDaemonInfo(copts = list(ctx.fragments.cpp.copts)),
        OutputGroupInfo(unstripped = binary[DefaultInfo].files),
    ]

guest_daemon = rule(
    implementation = _impl,
    fragments = ["cpp"],
    attrs = {
        "binary": attr.label(mandatory = True),
    } | STRIP_ATTRS,
)
