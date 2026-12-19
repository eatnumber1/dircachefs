\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE subvol_pins_mountpoint_served -----------------
(***************************************************************************)
(* Known bug: a mountpoint (dcfs.mountpoints) never pinned, but its    *)
(* GETATTR answered with the subvolume's attributes from its row, not   *)
(* dcfs's empty directory: writes inside the                            *)
(* subvolume never pass through dcfs, so the reply is stale.            *)
(*                                                                         *)
(* Put back by BugMountpointServed. Expected: AttrsLive is violated: a      *)
(* probe and LOOKUP of name 1; a write inside v1; a GETATTR of v1.       *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
