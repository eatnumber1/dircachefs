# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""xfstests_test: a QEMU test of the xfstests generic tests (step 17.1).

Every target that runs xfstests goes through this macro, so that it always has
the tags the CI test driver keys on (the `xfstests` job runs them, the full,
asan and ubsan partitions leave them out), one vCPU (two for the shard of
generic/650, see cpus); the sanitizer configurations run them too
(test/qemu/README.md, "xfstests (Phase 17)").
//test/qemu:xfstests_tags_test fails if BUILD.bazel starts an xfstests guest
script any other way.
"""

load(":filesystems.bzl", "NO_JOURNAL_MKFS", "fs_disk")
load(":qemu_test.bzl", "qemu_test")

# The printable ASCII characters from 32: the position of one in this string
# is its byte less 32 (Starlark has no ord()).
_ASCII = (
    " !\"#$%&'()*+,-./0123456789:;<=>?@" +
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`" +
    "abcdefghijklmnopqrstuvwxyz{|}~"
)

def xfstests_shard_of(test_id, shards):
    """The shard of a test: XfstestsShard's (guest/xfstests_lists.h), in Starlark.

    h = 31 * h + byte (mod 2^32) over the bytes of the id, the shard h mod
    shards plus one. An id with a byte outside 32 to 126 fails the load, as
    XfstestsShard refuses it. xfstests_shards_test compares the two.

    Args:
        test_id: "generic/NNN".
        shards: the number of shards.

    Returns:
        The shard, 1 to shards.
    """
    h = 0
    for c in test_id.elems():
        h = (h * 31 + 32 + _ASCII.index(c)) % 4294967296
    return h % shards + 1

# The kernel modules of every xfstests guest beyond its file systems: loop
# (tests that mount a loop device, and generic/564's losetup) and overlay
# (generic/631 and the idmapped-mount tests). The UML kernel has both built in
# (@bedrock//third_party/linux/uml/needs.config), so both environments give xfstests the
# same features and one set of expected-outcome lists serves both.
# The reason an xfstests shard has no variants on the other kernels (qemu_test's
# kernel_series): they are the expensive tests, and the owner of CI sizes which
# of them run on which kernel (a native shard also starts no dcfs).
XFSTESTS_KERNEL_SERIES = "xfstests: expensive, which the owner of CI sizes"

_KERNEL_MODULES = ["loop", "overlay"]

# MiB, plain and for --config=asan/ubsan builds (measured: README.md, "Guest
# memory").
XFSTESTS_MEM = 1024
XFSTESTS_ASAN_MEM = 1984

def xfstests_test(
        name,
        fstype,
        tags = [],
        mem = XFSTESTS_MEM,
        asan_mem = XFSTESTS_ASAN_MEM,
        cpus = 1,
        sanitized = False,
        journal = True,
        test_disk = "1G",
        **kwargs):
    """A qemu_test of xfstests in a guest, on a backing file system.

    Args:
        name: the target's name.
        fstype: ext4, xfs or btrfs: the backing file system of both disks; the
            test also gets the tag xfstests-<fstype>.
        tags: more tags (the slow and native variants add `manual`).
        mem: guest RAM in MiB (measured: README.md, "Guest memory").
        asan_mem: guest RAM in MiB for --config=asan/ubsan builds (measured:
            README.md, "Guest memory").
        cpus: the guest's vCPUs: one, or two for the shard that runs
            generic/650, which hot-plugs CPU 1 (BUILD.bazel).
        sanitized: the guest's dcfs is built under ASan and UBSan whatever
            --config the run has (qemu_test's `sanitized`).
        journal: False makes both disks of an ext4 without a journal and
            tells the guest, for the file systems it makes itself
            (dcfs_ext4_mkfs=, guest/dcfs_xfstests_plan.h).
        test_disk: the size of the test file system's disk (TEST_DIR), where
            a shard needs more than the scratch disk's 1G.
        **kwargs: for qemu_test (cmdline, `uml`, ...).
    """
    cmdline = kwargs.pop("cmdline", "")
    if fstype == "ext4" and not journal:
        cmdline = (cmdline + " dcfs_ext4_mkfs=" +
                   NO_JOURNAL_MKFS.replace(" ", ",")).strip()
    qemu_test(
        name = name,
        cmdline = cmdline,
        kernel_series = kwargs.pop("kernel_series", XFSTESTS_KERNEL_SERIES),
        sanitized = sanitized,
        disks = [
            fs_disk(("vda", fstype, test_disk), journal),
            fs_disk(("vdb", fstype, "1G"), journal),
        ],
        cpus = cpus,
        # guest/dcfs_xfstests_main.cc, which the image holds.
        guest_binary = "/usr/local/bin/dcfs_xfstests",
        mem = mem,
        asan_mem = asan_mem,
        modules = _KERNEL_MODULES,
        rootfs = "//test/qemu:xfstests_rootfs",
        size = "enormous",
        tags = ["xfstests", "xfstests-" + fstype] + tags,
        **kwargs
    )
