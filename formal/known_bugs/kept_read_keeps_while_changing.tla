\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kept_read_keeps_while_changing -------------------
(***************************************************************************)
(* A reader keeps a transaction that began while the number was odd.       *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NotBeforeTold is violated:  *)
(* it began before the commit could be seen; another reader answers the    *)
(* new state; then the kept one answers the old, as the number is still    *)
(* that odd one.                                                           *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
