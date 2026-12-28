\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE kept_listing_change_drops_at_once ------------------
(***************************************************************************)
(* Not the code: a change that succeeds drops the directory's pages        *)
(* itself, though a reading is amid the listing.                           *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NotStranded is violated: a  *)
(* reading has ".." kept; a name is made, and the page goes; the kernel    *)
(* adds nothing more to the listing, which is never whole.                 *)
(***************************************************************************)
EXTENDS kept_listing
=============================================================================
