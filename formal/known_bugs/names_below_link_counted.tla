\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE names_below_link_counted ----------------------
(***************************************************************************)
(* After a LINK below that could not read the file its number of links is  *)
(* one more, though others may link it there: once dcfs has removed its    *)
(* link it looks as if none were below.                                    *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: OnlyOutsideRecorded is violated. *)
(***************************************************************************)
EXTENDS names_below
=============================================================================
