# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Build the guest's SQLite workload independently of the daemon."""

load("//test/qemu:sanitized.bzl", "SANITIZER_COPTS", "SANITIZER_LINKOPTS")

_COPTS = "//command_line_option:copt"
_LINKOPTS = "//command_line_option:linkopt"
_SANITIZER = "@bedrock//tools/build_settings:sanitizer"
_OPTIONS = [_COPTS, _LINKOPTS, _SANITIZER]

def _testfixture_config(settings, _attr):
    sanitizer = settings[_SANITIZER]
    if sanitizer not in SANITIZER_COPTS:
        # guest_helper_binary handles MSan and TSan.
        return settings

    # SQLite runs in a separate process. Build its entire dependency graph
    # without ASan's heap overhead and link it statically so Tcl's pthread_exit
    # can unwind without a libgcc_s.so.1 in the guest.
    return {
        _COPTS: [flag for flag in settings[_COPTS] if flag not in SANITIZER_COPTS[sanitizer]],
        _LINKOPTS: [flag for flag in settings[_LINKOPTS] if flag not in SANITIZER_LINKOPTS[sanitizer]],
        _SANITIZER: "",
    }

_config = transition(
    implementation = _testfixture_config,
    inputs = _OPTIONS,
    outputs = _OPTIONS,
)

def _sqlite_testfixture_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = out,
        target_file = ctx.file.binary,
        is_executable = True,
    )
    return [DefaultInfo(files = depset([out]), executable = out)]

sqlite_testfixture = rule(
    implementation = _sqlite_testfixture_impl,
    attrs = {
        "binary": attr.label(
            allow_single_file = True,
            cfg = _config,
            mandatory = True,
        ),
    },
    executable = True,
)
