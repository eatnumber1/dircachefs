\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE kept_listing_ends_for_all ----------------------
(***************************************************************************)
(* Not the code: once dcfs has told the reading that began a listing that  *)
(* nothing follows, it takes the listing for whole, though others have the *)
(* directory open.                                                         *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: ReadingWhole is violated:   *)
(* the kernel finds a page of a whole listing missing and throws it away;  *)
(* an old reply for offset 0 begins the next; the reading that dcfs takes  *)
(* for its beginner is told the end; a name is removed, which dcfs does    *)
(* not note; the reader of the old reply ends the listing, and a reading   *)
(* that began after the removal is given the name.                         *)
(***************************************************************************)
EXTENDS kept_listing
=============================================================================
