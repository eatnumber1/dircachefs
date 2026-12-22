// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the shards of CI's test driver are balanced by: how long each long test
// ran (seconds, rounded), measured by the `fast` job of run 50861432183
// (2026-12-21, Bazel's "PASSED in Ns" lines, 1485 tests, 7610 s in all). Only
// the tests of 20 s or more are listed (59; together 3.8 ks of it): the other
// 1426 averaged 2.7 s each, which kDefaultTestSeconds rounds up. A test not
// listed counts the default; a listed test that has since changed costs the
// shards a worse balance, never a missed test (every target is dealt to
// exactly one shard whatever its weight). Sorted by label.
#ifndef DCFS_TOOLS_CI_TEST_WEIGHTS_H_
#define DCFS_TOOLS_CI_TEST_WEIGHTS_H_

#include <string_view>
#include <utility>

namespace dcfs {

inline constexpr int kDefaultTestSeconds = 3;

inline constexpr std::pair<std::string_view, int> kTestSeconds[] = {
    {"//dcfs:dir_cache_fs_test", 33},
    {"//formal/spec_check:spec_check_self_check_test", 28},
    {"//formal:atime_kernel_mark_normal_none_forget_relatime_btrfs_test", 20},
    {"//formal:atime_kernel_mark_normal_none_forget_relatime_ext4_lazy_test",
     40},
    {"//formal:atime_kernel_mark_normal_none_forget_relatime_ext4_test", 31},
    {"//formal:atime_kernel_mark_normal_none_forget_relatime_xfs_lazy_test",
     25},
    {"//formal:atime_kernel_mark_normal_none_forget_relatime_xfs_test", 22},
    {"//formal:atime_kernel_mark_normal_none_forget_strictatime_ext4_lazy_test",
     20},
    {"//formal:atime_kernel_mark_normal_none_trust_relatime_ext4_lazy_test",
     28},
    {"//formal:atime_kernel_mark_normal_none_trust_relatime_ext4_test", 23},
    {"//formal:atime_kernel_mark_sync_none_forget_relatime_ext4_lazy_test", 20},
    {"//formal:instance_hand_test", 26},
    {"//formal:kcache_expiring_test", 377},
    {"//formal:known_bug_kcache_relink_unlink_drops_written_test", 35},
    {"//formal:known_bug_rename_stale_source_observed_test", 31},
    {"//formal:known_bug_rename_stale_source_rename_nolock_test", 22},
    {"//formal:premise_cache_learns_at_commit_test", 25},
    {"//formal:spinup_choice_unknown_forget_test", 176},
    {"//formal:spinup_meta_test", 50},
    {"//formal:spinup_recovery_test", 28},
    {"//formal:subvol_pins_mountpoints_test", 36},
    {"//formal:subvol_pins_test", 35},
    {"//test/qemu:cancel_inventory_test_uml", 56},
    {"//test/qemu:cancel_test_uml", 40},
    {"//test/qemu:cthon04_tlock1_ext4_nfs3", 31},
    {"//test/qemu:cthon04_tlock1_ext4_nfs4", 31},
    {"//test/qemu:nfs_backing_test", 32},
    {"//test/qemu:nfs_test_btrfs_uml", 34},
    {"//test/qemu:nfs_test_uml", 24},
    {"//test/qemu:pressure_probe_test", 96},
    // The 32 sibylfs_full shards (the weekly sibylfs-weekly job; 2026-12-22,
    // remote executors): measured two per kind, dcfs shards 0 and 9 at 305 s
    // and 331 s and bare-backing ones at 128 s and 121 s, the rest at the
    // kind's mean (318 s, 125 s): each of 4 shards gets 4 of each kind.
    {"//test/qemu:sibylfs_full_0_native_test", 128},
    {"//test/qemu:sibylfs_full_0_test", 305},
    {"//test/qemu:sibylfs_full_10_native_test", 125},
    {"//test/qemu:sibylfs_full_10_test", 318},
    {"//test/qemu:sibylfs_full_11_native_test", 125},
    {"//test/qemu:sibylfs_full_11_test", 318},
    {"//test/qemu:sibylfs_full_12_native_test", 125},
    {"//test/qemu:sibylfs_full_12_test", 318},
    {"//test/qemu:sibylfs_full_13_native_test", 125},
    {"//test/qemu:sibylfs_full_13_test", 318},
    {"//test/qemu:sibylfs_full_14_native_test", 125},
    {"//test/qemu:sibylfs_full_14_test", 318},
    {"//test/qemu:sibylfs_full_15_native_test", 125},
    {"//test/qemu:sibylfs_full_15_test", 318},
    {"//test/qemu:sibylfs_full_1_native_test", 125},
    {"//test/qemu:sibylfs_full_1_test", 318},
    {"//test/qemu:sibylfs_full_2_native_test", 125},
    {"//test/qemu:sibylfs_full_2_test", 318},
    {"//test/qemu:sibylfs_full_3_native_test", 125},
    {"//test/qemu:sibylfs_full_3_test", 318},
    {"//test/qemu:sibylfs_full_4_native_test", 125},
    {"//test/qemu:sibylfs_full_4_test", 318},
    {"//test/qemu:sibylfs_full_5_native_test", 125},
    {"//test/qemu:sibylfs_full_5_test", 318},
    {"//test/qemu:sibylfs_full_6_native_test", 125},
    {"//test/qemu:sibylfs_full_6_test", 318},
    {"//test/qemu:sibylfs_full_7_native_test", 125},
    {"//test/qemu:sibylfs_full_7_test", 318},
    {"//test/qemu:sibylfs_full_8_native_test", 125},
    {"//test/qemu:sibylfs_full_8_test", 318},
    {"//test/qemu:sibylfs_full_9_native_test", 121},
    {"//test/qemu:sibylfs_full_9_test", 331},
    {"//test/qemu:sqlite_durability_test_xfs", 34},
    {"//test/qemu:sysrq_count_test_uml", 61},
    {"//test/qemu:sysrq_hang_ext_test_uml", 60},
    {"//test/qemu:sysrq_hang_test", 60},
    {"//test/qemu:sysrq_hang_test_uml", 60},
    {"//test/qemu:sysrq_spin_test", 60},
    {"//test/qemu:sysrq_spin_test_uml", 61},
    {"//test/qemu:time_travel_iowait_test_uml", 23},
    {"//test/qemu:trace_crash_test", 119},
    {"//test/qemu:trace_crash_test_uml", 116},
    {"//test/qemu:trace_create_test", 63},
    {"//test/qemu:trace_create_test_uml", 61},
    {"//test/qemu:trace_daemon_fault_forget_one_more_test", 24},
    {"//test/qemu:trace_daemon_fault_generation_moves_test", 23},
    {"//test/qemu:trace_daemon_fault_recheck_blind_test", 23},
    {"//test/qemu:trace_daemon_unfaulted_test", 24},
    {"//test/qemu:trace_removed_test", 326},
    {"//test/qemu:trace_setattr_test", 60},
    {"//test/qemu:trace_setattr_test_uml", 60},
    {"//test/qemu:trace_write_test", 263},
    {"//test/qemu:trace_write_test_uml", 251},
    {"//test/qemu:tt_bound_test_uml", 149},
    {"//test/qemu:uml_runner_hang_test", 118},
    {"//tools:history_gate_test", 48},
    {"//tools:no_remote_exec_accel_test", 21},
    {"//tools:repo_shape_self_check_test", 23},
    {"//tools:repo_shape_test", 26},
    {"//tools:test_needs_test", 72},
    {"//tools:wrap_binds_tree_test", 26},
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_TEST_WEIGHTS_H_
