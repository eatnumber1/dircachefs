\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE sync_unseen_store_no_bit -----------------------
(***************************************************************************)
(* Row F3025, the plan before it: arm C (a btrfs transaction commit) with  *)
(* the row's written bit set by the writes dcfs sees alone. A file mapped  *)
(* for writing is stored to with no request until the kernel's last        *)
(* FORGET; a sync point has cleared its row and the bit; a setattr marks   *)
(* the row again, with no bit, and the next commit is taken to cover it,   *)
(* though the stores' size and data are still in the page cache.           *)
(*                                                                         *)
(* Put in by UnseenStoresMark <- NoUnseenStoresMark, in                    *)
(* MC_sync_btrfs_c_mapping.cfg's bounds. Expected: ClearedMeansSynced is   *)
(* violated: an open for writing, a mapping, the last writable release, a  *)
(* sync point that fsyncs F and clears its row, a setattr (the row again,  *)
(* no bit), a store, the munmap and the last FORGET, a sync point whose    *)
(* commit clears the row. Checked with every invariant, CrashSafe is       *)
(* violated as well.                                                       *)
(***************************************************************************)
EXTENDS MC

NoUnseenStoresMark == FALSE
=============================================================================
