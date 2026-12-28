\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE late_requests_kernel_keeps ---------------------
(***************************************************************************)
(* The kernel keeps what it is told of a noted object.                     *)
(*                                                                         *)
(* Expected: KernelTrue is violated: the late request comes after the      *)
(* answer.                                                                 *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
