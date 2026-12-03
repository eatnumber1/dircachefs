\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE MCgate_order ------------------------------
EXTENDS gate_order
(***************************************************************************)
(* Finite scopes, not deployment limits: two units, a land that needs both *)
(* (the full claim of a presubmit) and two small claims that come back.    *)
(***************************************************************************)
Three == {"l", "a", "b"}
Weights == [c \in Three |-> IF c = "l" THEN 2 ELSE 1]
=============================================================================
