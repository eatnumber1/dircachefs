\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE instance_release_old_early ---------------------
(***************************************************************************)
(* Known bug, not the code: a start lets go of the lock on the file it     *)
(* found at its device's name before it has put its own there. Two starts  *)
(* of one device number then both replace the file. Expected: NamedToOwn   *)
(* is violated: A mounts on d1, where Z's lock file is; the helper         *)
(* unmounts it before A has put its file there; C mounts on d1; A locks    *)
(* Z's lock file, finds it at the name and lets go; C does the same; both  *)
(* rename their own over it, A last, and A, whose mount is gone, removes   *)
(* the device's name as it shuts down: C serves with none.                 *)
(***************************************************************************)
EXTENDS instance
=============================================================================
