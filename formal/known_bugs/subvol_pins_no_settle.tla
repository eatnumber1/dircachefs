\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE subvol_pins_no_settle ------------------------
(***************************************************************************)
(* Not the code: a reply that pinned a stub's root but handed the kernel   *)
(* no lookup keeps the pin (DirCacheFS::SettlePin missing from ReplyEntry, *)
(* Readdirplus and Getattr). A LOOKUP reply the kernel no longer waited    *)
(* for, or a GETATTR of a nodeid it holds no counted lookup of, then       *)
(* leaves a pin no FORGET will ever drop.                                  *)
(*                                                                         *)
(* Put in by BugNoSettle. Expected: PinsOnlyWhileHeld is violated: a probe *)
(* of name 1; a LOOKUP of it whose reply does not reach the kernel pins    *)
(* v1 with no lookup held.                                                 *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
