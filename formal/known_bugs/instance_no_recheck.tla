\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE instance_no_recheck -------------------------
(***************************************************************************)
(* Known bug, not the code: a start granted the lock of the file it found  *)
(* at the device's name renames its own over the name without checking     *)
(* that the file there is still the one it locked. Another start of the    *)
(* device number, waiting on the same file, may have replaced it.          *)
(* Expected: NamedToOwn is violated: A and C, both mounted on d1 (A's      *)
(* mount unmounted before it published), open Z's lock file; A locks it    *)
(* and puts its own there; C, granted Z's lock after, replaces A's; A,     *)
(* whose mount is gone, removes the device's name as it shuts down: C      *)
(* serves with none.                                                       *)
(***************************************************************************)
EXTENDS instance
=============================================================================
