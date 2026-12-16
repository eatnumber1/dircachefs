\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE subvol_pins_pin_without_row --------------------
(***************************************************************************)
(* Not the code: a stub's pin answers whether or not the subvolume still  *)
(* has a row. A pin on a deleted subvolume's root still fstats            *)
(* (kernel_facts_btrfs_subvol_test's B7), so once a listing has found the *)
(* subvolume gone and dropped its row, dcfs would go on serving it to the *)
(* kernel's references, which should get ESTALE.                           *)
(*                                                                         *)
(* Put in by BugPinWithoutRow. Expected: UnlistedNotServed is violated: a  *)
(* probe and a LOOKUP of name 1 pin v1; the host deletes it; a probe of   *)
(* name 1 drops its row; a GETATTR of v1 replies from the pin.            *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
