\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_signal_before -----------------------
(***************************************************************************)
(* The order of docs/plan/notes/24.8-remembering-a-failed-sync.md: the     *)
(* signal (xfs's getxattr, or ext4's test write) read before the fsyncs.   *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: the signal says the           *)
(* filesystem works, its own commit fails, and a directory's fsync returns *)
(* 0. (Put in by Signal = "before", on xfs;                                *)
(* writeback_signal_before_ext4.cfg on ext4.)                              *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
