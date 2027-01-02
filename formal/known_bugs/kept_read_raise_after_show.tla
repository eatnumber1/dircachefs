\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE kept_read_raise_after_show ---------------------
(***************************************************************************)
(* The number becomes odd after the commit can be seen.                    *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NotBeforeTold is violated:  *)
(* one reader begins anew and answers the new state; then the other keeps  *)
(* its old transaction.                                                    *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
