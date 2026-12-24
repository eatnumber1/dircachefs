# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""wrapped_qemu_cc_test, wrapped_cc_test: tests with link-time wrappers (F1546).

The target says what its run covers, which dcfs/testonly/wrapper_calls.h's
environment then checks: `wrappers` is "suite" (the run is every test that
fires the binary's wrappers, so each counter must fire), "scenario" (the run is
the one scenario that fires the fault's wrappers, so each scenario counter must
fire) or "off" (nothing is checked: say why in a comment). It is a required
argument, so a wrapped target cannot leave it out, and the binary carries the
symbol __dcfs_check_declared_<mode> that //tools:wrap_binds_tree_test looks for.
"""

load("@rules_cc//cc:defs.bzl", "cc_test")
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")
load(":refusals.bzl", "wrappers_refusal")

def _declaration(name, wrappers, args, linkopts):
    """The args and linkopts a target with link-time wrappers carries.

    Args:
      name: the target's name.
      wrappers: "suite", "scenario" or "off".
      args: the arguments of the run; the declaration is put before them.
      linkopts: the binary's linkopts, with the -Wl,--wrap flags.

    Returns:
      A struct of the `args` and the `linkopts` for the test rule.
    """
    refusal = wrappers_refusal(name, wrappers)
    if refusal:
        fail(refusal)
    return struct(
        args = ["--dcfs_wrappers=" + wrappers] + args,
        linkopts = linkopts + [
            "-Wl,--defsym=__dcfs_check_declared_%s=0" % wrappers,
        ],
    )

def wrapped_qemu_cc_test(name, wrappers, args = [], linkopts = [], **kwargs):
    """qemu_cc_test(name, ...) that declares what its wrappers' check covers.

    Args:
      name: the target's name.
      wrappers: "suite", "scenario" or "off".
      args: the guest arguments; the declaration is put before them.
      linkopts: the binary's linkopts, with the -Wl,--wrap flags.
      **kwargs: the rest of qemu_cc_test's arguments.
    """
    declared = _declaration(name, wrappers, args, linkopts)
    qemu_cc_test(
        name = name,
        args = declared.args,
        linkopts = declared.linkopts,
        **kwargs
    )

def wrapped_cc_test(name, wrappers, args = [], linkopts = [], **kwargs):
    """cc_test(name, ...) that declares what its wrappers' check covers.

    For a test that needs neither root nor a kernel (AGENTS.md: a guest only
    where they are needed): it runs natively, with the same declaration.

    Args:
      name: the target's name.
      wrappers: "suite", "scenario" or "off".
      args: the test's arguments; the declaration is put before them.
      linkopts: the binary's linkopts, with the -Wl,--wrap flags.
      **kwargs: the rest of cc_test's arguments.
    """
    declared = _declaration(name, wrappers, args, linkopts)
    cc_test(
        name = name,
        args = declared.args,
        linkopts = declared.linkopts,
        **kwargs
    )
