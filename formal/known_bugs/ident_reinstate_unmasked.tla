\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE ident_reinstate_unmasked ----------------------
(***************************************************************************)
(* cache::ReinstateInode (LINK of a removed record: the model's Relink)    *)
(* stores a poisoned statx's dummy; the next reopen replies ESTALE for the *)
(* live object.                                                            *)
(*                                                                         *)
(* Put in by BtimeBugs = {"reinstate_raw"}, on MC_ident_btime_drop.cfg     *)
(* (row F332, case C9c; docs/plan/notes/btime-design-2026-11-02.md section *)
(* 5). Expected: Invariant ServedWhileLive is violated.                    *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
