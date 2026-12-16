\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE subvol_pins_no_sweep ----------------------
(***************************************************************************)
(* Not the code: nothing drops the pin of a deleted subvolume whose row   *)
(* is gone. A relisting (or the cascade of its parent's inode row) drops  *)
(* the row after the kernel forgot the nodeid, so no request names the    *)
(* stub again; the pin holds the deleted subvolume's space, and the        *)
(* descriptors grow without bound (snapper's .snapshots/N/snapshot).      *)
(*                                                                         *)
(* Put in by BugNoSweep. Expected: DeadUnlistedPinDropped is violated: a  *)
(* LOOKUP of name 1 pins v1; the kernel forgets it; the host deletes it;  *)
(* a probe drops the row; the pin stays for ever.                         *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
