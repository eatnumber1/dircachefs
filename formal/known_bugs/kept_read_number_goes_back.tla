\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE kept_read_number_goes_back ---------------------
(***************************************************************************)
(* The writer puts the number back to what it was.                         *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NotBeforeAnswered is        *)
(* violated: a reader keeps its old transaction: it has the number of      *)
(* before the commit.                                                      *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
