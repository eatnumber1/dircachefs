# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""pynfs's locking groups against a file system exported over NFSv4.

The same groups run against its backing exported plain, in one guest: the
differential that third_party/pynfs/README.md specifies, which
//third_party/pynfs:runner does.
"""

load("//test/qemu:labels.bzl", "own", "own_location")
load("//test/qemu:qemu_test.bzl", "qemu_test")

# Not under the sanitizers (so the shards have no uml_sanitizers): the runner
# (//third_party/pynfs:runner) is guest software exec'd inside the
# Debian chroot, where only the image's own glibc exists, and a sanitizer
# build is dynamic against the toolchain's newer glibc. (bazel coverage is
# fine: the runner is built without coverage instrumentation, features
# -coverage at third_party/pynfs/BUILD.bazel, so the coverage build is still
# fully static.)
_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:asan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:ubsan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:msan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

# In four guests: each code of locking_tests.txt is in one shard
# (//test/qemu:pynfs_shards_test), and a guest judges the baseline entries of
# its codes. The REBT codes reboot the server and wait out a grace period each
# time.
PYNFS_SHARDS = [
    [
        "LOCK1",
        "LOCKHELD",
        "LOCK3",
        "LOCKRNG",
        "LOCKMRG",
        "LOCKCHGD",
        "LOCKCHGU",
        "LOCK4",
        "LOCK5",
        "LOCK6",
        "LOCK7",
        "LOCK8a",
        "LOCK8b",
        "LOCK8c",
        "LOCK9a",
        "LOCK9b",
        "LOCK9c",
        "LOCK10",
        "LOCK11",
        "LKT2f",
        "LKT2s",
        "LKT3",
        "LKT4",
        "LKT5",
        "LKTOVER",
        "LKT6",
        "LKT7",
        "LKT8",
        "LKT9",
        "LKU1",
        "LKUNONE",
        "LKUSPLIT",
        "LKUOVER",
        "LKU2",
        "LKU3",
        "LKU4",
        "LKU5",
        "LKU6",
        "LKU6b",
        "LKU7",
        "LKU8",
        "LKU9",
        "LKU10",
        "RLOWN1",
        "RLOWN2",
        "RLOWN3",
        "OPEN16",
        "RECC1",
        "RECC2",
        "RECC3",
        "RECC4",
    ],
    [
        "LOCK12a",
        "LOCK12b",
        "LOCK13",
        "LOCK14",
        "LOCK15",
        "LOCK16",
        "LOCK17",
        "LOCK18",
        "LOCK19",
        "LOCK20",
        "LOCK21",
        "LOCK22",
        "LOCK23",
        "LOCK24",
        "LKT1",
        "LKT2a",
        "LKT2b",
        "LKT2c",
        "LKT2d",
    ],
    [
        "REBT1",
        "REBT3",
    ],
    [
        "REBT10",
        "REBT11",
    ],
]

def pynfs_rootfs(name, filesystem, visibility = None):
    """The Debian image with pynfs, the runner and a file system's program.

    Args:
        name: the target's name; the image is <name>.ext4.
        filesystem: the label of the program, None for dcfs, which guest/init
            brings. It is /opt/pynfs/<its file name>, for the
            dcfs_pynfs_daemon= word (pynfs_runner.cc).
        visibility: the target's.
    """
    files = [
        own("//third_party/pynfs:baseline.txt"),
        own("//third_party/pynfs:locking_tests.txt"),
        own("//third_party/pynfs:runner"),
    ] + ([filesystem] if filesystem else [])
    tools = [
        own("//third_party/debian:mkrootfs"),
        own("//third_party/e2fsprogs:mke2fs.conf"),
        own("@bedrock//test/env:debugfs"),
        own("@bedrock//test/env:host_tools_root"),
        own("@bedrock//test/env:mke2fs"),
    ]
    native.genrule(
        name = name,
        testonly = 1,
        srcs = [
            own("@debian//:flat"),
            own("@pynfs//:all"),
        ] + files,
        outs = [name + ".ext4"],
        cmd = own_location("//third_party/debian:mkrootfs") + " " +
              "--flat " + own_location("@debian//:flat") + " " +
              "--out $@ --size 768M " +
              "--mke2fs " + own_location("@bedrock//test/env:mke2fs") + " " +
              "--debugfs " + own_location("@bedrock//test/env:debugfs") + " " +
              "--mke2fs-conf " + own_location("//third_party/e2fsprogs:mke2fs.conf") + " " +
              "--source-date-epoch 1796908391 " +
              # The whole pinned tree at /opt/pynfs: every $(location) of the
              # @pynfs filegroup carries the external-repository prefix
              # external/+http_archive+pynfs/ (another name where another
              # module is the root), which --tree strips (the file
              # external/+http_archive+pynfs/nfs4.0/xdrdef/nfs4.x lands at
              # /opt/pynfs/nfs4.0/xdrdef/nfs4.x).
              "--tree /opt/pynfs=%s/ " % Label("@pynfs//:all").workspace_root +
              "$(locations %s) " % own("@pynfs//:all") +
              # An empty prefix names each of the others by its basename, so
              # all land directly under /opt/pynfs.
              "--tree /opt/pynfs/= " +
              " ".join(["$(location %s)" % file for file in files]),
        tools = tools,
        visibility = visibility,
    )

def pynfs_guest_tests(cmdline = "", **kwargs):
    """The tests pynfs_<shard>_test_uml of a file system.

    Args:
        cmdline: more words of the kernel command line.
        **kwargs: qemu_test's guest_script or guest_binary, its rootfs and
            what else differs between file systems.
    """
    for shard, codes in enumerate(PYNFS_SHARDS):
        qemu_test(
            name = "pynfs_%d_test" % shard,
            cmdline = " ".join(
                ["dcfs_pynfs_codes=" + ",".join(codes)] +
                ([cmdline] if cmdline else []),
            ),
            # vda is a raw spare that nothing mounts, so that the backing
            # stays vdb (pynfs_runner.cc); the Debian image is the disk after
            # them (vdc).
            disks = [
                ("vda", "raw", "16M"),
                ("vdb", "ext4", "256M"),
            ],
            # nfsd is the server under test (sunrpc comes with it). The suite
            # speaks the protocol itself; nfsv4 is the kernel client only the
            # runner's grace-wait probe mount uses, outside the checked path.
            modules = [
                "nfsd",
                "nfsv4",
            ],
            # The guest's MEM line reports peak_used=162980 KB, under 256 MiB;
            # the image and modules are what the allowance is for, as for
            # //test/qemu's MEM_BIG_MODULES.
            mem = 288,
            # 668.5 s on QEMU, almost all of it waits for the server's grace
            # period and leases; UML with time-travel=ext only (no QEMU run)
            # skips them, and two boots must make the same requests and print
            # the same times (TT-LOG; uml_boots = 2).
            size = "medium",
            tags = ["pynfs"],
            target_compatible_with = _COMPATIBLE,
            time_travel = "ext",
            time_travel_request_log = True,
            uml = True,
            uml_boots = 2,
            **kwargs
        )
