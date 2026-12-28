\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE interrupt_ignored --------------------------
(***************************************************************************)
(* Not a historical bug (step 22.5): interruption points that never see    *)
(* the interrupt (CheckInterrupted not asking Interrupts::Interrupted, or  *)
(* asking a source that never says yes): a population runs to its end.     *)
(* Phase 22's model allowed this, since its Interrupt was a step that may  *)
(* happen, never one that must.                                            *)
(*                                                                         *)
(* Put in by overriding Sees with SeesNothing from the configuration, and  *)
(* checked for InterruptActedOn alone. Expected: the property is violated: *)
(* a request's population is recorded whole after its interrupt arrived.   *)
(***************************************************************************)
EXTENDS MC

\* An interruption point that never looks.
SeesNothing(r) == FALSE
=============================================================================
