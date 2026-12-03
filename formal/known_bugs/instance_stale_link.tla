\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE instance_stale_link -------------------------
(***************************************************************************)
(* Known bug: step 26.46 before its owner check. A    *)
(* killed daemon leaves its link /run/dcfs/<major>_<minor>.cache; if a     *)
(* daemon of the same cache database starts at another mount point before  *)
(* the dead mount is unmounted, the helper opens the database through the  *)
(* stale link and waits for the new daemon, which this unmount did not     *)
(* stop. BugStaleLink with HandStart TRUE puts it back. Expected:          *)
(* WaitsOnlyOnOwn is violated. The story and the fix (Probe, then          *)
(* Identify): formal/README.md, "instance_stale_link".                     *)
(***************************************************************************)
EXTENDS instance
=============================================================================
