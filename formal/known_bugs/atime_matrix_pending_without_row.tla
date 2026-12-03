\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE atime_matrix_pending_without_row ------------------
(***************************************************************************)
(* Not the code (step 25.28g): a "dcfs" writer that records the access's   *)
(* atime only as the pending one, leaving the row's atime as it was.       *)
(*                                                                         *)
(* Put in by RecordsRow <- Off, "dcfs-direct" at normal durability under   *)
(* strictatime on ext4. Expected: CleanNotBehind is violated: the sync     *)
(* point applies the pending atime, and the clean row is behind the        *)
(* backing.                                                                *)
(***************************************************************************)
EXTENDS atime_matrix

Off == FALSE
=============================================================================
