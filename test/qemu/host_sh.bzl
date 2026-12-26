# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""host_sh_test: a host shell test that runs on a PATH of declared tools.

A host script's commands come from the directory of applet links to the
declared busybox (//test/qemu:host_tools), alone on PATH, and not from the
machine that runs the test (row F1523). The test's program is not the script
but host_sh_launcher (host_sh_launcher.cc): it takes DCFS_HOST_TOOLS, the
file that directory holds the applet names in, makes PATH that directory
alone, and runs the script with the directory's sh (a Debian dash, not
busybox's ash, which runs its applets before it looks at PATH). So the
script has no PATH line to forget, and the program of every host_sh_test is
the launcher.

The test is its own rule, not an sh_test: sh_test's program is its script,
which the machine's /bin/sh would run on the machine's PATH. The rule
symlinks the launcher as the test executable, and passes the script as the
launcher's first argument, then the macro's args.

A tool that is no applet reaches the script by path (through args or env,
from a label), never by PATH.

An empty PATH alone would not make every undeclared command fail: `cmd ||
true`, `if ! cmd`, `$(cmd)` in a condition and `command -v` swallow the exit
127. //test/qemu:host_script_commands_test reads the command words of every
host script against HOST_TOOL_APPLETS, and //tools:host_sh_structure_test
fails an sh_test that does not use this macro.

The macro lives beside host_tools.bzl, which it depends on, and not in
//tools: the qemu_test macros and run-qemu.sh, which it was made for, are
here.
"""

load("//test/qemu:refusals.bzl", "host_sh_env_refusal", "host_sh_srcs_refusal")

# The tag by which //tools:host_sh_structure_test finds the tests of this
# macro among all the tests.
HOST_SH_TAG = "dcfs-host-sh"

# No InstrumentedFilesInfo of our own: Bazel makes a default one that lists
# the launcher, which ends in execve(2) and writes no coverage profile; it adds
# no line to a report, since .bazelrc's instrumentation filter leaves out
# //test/qemu. What a guest test's coverage needs is `_lcov_merger` and
# `_collect_cc_coverage` below: the rule must name them, as sh_test does, or
# `bazel coverage` gathers no .dat file that run-qemu.sh leaves in
# COVERAGE_DIR (measured: no dcfs line at all, F1544).
def _host_sh_test_impl(ctx):
    launcher = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = launcher,
        target_file = ctx.executable._launcher,
        is_executable = True,
    )
    targets = ctx.attr.data + [ctx.attr._tools]
    environment = {
        name: ctx.expand_location(
            # What short_paths = True gives, which Bazel lets only the main
            # repository ask for.
            value.replace("$(location", "$(rootpath"),
            targets,
        )
        for name, value in ctx.attr.env.items()
    }

    # The file that marks the tools' directory, as the test's cwd finds it.
    marker = ctx.attr._tools[DefaultInfo].files.to_list()[0]
    environment["DCFS_HOST_TOOLS"] = marker.short_path
    # The marker itself, which the tools' runfiles do not hold: the launcher
    # stats it, and refuses a test whose runfiles lack it.
    runfiles = ctx.runfiles(files = ctx.files.data + ctx.files.srcs + [marker])
    runfiles = runfiles.merge_all([
        ctx.attr._launcher[DefaultInfo].default_runfiles,
        ctx.attr._tools[DefaultInfo].default_runfiles,
    ] + [d[DefaultInfo].default_runfiles for d in ctx.attr.data])
    return [
        DefaultInfo(executable = launcher, runfiles = runfiles),
        RunEnvironmentInfo(environment = environment),
    ]

_host_sh_test = rule(
    implementation = _host_sh_test_impl,
    test = True,
    attrs = {
        "data": attr.label_list(allow_files = True),
        # Named as sh_test names them, so that the tools that read a test's
        # srcs and env (//tools:guest_test_graph) read this rule's alike.
        "srcs": attr.label_list(mandatory = True, allow_files = True),
        "env": attr.string_dict(),
        "_launcher": attr.label(
            default = "//test/qemu:host_sh_launcher",
            executable = True,
            cfg = "target",
        ),
        "_tools": attr.label(default = "//test/qemu:host_tools"),
        # What a test rule needs for `bazel coverage` to gather the .dat files
        # a test leaves in COVERAGE_DIR (run-qemu.sh's, from its guest) into
        # the combined report; sh_test has them, a Starlark test rule must
        # name them. //tools:host_sh_structure_test checks they stay.
        "_lcov_merger": attr.label(
            default = configuration_field(
                fragment = "coverage",
                name = "output_generator",
            ),
            executable = True,
            cfg = "exec",
        ),
        "_collect_cc_coverage": attr.label(
            default = "@bazel_tools//tools/test:collect_cc_coverage",
            executable = True,
            cfg = "exec",
        ),
    },
)

def host_sh_test(
        name,
        srcs,
        env = {},
        args = [],
        data = [],
        tags = [],
        **kwargs):
    """A test whose script runs on a PATH of declared tools.

    Args:
      name: the test's name.
      srcs: the one script, run by the declared busybox's sh.
      env: the script's environment; DCFS_HOST_TOOLS is added. A value
          expands only $(location), $(rootpath), $(execpath) and their
          plurals, not make variables ($(CC), ...) and not `$$`, which
          sh_test would expand (host_sh_env_refusal refuses them).
      args: the script's arguments, expanded as sh_test's are.
      data: the files the test needs.
      tags: the test's tags, with HOST_SH_TAG added.
      **kwargs: the rest of a test's attributes (size, timeout, ...).
    """
    refusal = host_sh_srcs_refusal(name, srcs)
    if refusal:
        fail(refusal)
    refusal = host_sh_env_refusal(name, env)
    if refusal:
        fail(refusal)
    _host_sh_test(
        name = name,
        srcs = srcs,
        env = env,
        args = ["$(rootpath %s)" % srcs[0]] + args,
        data = data + srcs,
        tags = tags + [HOST_SH_TAG],
        **kwargs
    )
