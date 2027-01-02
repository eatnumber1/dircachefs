# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The file systems dcfs is tested on, in one place (row F3064).

Every macro and every family of test/qemu/BUILD.bazel takes its file systems
from here. SUPPORTED_FILESYSTEMS is what README.md's "Supported file systems"
line names and what the nightly matrix runs: every test of a family that is
general runs on each of them every night. //tools:supported_filesystems_test
holds the three to each other. A file system joins the list when dcfs may
start on it, not before its harness exists.
"""

load("//test/qemu:refusals.bzl", "fs_families_refusal", "fs_variants_refusal")

SUPPORTED_FILESYSTEMS = ["ext4", "xfs", "btrfs"]

# The file system a landing runs a general family on (row F3064): ext4, made
# without a journal. "General" here means no more than this: ext4 without a
# journal takes dcfs's generic sync scheme, and in all else dcfs treats it as
# ext4. It does not stand for an unknown file system.
LANDING_FILESYSTEM = "ext4"

# File systems that some test target is for and that are not supported (yet):
# their targets are named <name>_<file system> like the others, and a target
# for a file system in neither list is refused by the test.
UNSUPPORTED_FILESYSTEMS = []

# The families (a test on more than one file system: its targets are named
# <name>_<file system>, with the kernel and runner suffixes left off) and what
# each one is, which test/qemu/BUILD.bazel's check_fs_families refuses to be
# without: a family on two or more file systems that is in none of the three
# is refused at load, and so is a name here that is no such family.
#
# GENERAL: the checks are the same on every file system. A landing runs it on
# LANDING_FILESYSTEM only, and every night runs it on all of them.
GENERAL_FAMILIES = [
    "xfstests_generic_531_test",
    "bench_smoke_test",
    "copy_seek_race_test",
    "credentials_test",
    "cut_removal_test",
    "link_count_race_test",
    "mmap_truncate_race_test",
    "names_random_test",
    "pjdfstest_chown_native_test",
    "pjdfstest_chown_test",
    "pjdfstest_rename2_native_test",
    "pjdfstest_rename2_test",
    "pjdfstest_rename_native_test",
    "pjdfstest_rename_test",
    "pjdfstest_rest2_native_test",
    "pjdfstest_rest2_test",
    "pjdfstest_rest_native_test",
    "pjdfstest_rest_test",
    "removal_power_loss_test",
    "removed_test",
    "rename_dirs_race_test",
    "setid_diff_test_chown",
    "setid_diff_test_copy_file_range",
    "setid_diff_test_fallocate",
    "setid_diff_test_otrunc",
    "setid_diff_test_punch",
    "setid_diff_test_setacl",
    "setid_diff_test_truncate",
    "setid_diff_test_write",
    "setid_diff_test_zero",
    "sibylfs_native_test",
    "sibylfs_test",
    "sparse_copy_declined_test",
    "sparse_copy_test",
    "stress_short_test",
    "threads_append_test",
    "xfstests_10_test",
    "xfstests_11_test",
    "xfstests_12_test",
    "xfstests_13_test",
    "xfstests_14_test",
    "xfstests_15_test",
    "xfstests_16_test",
    "xfstests_17_test",
    "xfstests_18_test",
    "xfstests_19_test",
    "xfstests_1_test",
    "xfstests_20_test",
    "xfstests_21_test",
    "xfstests_22_test",
    "xfstests_23_test",
    "xfstests_2_test",
    "xfstests_3_test",
    "xfstests_4_test",
    "xfstests_5_test",
    "xfstests_6_test",
    "xfstests_7_test",
    "xfstests_8_test",
    "xfstests_9_test",
    "xfstests_ext_generic_192_test",
    "xfstests_generic_014_test",
    "xfstests_generic_112_test",
    "xfstests_generic_208_test",
    "xfstests_generic_251_test",
    "xfstests_generic_323_test",
    "xfstests_generic_446_test",
    "xfstests_generic_551_test",
    "xfstests_generic_585_test",
    "xfstests_generic_617_test",
]

# Those of GENERAL_FAMILIES not moved yet: they still run on every file system
# before a landing. Each move takes its names out of this list; the last move
# takes the list itself.
NOT_YET_MOVED = [
]

# STAYS: a landing runs it on every file system it has, because of the reason
# it is under.
STAYING_FAMILIES = {
    # asserts how many reads and writes the backing disk saw, or what the
    # page cache holds: these differ by file system
    "exact I/O or page-cache assertion": [
        "avoided_spinups_test",
        "atime_test",
        "crash_test",
        "create_test",
        "idle_short_test",
        "memory_test",
        "names_test",
        "kernel_facts_passthrough_test",
        "passthrough_test",
        "rename_diff_test",
        "rename_test",
        "setattr_test",
        "spinup_ratchet_lazytime_test",
        "spinup_ratchet_noatime_test",
        "spinup_ratchet_relatime_test",
        "spinup_ratchet_tt_lazytime_test",
        "spinup_ratchet_tt_noatime_test",
        "spinup_ratchet_tt_relatime_test",
        "sync_measure_test",
        "write_test",
    ],
    # crash, power cut, failing disk or sync: what a restart finds, per sync
    # scheme (Product's fsync stack)
    "crash, power cut, failing disk or sync": [
        "xfstests_shutdown_1_test",
        "xfstests_shutdown_2_test",
        "xfstests_generic_705_test",
        "enospc_backing_test",
        "names_below_test",
        "fault_ace_test",
        "fault_ace_mixed_test",
        "fault_freeze_test",
        "fault_lookup_test",
        "fault_power_kill_test",
        "fault_power_test",
        "fault_recover_test",
        "fault_shutdown_test",
        "fault_write_test",
        "forget_power_loss_test",
        "frozen_sync_test",
        "power_cut_pairs_test",
        "power_test",
        "remount_ro_durable_test",
        "sqlite_durability_test",
        "stop_proof_test",
        "sync_open_test",
        "wipe_test",
        "xfstests_generic_530_test",
    ],
    # what each file system answers is its own (a known difference)
    "known difference": [
        "fsck_source_test",  # how an object is recognized; subvolumes
        "nfs_source_test",
        "copy_test",
        "file_data_error_test",
        "handles_test",
        "handles_after_wipe_test",
        "kernel_facts_acl_xattr_test",
        "kernel_facts_clock_test",
        "kernel_facts_clone_test",
        "kernel_facts_frozen_test",
        "kernel_facts_fsync_test",
        "kernel_facts_handle_bytes_test",
        "kernel_facts_held_fd_test",
        "kernel_facts_lease_test",
        "kernel_facts_listing_test",
        "kernel_facts_mapping_test",
        "kernel_facts_remount_test",
        "kernel_facts_special_fsync_test",
        "kernel_facts_test",
        "kernel_facts_trim_label_test",
        "per_open_flags_test",
        "trim_label_test",
        "xattr_limits_test",
    ],
    # a field of backing_filesystem.h that is not generic
    "a field of backing_filesystem.h that is not generic": [
        "deployment_test",
        "kernel_facts_shutdown_test",
        "shutdown_through_dcfs_test",
    ],
    # has no ext4 target: moving it would leave nothing before a landing
    "no ext4 target exists": [
        "rename_observer_test",
    ],
}

# Targets of a general family that a landing runs all the same, as "family:file
# system": generic/585 on btrfs is a past case of dcfs's (FAMILIES.tsv, R13),
# which only that file system caught; and only btrfs takes a negative offset of
# lseek(2) for the start, a branch of DirCacheFS::Lseek of its own.
LANDING_EXCEPTIONS = [
    "sparse_copy_declined_test:btrfs",
    "xfstests_generic_585_test:btrfs",
]

# NIGHTLY: a manual family (long or heavy): no landing runs it, every night
# runs it on all of them.
NIGHTLY_FAMILIES = [
    "fault_ace_mixed_long_test",
    "sqlite_guest_nightly_test",
    "stress_long_test",
    "stress_random_test",
    "xfstests_10_native_test",
    "xfstests_11_native_test",
    "xfstests_12_native_test",
    "xfstests_13_native_test",
    "xfstests_14_native_test",
    "xfstests_15_native_test",
    "xfstests_16_native_test",
    "xfstests_17_native_test",
    "xfstests_18_native_test",
    "xfstests_19_native_test",
    "xfstests_1_native_test",
    "xfstests_20_native_test",
    "xfstests_21_native_test",
    "xfstests_22_native_test",
    "xfstests_23_native_test",
    "xfstests_2_native_test",
    "xfstests_3_native_test",
    "xfstests_4_native_test",
    "xfstests_5_native_test",
    "xfstests_6_native_test",
    "xfstests_7_native_test",
    "xfstests_8_native_test",
    "xfstests_9_native_test",
    "xfstests_dev_native_test",
    "xfstests_dev_test",
    "xfstests_generic_616_test",
    "xfstests_notrun_1_test",
    "xfstests_notrun_2_test",
    "xfstests_notrun_3_test",
    "xfstests_notrun_4_test",
    "xfstests_slow_10_test",
    "xfstests_slow_11_test",
    "xfstests_slow_12_test",
    "xfstests_slow_13_test",
    "xfstests_slow_14_test",
    "xfstests_slow_15_test",
    "xfstests_slow_16_test",
    "xfstests_slow_17_test",
    "xfstests_slow_18_test",
    "xfstests_slow_19_test",
    "xfstests_slow_1_test",
    "xfstests_slow_20_test",
    "xfstests_slow_2_test",
    "xfstests_slow_3_test",
    "xfstests_slow_4_test",
    "xfstests_slow_5_test",
    "xfstests_slow_6_test",
    "xfstests_slow_7_test",
    "xfstests_slow_8_test",
    "xfstests_slow_9_test",
    "xfstests_slow_generic_089_test",
    "xfstests_slow_generic_476_test",
    "xfstests_slow_generic_642_test",
    "xfstests_slow_generic_707_test",
    "xfstests_slow_generic_750_test",
]

# The tags of a target that runs at night only (every non-landing target of a
# general family that has moved). The daily suite holds all manual tests, so
# the tag is for a reader and for a query.
NIGHTLY_TAGS = ["manual", "fs-nightly"]

# mke2fs's options for the ext4 a landing runs a general family on.
NO_JOURNAL_MKFS = "-O ^has_journal"

def is_moved(family):
    """Whether a general family has moved: a landing runs only its ext4."""
    return family in GENERAL_FAMILIES and family not in NOT_YET_MOVED

def suite_tags(filesystem):
    """The tags of the suite of a family's targets on a file system.

    A landing runs a moved family on LANDING_FILESYSTEM only, so the suite of
    any other file system holds night targets (manual), and `bazel test
    //...` expands a suite that is not manual to the manual targets it holds:
    that suite is manual too, and stays runnable by name.

    Args:
        filesystem: the file system the suite is of.

    Returns:
        The suite's tags.
    """
    return [] if filesystem == LANDING_FILESYSTEM else ["manual"]

def fs_variants(family, filesystems, moved = None):
    """The targets of a family: [(name suffix, file system, journal, tags)].

    A family that is not moved has one target per file system. A moved
    general family has the landing's (ext4 without a journal, named
    <name>_ext4) and, manual and at night, ext4 with a journal
    (<name>_ext4_journal) and the others.

    Args:
        family: the family's name.
        filesystems: the file systems it has, in order.
        moved: whether the family has moved, for a test; by default whether
            is_moved says so.

    Returns:
        A list of (name suffix, file system, journal, tags), the landing's
        first.
    """
    if moved == None:
        moved = is_moved(family)
    if not moved:
        return [(fs, fs, True, []) for fs in filesystems]
    refusal = fs_variants_refusal(family, filesystems, LANDING_FILESYSTEM)
    if refusal:
        fail(refusal)
    variants = [(LANDING_FILESYSTEM, LANDING_FILESYSTEM, False, [])]
    journal = LANDING_FILESYSTEM + "_journal"
    variants.append((journal, LANDING_FILESYSTEM, True, NIGHTLY_TAGS))
    for fs in filesystems:
        if fs == LANDING_FILESYSTEM:
            continue
        if "%s:%s" % (family, fs) in LANDING_EXCEPTIONS:
            variants.append((fs, fs, True, []))
        else:
            variants.append((fs, fs, True, NIGHTLY_TAGS))
    return variants

def with_mkfs_options(disk, options):
    """A disk tuple (name, fstype, size[, mkfs options]) with options added."""
    if len(disk) > 3 and disk[3]:
        return (disk[0], disk[1], disk[2], disk[3] + " " + options)
    return (disk[0], disk[1], disk[2], options)

def fs_disk(disk, journal):
    """A disk of a family's target: ext4 without a journal unless journal."""
    if journal or disk[1] != "ext4":
        return disk
    return with_mkfs_options(disk, NO_JOURNAL_MKFS)

def check_fs_families():
    """Fails at load for a family the lists above do not name."""
    names = [
        rule["name"]
        for rule in native.existing_rules().values()
        if rule["kind"].endswith("_test")
    ]
    staying = [name for names in STAYING_FAMILIES.values() for name in names]
    message = fs_families_refusal(
        names,
        SUPPORTED_FILESYSTEMS,
        GENERAL_FAMILIES,
        NOT_YET_MOVED,
        staying,
        NIGHTLY_FAMILIES,
    )
    if message:
        fail(message)
