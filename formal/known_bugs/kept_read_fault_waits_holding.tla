\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE kept_read_fault_waits_holding --------------------
(***************************************************************************)
(* A reader waits for the writer with its own mutex held.                  *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: WriterEnds is violated: the *)
(* writer waits for the reader's mutex, and the reader for the writer.     *)
(***************************************************************************)
EXTENDS kept_read
=============================================================================
