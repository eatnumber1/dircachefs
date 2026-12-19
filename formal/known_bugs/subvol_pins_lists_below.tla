\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE subvol_pins_lists_below ----------------------
(***************************************************************************)
(* Known bug: a mountpoint's listing and lookups read from the backing,   *)
(* as any directory's, so that the snapshots below a plain `.snapraid`    *)
(* are probed and handed out as stubs, and pinned.                        *)
(*                                                                         *)
(* Put back by BugListsBelow. Expected: NothingBelowPinned is violated: a *)
(* probe of name 1, below the mountpoint, records v1; a LOOKUP pins it.   *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
