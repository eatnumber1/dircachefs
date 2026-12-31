\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE cached_answer_set_out_no_guard ----------------
(***************************************************************************)
(* A file leaves the set, and the guards' clock does not move.             *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NothingStale is violated:   *)
(* a fill reads the disk while the file is held, the disk changes, the     *)
(* hold ends, and the fill records what it read as known.                  *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
