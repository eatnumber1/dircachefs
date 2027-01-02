\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE kept_read_number_left_odd ----------------------
(***************************************************************************)
(* A commit that fails leaves the number odd.                              *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NumberRests is violated:    *)
(* the writer is idle, the number is odd, and from then on no reader keeps *)
(* anything.                                                               *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
