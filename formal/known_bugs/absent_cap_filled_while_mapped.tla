\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE absent_cap_filled_while_mapped -------------------
(***************************************************************************)
(* Not the code: a getxattr records F's security.capability absent while F *)
(* is no longer open for writing but may be mapped.                        *)
(*                                                                         *)
(* Put in by AbsentCapFillable <- AbsentCapFillableIfMapped. Expected:     *)
(* CrashSafe is violated: F opened for writing and mapped, its last        *)
(* writable release (the capability present), a sync point clears its row, *)
(* a MADV_REMOVE through the mapping removes the capability in memory      *)
(* only, and a getxattr records it absent on the clean row. A power loss   *)
(* brings it back on the backing, and the late close of the written hold   *)
(* forgets no capability after one.                                        *)
(***************************************************************************)
EXTENDS MC

AbsentCapFillableIfMapped == ~fm.dheld /\ fm.kh
=============================================================================
