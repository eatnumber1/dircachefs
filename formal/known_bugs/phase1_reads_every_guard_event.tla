\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE phase1_reads_every_guard_event ------------------
(***************************************************************************)
(* The phase-1 verification of an unlink and a rename as the code had it   *)
(* (not historical as a bug: it refused nothing that was wrong): no guard  *)
(* event of D since the snapshot taken before the resolve, and none in     *)
(* flight, as CanFill tests a fill. Put in by overriding ResolveSnapshot   *)
(* and Phase1Verifies with dcfs.tla's GuardSnapshot and                    *)
(* Phase1VerifiesGuards from the configuration. (The code tested the      *)
(* child's guards too, and the rename's source and target; the model      *)
(* holds no guards of D's children.)                                       *)
(*                                                                         *)
(* Expected: NotRefusedUnderTheLock is violated: under the kernel's lock   *)
(* an unlink of "a" resolves it, then a guard event of D that holds no     *)
(* lock of D (a rename of D within its parent, or a prune of the fill     *)
(* guards) moves D's guard, and the unlink's phase 1 replies EAGAIN,       *)
(* though "a" holds what it resolved.                                      *)
(***************************************************************************)
EXTENDS MC
=============================================================================
