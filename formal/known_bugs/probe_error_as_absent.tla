\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE probe_error_as_absent --------------------
(***************************************************************************)
(* A failed probe taken for absence: a lookup whose probe                  *)
(* of the name fails with EIO records the name as absent (a negative       *)
(* entry) and answers ENOENT, though the name exists. Put in by            *)
(* overriding ProbeErrorSurfaces with dcfs_base.tla's ErrorAsAbsent from   *)
(* the configuration.                                                      *)
(*                                                                         *)
(* Expected: CacheNeverWrong is violated: a exists; a lookup's probe of a  *)
(* fails with EIO and the lookup records a as absent.                      *)
(***************************************************************************)
EXTENDS MC
=============================================================================
