\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE kept_read_visited_once -----------------------
(***************************************************************************)
(* The writer visits each reader once before the copy.                     *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: LogStartsOver is violated:  *)
(* two readers hold both slots; a third, visited already, begins at the    *)
(* older mark of one of them; that mark is held when the copy begins,      *)
(* which copies only so far.                                               *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
