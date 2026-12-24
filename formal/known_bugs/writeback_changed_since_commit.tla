\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE writeback_changed_since_commit --------------------
(***************************************************************************)
(* Not the plan: on btrfs the last START_SYNC clears every row that was    *)
(* there at the point's commit, whatever has changed since: requests are   *)
(* served between the two.                                                 *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a directory changes, the      *)
(* commit covers it, it changes again, and the last START_SYNC, which only *)
(* begins the next commit, answers 0. (Put in by ChangeEndsCover <- Off.)  *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
