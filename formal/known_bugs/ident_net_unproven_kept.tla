\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE ident_net_unproven_kept -----------------------
(***************************************************************************)
(* Row F1628: a start with nothing to try (the root and every row dirty or *)
(* their attributes unknown) serves the cache all the same, trusting that  *)
(* the recovery's probes by handle forget what is wrong. They cannot: a    *)
(* handle of the other backing's may be byte-identical.                    *)
(*                                                                         *)
(* Put in by SubvolBugs' "unproven_kept", with                             *)
(* MC_ident_net_same_root.cfg's backing. Expected:                         *)
(* HandlesResolveToTheirObject is violated: look a up (o1, row 1); the     *)
(* client takes its handle; dcfs crashes; the backing is swapped (o4 at a, *)
(* with o1's handle bytes); start: nothing to try, the rows stay, and the  *)
(* client's handle reaches o4.                                             *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
