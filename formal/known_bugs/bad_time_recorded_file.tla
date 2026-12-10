\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE bad_time_recorded_file --------------------
(***************************************************************************)
(* Not the code (F799): bad_time_recorded for the file F. Its refresh and  *)
(* held fill record the attributes of a statx whose time is no time, as   *)
(* valid ones. Put in by overriding BadTimeRecorded with dcfs_base.tla's   *)
(* BadTimeIsRecorded from the configuration; only F's requests run, so    *)
(* only F's fills can record one.                                          *)
(*                                                                         *)
(* Expected: NoBadTimeRow is violated, by F's row (fattrBad): an fgetattr  *)
(* or a release's held fill reads a bad time and commits it.               *)
(***************************************************************************)
EXTENDS MC
=============================================================================
