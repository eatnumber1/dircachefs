\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------- MODULE durability_durable_point_error_forgotten --------------
(***************************************************************************)
(* The code before row F1581: Connection::MakeDurable reported a failed    *)
(* fsync of the WAL once, and the next durable point fsynced again. Linux  *)
(* had reported the writeback error to the first fsync, so the second      *)
(* returned 0 and an FSYNC replied OK with commits a power loss can still  *)
(* take.                                                                   *)
(*                                                                         *)
(* Re-introduced by BugDurablePointErrorForgotten. Expected:               *)
(* FsyncedDurable is violated: a fill, a request whose FSYNC fails, then   *)
(* its FSYNC again, which replies OK with the fill still losable.          *)
(***************************************************************************)
EXTENDS durability
=============================================================================
