\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE kept_read_number_after_begin --------------------
(***************************************************************************)
(* The reader takes the number only after its transaction began.           *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NotBeforeAnswered is        *)
(* violated: a commit falls between the two; the old state has the new     *)
(* number, and the next request keeps it.                                  *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
