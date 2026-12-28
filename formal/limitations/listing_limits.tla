\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE listing_limits ----------------------------
(***************************************************************************)
(* What a directory listed in parts does not keep yet (listing.tla).       *)
(* listing_reading_dropped expects TLC's counterexample:                   *)
(*                                                                         *)
(*  - ReaderEnds, with no assumption on the readings: each request is      *)
(*    interrupted amid the reading of the names, and the place it left is  *)
(*    dropped before the next one, so that begins again and the reader     *)
(*    never comes to its end. It takes a program interrupted at every      *)
(*    request, and each time other readings that wait and are together     *)
(*    larger than what dcfs keeps of them (docs/limitations.md). Each open *)
(*    directory's place would have to be kept for this to hold, and with it*)
(*    the names read, whatever memory they take.                           *)
(***************************************************************************)
EXTENDS listing
=============================================================================
