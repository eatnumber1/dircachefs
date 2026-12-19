\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE subvol_pins_mountpoint_pinned -----------------
(***************************************************************************)
(* Known bug: a mountpoint (dcfs.mountpoints) handled as any stub: its  *)
(* LOOKUP, which the bind's path walk makes, pins its subvolume's root,   *)
(* so that a subvolume deleted there stays allocated until dcfs stops.  *)
(*                                                                         *)
(* Put back by BugMountpointPinned. Expected: MountpointsNeverPinned is         *)
(* violated: a probe of name 1 records v1; a LOOKUP of name 1 pins it.   *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
