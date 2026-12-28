# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The dcfs daemon built as `--config=asan` and `--config=ubsan` build it.

The history gate runs every test in one Bazel invocation in the default
configuration, and a second invocation with another --config would throw away
Bazel's analysis cache. `sanitized` forwards the files of its `files` target
(a dcfs daemon) built in a configuration that adds the flags of both
sanitizers (.bazelrc's build:asan and build:ubsan) and the flag that selects
the guest's sanitizer handling (@bedrock//tools/build_settings:asan_build). Only the daemon and
what it links (Abseil, SQLite) are transitioned: the rest of the
guest image (busybox, the test helpers, fhtest, testutil) keeps the
invocation's configuration, so UB in a helper never reads as a dcfs fault.

The guest knows one sanitizer by name (dcfs_sanitizer=asan on its kernel
command line); UBSan's findings are fatal at compile time
(-fno-sanitize-recover=all), as under --config=ubsan.
"""

load("@bedrock//test/qemu:guest_daemon.bzl", "GuestDaemonInfo")
load("@bedrock//test/qemu:stripped.bzl", "STRIP_ATTRS", "stripped_files")

# .bazelrc's build:asan and build:ubsan `--copt` and `--linkopt` lines, in
# order. //tools/style:sanitizer_flags_test fails if these drift from it.
SANITIZER_COPTS = {
    "asan": [
        "-fsanitize=address",
        "-DADDRESS_SANITIZER",
        "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
    "ubsan": [
        "-fsanitize=undefined",
        "-fsanitize=vptr",
        "-fsanitize=nullability",
        "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST",
        "-fno-sanitize-recover=all",
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
    ],
}

SANITIZER_LINKOPTS = {
    "asan": [
        "-fsanitize=address",
        "-fsanitize-link-c++-runtime",
    ],
    "ubsan": [
        "-fsanitize=undefined",
        "-fsanitize=vptr",
        "-fsanitize=nullability",
        "-fsanitize-link-c++-runtime",
        "-fno-sanitize-recover=all",
    ],
}

def _both(table):
    """The flags of asan then ubsan, each once."""
    flags = []
    for flag in table["asan"] + table["ubsan"]:
        if flag not in flags:
            flags.append(flag)
    return flags

def _sanitize_impl(settings, _attr):
    return {
        "//command_line_option:copt": list(settings["//command_line_option:copt"]) + _both(SANITIZER_COPTS),
        "//command_line_option:linkopt": list(settings["//command_line_option:linkopt"]) + _both(SANITIZER_LINKOPTS),
        "//command_line_option:strip": "never",
        "@bedrock//tools/build_settings:sanitizer": "asan",
    }

_sanitize = transition(
    implementation = _sanitize_impl,
    inputs = [
        "//command_line_option:copt",
        "//command_line_option:linkopt",
    ],
    outputs = [
        "//command_line_option:copt",
        "//command_line_option:linkopt",
        "//command_line_option:strip",
        "@bedrock//tools/build_settings:sanitizer",
    ],
)

def _sanitized_impl(ctx):
    return [
        DefaultInfo(files = depset(stripped_files(ctx, ctx.attr.files[DefaultInfo].files))),
        OutputGroupInfo(unstripped = ctx.attr.files[DefaultInfo].files),
        GuestDaemonInfo(copts = list(ctx.fragments.cpp.copts)),
    ]

sanitized = rule(
    implementation = _sanitized_impl,
    cfg = _sanitize,
    fragments = ["cpp"],
    attrs = {
        "files": attr.label(mandatory = True),
    } | STRIP_ATTRS,
)
