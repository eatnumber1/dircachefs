\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE subvol_pins_pin_kept_after_forget ------------------
(***************************************************************************)
(* Not the code: the kernel's last FORGET of a stub's nodeid leaves its   *)
(* pin open. Then the pins are bounded by the subvolumes dcfs ever        *)
(* reached in the run, not by the stubs the kernel holds, and the root    *)
(* of a subvolume deleted since stays allocated until dcfs exits.         *)
(*                                                                         *)
(* Put in by BugPinKeptAfterForget. Expected: PinsOnlyWhileHeld is        *)
(* violated: a LOOKUP of name 1 pins v1; the kernel forgets it.            *)
(***************************************************************************)
EXTENDS subvol_pins
=============================================================================
