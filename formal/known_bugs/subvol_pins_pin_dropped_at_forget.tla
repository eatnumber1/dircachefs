\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE subvol_pins_pin_dropped_at_forget -----------------
(***************************************************************************)
(* Not the code: the kernel's last FORGET of a stub's nodeid drops its    *)
(* pin, as the code did before F1549. The next LOOKUP then opens the root *)
(* again, which reads the subvolume's inodes from the disk where the host *)
(* evicted them: a stat of a stub wakes an idle disk.                     *)
(*                                                                         *)
(* Put in by BugPinDroppedAtForget. Expected: PinsKept is violated: a     *)
(* LOOKUP of name 1 pins v1; the kernel forgets it.                       *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
