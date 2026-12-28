\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE kept_listing_error_keeps ----------------------
(***************************************************************************)
(* A change of a directory that happened and that dcfs answers with an     *)
(* error drops the kernel's attributes of the directory alone, as until    *)
(* row F3259, and not its pages.                                           *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: KeptListingCurrent is       *)
(* violated: a listing is kept; a name is made in the same tick of the     *)
(* clock as the change before, and the request fails; the kernel serves    *)
(* the listing without the name.                                           *)
(***************************************************************************)
EXTENDS kept_listing
=============================================================================
