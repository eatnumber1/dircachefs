\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE rename_end_releases_e -----------------------
(***************************************************************************)
(* P6-S7: Mutation::End releases E's guard after every mutation, also one  *)
(* that never raised it (a rename within D: emseq = 0). Put in by          *)
(* overriding EndMutationOf with EndReleasesE.                             *)
(*                                                                         *)
(* Expected: TypeOK is violated: after a rename within D ends, E's         *)
(* inflight is -1, no longer a Nat (FillGuards::inflight[E] would wrap).   *)
(***************************************************************************)
EXTENDS MC
EndReleasesE(r, entries) ==
    /\ seq' = seq + 1 /\ inflight' = inflight - 1
    /\ eseq' = IF entries THEN eseq + 1 ELSE eseq
    /\ ge' = [ge EXCEPT !.seq = @ + 1, !.inflight = @ - 1]
    /\ UNCHANGED <<durableD, fm>>
=============================================================================
