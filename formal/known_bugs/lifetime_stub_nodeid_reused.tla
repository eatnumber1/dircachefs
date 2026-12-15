\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE lifetime_stub_nodeid_reused ---------------------
(***************************************************************************)
(* A subvolume stub's nodeid handed out again for another subvolume while *)
(* the kernel holds it. Since row F1346 a stub's nodeid is derived from    *)
(* its subvolume (SubBase + tree id), so it is reused exactly when btrfs   *)
(* hands a tree id out again, which it does not while its superblock is    *)
(* mounted, and dcfs's clone keeps it mounted while dcfs runs              *)
(* (fs/btrfs/disk-io.c:btrfs_get_free_objectid, Linux v6.18;               *)
(* kernel_facts_btrfs_subvol_test's B6). Put in by BugTreeReuseWhileUp,    *)
(* with OutOfBand. Expected: NodeidStable is violated: look up the         *)
(* subvolume at 1 (tree id 1); the host deletes it and makes another at 1  *)
(* on tree id 1, with a new uuid: the nodeid the kernel holds for the      *)
(* first resolves to the second.                                           *)
(*                                                                         *)
(* Before row F1346 this variant was step 12.4b's bug: a stub's nodeid,    *)
(* from a counter (cache_state.last_stub_id), was MAX(id) + 1 of the live  *)
(* stubs. The counter and its table go in the plan's slice S5a, so that    *)
(* bug can no longer be written in the model.                              *)
(***************************************************************************)
EXTENDS MClifetime
=============================================================================
