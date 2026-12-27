\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE interrupted_listing_goes_on --------------------
(***************************************************************************)
(* Not a historical bug (row F3068): a listing whose reading of the names is *)
(* interrupted does not reply with the names it has, but asks for the      *)
(* listing again, as one without an interrupt does when its population was *)
(* not recorded. The reading goes on, a part at a time, to its end: the    *)
(* signal ended nothing.                                                   *)
(*                                                                         *)
(* Put in by overriding WaitingListing from the configuration.             *)
(* Expected: InterruptBound is violated: a readdir's reads after its       *)
(* interrupt have no bound.                                                *)
(***************************************************************************)
EXTENDS MC

\* As before its first population.
NoListingWaits == 0
=============================================================================
