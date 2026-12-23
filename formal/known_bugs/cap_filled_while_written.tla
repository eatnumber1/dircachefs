\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE cap_filled_while_written -----------------------
(***************************************************************************)
(* Not the code: F's security.capability recorded while F may be mapped    *)
(* (row F3014: CapFillable without the written-file set, `kh`).            *)
(*                                                                         *)
(* Put in by CapFillable <- CapFillableIgnoresMappings. Expected:          *)
(* CacheNeverWrong is violated: F opened for writing and mapped, released, *)
(* a getxattr records the capability present, and a MADV_REMOVE through    *)
(* the mapping removes it on the backing alone.                            *)
(***************************************************************************)
EXTENDS MC

CapFillableIgnoresMappings == ~fm.dheld
=============================================================================
