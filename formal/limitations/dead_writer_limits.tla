\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE dead_writer_limits --------------------------
(***************************************************************************)
(* What F1555's adoption of a dead mount's writable opens does not deliver *)
(* (README "Limitations", docs/design.md "Access times"):                  *)
(*                                                                         *)
(*  - dead_writers_no_fusectl: without fusectl at /sys/fs/fuse/connections *)
(*    the start does not look for the writable opens a dead mount of an    *)
(*    earlier run still holds (russ, 2026-12-16, row F1561: "If fusectl is *)
(*    not mounted, skip the scan and document the risk"), and logs a       *)
(*    WARNING. Such a writer's writes after the start are then unseen: a   *)
(*    getattr records F's attributes, and the dead mount's next write      *)
(*    makes them stale (AdoptStep <- AdoptNothing, as F1555's first version    *)
(*    was everywhere). CacheNeverWrong is violated: a writable open of F;  *)
(*    the stop; the start; a getattr; a write through the dead mount.      *)
(***************************************************************************)
EXTENDS MC
=============================================================================
