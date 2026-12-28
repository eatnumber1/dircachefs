# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The kernel variants of a guest test: it runs on the series we build.

dcfs supports Linux 6.12 and later, and a guest test runs on the default
kernel (6.18). qemu_test and qemu_cc_test declare, beside every such test, a
variant of its QEMU target on each other series kernel, from one list
(VARIANT_KERNELS): `NAME_6_12` on the 6.12 minimum and `NAME_latest` on the
newest. A test opts out with `kernel_series = "reason"` (a native oracle, a
harness self-test that starts no dcfs, a test about one kernel, an expensive
family the owner of CI sizes), and a package refuses a default-kernel test
with neither its variants nor a reason (kernel_missing_refusal). A variant is
the same rule with another kernel: the one binary, image and guest script, so
it adds one rule and no build action.

Development is on 6.18 alone (russ, 2026-12-22: "run only against 6.18 in
normal development, and use CI to detect regressions against other kernel
versions"), so no variant is in the default `bazel test //...`: all are
`manual` and tagged `dcfs-kernel-6-12` or `dcfs-kernel-7-3`. CI runs them by
tag (ci_test_driver --tag=T --include-manual), in two sets: the PUSH SET (PUSH
below, and every variant of a kernel facts test) is also tagged
`dcfs-kernel-push`, chosen by what differs between kernels, each with its
reason, and runs in every landing (//:presubmit holds it, and Bazel's cache
serves what a change does not reach) and on every push to main; the FULL SET is
every variant, and runs nightly, one tag for each kernel.

A change of dcfs takes most variants out of the cache (dir_cache_fs.cc: 596 of
the 841 of //test/qemu), so the gate runs that fixed set alone. A guest test
outside it that is green on 6.18 and red on another kernel is found by the
night after the push.

A variant is plain-only (PLAIN_ONLY_COMPATIBLE): the sanitizer and coverage
builds run the test on the default kernel, where their findings are the same.
The push set's are not: CI also runs that set under asan and ubsan, nightly,
since it holds what differs between the kernels (a btrfs that can be stopped).

Only the tests declared by qemu_test and qemu_cc_test have variants. The
trace tests of formal/trace.bzl (tla_trace_test) have none: they run the
default kernel alone (row F3050 asks for it on the others). Nor have the
UML and time-travel tests: they run the User-Mode Linux build, not a
series kernel.
The rows of test/qemu/test_needs.txt are the base test's: a variant has none
of its own (tools:test_needs_test reads them from the base), so a need that a
series lacks (6.18's fuse_io_uring) puts the test in NOT_ON for that kernel,
which the same check enforces. A variant's timeout class is its own row of
GUEST_LIMITS if it has one, else its base's.
"""

load("//test/env:kernel.bzl", "DEFAULT_KERNEL", "KERNEL_RELEASES", "kernel_label")
load("//test/qemu:host_only.bzl", "PLAIN_ONLY_COMPATIBLE")
load("//test/qemu:refusals.bzl", "kernel_series_refusal")

# The series kernels a variant runs on, beside the default's.
VARIANT_KERNELS = ["6_12", "latest"]

# The kernels that are a series kernel with one more option, by label: the
# name that follows the series in their variants' kernels (kernel_6_12_shrinker
# is the 6.12 kernel with CONFIG_SHRINKER_DEBUG). A test on one has its
# variants on the same flavour of each series, from the series' own list.
FLAVOURS = {
    "//test/env:kernel_shrinker": "shrinker",
}

# The tag of a kernel's variants: the version the kernel is.
KERNEL_TAGS = {
    "6_12": "dcfs-kernel-6-12",
    "latest": "dcfs-kernel-7-3",
}

# The tag of a test on the default kernel, and the marker of one that gives
# the reason it has no variants.
DEFAULT_KERNEL_TAG = "dcfs-kernel-6-18"
OFF_TAG = "dcfs-kernel-series-off"

# The tag of the push set: the variants CI runs on every push to main.
PUSH_TAG = "dcfs-kernel-push"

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
    "//test/qemu:nfs_server_test": _both(
        "NFS server: the start of nfsd and mountd, which every NFS " +
        "test needs",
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
    "//test/qemu:readonly_test_btrfs": {"6_12": _DROP_CACHES},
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

def facts_variant_tags(series):
    """The tags of a kernel facts test's variant on `series`: all are pushed.

    Args:
        series: the kernel's name, "6_18", "6_12" or "latest".

    Returns:
        [] for the default kernel; else the kernel's tag, the push tag and
        `manual`, which keeps the variant out of a local `bazel test //...`.
    """
    if series not in VARIANT_KERNELS:
        return []
    return [KERNEL_TAGS[series], PUSH_TAG, "manual"]

def kernel_variant_plan(label, name, tags, push, not_on, flavour = None):
    """The variants of the test `label`, as a list of their parts.

    Args:
        label: of the base test, "//package:name".
        name: of the base test.
        tags: of the base test.
        push: the PUSH table.
        not_on: the NOT_ON table.
        flavour: None, or the name of the kernel flavour the test is on
            (FLAVOURS): its variants are on that flavour of each series.

    Returns:
        A list of dicts, one for each variant: name, kernel (its label),
        release (what `uname -r` prints on it), tags (the base's, the
        kernel's, the push tag if the push set has it, and manual) and
        plain_only (whether the sanitizer and coverage builds leave it out:
        all but the push set's).
    """
    plan = []
    for series in VARIANT_KERNELS:
        if series in not_on.get(label, {}):
            continue
        variant_tags = tags + [KERNEL_TAGS[series]]
        if series in push.get(label, {}):
            variant_tags.append(PUSH_TAG)
        if "manual" not in tags:
            variant_tags.append("manual")
        plan.append({
            "name": name + "_" + series,
            "kernel": kernel_label(series + ("_" + flavour if flavour else "")),
            "release": KERNEL_RELEASES[series],
            "tags": variant_tags,
            "plain_only": PUSH_TAG not in variant_tags,
        })
    return plan

def kernel_series(name, kernel, tags, off, package):
    """The tags of a guest test, and its variants on the other kernels.

    Every guest test on the default kernel has its variants, unless it gives
    the reason it has none; one on another kernel (no NFS, failslab) is not
    of the series, unless the kernel is a flavour of the series (FLAVOURS).

    Args:
        name: of the test.
        kernel: its kernel label.
        tags: its tags.
        off: None, or the reason the test has no variants.
        package: the package being loaded.

    Returns:
        A dict: tags (the test's, with the tag of the default kernel, and the
        opt-out's marker when `off`), variants (kernel_variant_plan's dicts,
        each with its target_compatible_with).
    """
    problem = kernel_series_refusal(name, off)
    if problem:
        fail(problem)
    flavour = FLAVOURS.get(kernel)
    if kernel != kernel_label(DEFAULT_KERNEL) and not flavour:
        return {"tags": tags, "variants": []}
    base_tags = tags + [DEFAULT_KERNEL_TAG]
    if off:
        return {"tags": base_tags + [OFF_TAG], "variants": []}
    label = "//%s:%s" % (package, name)
    plan = kernel_variant_plan(label, name, tags, PUSH, NOT_ON, flavour)
    for variant in plan:
        variant["target_compatible_with"] = (
            PLAIN_ONLY_COMPATIBLE if variant["plain_only"] else []
        )
    return {"tags": base_tags, "variants": plan}
