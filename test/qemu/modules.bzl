# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The kernel modules a QEMU test declares (step 24.2).

The test kernel is our own build with every driver built in
(third_party/linux/README.md, "QEMU guest kernels"), so no initramfs carries
a module: the declaration stays as the kernel needs of the test
(test/qemu/test_needs.txt), and the archive of it is empty.
"""

load("//test/qemu:labels.bzl", "own", "own_location")

# The module of each backing or root filesystem type a test's `disks` and
# `rootfs` name.
_FS_MODULES = {
    "btrfs": "btrfs",
    "ext4": "ext4",
    "xfs": "xfs",
}

def test_modules(disks, extra = [], rootfs = False):
    """Returns the sorted module names a test needs.

    Args:
        disks: the test's (device, fstype, size) tuples.
        extra: modules the test needs beyond the defaults.
        rootfs: whether the test boots a Debian ext4 root filesystem.

    Returns:
        fuse (dcfs mounts a FUSE filesystem in every test), virtio_blk (the
        coverage profile disk), the filesystem modules of the disks, virtio_scsi
        and sd_mod when a disk is named sd<letter> (a SCSI disk behind the
        virtio-scsi controller, step 5.18), and extra.
    """
    modules = {"fuse": True}
    for module in extra:
        modules[module] = True
    # Every guest gets virtio_blk: under `bazel coverage` run-qemu.sh adds a
    # disk the guest writes its profiles to (step 7.2); a plain run has none
    # for it to drive.
    modules["virtio_blk"] = True
    for disk in disks:
        # A raw disk (fstype "raw") has no file system to need a module for.
        if disk[1] != "raw":
            modules[_FS_MODULES[disk[1]]] = True
        if disk[0].startswith("sd"):
            modules["virtio_scsi"] = True
            modules["sd_mod"] = True
    if rootfs:
        modules["ext4"] = True
    return sorted(modules.keys())

def modules_cpio(modules):
    """Declares (once per package) the archive for a module set.

    The archive holds no file: every driver is built into the kernel. Its
    name still lists the modules, which tools/guest_test_graph.cc reads as the
    kernel needs the test declares.

    Args:
        modules: the sorted module names.

    Returns:
        The label of the archive, relative to the calling package.
    """
    name = "modules_" + "_".join([m.replace("-", "_") for m in modules])
    if not native.existing_rule(name + "_cpio"):
        native.genrule(
            name = name + "_cpio",
            testonly = 1,
            srcs = [own("//test/env:busybox")],
            outs = [name + ".cpio.gz"],
            cmd = ": | " + own_location("//test/env:busybox") + " cpio -o -H newc " +
                  "| gzip -1 > $@",
        )
    return ":" + name + ".cpio.gz"
