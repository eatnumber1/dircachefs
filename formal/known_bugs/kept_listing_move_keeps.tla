\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE kept_listing_move_keeps -----------------------
(***************************************************************************)
(* Not the code: a move of a directory to another parent does not drop its *)
(* listing, whose ".." has the parent's inode number.                      *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: KeptListingCurrent is       *)
(* violated: a listing is kept; the directory moves, which changes neither *)
(* its mtime nor the kernel's version of it; the kernel serves the old     *)
(* "..".                                                                   *)
(***************************************************************************)
EXTENDS kept_listing
=============================================================================
