# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The Kconfig fragment of the needs a kernel provides.

kernel_fragment(name, provides, runner) writes `name.config`: the `baseline`
row of test/qemu/need_kernel_config.txt, the rows of the needs the kernel
provides, and the runner's own options, as third_party/linux/need_fragment.h
defines. The tool also checks a built .config against the same inputs (its
--check flag), which a kernel's own check uses.
"""

NEED_TABLE = "//test/qemu:need_kernel_config.txt"

def kernel_fragment(
        name,
        provides = [],
        provides_file = None,
        runner = None,
        gone = None,
        visibility = None):
    """Defines the fragment `name.config` of a kernel.

    Args:
      name: of the target; the file is name.config.
      provides: the needs the kernel provides (rows of the table).
      provides_file: label of a file of `need | why` rows (uml_provides.txt)
        whose needs the kernel provides as well.
      runner: label of the runner's options (CONFIG_X=y lines), or None.
      gone: label of a file of `CONFIG_X | why` rows: options the kernel's
        Kconfig no longer has, which the fragment leaves out, or None.
      visibility: of the target.
    """
    srcs = [NEED_TABLE]
    flags = [
        "--table=$(location %s)" % NEED_TABLE,
        "--provides=" + ",".join(provides),
    ]
    if provides_file:
        srcs.append(provides_file)
        flags.append("--provides_file=$(location %s)" % provides_file)
    if runner:
        srcs.append(runner)
        flags.append("--runner=$(location %s)" % runner)
    if gone:
        srcs.append(gone)
        flags.append("--gone=$(location %s)" % gone)
    native.genrule(
        name = name,
        srcs = srcs,
        outs = [name + ".config"],
        cmd = "$(location //third_party/linux:need_fragment) %s > $@" %
              " ".join(flags),
        tools = ["//third_party/linux:need_fragment"],
        visibility = visibility,
    )
