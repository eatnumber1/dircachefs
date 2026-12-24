\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE writeback_holder_unknown -----------------------
(***************************************************************************)
(* Not the plan: a new object's row goes with any directory's fsync if the *)
(* cache knows of no directory that holds it. A start after a crash        *)
(* forgets the names of the directories the run had changed, but not the   *)
(* row.                                                                    *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a create in D, a crash, a     *)
(* start that leaves D's names unknown, and E's fsync. (Put in by          *)
(* KnownToHold <- AnyIfUnknown.)                                           *)
(***************************************************************************)
EXTENDS writeback

AnyIfUnknown(d) == d \in Holders \/ Holders = {}
=============================================================================
