\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE gone_rows_covered_ignored ---------------------
(***************************************************************************)
(* Not the code: rule 3 takes the tree for known whole though a directory  *)
(* of dcfs.mountpoints is never listed.                                    *)
(*                                                                         *)
(* Put in by the bug's name in Bugs. Expected: NoLiveRowGoes is violated: f*)
(* has links in A and in B, which is covered; the one in A is removed;     *)
(* crash; A is listed, no name holds f, and its row goes, though B names   *)
(* it.                                                                     *)
(***************************************************************************)
EXTENDS gone_rows
=============================================================================
