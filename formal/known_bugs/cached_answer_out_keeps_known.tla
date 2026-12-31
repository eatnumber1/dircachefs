\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE cached_answer_out_keeps_known ----------------
(***************************************************************************)
(* An "out" leaves the set and does not mark the row unknown.              *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NothingStale is violated:   *)
(* a failed "in" left the row known; the disk changed while the file was   *)
(* held; "out" took the file out of the set and left the old row known.    *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
