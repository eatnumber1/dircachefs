# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""xfstests_test: a QEMU test of the xfstests generic tests (step 17.1).

Every target that runs xfstests goes through this macro, so that it always has
the tags .github/ci/test.sh keys on (the `xfstests` job runs them, the full,
asan and ubsan partitions leave them out), one vCPU (two for the shard of
generic/650, see cpus) and the incompatibility with the sanitizer configurations
(test/qemu/README.md, "xfstests (Phase 17)").
//test/qemu:xfstests_tags_test fails if BUILD.bazel starts an xfstests guest
script any other way.
"""

load(":qemu_test.bzl", "qemu_test")

# The printable ASCII characters from 32: the position of one in this string
# is its byte less 32 (Starlark has no ord()).
_ASCII = (
    " !\"#$%&'()*+,-./0123456789:;<=>?@" +
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`" +
    "abcdefghijklmnopqrstuvwxyz{|}~"
)

def xfstests_shard_of(test_id, shards):
    """The shard of a test: guest/xfstests.shard.awk's hash, in Starlark.

    h = 31 * h + byte (mod 2^32) over the bytes of the id, the shard h mod
    shards plus one. An id with a byte outside 32 to 126 fails the load, as
    the awk refuses it. xfstests_script_test compares the two.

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

# Not under the sanitizers: the helpers and the tools of the guest's image are
# glibc programs next to a musl userland, which the sanitizer builds (dynamic,
# with the sanitizer runtime) cannot be put in; a shard run under ASan failed
# within 36 s relocating the preloaded error-message library.
XFSTESTS_COMPATIBLE = select({
    "//test/qemu:asan_build": ["@platforms//:incompatible"],
    "//test/qemu:ubsan_build": ["@platforms//:incompatible"],
    "//conditions:default": [],
})

# The kernel modules of every xfstests guest beyond its file systems: loop
# (tests that mount a loop device, and generic/564's losetup) and overlay
# (generic/631 and the idmapped-mount tests). The UML kernel has both built in
# (third_party/linux/uml/needs.config), so both environments give xfstests the
# same features and one set of expected-outcome lists serves both.
_KERNEL_MODULES = ["loop", "overlay"]

def xfstests_test(
        name,
        fstype,
        guest_script,
        tags = [],
        mem = 1024,
        cpus = 1,
        **kwargs):
    """A qemu_test of an xfstests guest script on a backing file system.

    Args:
        name: the target's name.
        fstype: ext4, xfs or btrfs: the backing file system of both disks; the
            test also gets the tag xfstests-<fstype>.
        guest_script: the guest/xfstests*.sh script.
        tags: more tags (the slow and native variants add `manual`).
        mem: guest RAM in MiB (measured: README.md, "Guest memory").
        cpus: the guest's vCPUs: one, or two for the shard that runs
            generic/650, which hot-plugs CPU 1 (BUILD.bazel).
        **kwargs: for qemu_test (cmdline, `uml`, ...).
    """
    qemu_test(
        name = name,
        disks = [("vda", fstype, "1G"), ("vdb", fstype, "1G")],
        cpus = cpus,
        guest_script = guest_script,
        mem = mem,
        modules = _KERNEL_MODULES,
        rootfs = "//test/qemu:xfstests_rootfs",
        size = "enormous",
        tags = ["xfstests", "xfstests-" + fstype] + tags,
        target_compatible_with = XFSTESTS_COMPATIBLE,
        **kwargs
    )
