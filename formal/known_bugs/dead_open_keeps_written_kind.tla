\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE dead_open_keeps_written_kind -----------------------
(***************************************************************************)
(* Not the code: the start's record of a file a dead connection may hold   *)
(* keeps the crashed run's written-hold kind (row F3014's review, F3).     *)
(*                                                                         *)
(* Put in by DeadOpenRow <- DeadOpenRowKeepsKind. Expected:                *)
(* WrittenKindExact is violated: F opened for writing, the daemon crashes  *)
(* with the open held, and the start keeps F with a written hold that no   *)
(* written-file set of this run stands behind: the held row's kind no      *)
(* longer says whose hold it is, the bookkeeping WrittenKindExact keeps    *)
(* (and the checker's written-kind), on which the stop's choice between    *)
(* keeping a written hold and an open's mutation row (StopKeepsF) rests.   *)
(***************************************************************************)
EXTENDS MC

DeadOpenRowKeepsKind(r) == [DeadOpenRowCode(r) EXCEPT !.fWHold = r.fWHold]
=============================================================================
