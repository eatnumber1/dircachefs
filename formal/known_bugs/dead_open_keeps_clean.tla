\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE dead_open_keeps_clean -----------------------
(***************************************************************************)
(* The code until 2026-12-24: a start after a clean stop that finds F held *)
(* and a dead connection alive makes F's row a mutation's in one commit    *)
(* and stops the database saying clean in a later one (StartRun).          *)
(*                                                                         *)
(* Put in by DeadOpenRow <- DeadOpenRowClean. Expected:                    *)
(* CleanMeansNoWriterRow is violated between the two.                      *)
(***************************************************************************)
EXTENDS MC

DeadOpenRowClean(r) == [DeadOpenRowCode(r) EXCEPT !.clean = r.clean]
=============================================================================
