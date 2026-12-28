\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kept_listing_change_keeps_part -------------------
(***************************************************************************)
(* Not the code: a change that succeeds drops no pages, as the kernel      *)
(* counts the directory's version up itself.                               *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: ReadingWhole is violated:   *)
(* one reading has a name kept; the name is removed; a second reading      *)
(* begins, and asks dcfs, as the listing is not whole; the first one ends  *)
(* it; the second goes on from the kept listing, whose version the kernel  *)
(* compares at offset 0 alone, and is given the name that was removed      *)
(* before it began.                                                        *)
(***************************************************************************)
EXTENDS kept_listing
=============================================================================
