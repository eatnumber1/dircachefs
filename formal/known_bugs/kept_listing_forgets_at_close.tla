\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kept_listing_forgets_at_close --------------------
(***************************************************************************)
(* Not the code: dcfs forgets what it knows of a directory's listing when  *)
(* nobody has the directory open any more, and begins as at a mount.       *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: ReadingWhole is violated:   *)
(* a reading has a name kept; the name is removed; the reader closes the   *)
(* directory, and dcfs forgets that it changed; two others open it, one    *)
(* ends the listing, and the other is given the name.                      *)
(***************************************************************************)
EXTENDS kept_listing
=============================================================================
