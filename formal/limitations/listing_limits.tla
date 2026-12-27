\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE listing_limits ----------------------------
(***************************************************************************)
(* What a directory listed in parts does not keep yet (listing.tla).       *)
(* listing_reading_interrupted expects TLC's counterexample:               *)
(*                                                                         *)
(*  - ReaderEnds, with no assumption on the interrupts: each request's     *)
(*    fill is interrupted amid the reading of the names, records nothing,  *)
(*    and the next one begins again, so the reader never comes to its end. *)
(*    A program does that whose timer is shorter than the reading. The     *)
(*    backing filesystem keeps the place in the open directory and always  *)
(*    gets on. Row F3120 (reading in parts) is to make this hold; then the *)
(*    configuration becomes one of the model's own.                        *)
(***************************************************************************)
EXTENDS listing
=============================================================================
