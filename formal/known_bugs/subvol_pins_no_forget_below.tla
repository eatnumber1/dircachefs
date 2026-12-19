\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE subvol_pins_no_forget_below --------------------
(***************************************************************************)
(* Known bug: the start with dcfs.mountpoints keeps the rows a cache      *)
(* built before the option holds below a mountpoint (no ForgetBelow), so  *)
(* that an NFS handle of a snapshot's stub there, decoded by its nodeid,  *)
(* is answered from its row and pins the snapshot.                        *)
(*                                                                         *)
(* Put back by BugNoForgetBelow. Expected: NothingBelowPinned is          *)
(* violated: the start; a decode of the stub at name 1 pins v1.           *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
