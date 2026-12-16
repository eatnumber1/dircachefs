\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE subvol_pins_no_liveness_check --------------------
(***************************************************************************)
(* Known bug: the code before russ's "Check on each stat, accept residue" *)
(* (2026-12-15). A pinned root answered with no check that it lives, and  *)
(* a pin on a deleted subvolume's root still fstats                        *)
(* (kernel_facts_btrfs_subvol_test's B7), so dcfs went on serving the dead *)
(* root's attributes, where the backing says the name is gone, until a    *)
(* listing dropped its row or the kernel forgot the stub.                  *)
(*                                                                         *)
(* Put back by BugNoLivenessCheck. Expected: DeadNotServed is violated: a  *)
(* probe and a LOOKUP of name 1 pin v1; the host deletes it; a GETATTR of  *)
(* v1 replies from the pin.                                                *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
