\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE rename_cross_fast_path ----------------------
(***************************************************************************)
(* P6-S7: phase 1 of a rename across D and E takes the fast path (its      *)
(* commit at normal durability) when D alone is durably dirty: it tests    *)
(* Context::dirty.durable for D's id and not for E's. Put in by overriding *)
(* Phase1Known with dcfs.tla's Phase1KnownD.                               *)
(*                                                                         *)
(* Expected: RenameCrashAtomic is violated: a rename within D makes D      *)
(* durably dirty; a rename between D and E then commits its phase 1 (E's   *)
(* dirty mark and its names unknown) at normal durability, its renameat2   *)
(* runs, and a power loss keeps the backing's rename and loses the phase   *)
(* 1: recovery keeps E's clean rows and serves the old name.               *)
(***************************************************************************)
EXTENDS MC
=============================================================================
