\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE instance_sends_early ------------------------
(***************************************************************************)
(* Known bug, not the code: a start sends its mount to its wrapper, and    *)
(* keeps no descriptor of it, before its lock file is at the device's      *)
(* name. Expected: NamedToOwn is violated: A's mount takes a device number *)
(* and goes (its attach fails, or it is attached and unmounted) before A   *)
(* has put its lock file at the name; C's mount gets the same number; both *)
(* put their files at the one name, and C serves without its own there. No *)
(* recheck of the name is in the code to stop it: what does is that a      *)
(* start holds its mount until its lock file is in place.                  *)
(***************************************************************************)
EXTENDS instance
=============================================================================
