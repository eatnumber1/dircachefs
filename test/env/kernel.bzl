# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The guest kernels of //test/env, from one list."""

# What `uname -r` of each series' kernel prints, the one place that names it:
# //third_party/linux's qemu_kernel rules take their `release` from here.
# test/qemu/guest/boot.sh compares the running kernel to the release of the
# kernel its target boots exactly (boot_test, qemu_test's kernel_release), so
# a bump of a pin fails there only if the kernel is not the one pinned.
KERNEL_RELEASES = {
    "6_18": "6.18.68",
    "6_12": "6.12.122",
    "latest": "7.3.9",
}

# What `uname -r` of //test/env:kernel prints: the default's release.
KERNEL_RELEASE = KERNEL_RELEASES["6_18"]

# The guest kernels: the name of each (the suffix of its aliases
# //test/env:kernel_NAME and :kernel_NAME_provides) and the target of
# //third_party/linux that builds it. The environments qemu-6.12 and qemu-6.18
# of F1338 S8 are the first two; no_nfs is the 6.18 with no NFS client and
# failslab the 6.18 with fault injection, each for the tests that need what
# only it provides, and neither a series (they provide what the default does
# not). A
# kernel and the file of the needs it provides are one entry, so that neither
# can be added without the other (the aliases come from this list only;
# tools:test_needs_test refuses a hand-written one).
KERNELS = {
    "6_18": "qemu_6_18",
    "6_12": "qemu_6_12",
    "latest": "qemu_latest",
    "no_nfs": "qemu_6_18_no_nfs",
    "failslab": "qemu_6_18_failslab",
    "shrinker": "qemu_6_18_shrinker",
    "6_12_shrinker": "qemu_6_12_shrinker",
    "latest_shrinker": "qemu_latest_shrinker",
}

# The kernel of a guest test that names none: //test/env:kernel and
# :kernel_provides are the aliases of this one's.
DEFAULT_KERNEL = "6_18"

def kernel_environments():
    """Defines the aliases of every entry of KERNELS, and the default's."""
    for name, target in KERNELS.items():
        native.alias(
            name = "kernel_" + name,
            actual = "//third_party/linux:" + target,
        )
        native.alias(
            name = "kernel_" + name + "_provides",
            actual = "//third_party/linux:" + target + "_provides.txt",
        )
    default = KERNELS[DEFAULT_KERNEL]
    native.alias(
        name = "kernel",
        actual = "//third_party/linux:" + default,
    )
    native.alias(
        name = "kernel_provides",
        actual = "//third_party/linux:" + default + "_provides.txt",
    )

# The kernels CI builds once and keeps in its kernel cache: all of KERNELS and
# the UML one. The workflow builds them as one target, :cached_kernels, so a
# kernel added above is cached with no list to change there.
CACHED_KERNELS = ["//third_party/linux:uml_6_18"] + [
    "//third_party/linux:" + target
    for target in KERNELS.values()
]

def kernel_names():
    """The names of KERNELS, the default first."""
    others = [name for name in KERNELS if name != DEFAULT_KERNEL]
    return [DEFAULT_KERNEL] + others

def kernel_label(name):
    """The label guest tests name the kernel `name` by.

    The default is //test/env:kernel, not its kernel_NAME twin: a test names
    one of them, and the check of which kernel it is on looks for that label.
    """
    if name == DEFAULT_KERNEL:
        return "//test/env:kernel"
    return "//test/env:kernel_" + name

def kernel_provides_label(name):
    """The label of the file of needs of the kernel `name`."""
    if name == DEFAULT_KERNEL:
        return "//test/env:kernel_provides"
    return "//test/env:kernel_" + name + "_provides"
