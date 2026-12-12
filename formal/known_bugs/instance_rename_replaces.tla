\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE instance_rename_replaces ----------------------
(***************************************************************************)
(* Known bug, not the code: a start that found no file at its device's     *)
(* name puts its own there with a rename that replaces, not                *)
(* RENAME_NOREPLACE. Expected: NamedToOwn is violated: A mounts on d2 and  *)
(* the helper unmounts it before A has put its file there; C mounts on d2; *)
(* both find no lock file and rename theirs into place, A last; A's        *)
(* shutdown removes the device's name, which is C's.                       *)
(***************************************************************************)
EXTENDS instance
=============================================================================
