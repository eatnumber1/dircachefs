\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE fill_ends_part_as_all --------------------
(***************************************************************************)
(* The listing of a directory whose population ended early replied as the  *)
(* whole: the known names, and then the end. Put in by overriding          *)
(* KnownPart with ListRes from the configuration.                          *)
(*                                                                         *)
(* Expected: ReplyObservable is violated: a and b exist; a readdir's       *)
(* population ends after a, and it replies that a is all there is.         *)
(***************************************************************************)
EXTENDS MC
=============================================================================
