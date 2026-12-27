# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A guest helper built without MemorySanitizer under `--config=msan`.

MemorySanitizer is sound only for a process whose every byte of code it
instruments, and what it reports about a third-party helper (fsstress, the
Tcl fixture, tlock, snapraid) is the helper's own, not dcfs's. In a guest each
helper is a process of its own, so the helpers are built as the plain build
builds them: no msan flags, and not the instrumented libc++ that --custom_malloc
adds, by a configuration transition on the rule that carries them into the
image. Only under msan: in every other build the transition changes nothing,
and ASan and UBSan keep the helpers as they are (the converse of sanitized.bzl,
which builds the daemon sanitized whatever the invocation says).
"""

# .bazelrc's build:msan `--copt` and `--linkopt` lines, in order.
_MSAN_COPTS = [
    "-fsanitize=memory",
    "-fsanitize-memory-track-origins=2",
    "-DMEMORY_SANITIZER",
    "-O1",
    "-g",
    "-fno-omit-frame-pointer",
]

_MSAN_LINKOPTS = [
    "-fsanitize=memory",
    "-fsanitize-link-c++-runtime",
]

_INPUTS = [
    "//command_line_option:copt",
    "//command_line_option:linkopt",
    "//command_line_option:custom_malloc",
    "@bedrock//tools/build_settings:sanitizer",
]

def _unsanitize_impl(settings, _attr):
    if settings["@bedrock//tools/build_settings:sanitizer"] != "msan":
        return {name: settings[name] for name in _INPUTS}
    return {
        "//command_line_option:copt": [
            f
            for f in settings["//command_line_option:copt"]
            if f not in _MSAN_COPTS
        ],
        "//command_line_option:linkopt": [
            f
            for f in settings["//command_line_option:linkopt"]
            if f not in _MSAN_LINKOPTS
        ],
        "//command_line_option:custom_malloc": None,
        "@bedrock//tools/build_settings:sanitizer": "",
    }

_unsanitize = transition(
    implementation = _unsanitize_impl,
    inputs = _INPUTS,
    outputs = _INPUTS,
)

def _unsanitized_impl(ctx):
    # The image installs a program under the name of its file: the program of
    # `name_plain` is copied to a file called `name`.
    program = ctx.attr.files[DefaultInfo].files.to_list()[0]
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.run_shell(
        inputs = [program],
        outputs = [out],
        command = "cp -f \"$1\" \"$2\"",
        arguments = [program.path, out.path],
        mnemonic = "CopyGuestHelper",
    )
    return [DefaultInfo(files = depset([out]), executable = out)]

unsanitized = rule(
    implementation = _unsanitized_impl,
    cfg = _unsanitize,
    attrs = {
        "files": attr.label(mandatory = True),
    },
)
