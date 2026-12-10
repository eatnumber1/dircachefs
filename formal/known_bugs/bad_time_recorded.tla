\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE bad_time_recorded ----------------------
(***************************************************************************)
(* Not the code (F799): a fill records the attributes of a statx whose     *)
(* time is no time, as valid ones, though dcfs replies them raw and        *)
(* records none of them. Put in by overriding BadTimeRecorded with         *)
(* dcfs_base.tla's BadTimeIsRecorded from the configuration.               *)
(*                                                                         *)
(* Expected: NoBadTimeRow is violated: a getattr's statx reports a bad     *)
(* time and its fill commits the row with those attributes. (The cache     *)
(* never serves wrong by it: the value is the backing's own, which is why  *)
(* CacheNeverWrong cannot say it.)                                         *)
(***************************************************************************)
EXTENDS MC
=============================================================================
