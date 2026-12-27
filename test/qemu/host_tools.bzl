# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The commands the host scripts run: one directory of them.

Each name is a link to the declared static busybox (//test/env:busybox), which
runs the applet its argv[0] names. run-qemu.sh and host_sh_launcher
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
    "cmp",
    "cp",
    "cut",
    "dd",
    "diff",
    "dirname",
    "env",
    "find",
    "grep",
    "gzip",
    "head",
    "install",
    "ln",
    "ls",
    "mkdir",
    "mkfifo",
    "mktemp",
    "mv",
    "readlink",
    "rm",
    "sed",
    "sh",
    "sha256sum",
    "sleep",
    "sort",
    "stat",
    "tail",
    "tar",
    "tee",
    "timeout",
    "tr",
    "truncate",
    "wc",
]

def _relative(from_dir, to_path):
    """The path from a short_path directory to a short_path."""
    from_parts = [p for p in from_dir.split("/") if p]
    to_parts = [p for p in to_path.split("/") if p]
    common = 0
    for a, b in zip(from_parts, to_parts):
        if a != b:
            break
        common += 1
    return "/".join([".."] * (len(from_parts) - common) + to_parts[common:])

def _host_tools_impl(ctx):
    # Every name but those of `tree_tools` is a link to busybox. Debian's
    # busybox runs its own applets before it looks at PATH, whether it is the
    # shell (`sh`) or a command that runs another (`env`, `timeout`, `find`,
    # ...), so those are the trixie programs, run by debian_exec with a
    # `NAME.cfg` beside each: a command is then found only as a link in this
    # directory.
    links = [
        ctx.actions.declare_file(ctx.label.name + "/" + name)
        for name in ctx.attr.applets
        if name not in ctx.attr.tree_tools
    ]
    for link in links:
        ctx.actions.symlink(
            output = link,
            target_file = ctx.file.busybox,
            is_executable = True,
        )
    tree = ctx.attr.tree[DefaultInfo].files.to_list()[0]
    wrapped = []
    for name, path in sorted(ctx.attr.tree_tools.items()):
        wrapper = ctx.actions.declare_file(ctx.label.name + "/" + name)
        ctx.actions.symlink(
            output = wrapper,
            target_file = ctx.executable._exec,
            is_executable = True,
        )
        cfg = ctx.actions.declare_file(ctx.label.name + "/" + name + ".cfg")
        ctx.actions.write(cfg, "".join([line + "\n" for line in [
            "tree=" + _relative(wrapper.short_path.rpartition("/")[0], tree.short_path),
            "path=" + path,
            "argv0=" + name,
        ]]))
        wrapped += [wrapper, cfg]

    # The one file the rule names: its directory is the one to put on PATH.
    names = ctx.actions.declare_file(ctx.label.name + "/APPLETS")
    ctx.actions.write(names, "".join([n + "\n" for n in ctx.attr.applets]))
    return [DefaultInfo(
        files = depset([names]),
        runfiles = ctx.runfiles(
            files = links + wrapped + [tree, ctx.file.busybox, ctx.executable._exec],
        ),
    )]

host_tools = rule(
    implementation = _host_tools_impl,
    attrs = {
        "applets": attr.string_list(mandatory = True),
        "busybox": attr.label(
            default = "//test/env:busybox",
            allow_single_file = True,
        ),
        "tree": attr.label(mandatory = True),
        "tree_tools": attr.string_dict(mandatory = True),
        "_exec": attr.label(
            default = "//third_party/debian:debian_exec_of_a_test",
            executable = True,
            cfg = "target",
        ),
    },
    doc = "A directory of applet-named links to busybox, but for the names " +
          "of tree_tools, which are programs of a Debian tree; its APPLETS " +
          "file lists the names and marks the directory.",
)
