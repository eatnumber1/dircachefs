# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The commands the host scripts run: one directory of them.

Each name is a link to the declared static busybox (//test/env:busybox), which
runs the applet its argv[0] names. run-qemu.sh and the host_sh_test scripts
(host_sh.bzl) set PATH to this directory alone, so no command comes from the
machine that runs the test.
"""

# The commands the host scripts run by name (run-qemu.sh, cov-lcov.sh,
# the host_sh_test scripts).
# //test/qemu:host_script_commands_test fails when a host script names another.
HOST_TOOL_APPLETS = [
    "awk",
    "basename",
    "cat",
    "chmod",
    "cp",
    "cut",
    "diff",
    "dirname",
    "grep",
    "head",
    "mkdir",
    "mkfifo",
    "mktemp",
    "rm",
    "sed",
    "sh",
    "sha256sum",
    "sleep",
    "sort",
    "tail",
    "tar",
    "tee",
    "timeout",
    "tr",
    "truncate",
    "wc",
]

def _host_tools_impl(ctx):
    links = [
        ctx.actions.declare_file(ctx.label.name + "/" + name)
        for name in ctx.attr.applets
    ]
    for link in links:
        ctx.actions.symlink(
            output = link,
            target_file = ctx.file.busybox,
            is_executable = True,
        )

    # The one file the rule names: its directory is the one to put on PATH.
    names = ctx.actions.declare_file(ctx.label.name + "/APPLETS")
    ctx.actions.write(names, "".join([n + "\n" for n in ctx.attr.applets]))
    return [DefaultInfo(
        files = depset([names]),
        runfiles = ctx.runfiles(files = links + [ctx.file.busybox]),
    )]

host_tools = rule(
    implementation = _host_tools_impl,
    attrs = {
        "applets": attr.string_list(mandatory = True),
        "busybox": attr.label(
            default = "//test/env:busybox",
            allow_single_file = True,
        ),
    },
    doc = "A directory of applet-named links to busybox; its APPLETS file " +
          "lists the names and marks the directory.",
)
