# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The dcfs daemon as a guest boots it: optimized, with its asserts.

`bazel test --config=remote` sets no compilation mode, so the daemon and
everything it links (Abseil, SQLite) are fastbuild, -O0. A guest
that runs the daemon then spends most of its CPU in unoptimized leaf
frames (xfstests generic/251 on ext4: dcfs CPU 129.5 s, test 277 s; at -O2
43.0 s and 140 s). `guest_daemon` forwards a daemon binary built with
`-O2` added to the copts of its whole dependency graph. It adds no
-DNDEBUG: the asserts and the checks stay, so behaviour is unchanged. Only
the copy the guest takes is transitioned; host builds, host unit tests and
//dcfs:main keep their mode.

The copy has no debug sections (stripped.bzl).

Sanitizer and coverage builds keep their own flags: there the transition
changes nothing (`optimize` is false, see `guest_daemon`).
"""

load(":stripped.bzl", "STRIP_ATTRS", "stripped_files")

OPTIMIZE_FLAG = "-O2"

def _optimize_impl(settings, attr):
    copts = list(settings["//command_line_option:copt"])
    if attr.optimize:
        copts.append(OPTIMIZE_FLAG)
    return {"//command_line_option:copt": copts}

_optimize = transition(
    implementation = _optimize_impl,
    inputs = ["//command_line_option:copt"],
    outputs = ["//command_line_option:copt"],
)

GuestDaemonInfo = provider(
    doc = "The copts of the configuration the forwarded daemon is built in.",
    fields = {"copts": "list of the --copt values"},
)

def _guest_daemon_impl(ctx):
    binary = ctx.attr.binary
    return [
        DefaultInfo(files = depset(stripped_files(ctx, binary[DefaultInfo].files))),
        GuestDaemonInfo(copts = list(ctx.fragments.cpp.copts)),
        OutputGroupInfo(unstripped = binary[DefaultInfo].files),
    ]

_guest_daemon = rule(
    implementation = _guest_daemon_impl,
    cfg = _optimize,
    fragments = ["cpp"],
    attrs = {
        "binary": attr.label(mandatory = True),
        "optimize": attr.bool(mandatory = True),
    } | STRIP_ATTRS,
)

def guest_daemon(name, binary, **kwargs):
    """Forwards `binary` (a dcfs daemon) built with -O2 and its asserts.

    Under --config=asan, --config=ubsan and `bazel coverage` the daemon is
    forwarded as built: those configs choose their own flags.

    Args:
      name: the target name.
      binary: the daemon cc_binary.
      **kwargs: the rest of the target's attributes.
    """
    _guest_daemon(
        name = name,
        binary = binary,
        optimize = select({
            "//tools/build_settings:asan_build": False,
            "//tools/build_settings:ubsan_build": False,
            "//tools/build_settings:msan_build": False,
            "//tools/build_settings:coverage_build": False,
            "//conditions:default": True,
        }),
        **kwargs
    )
