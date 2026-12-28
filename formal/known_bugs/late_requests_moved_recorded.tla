\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE late_requests_moved_recorded --------------------
(***************************************************************************)
(* What a run moves into a noted directory is recorded; what it makes there *)
(* is not.                                                                 *)
(*                                                                         *)
(* Expected: RowsTrue is violated: a create was killed; the next run moves *)
(* a file of its own onto that name, which the old request then changes.   *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
