# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""wrapped_qemu_cc_test: a qemu_cc_test with link-time wrappers (F1546).

The target says what its run covers, which dcfs/testonly/wrapper_calls.h's
environment then checks: `wrappers` is "suite" (the run is every test that
fires the binary's wrappers, so each counter must fire), "scenario" (the run is
the one scenario that fires the fault's wrappers, so each scenario counter must
fire) or "off" (nothing is checked: say why in a comment). It is a required
argument, so a wrapped target cannot leave it out, and the binary carries the
symbol __dcfs_check_declared_<mode> that //tools:wrap_binds_tree_test looks for.
"""

load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

def wrapped_qemu_cc_test(name, wrappers, args = [], linkopts = [], **kwargs):
    """qemu_cc_test(name, ...) that declares what its wrappers' check covers.

    Args:
      name: the target's name.
      wrappers: "suite", "scenario" or "off".
      args: the guest arguments; the declaration is put before them.
      linkopts: the binary's linkopts, with the -Wl,--wrap flags.
      **kwargs: the rest of qemu_cc_test's arguments.
    """
    if wrappers not in ["suite", "scenario", "off"]:
        fail("%s: wrappers is suite, scenario or off: %s" %
             (name, wrappers))
    qemu_cc_test(
        name = name,
        args = ["--dcfs_wrappers=" + wrappers] + args,
        linkopts = linkopts + [
            "-Wl,--defsym=__dcfs_check_declared_%s=0" % wrappers,
        ],
        **kwargs
    )
