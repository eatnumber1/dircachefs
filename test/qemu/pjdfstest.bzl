# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The guests that run dcfs's shards of pjdfstest."""

load(
    "//test/qemu:filesystems.bzl",
    "SUPPORTED_FILESYSTEMS",
    "fs_disk",
    "fs_variants",
)
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

# Why a native guest has no variants on the other kernels.
_NATIVE = "a native oracle run: the guest holds no dcfs"

def pjdfstest_guests(shard, uml, mem, asan_mem):
    """Two guests of a shard for each file system.

    pjdfstest_<shard>_test_<file system> runs the suite on dcfs, and
    pjdfstest_<shard>_native_test_<file system>, whose image holds no dcfs, on
    the file system itself: it runs again when the kernel or the suite
    changes, not when dcfs does.

    Args:
        shard: a shard of @fsgauntlet//test/qemu:guest/pjdfstest.shards.
        uml: run them on UML alone, with time_travel = "ext". The backing
            that dcfs is held to is then that kernel's too.
        mem: the memory of the guest with dcfs, in MiB.
        asan_mem: the same in the sanitizer builds.
    """
    for family, test, dcfs in [
        ("pjdfstest_%s_test", "DcfsFailsTheChecksThatTheBackingFails", True),
        ("pjdfstest_%s_native_test", "TheBackingFailsTheListedChecks", False),
    ]:
        for suffix, fstype, journal, fs_tags in fs_variants(
            family % shard,
            SUPPORTED_FILESYSTEMS,
        ):
            qemu_cc_test(
                name = "%s_%s" % (family % shard, suffix),
                size = "medium",
                srcs = [],
                args = [
                    "--gtest_filter=*%s/%s" % (test, shard),
                    "--gtest_fail_if_no_test_selected=1",
                ],
                asan_mem = asan_mem if dcfs else None,
                data = [
                    "@fsgauntlet//test/qemu:guest/pjdfstest.checks",
                    "@fsgauntlet//test/qemu:guest/pjdfstest.shards",
                    "@fsgauntlet//test/qemu:guest/pjdfstest.%s.backing_failures" % fstype,
                    "@fsgauntlet//test/qemu:pjdfstest_tests",
                    "@fsgauntlet//test/qemu:stripped_pjdfstest/pjdfstest",
                ],
                dcfs = dcfs,
                # The disks of time-travel=ext are vda, vdb, ... with no gap.
                disks = [
                    fs_disk(("vda" if uml else "vdb", fstype, "512M"), journal),
                ],
                kernel_series = None if dcfs else _NATIVE,
                mem = mem if dcfs else None,
                tags = fs_tags,
                time_travel = "ext" if uml else False,
                uml = uml,
                uml_sanitizers = uml and dcfs,
                deps = [
                    ":dcfs_pjdfstest_lib",
                    "@googletest//:gtest_main",
                ],
            )
