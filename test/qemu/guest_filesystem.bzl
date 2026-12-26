# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The file system a guest test tests: its daemon and its guest images.

qemu_test and qemu_cc_test take it as `fs`, DCFS unless the test says
otherwise. It is a struct, not a provider: the macros choose labels by the
test's size while the package loads, and a provider is read only in analysis.
"""

load(
    "//test/qemu:refusals.bzl",
    "fs_build_refusal",
    "guest_filesystem_refusal",
)

def guest_filesystem(name, daemons, images = {}):
    """Describes a file system to the guest test macros.

    Args:
        name: the daemon's file name in the guest of a qemu_cc_test
            (/test/data/<name>).
        daemons: the daemon's label by build: "plain", the build that ships,
            and, where the file system has one, "checked", the testonly build
            that checks its own invariants.
        images: the e2e initramfs's label by build: one for each of `daemons`,
            and, where the file system has them, "none" (a stand-in for the
            daemon) and "sanitized" (the plain daemon under ASan and UBSan).
            With no image at all, only qemu_cc_test can test it.

    Returns:
        The struct, for `fs`.
    """
    refusal = guest_filesystem_refusal(name, daemons, images)
    if refusal:
        fail(refusal)
    return struct(name = name, daemons = daemons, images = images)

def fs_build(fs, size):
    """The daemon build a test of tier `size` runs when it names none.

    The fast and presubmit tiers (small, medium) run the checked build, where
    the file system has one, and the others the plain one.
    """
    if size in ("small", "medium") and "checked" in fs.daemons:
        return "checked"
    return "plain"

def fs_image(fs, build):
    """The label of the initramfs with the `build` daemon of `fs`."""
    refusal = fs_build_refusal(fs.name, build, fs.images)
    if refusal:
        fail(refusal)
    return fs.images[build]

DCFS = guest_filesystem(
    name = "dcfs",
    daemons = {
        "plain": "//dcfs:main_static",
        "checked": "//dcfs:main_static_checked",
    },
    images = {
        "plain": "//test/qemu:initramfs",
        "checked": "//test/qemu:initramfs_checked",
        "none": "//test/qemu:initramfs_no_dcfs",
        "sanitized": "//test/qemu:initramfs_sanitized",
    },
)
