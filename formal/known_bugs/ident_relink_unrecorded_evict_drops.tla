\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE ident_relink_unrecorded_evict_drops -----------------
(***************************************************************************)
(* The control for row F1632's last FORGET: a removed record whose object  *)
(* a LINK named again without recording it (RelinkUnrecorded) goes at the  *)
(* kernel's eviction of its nodeid with no row for it, as before the row's *)
(* fix (RecordNamedRemoved).                                               *)
(*                                                                         *)
(* Put in by "relink_unrecorded_evict_drops" in SubvolBugs. Expected:      *)
(* ServedWhileLive is violated: look a up (o1, nodeid 1); the client takes *)
(* its handle; unlink a (a removed record holds o1 for nodeid 1); link    *)
(* nodeid 1 to a, its record failing; the kernel evicts nodeid 1: o1 lives *)
(* at a, but its handle has no row to be answered from.                    *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
