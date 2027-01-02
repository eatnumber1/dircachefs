\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_unmade_unmarked ---------------------
(***************************************************************************)
(* The code before row F4253: a row made by the name that a failed create  *)
(* left is marked only while its directory is, on a filesystem where a     *)
(* name made durable does not bring its object.                            *)
(*                                                                         *)
(* Expected: CrashSafe is violated: a create whose phase 3 fails, the      *)
(* directory's fsync, and a lookup: a power loss would leave the cache     *)
(* saying what the disk does not have. (Put in by MarksUnmade <- Off.)     *)
(***************************************************************************)
EXTENDS writeback
=============================================================================
