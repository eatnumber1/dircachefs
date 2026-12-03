\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE rename_end_keeps_e ------------------------
(***************************************************************************)
(* P6-S7: Mutation::End of a rename across D and E releases D's guard and  *)
(* not E's (inflight[E] never goes down). Put in by overriding             *)
(* EndMutationOf with EndKeepsE.                                           *)
(*                                                                         *)
(* Expected: GuardsBalanced is violated: after a rename between D and E    *)
(* ends, E's guard still counts it in flight.                              *)
(***************************************************************************)
EXTENDS MC
EndKeepsE(r, entries) == EndMutation(entries)
=============================================================================
