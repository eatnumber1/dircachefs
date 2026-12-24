\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE writeback_evicted_size ------------------------
(***************************************************************************)
(* Not the plan: dcfs opens a file for its fsync and does not look at its  *)
(* size. The kernel had failed to write its data and then dropped the      *)
(* inode, and its error with it.                                           *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: F's data is not written, F's  *)
(* inode goes from memory, and the fsync of the inode read back from the   *)
(* disk returns 0, with F's new size in the cache. (Put in by SeesTheDisk  *)
(* <- Off.)                                                                *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
