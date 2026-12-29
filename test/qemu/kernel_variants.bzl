# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""PUSH and NOT_ON: the kernel variants of this repository's guest tests.

dcfs supports Linux 6.12 and later, and a guest test runs on the default
kernel (6.18). bedrock's qemu_test and qemu_cc_test declare, beside every such
test, a variant of its QEMU target on each other series kernel
(@bedrock//test/qemu:kernel_variants.bzl says how, with the tags CI selects
them by): `NAME_6_12` on the 6.12 minimum and `NAME_latest` on the newest.
The two tables below say which variants run on every push and which do not
exist; the rest run nightly.

Development is on 6.18 alone (russ, 2026-12-22: "run only against 6.18 in
normal development, and use CI to detect regressions against other kernel
versions"). A change of dcfs takes most variants out of the cache
(dir_cache_fs.cc: 596 of the 841 of //test/qemu), so the gate runs the push
set alone. A guest test outside it that is green on 6.18 and red on another
kernel is found by the night after the push.

The rows of test/qemu/test_needs.txt are the base test's: a variant has none
of its own (tools:test_needs_test reads them from the base), so a need that a
series lacks (6.18's fuse_io_uring) puts the test in NOT_ON for that kernel,
which the same check enforces. A variant's timeout class is its own row of
GUEST_LIMITS if it has one, else its base's.
"""

def _both(reason):
    # The one reason that holds on both kernels.
    return {"6_12": reason, "latest": reason}

# The push set, beside every variant of a kernel facts test (kernel_facts.bzl):
# label of the base test -> kernel -> why this test is on that kernel in every
# push. The choice is by what differs between kernels (writeback, syncfs,
# forget, passthrough, INIT, readdir, mount, revalidation, crash recovery,
# NFS): each reason names the part of the kernel its test depends on, which
# fs/fuse and the file systems changed between them.
PUSH = {
    "//test/qemu:autofs_mount_test": _both(
        "autofs and mount: mounting dcfs behind a direct autofs mount " +
        "(autofs_oz_mode, autofs_d_manage and detached mount on \"/\")",
    ),
    "//test/qemu:kernel_cache_test": _both(
        "caching and revalidation: the kernel's attribute and dentry " +
        "caches, which dcfs's timeouts never end",
    ),
    "//test/qemu:removed_test_ext4": _both(
        "forget: what the kernel asks of dcfs for an object removed " +
        "while something refers to it",
    ),
    "//test/qemu:handle_open_test": _both(
        "forget: open_by_handle_at after a removal, a rename or the " +
        "reuse of an inode number, which the kernel's eviction of the " +
        "inode decides",
    ),
    "//test/qemu:rename_observer_test": _both(
        "rename: what a concurrent observer sees of RENAME_EXCHANGE and " +
        "of a rename in one directory, through the kernel's dentry cache",
    ),
    "//test/qemu:per_open_flags_test_ext4": _both(
        "passthrough: the flags of the backing file that the kernel's " +
        "passthrough open uses",
    ),
    "//test/qemu:passthrough_test_ext4": _both(
        "passthrough and mappings: the kernel's passthrough of a file's " +
        "reads and writes to its backing file",
    ),
    "//test/qemu:stacked_backing_test": _both(
        "passthrough: the stack depth of a backing that the kernel " +
        "accepts (an overlayfs under dcfs)",
    ),
    "//test/qemu:mount_flags_mirror_test": _both(
        "INIT and mount: the mount's flags (nosuid, nodev, noexec) that " +
        "dcfs takes from its clone of the backing mount",
    ),
    "//test/qemu:writeback_follow_test": _both(
        "writeback: the kernel's flusher sysctls, whose writes raise the " +
        "notification the sync points follow",
    ),
    "//test/qemu:syscall_traces_test": {
        "6_12": "sync: ext4's syncfs of a stopped filesystem succeeds " +
                "before Linux 6.13 (150c174a6053), so the sync point " +
                "fsyncs the source's root",
        "latest": "sync: ext4's syncfs of a stopped filesystem fails from " +
                  "Linux 6.13 (150c174a6053), so the sync point has no " +
                  "fsync of the source's root",
    },
    "//test/qemu:crash_test_ext4": _both(
        "crash recovery: what ext4 keeps of a crash, and what dcfs " +
        "recovers from it",
    ),
    "//test/qemu:crashed_daemon_test": _both(
        "crash recovery: the umount helper's wait for the flock of a " +
        "daemon that was killed",
    ),
    "//test/qemu:shutdown_through_dcfs_test_btrfs": {
        "latest": "shutdown: btrfs has FS_IOC_SHUTDOWN for every build " +
                  "only from Linux 7.1 (41e706c07ef9, v7.1-rc2), so this " +
                  "is the one test of what dcfs does when the backing " +
                  "btrfs is stopped",
    },
    # NFS, which the kernels change on both sides, the client under dcfs and the
    # server over it. Three of the four variants that a landing found red
    # between 2026-12-25 and 2026-12-26 were NFS tests.
    "//test/qemu:cthon04_tlock1_ext4_nfs3": _both(
        "NFS server: the locks (lockd's) of an NFSv3 client of dcfs's " +
        "export",
    ),
    "//test/qemu:cthon04_tlock1_ext4_nfs4": _both(
        "NFS server: the locks (nfsd's) of an NFSv4 client of dcfs's " +
        "export",
    ),
    "//test/qemu:names_below_nfs_test": _both(
        "NFS server: the handles that nfsd's own threads decode below " +
        "a name of mountpoints",
    ),
    "//test/qemu:nfs_acl_test": _both(
        "NFS client: whom the client and its server let into a file " +
        "with an ACL",
    ),
    "//test/qemu:nfs_automount_test": _both(
        "NFS client: the directory where the client mounts another " +
        "export of its server",
    ),
    "//test/qemu:nfs_backing_test": {
        "latest": "NFS client: the handles, birth times and statfs of " +
                  "a mount, on which dcfs's design for it rests (6.12: " +
                  "NOT_ON)",
    },
    "//test/qemu:nfs_listing_test": _both(
        "NFS client: what the client asks its server for in a cold " +
        "listing",
    ),
    "//test/qemu:nfs_recall_test": _both(
        "NFS client: the return of delegations that the server's " +
        "shrinker recalls",
    ),
    "//test/qemu:nfs_late_request_test": _both(
        "NFS client: a call whose program was killed, which the server " +
        "does later",
    ),
    "//test/qemu:nfs_removal_test": _both(
        "NFS client: what the client keeps of an object after its " +
        "removal",
    ),
    "//test/qemu:nfs_source_test_btrfs": _both(
        "NFS client: the handles and the file system id of an export " +
        "of btrfs",
    ),
    "//test/qemu:nfs_source_test_ext4": _both(
        "NFS client: the handles and the file system id of an export " +
        "of ext4",
    ),
    "//test/qemu:nfs_sync_test": _both(
        "NFS client: what a sync says of a COMMIT that the server " +
        "refuses",
    ),
    "//test/qemu:pynfs_rpc_timeout_call_thread_test": _both(
        "NFS server: the pynfs client's CALL thread, which the " +
        "locking tests of nfsd need",
    ),
    "//test/qemu:pynfs_rpc_timeout_test": _both(
        "NFS server: the pynfs client's RPC timeouts, which the " +
        "locking tests of nfsd need",
    ),
    "//test/qemu:spinup_ratchet_nfs_test": _both(
        "NFS client: which operations on a warm cache reach the " +
        "server's disk",
    ),
}

_DROP_CACHES = (
    "drop_caches does not evict btrfs metadata before 3649833a58b6 " +
    "(v6.16-rc1), so a cold read after it never reaches the device " +
    "(need drop_caches_evicts_btrfs_metadata, test_needs.txt)"
)

# The variants that do not exist: label of the base test -> kernel -> the
# kernel and the change behind it (a commit or a source line), or the
# failure that keeps the test off the kernel until it is fixed.
NOT_ON = {
    "//test/qemu:avoided_spinups_btrfs_test": {"6_12": _DROP_CACHES},
    "//test/qemu:casefold_tune_oops_test": {
        "6_12": "EXT4_IOC_SET_TUNE_SB_PARAM exists from Linux 6.18 (need " +
                "kernel_min_6_18, test_needs.txt)",
    },
    "//test/qemu:deployment_systemd_test": {"6_12": _DROP_CACHES},
    "//test/qemu:fault_recover_btrfs_unpinned_test": {
        "6_12": _DROP_CACHES,
    },
    "//test/qemu:fault_recover_test_btrfs": {"6_12": _DROP_CACHES},
    "//test/qemu:fuse_request_timeout_test": {
        "6_12": "the fs.fuse request timeouts do not exist before " +
                "Linux 6.15 (need kernel_min_6_18, test_needs.txt)",
    },
    "//test/qemu:idle_short_test_btrfs": {"6_12": _DROP_CACHES},
    "//test/qemu:lifecycle_test": {
        "6_12": "the fuse enable_uring parameter does not exist before " +
                "24fe962c86f5 (v6.14-rc1), so the io-uring case fails " +
                "(need fuse_io_uring, test_needs.txt)",
    },
    "//test/qemu:nfs_backing_test": {
        "6_12": "the NFS client reports no btime before 4b5427414749 " +
                "(v6.17-rc1): `statx %W` of the mount prints 0, where the " +
                "test wants the server's; the expectation by kernel is " +
                "four lines of shell, which the shell list that only " +
                "shrinks allows with russ's approval",
    },
    "//test/qemu:rename_diff_test_btrfs": {"6_12": _DROP_CACHES},
    "//test/qemu:spinup_ratchet_btrfs_lazytime_test": {"6_12": _DROP_CACHES},
    "//test/qemu:spinup_ratchet_btrfs_noatime_test": {"6_12": _DROP_CACHES},
    "//test/qemu:spinup_ratchet_btrfs_relatime_test": {"6_12": _DROP_CACHES},
    "//test/qemu:sync_point_cost_test": {
        "latest": "btrfs keeps large data folios from 9bce95edb1b4 " +
                  "(v7.2-rc1), so the client-writeback guard of the btrfs " +
                  "arm B reads 16 pages for 1024 and refuses it, and arm " +
                  "C's commit trace/probe sees 6 and 1 (the cause of that " +
                  "one is not known): the measurement needs porting to " +
                  "7.3 (row F3051)",
    },
    "//test/qemu:unbound_subvolume_idle_test": {"6_12": _DROP_CACHES},
}
