\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE cached_answer_doubt_taken_back -------------------
(***************************************************************************)
(* A failed commit takes its doubt out of the set again.                   *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NothingStale is violated:   *)
(* the disk changed while the file was in doubt, and the old row counts as *)
(* known again.                                                            *)
(***************************************************************************)
EXTENDS cached_answer
=============================================================================
