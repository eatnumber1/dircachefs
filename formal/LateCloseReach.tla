\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE LateCloseReach ---------------------------
(***************************************************************************)
(* Row F3022: evidence for Trace.tla's T_Recover, whose traces follow no   *)
(* file, that the model has the behaviour it takes a recover line with a   *)
(* late close for. F is held for reading over a stop, which is clean, its  *)
(* access time moves, its holder closes it, and the next start, on the     *)
(* same boot over the same instance with no dead connection left, trusts   *)
(* the cache and still ends with the database not clean: F's late close    *)
(* found another time than the copy its open kept (dcfs_steps.tla,         *)
(* LateCloseCode). late_close_reach_test expects the property violated.    *)
(***************************************************************************)
EXTENDS MC

TrustingStart == mode = "recover" /\ mode' = "start" /\ StartTrusts

MovedLateCloseUnreached ==
    [][~(/\ TrustingStart /\ ~dbCur'.clean
         /\ dbCur.fHeldMark /\ dbCur.fKnown # {})]_vars
=============================================================================
