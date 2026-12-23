\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE forget_trusts_store_fields ---------------------
(***************************************************************************)
(* Not the code: the kernel's last FORGET of a written F whose row a sync  *)
(* point cleared since its last writable release trusts fields that read   *)
(* as they did then, and fills with no mark, though F's capability is not  *)
(* recorded absent (row F3014, the code before its review).                *)
(*                                                                         *)
(* Put in by ForgetMarks <- TrustsTheFields. Expected: CrashSafe is        *)
(* violated: F opened for writing and mapped, its last writable release    *)
(* (the capability present), a sync point clears its row, a MADV_REMOVE    *)
(* over a hole in the tick of the release's statx removes the capability   *)
(* and moves nothing the statx has (HiddenPunch), the FORGET marks         *)
(* nothing, and a getxattr records the capability absent: a power loss     *)
(* undoes the punch.                                                       *)
(***************************************************************************)
EXTENDS MC

TrustsTheFields == ~FHides
=============================================================================
