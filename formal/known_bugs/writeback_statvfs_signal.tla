\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_statvfs_signal -----------------------
(***************************************************************************)
(* Not the plan: on btrfs statvfs's read-only flag in place of the last    *)
(* START_SYNC. A shutdown (its ioctl, a lost device; v7.3-rc7) fails every *)
(* transaction and leaves the filesystem writable.                         *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a directory changes, a        *)
(* point's START_SYNC passes its test and finds the commit under way, the  *)
(* filesystem is shut down, both calls answer 0, and statvfs says nothing. *)
(* (Put in by SignalIsStatvfs <- On.)                                      *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
