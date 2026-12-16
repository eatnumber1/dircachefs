# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""host_sh_test: a host shell test that runs on a PATH of declared tools.

A host script's commands come from the directory of applet links to the
declared busybox (//test/qemu:host_tools), alone on PATH, and not from the
machine that runs the test (row F1523). The macro hands the script
DCFS_HOST_TOOLS, the file that directory holds the applet names in, and the
script's first statement sets PATH from it:

    : "${DCFS_HOST_TOOLS:?is required}"
    PATH=$(cd "${DCFS_HOST_TOOLS%/*}" && pwd)

A tool that is no applet reaches the script by path (through args or
env, from a label), never by PATH.

An empty PATH alone would not make every undeclared command fail: `cmd ||
true`, `if ! cmd`, `$(cmd)` in a condition and `command -v` swallow the exit
127. //test/qemu:host_script_commands_test reads the command words of every
host script against HOST_TOOL_APPLETS, and //tools:host_sh_structure_test
fails a sh_test that does not use this macro.

The macro lives beside host_tools.bzl, which it depends on, and not in
//tools: the qemu_test macros and run-qemu.sh, which it was made for, are
here.
"""

load("@rules_shell//shell:sh_test.bzl", "sh_test")

# The tag by which //tools:host_sh_structure_test finds the tests of this
# macro among all the sh_tests.
HOST_SH_TAG = "dcfs-host-sh"

def host_sh_test(name, env = {}, data = [], tags = [], **kwargs):
    """An sh_test whose script runs on a PATH of declared tools.

    Args:
      name: the sh_test's name.
      env: the sh_test's env, with DCFS_HOST_TOOLS added.
      data: the sh_test's data, with the host tools added.
      tags: the sh_test's tags, with HOST_SH_TAG added.
      **kwargs: the rest of sh_test's attributes.
    """
    sh_test(
        name = name,
        data = data + ["//test/qemu:host_tools"],
        env = dict(
            env,
            DCFS_HOST_TOOLS = "$(rootpath //test/qemu:host_tools)",
        ),
        tags = tags + [HOST_SH_TAG],
        **kwargs
    )
