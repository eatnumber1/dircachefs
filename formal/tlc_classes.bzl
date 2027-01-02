# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
    "borndirty_ext4_test": "default",  # 4,310,560 (2026-12-19, F1630)
    "borndirty_nolock_ext4_test": "default",  # 138,762
    "borndirty_nolock_test": "default",  # 116,224
    "borndirty_recovery_test": "small",  # 3,288
    "borndirty_seq_test": "default",  # 3,543,360 (2026-12-19, F1630)
    "cachefs_wal_btrfs_test": "small",  # 38,398
    "cachefs_wal_btrfs_nocow_test": "small",  # 58,103
    "cachefs_wal_ext4_test": "small",  # 58,103
    "cachefs_wal_xfs_test": "small",  # 58,103
    "cached_answer_reach_fast_test": "small",
    "cached_answer_reach_slow_test": "small",
    "crash_ext4_test": "default",  # 1,768,005 (2026-12-28)
    "crash_metaprefix_test": "default",  # 1,472,227 (2026-12-28)
    "ident_btime_drop_test": "default",  # 183,493
    "ident_btime_test": "small",  # 69,511
    "ident_decode_test": "small",  # 64
    "ident_decode_own_test": "small",  # 120
    "ident_files_subvols_test": "default",  # 1,074,402
    "ident_mounts_test": "small",  # 60,785
    "ident_net_root_btime_drop_test": "small",  # 2,377
    "ident_net_root_btime_test": "small",  # 1,123
    "ident_net_same_root_test": "default",  # 325,047
    "ident_net_test": "small",  # 63,030
    "ident_oob_test": "small",  # 69,511
    "ident_placeholder_subvol_test": "small",  # 8
    "ident_placeholders_test": "small",  # 2,830
    "ident_power_test": "default",  # 389,565
    "ident_subvol_redrawn_test": "default",  # 155,725
    "ident_subvol_rollback_test": "small",  # 640
    "ident_subvol_zero_uuid_test": "small",  # 22
    "ident_subvols_test": "default",  # 243,937
    "ident_target_net_test": "small",  # 9,945
    "ident_target_test": "default",  # 255,351
    "ident_test": "small",  # 14,361
    "ident_relink_test": "small",  # 9,922
    "interrupt_reach_RN_probe_test": "small",  # 215
    "kept_listing_reach_dropped_test": "small",
    "kept_listing_reach_kept_test": "small",
    "kept_read_reach_keep_test": "small",  # 465
    "kept_read_reach_old_mark_test": "default",  # 247,792
    "kept_read_reach_start_over_test": "small",  # 27,472
    "known_bug_atime_fill_while_held_test": "small",  # not yet measured
    "known_bug_atime_held_fill_no_touch_test": "small",  # 5,400
    "known_bug_atime_open_keeps_attrs_test": "small",  # 906
    "known_bug_atime_release_always_clean_test": "small",  # not yet measured
    "known_bug_kept_read_fault_keeps_transaction_test": "small",  # 13
    "known_bug_kept_read_fault_waits_holding_test": "small",  # 19,834
    "known_bug_kept_read_keeps_while_changing_test": "small",  # 34,038
    "known_bug_kept_read_no_visit_after_copy_test": "small",  # 31,601
    "known_bug_kept_read_no_visit_test": "small",  # 11,850
    "known_bug_kept_read_number_after_begin_test": "small",  # 88,234
    "known_bug_kept_read_number_goes_back_test": "small",  # 42,061
    "known_bug_kept_read_number_left_odd_test": "small",  # 19
    "known_bug_kept_read_raise_after_show_test": "small",  # 7,870
    "known_bug_kept_read_show_before_sync_test": "small",  # 15
    "known_bug_kept_read_visit_skips_busy_test": "default",  # 124,518
    "known_bug_kept_read_visit_without_mutex_test": "small",  # 2,640
    "known_bug_kept_read_visited_once_test": "default",  # 797,376
    "known_bug_recovery_skips_late_close_test": "small",  # not yet measured
    "known_bug_held_mark_writer_leaves_unmarked_test": "small",  # not yet measured
    "known_bug_held_mark_cold_unknown_unmarked_test": "small",  # not yet measured
    "known_bug_late_close_before_gone_test": "small",  # not yet measured
    "known_bug_stop_clears_writer_row_test": "small",  # not yet measured
    "known_bug_sync_clears_dead_held_test": "small",  # not yet measured
    "known_bug_late_close_always_clean_test": "small",  # not yet measured
    "known_bug_reboot_kept_past_start_test": "small",  # not yet measured
    "known_bug_start_trusts_new_instance_test": "small",  # not yet measured
    "known_bug_view_fold_epoch_test": "default",  # 4,906,947 (2026-12-28)
    "known_bug_view_fold_snapshot_test": "small",  # 36,784 (2026-12-23)
    "known_bug_view_fold_clock_test": "default",  # 172,728 (2026-12-23)
    "known_bug_view_fold_idle_test": "small",  # 89 (2026-12-23)
    "known_bug_view_fold_crash_names_test": "small",  # 10,396 (2026-12-23)
    "known_bug_view_fold_crash_attrs_test": "small",  # 7,928 (2026-12-23)
    "known_bug_view_fold_crash_copy_test": "small",  # 33,986 (2026-12-23)
    "known_bug_view_fold_reboot_names_test": "small",  # 10,542 (2026-12-23)
    "known_bug_view_fold_reboot_attrs_test": "small",  # 4,100 (2026-12-23)
    "known_bug_view_fold_reboot_copy_test": "small",  # 2,378 (2026-12-23)
    "known_bug_view_fold_reboot_carried_test": "small",  # 32,892 (2026-12-23)
    "known_bug_view_fold_mapping_clock_test": "small",  # 40,088 (2026-12-24)
    "known_bug_view_fold_cap_clock_test": "default",  # 121,158 (2026-12-24)
    "known_bug_view_fold_mapping_rel_test": "small",  # 26,003 (2026-12-24)
    "known_bug_view_fold_dirs_names_test": "small",  # 33,812 (2026-12-24)
    "known_bug_view_fold_born_absent_test": "small",  # 755 (2026-12-24)
    "known_bug_view_fold_born_present_test": "small",  # 2,369 (2026-12-24)
    "known_bug_view_fold_cap_kept_test": "small",  # 9,824 (2026-12-24)
    "known_bug_view_fold_stop_carried_test": "default",  # 151,046 (2026-12-24)
    "known_bug_view_fold_slots_named_test": "small",  # 338 (2026-12-24)
    "known_bug_start_trusts_after_reboot_test": "small",  # not yet measured
    "known_bug_carry_touched_row_test": "small",  # not yet measured
    "known_bug_crash_rows_carried_test": "small",  # not yet measured
    "known_bug_dead_open_keeps_clean_test": "small",  # 93
    "known_bug_dead_open_unmarked_test": "small",  # not yet measured
    "known_bug_mapping_only_unmarked_test": "small",  # not yet measured
    "known_bug_written_close_unmarked_test": "small",  # not yet measured
    "known_bug_forget_not_a_guard_event_test": "small",  # not yet measured
    "known_bug_forget_marks_nothing_test": "small",  # not yet measured
    "known_bug_absent_cap_filled_while_mapped_test": "small",  # not yet measured
    "known_bug_reader_release_records_absent_cap_test": "small",  # not yet measured
    "known_bug_absent_cap_by_mutation_row_test": "small",  # not yet measured
    "known_bug_sync_kept_row_drives_test": "small",  # not yet measured
    "known_bug_forget_trusts_store_fields_test": "small",  # not yet measured
    "known_bug_cap_filled_while_written_test": "small",  # not yet measured
    "known_bug_release_records_present_cap_test": "small",  # not yet measured
    "known_bug_dead_open_keeps_written_kind_test": "small",  # not yet measured
    "known_bug_stop_ends_live_holds_test": "small",  # not yet measured
    "known_bug_stop_keeps_closed_open_test": "small",  # 792
    "known_bug_stop_trusts_abort_test": "small",  # not yet measured
    "known_bug_relink_held_unmarked_test": "small",  # not yet measured
    "known_bug_relink_held_mark_unheld_test": "small",  # not yet measured
    # Not yet measured:
    "known_bug_relink_destroy_reinstated_current_test": "small",
    "known_bug_attr_change_end_skipped_test": "small",  # 82
    "known_bug_bad_time_recorded_test": "small",  # 40
    "known_bug_bad_time_recorded_file_test": "small",  # 39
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
    "known_bug_cached_answer_clock_not_moved_test": "small",
    "known_bug_cached_answer_doubt_not_marked_test": "small",
    "known_bug_cached_answer_doubt_taken_back_test": "small",
    "known_bug_cached_answer_fail_after_unmark_test": "small",
    "known_bug_cached_answer_guards_clock_test": "small",
    "known_bug_cached_answer_mark_after_commit_test": "small",
    "known_bug_cached_answer_mark_ended_early_test": "small",
    "known_bug_cached_answer_no_check_test": "small",
    "known_bug_cached_answer_out_keeps_known_test": "small",
    "known_bug_cached_answer_out_unmarked_before_commit_test": "small",
    "known_bug_cached_answer_set_out_no_guard_test": "small",
    "known_bug_cached_answer_sets_apart_test": "small",
    "known_bug_cached_answer_version_after_read_test": "small",
    "known_bug_gone_rows_check_asks_no_handle_test": "small",
    "known_bug_gone_rows_check_no_sync_test": "small",
    "known_bug_gone_rows_check_passes_errors_test": "small",
    "known_bug_gone_rows_check_trusts_count_test": "small",
    "known_bug_gone_rows_count_outlives_boot_test": "small",
    "known_bug_gone_rows_link_not_counted_test": "small",
    "known_bug_gone_rows_no_count_off_test": "small",
    "known_bug_gone_rows_no_retry_test": "small",
    "known_bug_kept_listing_change_drops_at_once_test": "small",
    "known_bug_kept_listing_change_keeps_part_test": "default",
    "known_bug_kept_listing_ends_for_all_test": "default",
    "known_bug_kept_listing_error_keeps_test": "small",
    "known_bug_kept_listing_forgets_at_close_test": "default",
    "known_bug_kept_listing_move_keeps_test": "small",
    "known_bug_names_below_count_ignored_test": "small",
    "known_bug_names_below_file_unmarked_test": "small",
    "known_bug_names_below_files_alone_test": "small",
    "known_bug_names_below_forgets_by_name_test": "small",
    "known_bug_names_below_level_changed_test": "small",
    "known_bug_names_below_move_first_test": "small",
    "known_bug_names_below_move_kept_test": "small",
    "known_bug_names_below_moved_by_id_test": "small",
    "known_bug_names_below_name_lasts_test": "small",
    "known_bug_names_below_names_recorded_test": "small",
    "known_bug_names_below_names_served_test": "small",
    "known_bug_names_below_not_at_recovery_test": "small",
    "known_bug_names_below_records_below_test": "small",
    "known_bug_names_below_release_forgotten_test": "small",
    "known_bug_names_below_release_ignored_test": "small",
    "known_bug_names_below_update_unsynced_test": "small",
    "known_bug_cachefs_wal_ckpt_after_failure_test": "small",  # 4,617
    "known_bug_cachefs_wal_ckpt_no_db_sync_test": "small",  # 2,825
    "known_bug_cachefs_wal_ckpt_no_wal_sync_test": "small",  # 179
    "known_bug_cachefs_wal_header_not_synced_test": "small",  # 5,243
    "known_bug_cachefs_wal_log_not_rewritten_test": "small",  # 277
    "known_bug_cachefs_wal_no_chain_test": "small",  # 1,352
    "known_bug_cachefs_wal_no_ckpt_at_open_test": "small",  # 3,918
    "known_bug_cachefs_wal_no_wal_sync_test": "small",  # 5
    "known_bug_cachefs_wal_restart_keeps_salt_test": "small",  # 498
    "known_bug_cap_kept_present_over_truncate_test": "small",  # not yet measured
    "known_bug_adopted_cap_recorded_test": "small",  # not yet measured
    "known_bug_adopted_phase3_cap_recorded_test": "small",  # not yet measured
    "known_bug_adopted_populate_cap_recorded_test": "small",  # not yet measured
    "known_bug_crash_f1_phase1_not_durable_test": "small",  # 31,957
    "known_bug_crash_f3_create_keeps_parent_attrs_test": "small",  # 1,388
    "known_bug_durability_failure_not_recorded_test": "small",  # 415
    "known_bug_durability_never_checkpoint_test": "small",  # 372
    "known_bug_durability_poisoned_run_goes_on_test": "small",  # not yet measured
    "known_bug_durability_sync_point_skips_checkpoint_test": "small",  # 429
    "known_bug_effect_after_syscall_test": "small",  # 314
    "known_bug_commit_with_the_syscall_test": "small",
    "known_bug_effect_before_syscall_test": "small",  # 144
    "known_bug_fgetattr_while_writing_records_current_test": "small",  # not yet measured
    "known_bug_fset_while_writing_records_current_test": "small",  # not yet measured
    "known_bug_file_setattr_end_skipped_test": "small",  # 24
    "known_bug_fsync_skips_durable_point_test": "small",  # 456
    "known_bug_ident_btime_overwrite_test": "small",  # 37
    "known_bug_ident_btime_unmasked_kept_test": "small",  # 49
    "known_bug_ident_btime_unmasked_match_test": "small",  # 8
    "known_bug_ident_btime_unmasked_verify_test": "small",  # 56
    "known_bug_ident_btime_zero_unknown_test": "small",  # 87
    "known_bug_ident_clone_window_test": "small",  # 839
    "known_bug_ident_decode_crosses_subvols_test": "small",  # 3
    "known_bug_ident_decode_outside_source_test": "small",  # 3
    "known_bug_ident_decode_own_subvolume_test": "small",  # 3
    "known_bug_ident_placeholder_fixed_generation_test": "small",  # 133
    "known_bug_ident_tree_limit_at_subbase_test": "small",  # 2
    "known_bug_ident_relink_unrecorded_new_row_test": "small",  # 120
    "known_bug_ident_relink_unrecorded_evict_drops_test": "small",  # 373
    "known_bug_ident_files_subvols_wrap_test": "small",  # 57
    "known_bug_ident_generation_from_counter_test": "small",  # 2,248
    "known_bug_ident_net_estale_is_another_test": "small",  # 426
    "known_bug_ident_net_forget_on_error_test": "small",  # 990
    "known_bug_ident_net_handle_alone_proves_test": "small",  # 388
    "known_bug_ident_net_no_source_check_test": "small",  # 605
    "known_bug_ident_nameless_estale_test": "small",  # 371
    "known_bug_ident_net_root_alone_proves_test": "small",  # 220
    "known_bug_ident_net_unconfirmed_estale_test": "small",  # 828
    "known_bug_ident_net_unproven_kept_test": "small",  # 388
    "known_bug_ident_probe_by_name_gen_first_test": "small",  # 311
    "known_bug_ident_probe_by_name_handle_first_test": "small",  # 494
    "known_bug_ident_record_child_raw_test": "small",  # 31
    "known_bug_ident_recursive_clone_test": "small",  # 5
    "known_bug_ident_refresh_overwrite_test": "small",  # 39
    "known_bug_ident_refresh_root_overwrite_test": "small",  # 9
    "known_bug_ident_refresh_root_unmasked_test": "small",  # 9
    "known_bug_ident_refresh_unmasked_test": "small",  # 267
    "known_bug_ident_reinstate_unmasked_test": "small",  # 586
    "known_bug_ident_requests_in_private_ns_test": "small",  # 81
    "known_bug_ident_root_no_btime_test": "small",  # 256
    "known_bug_ident_root_overwrite_test": "small",  # 1,963
    "known_bug_ident_root_unmasked_test": "small",  # 18
    "known_bug_ident_rowid_from_max_test": "small",  # 123
    "known_bug_ident_shared_propagation_test": "small",  # 37
    "known_bug_ident_skip_identity_statx_test": "small",  # 215
    "known_bug_ident_source_not_held_test": "small",  # 36
    "known_bug_ident_subvol_no_tree_limit_test": "small",  # 9
    "known_bug_ident_subvol_otransid_rollback_test": "small",  # 227
    "known_bug_ident_subvol_shared_nodeid_test": "small",  # 5
    "known_bug_ident_trace_zero_unknown_test": "small",  # 6
    "known_bug_ident_unknown_as_zero_test": "small",  # 27
    "known_bug_interrupt_after_syscall_reduced_test": "small",  # 81,446
    "known_bug_interrupt_after_syscall_test": "default",  # 106,070
    "known_bug_interrupt_ignored_test": "small",  # 2,410
    "known_bug_interrupt_leaks_guard_test": "small",  # 1,108
    "known_bug_interrupt_not_replied_test": "small",  # 1,232
    "known_bug_interrupted_listing_goes_on_test": "small",  # 1,000
    "known_bug_interrupt_undo_test": "default",  # 438,185
    "known_bug_lifetime_crash_before_settle_test": "small",  # 884
    "known_bug_lifetime_destroy_with_open_files_test": "small",  # 3,061
    "known_bug_lifetime_forget_multi_counted_as_one_test": "small",  # 188
    "known_bug_lifetime_nonfinal_forget_drops_held_test": "small",  # 236
    "known_bug_lifetime_relink_untracked_test": "small",  # not yet measured
    "known_bug_lifetime_nonfinal_forget_drops_rec_test": "small",  # 1,123
    "known_bug_lifetime_probe_list_in_memory_test": "small",  # 1,992
    "known_bug_lifetime_stub_nodeid_reused_test": "small",  # 340
    "known_bug_lifetime_tmpfile_row_survives_crash_test": "small",  # 624
    "known_bug_linkcreate_failed_phase3_eexist_test": "small",  # not yet measured
    "known_bug_phase1_reads_every_guard_event_test": "small",  # 1,163
    "known_bug_phase3_attrs_seq_only_test": "small",  # not yet measured
    "known_bug_phase3_attrs_unowned_test": "small",  # not yet measured
    "known_bug_phase3_e_attrs_seq_only_test": "small",  # not yet measured
    "known_bug_phase3_e_attrs_unowned_test": "small",  # not yet measured
    "known_bug_phase3_f_attrs_seq_only_test": "small",  # not yet measured
    "known_bug_phase3_f_attrs_unowned_test": "small",  # not yet measured
    "known_bug_fill_ends_part_as_all_test": "small",
    "known_bug_fill_ends_unprobed_absent_test": "small",
    "known_bug_listed_for_known_test": "small",
    "known_bug_probe_error_as_absent_test": "small",  # 947
    "known_bug_readdirplus_unlocked_test": "small",  # 20,461
    "known_bug_recover_clears_dirty_first_test": "small",  # 453
    "known_bug_recovery_clears_dirty_test": "small",  # 804
    "known_bug_recovery_keeps_listed_test": "small",
    "known_bug_rename_cross_fast_path_test": "default",  # 221,483
    "known_bug_rename_drops_dst_early_test": "small",  # 4,206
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
    "known_bug_rename_ignores_failed_phase1_test": "small",
    "known_bug_rename_reply_enospc_after_success_test": "small",
    "known_bug_rename_stale_source_test": "default",  # 1,168,560
    "known_bug_rename_sync_clears_dirty_test": "small",  # 3,385
    "known_bug_rename_sync_clears_e_test": "small",  # 29,354
    "known_bug_rename_whiteout_records_absent_test": "small",  # 893
    "known_bug_reply_after_failed_syscall_test": "small",  # 63
    "known_bug_reply_unknown_as_negative_test": "small",  # 175
    "known_bug_reval_casefold_passed_through_test": "small",  # 2,727
    "known_bug_reval_no_recheck_test": "small",  # 9,441
    "known_bug_reval_no_write_fd_test": "small",  # 1,356
    "known_bug_reval_recheck_if_changed_test": "small",  # 23,551
    "known_bug_reval_shared_fd_writes_test": "small",
    "known_bug_reval_write_fd_beside_passthrough_test": "small",
    "known_bug_reval_write_fd_last_writer_test": "small",  # 46,077
    "known_bug_reval_write_fd_never_dropped_test": "small",  # 4,352
    "known_bug_spinup_getattr_reads_backing_test": "small",  # 5
    "known_bug_spinup_readdir_repopulates_test": "small",  # 163
    "known_bug_spinup_recover_forgets_clean_test": "small",  # 253
    "known_bug_spinup_sync_without_due_test": "small",  # 3
    "known_bug_stopped_sync_clears_test": "small",  # 989
    "known_bug_subvol_pins_attrs_from_row_test": "small",  # 20
    "known_bug_subvol_pins_lists_below_test": "small",
    "known_bug_subvol_pins_mountpoint_pinned_test": "small",
    "known_bug_subvol_pins_mountpoint_served_test": "small",
    "known_bug_subvol_pins_no_forget_below_test": "small",
    "known_bug_subvol_pins_no_liveness_check_test": "small",  # 7
    "known_bug_subvol_pins_no_sweep_test": "small",  # 696
    "known_bug_subvol_pins_pin_dropped_at_forget_test": "small",  # 18
    "known_bug_subvol_pins_pin_without_row_test": "small",  # 64
    "known_bug_sync_aged_clears_young_test": "small",  # 1,259
    "known_bug_sync_dead_open_no_bit_test": "default",
    "known_bug_sync_each_keeps_durable_test": "small",
    "known_bug_sync_unseen_store_no_bit_test": "default",
    "known_bug_sync_clears_before_return_test": "small",  # 106
    "known_bug_sync_born_row_on_file_fsync_dir_failed_test": "small",  # 100
    "known_bug_sync_born_row_on_file_fsync_test": "small",  # 87
    "known_bug_sync_clears_file_in_flight_test": "small",  # 68
    "known_bug_sync_by_file_fsync_test": "small",  # 265
    "known_bug_sync_clears_without_step_test": "small",  # 111
    "known_bug_sync_during_mutation_test": "small",  # 2,223
    "known_bug_sync_file_row_on_dir_fsync_test": "small",  # 925
    "known_bug_sync_mark_no_allowance_test": "small",  # 186
    "known_bug_sync_straddles_attach_test": "small",  # 144
    "known_bug_sync_written_bit_slow_path_test": "small",  # 723
    "known_bug_sync_written_row_on_commit_test": "small",  # 136
    "known_bug_tristate_f1_unguarded_fills_test": "small",  # 1,232
    "known_bug_tristate_f4_restore_complete_test": "small",  # 16,958
    "known_bug_unlink_reply_eagain_test": "small",  # 3,743
    "limitation_atime_power_loss_while_open_test": "small",  # 918
    "limitation_dir_atime_cache_only_test": "small",  # 170
    "limitation_ident_btime_only_drop_test": "small",  # 141
    "limitation_ident_net_same_identity_test": "small",  # 220
    "limitation_ident_net_swap_while_running_test": "small",  # 176
    "limitation_ident_net_volatile_handles_test": "small",  # 658
    "limitation_ident_no_generations_test": "small",  # 3,332
    "limitation_ident_power_loss_test": "small",  # 1,030
    "limitation_ident_subvol_generation_collision_test": "small",  # 34
    "limitation_ident_subvol_tree_reuse_while_up_test": "small",  # 17
    "limitation_ident_subvol_uuid_redrawn_test": "small",  # 10
    "limitation_ident_subvol_zero_uuid_later_test": "small",  # 34
    "limitation_ident_target_net_wipe_test": "small",  # 432
    "limitation_ident_target_out_of_band_test": "small",  # 236
    "limitation_ident_target_uncached_nodeid_test": "small",  # 437
    "limitation_ident_wipe_test": "small",  # 1,057
    "limitation_ident_relink_crash_test": "small",  # 1,337
    "limitation_idle_journal_abort_test": "small",  # 137
    "limitation_litmus_create_ext4_test": "small",  # 1,801
    "limitation_litmus_create_metaprefix_test": "small",  # 1,255
    "limitation_litmus_replace_ext4_test": "small",  # 1,933
    "limitation_litmus_replace_metaprefix_test": "small",  # 1,381
    "limitation_out_of_band_casefold_test": "small",  # 3,635
    "limitation_out_of_band_mode_test": "small",  # 7,373
    "limitation_out_of_band_stale_test": "small",  # 22,303
    "limitation_spinup_closed_after_the_question_test": "small",
    "limitation_spinup_lookup_apart_test": "small",
    "limitation_spinup_noatime_open_sync_test": "small",  # 14
    "limitation_spinup_plain_listing_apart_test": "small",
    "limitation_spinup_relatime_writeback_test": "small",  # 20
    "limitation_spinup_strictatime_writeback_test": "small",  # 20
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
    "premise_epoch_snapshot_entry_test": "small",  # 14,205 (2026-12-24)
    "premise_epoch_snapshot_overtaken_test": "small",  # 36 (2026-12-24)
    "premise_born_dirty_fill_test": "small",  # 610
    "premise_born_dirty_test": "small",  # 172
    "premise_cache_learns_at_commit_e_test": "small",  # 1,733
    "premise_cache_learns_at_commit_test": "default",  # 296,414
    "premise_cached_mode_current_test": "small",  # 992
    "premise_clear_only_after_sync_file_test": "small",  # 374
    "premise_clear_only_after_sync_in_flight_test": "small",  # 34
    "premise_clear_only_after_sync_name_test": "small",  # 39
    "premise_clear_only_after_sync_test": "small",  # 806
    "premise_dead_row_unknown_mapping_test": "small",  # 5,861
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
    "premise_interrupt_bound_create_test": "small",  # 47
    "premise_interrupt_bound_unlink_test": "small",  # 97
    "premise_kernel_mode_current_test": "small",  # 840
    "premise_lifetime_recovery_idempotent_test": "small",  # 359
    "premise_lost_row_probed_test": "small",  # 172
    "premise_never_eintr_test": "small",  # 1,027
    "premise_not_retired_while_referenced_test": "small",  # 1,076
    "premise_nothing_leaks_test": "small",  # 1,089
    "premise_open_exact_test": "small",  # 9,465
    "premise_open_mode_exact_test": "small",  # 3,864
    "premise_phase3_one_commit_test": "small",  # not yet measured
    "premise_quiet_steps_uncounted_test": "small",  # 135
    "premise_recovery_forgets_dirty_e_attrs_test": "small",  # 1,065
    "premise_recovery_forgets_dirty_e_names_test": "small",  # 850
    "premise_recovery_forgets_dirty_test": "small",  # 209
    "premise_recovery_terminates_test": "small",  # 3,693
    "premise_tristate_absent_from_complete_test": "small",  # 945
    "premise_tristate_e_test": "small",  # 7,320
    "premise_writes_use_a_writable_fd_test": "small",  # 4,358
    "spinup_choice_unknown_forget_recovery_test": "small",  # 200
    "spinup_choice_unknown_forget_test": "small",  # 6,097
    "spinup_choice_unknown_meta_test": "small",  # 468
    "spinup_choice_unknown_stale_test": "small",  # 307
    "spinup_clean_start_test": "small",  # 35,406
    "spinup_dir_plain_test": "small",
    "spinup_dir_test": "small",  # 86
    "spinup_meta_test": "small",  # 12,800
    "spinup_recovery_test": "small",  # 24,855
    "spinup_shutdown_test": "small",  # 5 (as limitation_spinup_shutdown_test)
    "stop_dead_conn_test": "small",  # not yet measured
    "stop_remount_held_test": "small",  # not yet measured
    "sync_btrfs_c_aged_atime_test": "small",  # 32,684
    "sync_btrfs_c_aged_atime_window_test": "small",  # 460
    "sync_btrfs_c_aged_free_test": "small",  # 9,411
    "sync_btrfs_c_aged_test": "small",  # 32,026
    "sync_btrfs_c_aged_window_test": "small",  # 91
    "sync_btrfs_c_clock_wb_loss_test": "small",  # 137
    "sync_btrfs_c_clock_wb_twice_test": "small",  # 251
    "sync_btrfs_c_clock_young_points_test": "small",  # 155
    "sync_btrfs_c_flush_test": "small",  # 46,864
    "sync_btrfs_c_fsync_test": "small",  # 88,624
    "sync_btrfs_c_keep_bound_test": "small",  # 158
    "sync_btrfs_c_keep_born_test": "small",  # 80,360
    "sync_btrfs_c_keep_mixed_test": "small",  # 34,938
    "sync_btrfs_c_keep_test": "small",  # 83,631
    "sync_btrfs_c_setattr_test": "small",  # 46,864
    "sync_ext4_a_aged_atime_test": "small",  # 30,930
    "sync_ext4_a_aged_atime_window_test": "small",  # 460
    "sync_ext4_a_aged_free_test": "small",  # 9,650
    "sync_ext4_a_aged_test": "small",  # 21,454
    "sync_ext4_a_aged_window_test": "small",  # 91
    "sync_ext4_a_clock_wb_loss_test": "small",  # 137
    "sync_ext4_a_clock_wb_twice_test": "small",  # 251
    "sync_ext4_a_clock_young_points_test": "small",  # 155
    "sync_ext4_each_born_test": "default",
    "sync_ext4_each_test": "default",
    "sync_xfs_each_test": "default",
    "sync_ext4_a_fsync_born_test": "default",  # 179,156
    "sync_ext4_a_fsync_test": "default",  # 151,633
    "sync_ext4_a_keep_bound_test": "small",  # 158
    "sync_ext4_a_keep_born_test": "small",  # 62,282
    "sync_ext4_a_keep_test": "default",  # 164,227
    "sync_xfs_a_aged_atime_test": "small",  # 30,930
    "sync_xfs_a_aged_atime_window_test": "small",  # 460
    "sync_xfs_a_aged_free_test": "small",  # 8,366
    "sync_xfs_a_aged_test": "small",  # 21,454
    "sync_xfs_a_aged_window_test": "small",  # 91
    "sync_xfs_a_clock_wb_loss_test": "small",  # 137
    "sync_xfs_a_clock_wb_twice_test": "small",  # 251
    "sync_xfs_a_clock_young_points_test": "small",  # 155
    "sync_xfs_a_fsync_test": "default",  # 137,549
    "sync_xfs_a_keep_bound_test": "small",  # 158
    "sync_xfs_a_keep_test": "small",  # 74,244
}

def tlc_class(name):
    """Returns the resource class of the loop-declared TLC test `name`.

    Fails if `name` is not in TLC_CLASS_OF_LOOP_TARGET.
    """
    return TLC_CLASS_OF_LOOP_TARGET[name]

# The distinct states of each default-class target whose configuration has
# a VIEW and ends without a violation, which tlc_test checks exactly
# (expect_distinct_states). A VIEW can make TLC's count depend on the
# workers; the count is the same at 2 and at 3 workers on every one of
# these (2026-12-21, F4010), so the class's 3 workers check the same
# states as the 2 before. A model change that moves a count moves its row.
# long_names, nolock_small, phase1 and interrupt pin their own constants
# (SlotsView, in formal/BUILD.bazel) and are not listed.
TLC_PINNED_DISTINCT_STATES = {
    "atime_concurrent_test": 988342,
    "atime_mapping_cap_reader_test": 175696,
    "atime_mapping_cap_sync_test": 74442,
    "atime_mapping_cap_sync_two_opens_test": 561391,
    "atime_mapping_cap_test": 543650,
    "atime_mapping_cap_two_opens_test": 81916,
    "atime_mapping_crashes2_test": 782162,
    "atime_mapping_test": 453906,
    "atime_relink_crash_test": 3379798,
    "atime_relink_test": 478576,
    "atime_test": 1222534,
    "atime_writable_none_test": 1734653,
    "atime_writable_some_test": 1734653,
    "borndirty_ext4_test": 1207932,
    "borndirty_nolock_ext4_test": 135268,
    "borndirty_nolock_test": 115532,
    "borndirty_seq_test": 944812,
    "cap_dead_test": 145584,
    "cap_test": 983144,
    "crash_ext4_test": 3596419,
    "crash_metaprefix_test": 2722891,
    "interrupt_muts2_test": 3601778,
    "interrupt_nolock_test": 9443027,
    "large_test": 61698933,
    "nolock_test": 50505250,
    "phase3_fail_test": 432190,
    "rename2_erename_test": 637433,
    "rename2_nolock_test": 24608904,
    "rename2_small_nolock_test": 229226,
    "rename2_twice_nolock_test": 441314,
    "rename2_twice_test": 224583,
    "rename_nolock_test": 1296562,
    "rename_test": 806811,
    "rename_whiteout_test": 1253454,
    "stop_atime_test": 42044,
    "sync_btrfs_c_mapping_test": 1056528,
    "sync_ext4_a_fsync_born_test": 503402,
    "sync_ext4_a_fsync_test": 168156,
    "sync_ext4_a_keep_test": 188419,
    "sync_ext4_a_mapping_test": 1142687,
    "sync_xfs_a_fsync_test": 151654,
    "sync_xfs_a_mapping_test": 1023387,
}

def tlc_pin(name):
    """Returns the pinned distinct-state count of the target `name`, or 0.

    Args:
      name: the target's name.

    Returns:
      The count in TLC_PINNED_DISTINCT_STATES, or 0 (no check).
    """
    return TLC_PINNED_DISTINCT_STATES.get(name, 0)
