# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""PUSH and NOT_ON: the kernel variants of this repository's guest tests.

dcfs supports Linux 6.18 and later, and a guest test runs on the default
kernel (6.18). bedrock's qemu_test and qemu_cc_test declare, beside every such
test, a variant of its QEMU target on each other series kernel
(@bedrock//test/qemu:kernel_variants.bzl says how, with the tags CI selects
them by): `NAME_latest` on the newest. Two legacy guests retain 6.12.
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

LEGACY_6_12 = {
    "//test/qemu:fault_shutdown_test_ext4": "ext4 can stop without a read-only mark",
    "//test/qemu:source_id_map_test": "statmount can omit an idmapped mount's maps",
}

def _latest(reason):
    return {"latest": reason}

# The push set, beside every variant of a kernel facts test (kernel_facts.bzl):
# label of the base test -> kernel -> why this test is on that kernel in every
# push. The choice is by what differs between kernels (writeback, syncfs,
# forget, passthrough, INIT, readdir, mount, revalidation, crash recovery,
# NFS): each reason names the part of the kernel its test depends on, which
# fs/fuse and the file systems changed between them.
PUSH = {
    label: {"6_12": reason}
    for label, reason in LEGACY_6_12.items()
} | {
    "//test/qemu:autofs_mount_test": _latest(
        "autofs and mount: mounting dcfs behind a direct autofs mount " +
        "(autofs_oz_mode, autofs_d_manage and detached mount on \"/\")",
    ),
    "//test/qemu:kernel_cache_test": _latest(
        "caching and revalidation: the kernel's attribute and dentry " +
        "caches, which dcfs's timeouts never end",
    ),
    "//test/qemu:removed_test_ext4": _latest(
        "forget: what the kernel asks of dcfs for an object removed " +
        "while something refers to it",
    ),
    "//test/qemu:fuse_request_channel_test": _latest(
        "what fs/fuse refuses of a reply, which the loop answers by; " +
        "fusewire ran it on each kernel",
    ),
    "//test/qemu:fuse_request_test": _latest(
        "what fs/fuse refuses of a reply, as the channel test",
    ),
    "//test/qemu:session_loop_test": _latest(
        "what a read of /dev/fuse gives at an interrupt and at the end, " +
        "which fs/fuse decides; fusewire ran it on each kernel",
    ),
    "//test/qemu:handle_open_test": _latest(
        "forget: open_by_handle_at after a removal, a rename or the " +
        "reuse of an inode number, which the kernel's eviction of the " +
        "inode decides",
    ),
    "//test/qemu:rename_observer_test": _latest(
        "rename: what a concurrent observer sees of RENAME_EXCHANGE and " +
        "of a rename in one directory, through the kernel's dentry cache",
    ),
    "//test/qemu:per_open_flags_test_ext4": _latest(
        "passthrough: the flags of the backing file that the kernel's " +
        "passthrough open uses",
    ),
    "//test/qemu:passthrough_test_ext4": _latest(
        "passthrough and mappings: the kernel's passthrough of a file's " +
        "reads and writes to its backing file",
    ),
    "//test/qemu:stacked_backing_test": _latest(
        "passthrough: the stack depth of a backing that the kernel " +
        "accepts (an overlayfs under dcfs)",
    ),
    "//test/qemu:mount_flags_mirror_test": _latest(
        "INIT and mount: the mount's flags (nosuid, nodev, noexec) that " +
        "dcfs takes from its clone of the backing mount",
    ),
    "//test/qemu:writeback_follow_test": _latest(
        "writeback: the kernel's flusher sysctls, whose writes raise the " +
        "notification the sync points follow",
    ),
    "//test/qemu:syscall_traces_test": {
        "latest": "sync: ext4's syncfs of a stopped filesystem fails from " +
                  "Linux 6.13 (150c174a6053), so the sync point has no " +
                  "fsync of the source's root",
    },
    "//test/qemu:crash_test_ext4": _latest(
        "crash recovery: what ext4 keeps of a crash, and what dcfs " +
        "recovers from it",
    ),
    "//test/qemu:crashed_daemon_test": _latest(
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
    "//test/qemu:names_below_nfs_test": _latest(
        "NFS server: the handles that nfsd's own threads decode below " +
        "a name of mountpoints",
    ),
    "//test/qemu:nfs_acl_test": _latest(
        "NFS client: whom the client and its server let into a file " +
        "with an ACL",
    ),
    "//test/qemu:nfs_automount_test": _latest(
        "NFS client: the directory where the client mounts another " +
        "export of its server",
    ),
    "//test/qemu:nfs_backing_qemu_test": {
        "latest": "NFS client: the birth time of a mount, on which " +
                  "dcfs's design for it rests",
    },
    "//test/qemu:nfs_listing_test": _latest(
        "NFS client: what the client asks its server for in a cold " +
        "listing",
    ),
    "//test/qemu:nfs_recall_test": _latest(
        "NFS client: the return of delegations that the server's " +
        "shrinker recalls",
    ),
    "//test/qemu:kernel_facts_nfs_test_uml": _latest(
        "NFS client: the handles, attributes, caches, delegations and " +
        "commits of a mount, on which dcfs's design for it rests",
    ),
    "//test/qemu:nfs_backing_test_uml": _latest(
        "NFS client: the handles and statfs of a mount, on which dcfs's " +
        "design for it rests",
    ),
    "//test/qemu:nfs_late_request_test": _latest(
        "NFS client: a call whose program was killed, which the server " +
        "does later",
    ),
    "//test/qemu:nfs_removal_test": _latest(
        "NFS client: what the client keeps of an object after its " +
        "removal",
    ),
    "//test/qemu:nfs_sync_test": _latest(
        "NFS client: what a sync says of a COMMIT that the server " +
        "refuses",
    ),
    "//test/qemu:pynfs_rpc_timeout_call_thread_test": _latest(
        "NFS server: the pynfs client's CALL thread, which the " +
        "locking tests of nfsd need",
    ),
    "//test/qemu:pynfs_rpc_timeout_test": _latest(
        "NFS server: the pynfs client's RPC timeouts, which the " +
        "locking tests of nfsd need",
    ),
    "//test/qemu:spinup_ratchet_nfs_test": _latest(
        "NFS client: which operations on a warm cache reach the " +
        "server's disk",
    ),
}

# Variants whose kernel cannot run the test or meet its expectations.
NOT_ON = {
    "//test/qemu:sync_point_cost_test": {
        "latest": "btrfs keeps large data folios from 9bce95edb1b4 " +
                  "(v7.2-rc1), so the client-writeback guard of the btrfs " +
                  "arm B reads 16 pages for 1024 and refuses it, and arm " +
                  "C's commit trace/probe sees 6 and 1 (the cause of that " +
                  "one is not known): the measurement needs porting to " +
                  "7.3 (row F3051)",
    },
}
