# SPDX-License-Identifier: MIT
"""Resource classes of the TLC tests //formal declares in loops (step 12.25).

The classes are //third_party/tlaplus:tlc.bzl's TLC_CLASSES. A target that is
declared alone names its class in formal/BUILD.bazel; the loops that declare
many targets of very different sizes look theirs up here.

The table lists every loop-declared target, so it is the complete declaration;
a name that is not listed fails the build. The counts are the largest
"distinct states found" over the test logs of lanes 1 to 8 (bazel-testlogs,
read 2026-10-21), the same measure as
docs/plan/notes/time-analysis-2026-10-18.md section 4. That note counts only
the dominant configs, so the others are counted from the logs. "small" is
under 100,000 distinct states. No loop target is in the "largest" class: its
members are declared alone.
"""

TLC_CLASS_OF_LOOP_TARGET = {
    "borndirty_ext4_test": "default",  # 444,106
    "borndirty_nolock_ext4_test": "default",  # 138,762
    "borndirty_nolock_test": "default",  # 116,224
    "borndirty_recovery_test": "small",  # 3,288
    "borndirty_seq_test": "default",  # 326,482
    "crash_ext4_test": "default",  # 402,796
    "crash_metaprefix_test": "default",  # 335,050
    "ident_btime_drop_test": "default",  # 183,493
    "ident_btime_test": "small",  # 69,511
    "ident_net_root_btime_drop_test": "small",  # 2,377
    "ident_net_root_btime_test": "small",  # 1,123
    "ident_net_test": "small",  # 63,030
    "ident_oob_test": "small",  # 69,511
    "ident_power_test": "default",  # 389,565
    "ident_stubs_btime_drop_test": "default",  # 226,283
    "ident_stubs_test": "default",  # 1,362,097
    "ident_target_net_test": "small",  # 9,945
    "ident_target_test": "default",  # 255,351
    "ident_test": "small",  # 14,361
    "interrupt_reach_A_sys_test": "small",  # 329
    "interrupt_reach_C_sys_test": "small",  # 121
    "interrupt_reach_FC_sys_test": "small",  # 187
    "interrupt_reach_FG_rstat_test": "small",  # 298
    "interrupt_reach_FG_stat_test": "small",  # 590
    "interrupt_reach_FS_sys_test": "small",  # 202
    "interrupt_reach_GA_stat_test": "small",  # 274
    "interrupt_reach_PD_commit_test": "small",  # 215
    "interrupt_reach_PD_read_test": "small",  # 90
    "interrupt_reach_RN_probe_test": "small",  # 2,933
    "interrupt_reach_R_sys_test": "small",  # 3,926
    "interrupt_reach_U_sys_test": "small",  # 1,475
    "interrupt_reach_W_sys_test": "small",  # 153
    "known_bug_atime_held_fill_no_touch_test": "small",  # 5,400
    "known_bug_atime_open_not_dirty_test": "small",  # 906
    "known_bug_atime_sync_clears_held_test": "small",  # 8,354
    "known_bug_attr_change_end_skipped_test": "small",  # 82
    "known_bug_borndirty_fill_rule_a_failed_phase3_test": "small",  # 142
    "known_bug_borndirty_fill_rule_a_test": "small",  # 610
    "known_bug_borndirty_fill_rule_b_failed_phase3_test": "small",  # 142
    "known_bug_borndirty_fill_rule_b_test": "small",  # 567
    "known_bug_borndirty_fill_unmarked_after_crash_test": "small",  # 610
    # 132 distinct states.
    "known_bug_borndirty_fill_unmarked_after_failed_phase3_test": "small",
    "known_bug_borndirty_fill_unmarked_test": "small",  # 110
    "known_bug_borndirty_not_born_here_test": "small",  # 5,925
    "known_bug_borndirty_parent_not_durable_test": "small",  # 242
    "known_bug_borndirty_recover_keeps_file_test": "small",  # 184
    "known_bug_borndirty_sync_keeps_durable_test": "small",  # 507
    "known_bug_borndirty_trusts_any_row_test": "small",  # 338
    "known_bug_borndirty_two_commits_test": "small",  # 171
    "known_bug_crash_f1_phase1_not_durable_test": "small",  # 31,957
    "known_bug_crash_f3_create_keeps_parent_attrs_test": "small",  # 1,388
    "known_bug_durability_never_checkpoint_test": "small",  # 372
    "known_bug_durability_sync_point_skips_checkpoint_test": "small",  # 429
    "known_bug_effect_after_syscall_test": "small",  # 314
    "known_bug_effect_before_syscall_test": "small",  # 144
    "known_bug_file_setattr_end_skipped_test": "small",  # 24
    "known_bug_fsync_skips_durable_point_test": "small",  # 456
    "known_bug_ident_btime_overwrite_test": "small",  # 37
    "known_bug_ident_btime_unmasked_kept_test": "small",  # 49
    "known_bug_ident_btime_unmasked_match_test": "small",  # 8
    "known_bug_ident_btime_unmasked_verify_test": "small",  # 56
    "known_bug_ident_btime_zero_unknown_test": "small",  # 87
    "known_bug_ident_generation_from_counter_test": "small",  # 2,248
    "known_bug_ident_net_forget_on_error_test": "small",  # 990
    "known_bug_ident_net_no_source_check_test": "small",  # 605
    "known_bug_ident_net_unconfirmed_estale_test": "small",  # 828
    "known_bug_ident_probe_by_name_gen_first_test": "small",  # 311
    "known_bug_ident_probe_by_name_handle_first_test": "small",  # 494
    "known_bug_ident_record_child_raw_test": "small",  # 31
    "known_bug_ident_refresh_overwrite_test": "small",  # 39
    "known_bug_ident_refresh_root_overwrite_test": "small",  # 9
    "known_bug_ident_refresh_root_unmasked_test": "small",  # 9
    "known_bug_ident_refresh_unmasked_test": "small",  # 267
    "known_bug_ident_reinstate_unmasked_test": "small",  # 586
    "known_bug_ident_root_no_btime_test": "small",  # 256
    "known_bug_ident_root_overwrite_test": "small",  # 1,963
    "known_bug_ident_root_unmasked_test": "small",  # 18
    "known_bug_ident_rowid_from_max_test": "small",  # 123
    "known_bug_ident_skip_identity_statx_test": "small",  # 215
    "known_bug_ident_stub_generation_reused_test": "small",  # 303
    "known_bug_ident_stub_kept_test": "small",  # 361
    "known_bug_ident_stub_unknown_as_zero_test": "small",  # 2
    "known_bug_ident_stub_unmasked_test": "small",  # 3
    "known_bug_ident_trace_zero_unknown_test": "small",  # 6
    "known_bug_ident_unknown_as_zero_test": "small",  # 27
    "known_bug_interrupt_after_syscall_reduced_test": "small",  # 81,446
    "known_bug_interrupt_after_syscall_test": "default",  # 106,070
    "known_bug_interrupt_ignored_test": "small",  # 2,410
    "known_bug_interrupt_leaks_guard_test": "small",  # 1,108
    "known_bug_interrupt_not_replied_test": "small",  # 1,232
    "known_bug_interrupt_undo_test": "default",  # 438,185
    "known_bug_interruption_point_removed_create_reduced_test": "small",  # 107
    "known_bug_interruption_point_removed_create_test": "small",  # 107
    "known_bug_interruption_point_removed_unlink_reduced_test": "small",  # 83
    "known_bug_interruption_point_removed_unlink_test": "small",  # 87
    "known_bug_lifetime_crash_before_settle_test": "small",  # 884
    "known_bug_lifetime_destroy_with_open_files_test": "small",  # 3,061
    "known_bug_lifetime_forget_multi_counted_as_one_test": "small",  # 188
    "known_bug_lifetime_nonfinal_forget_drops_held_test": "small",  # 236
    "known_bug_lifetime_nonfinal_forget_drops_rec_test": "small",  # 1,123
    "known_bug_lifetime_probe_list_in_memory_test": "small",  # 1,992
    "known_bug_lifetime_stub_nodeid_reused_test": "small",  # 7,329
    "known_bug_lifetime_tmpfile_row_survives_crash_test": "small",  # 624
    "known_bug_phase1_reads_every_guard_event_test": "small",  # 1,163
    "known_bug_probe_error_as_absent_test": "small",  # 947
    "known_bug_readdirplus_unlocked_test": "small",  # 20,461
    "known_bug_recover_clears_dirty_first_test": "small",  # 453
    "known_bug_recovery_clears_dirty_test": "small",  # 804
    "known_bug_rename_cross_fast_path_test": "default",  # 221,483
    "known_bug_rename_drops_dst_early_test": "small",  # 4,206
    "known_bug_rename_e_fill_unguarded_test": "small",  # 96,181
    "known_bug_rename_e_not_dirty_test": "small",  # 29,347
    "known_bug_rename_end_keeps_e_test": "default",  # 270,460
    "known_bug_rename_end_releases_e_test": "small",  # 952
    "known_bug_rename_keeps_e_attrs_test": "small",  # 8,263
    "known_bug_rename_keeps_src_known_test": "small",  # 4,930
    "known_bug_rename_no_retry_progress_test": "small",  # 13,420
    "known_bug_rename_phase1_not_durable_test": "small",  # 1,249
    "known_bug_rename_phase3_before_syscall_test": "small",  # 4,948
    "known_bug_rename_recover_keeps_e_test": "small",  # 29,347
    "known_bug_rename_reply_eagain_test": "small",  # 52,090
    "known_bug_rename_stale_source_test": "default",  # 1,168,560
    "known_bug_rename_sync_clears_dirty_test": "small",  # 3,385
    "known_bug_rename_sync_clears_e_test": "small",  # 29,354
    "known_bug_reply_after_failed_syscall_test": "small",  # 63
    "known_bug_reply_unknown_as_negative_test": "small",  # 175
    "known_bug_reval_casefold_passed_through_test": "small",  # 2,727
    "known_bug_reval_no_recheck_test": "small",  # 9,441
    "known_bug_reval_no_write_fd_test": "small",  # 1,356
    "known_bug_reval_recheck_if_changed_test": "small",  # 23,551
    "known_bug_reval_write_fd_last_writer_test": "small",  # 46,077
    "known_bug_reval_write_fd_never_dropped_test": "small",  # 4,352
    "known_bug_sync_aged_clears_young_test": "small",  # 91
    "known_bug_sync_born_row_on_file_fsync_dir_failed_test": "small",  # 103
    "known_bug_sync_born_row_on_file_fsync_test": "small",  # 87
    "known_bug_sync_by_file_fsync_test": "small",  # 644
    "known_bug_sync_clears_without_step_test": "small",  # 111
    "known_bug_sync_during_mutation_test": "small",  # 3,638
    "known_bug_sync_file_row_on_dir_fsync_test": "small",  # 969
    "known_bug_sync_mark_no_allowance_test": "small",  # 186
    "known_bug_sync_straddles_attach_test": "small",  # 144
    "known_bug_sync_written_row_on_commit_test": "small",  # 136
    "known_bug_tristate_f1_unguarded_fills_test": "small",  # 1,232
    "known_bug_tristate_f4_restore_complete_test": "small",  # 16,958
    "known_bug_unlink_reply_eagain_test": "small",  # 3,743
    "limitation_atime_power_loss_while_open_test": "small",  # 918
    "limitation_dir_atime_cache_only_test": "small",  # 170
    "limitation_durability_durable_point_fails_test": "small",  # 339
    "limitation_durability_idle_test": "small",  # 176
    "limitation_ident_btime_only_drop_test": "small",  # 141
    "limitation_ident_net_same_identity_test": "small",  # 710
    "limitation_ident_net_swap_while_running_test": "small",  # 176
    "limitation_ident_net_volatile_handles_test": "small",  # 658
    "limitation_ident_no_generations_test": "small",  # 3,332
    "limitation_ident_power_loss_test": "small",  # 1,030
    "limitation_ident_target_net_wipe_test": "small",  # 432
    "limitation_ident_target_out_of_band_test": "small",  # 236
    "limitation_ident_target_uncached_nodeid_test": "small",  # 437
    "limitation_ident_wipe_test": "small",  # 1,057
    "limitation_litmus_create_ext4_test": "small",  # 1,801
    "limitation_litmus_create_metaprefix_test": "small",  # 1,255
    "limitation_litmus_replace_ext4_test": "small",  # 1,933
    "limitation_litmus_replace_metaprefix_test": "small",  # 1,381
    "limitation_out_of_band_casefold_test": "small",  # 3,635
    "limitation_out_of_band_mode_test": "small",  # 7,373
    "limitation_out_of_band_stale_test": "small",  # 22,303
    "litmus_create_seq_test": "small",  # 1,782
    "litmus_fsync_dir_ext4_test": "small",  # 1,073
    "litmus_fsync_dir_files_ext4_test": "small",  # 1,037
    "litmus_fsync_dir_metaprefix_test": "small",  # 791
    "litmus_fsync_file_ext4_test": "small",  # 1,055
    "litmus_fsync_file_metaprefix_test": "small",  # 761
    "litmus_replace_seq_test": "small",  # 1,874
    "no_stronger_than_ext4_fsync_dir_loses_data_test": "small",  # 737
    "no_stronger_than_ext4_fsync_file_loses_entry_test": "small",  # 785
    "no_stronger_than_metaprefix_fsync_dir_loses_data_test": "small",  # 373
    "premise_born_dirty_fill_test": "small",  # 610
    "premise_born_dirty_test": "small",  # 172
    "premise_cache_learns_at_commit_e_test": "small",  # 1,733
    "premise_cache_learns_at_commit_test": "default",  # 296,414
    "premise_cached_mode_current_test": "small",  # 992
    "premise_clean_means_no_dirty_test": "small",  # 1,586
    "premise_clear_only_after_sync_file_test": "small",  # 374
    "premise_clear_only_after_sync_test": "small",  # 806
    "premise_complete_never_hides_test": "small",  # 18,382
    "premise_crash_refines_test": "small",  # 1,557
    "premise_dirty_before_change_attrs_test": "small",  # 11
    "premise_dirty_before_change_file_test": "small",  # 80
    "premise_dirty_before_change_test": "small",  # 295
    "premise_dot_dot_follows_d_test": "default",  # 126,121
    "premise_dot_dot_follows_recovery_test": "small",  # 1,623
    "premise_durable_set_sound_e_test": "small",  # 689
    "premise_durable_set_sound_test": "small",  # 398
    "premise_forget_known_test": "small",  # 2
    "premise_gone_is_stale_test": "small",  # 665
    "premise_guards_balanced_e_test": "small",  # 850
    "premise_handles_resolve_to_their_object_test": "small",  # 437
    "premise_held_flags_legit_test": "small",  # 9,459
    "premise_held_mode_legit_test": "small",  # 7,327
    "premise_held_only_while_written_test": "small",  # 1,058
    "premise_interrupt_prompt_test": "small",  # 127
    "premise_kernel_mode_current_test": "small",  # 840
    "premise_lifetime_recovery_idempotent_test": "small",  # 359
    "premise_lost_row_probed_test": "small",  # 172
    "premise_not_retired_while_referenced_test": "small",  # 1,076
    "premise_nothing_leaks_test": "small",  # 1,089
    "premise_open_exact_test": "small",  # 9,465
    "premise_open_mode_exact_test": "small",  # 3,864
    "premise_quiet_steps_uncounted_test": "small",  # 135
    "premise_recovery_forgets_dirty_e_attrs_test": "small",  # 1,065
    "premise_recovery_forgets_dirty_e_names_test": "small",  # 850
    "premise_recovery_forgets_dirty_test": "small",  # 209
    "premise_recovery_terminates_test": "small",  # 3,693
    "premise_tristate_absent_from_complete_test": "small",  # 945
    "premise_tristate_e_test": "small",  # 7,320
    "premise_writes_use_a_writable_fd_test": "small",  # 4,358
    "sync_btrfs_c_aged_atime_test": "small",  # 35,400
    "sync_btrfs_c_aged_atime_window_test": "small",  # 460
    "sync_btrfs_c_aged_test": "small",  # 41,154
    "sync_btrfs_c_aged_window_test": "small",  # 144
    "sync_btrfs_c_flush_test": "small",  # 43,800
    "sync_btrfs_c_fsync_test": "small",  # 85,937
    "sync_btrfs_c_keep_bound_test": "small",  # 33
    "sync_btrfs_c_keep_test": "small",  # 99,885
    "sync_btrfs_c_setattr_test": "small",  # 43,800
    "sync_ext4_a_aged_atime_test": "small",  # 31,382
    "sync_ext4_a_aged_atime_window_test": "small",  # 460
    "sync_ext4_a_aged_test": "small",  # 25,168
    "sync_ext4_a_aged_window_test": "small",  # 144
    "sync_ext4_a_fsync_test": "default",  # 163,562
    "sync_ext4_a_keep_bound_test": "small",  # 33
    "sync_ext4_a_keep_test": "default",  # 175,094
    "sync_xfs_a_aged_atime_test": "small",  # 31,382
    "sync_xfs_a_aged_atime_window_test": "small",  # 460
    "sync_xfs_a_aged_test": "small",  # 25,168
    "sync_xfs_a_aged_window_test": "small",  # 144
    "sync_xfs_a_fsync_test": "default",  # 146,386
    "sync_xfs_a_keep_bound_test": "small",  # 33
    "sync_xfs_a_keep_test": "small",  # 85,246
}

def tlc_class(name):
    """Returns the resource class of the loop-declared TLC test `name`.

    Fails if `name` is not in TLC_CLASS_OF_LOOP_TARGET.
    """
    return TLC_CLASS_OF_LOOP_TARGET[name]
