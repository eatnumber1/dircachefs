\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE written_close_unmarked -----------------------
(***************************************************************************)
(* Not the code: a written hold's late close on the same boot ends the     *)
(* hold with no mark, as after a reboot (row F3014's design question).     *)
(*                                                                         *)
(* Put in by WrittenClose <- WrittenCloseEndsOnly. Expected:               *)
(* ClearedMeansSynced is violated: F written and mapped, released, a sync  *)
(* point clears F's row, the daemon crashes with the mapping left, it      *)
(* stores through the dead mount and unmaps, and the start, finding no     *)
(* connection, ends the hold: F's row is clean while the store is not on   *)
(* the disk, so a later fill's record could outlive a power loss.          *)
(***************************************************************************)
EXTENDS MC

WrittenCloseEndsOnly(d) == EndHeld(d)
=============================================================================
