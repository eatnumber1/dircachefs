\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE late_requests_read_recorded ---------------------
(***************************************************************************)
(* What is read of a noted object is recorded.                             *)
(*                                                                         *)
(* Expected: RowsTrue is violated: the late request comes after the read.  *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
