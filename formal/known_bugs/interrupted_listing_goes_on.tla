\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE interrupted_listing_goes_on --------------------
(***************************************************************************)
(* Not a historical bug (row F3068): a listing that has an entry probes    *)
(* its next names all the same after its interrupt: the signal ended       *)
(* nothing.                                                                *)
(*                                                                         *)
(* Put in by overriding Sees from the configuration.                       *)
(* Expected: InterruptBound is violated: a readdir takes the names' read   *)
(* and the probe of each name after its interrupt.                         *)
(***************************************************************************)
EXTENDS MC

ListingGoesOn(r) == FALSE
=============================================================================
