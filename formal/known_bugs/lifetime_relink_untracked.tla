\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE lifetime_relink_untracked ----------------------
(***************************************************************************)
(* The code on main (row F3004): the row a relink of a removed object      *)
(* gives back, at LinkRemoved or at a later resolve of the name after its  *)
(* record failed, has no written_ entry, though the object was written in  *)
(* this run (its O_TMPFILE open).                                          *)
(*                                                                         *)
(* Put in by RelinkWr <- the entry as it was. Expected:                    *)
(* WrittenUntilLastForget is violated: a tmpfile (written), its release    *)
(* (retired: the removed record answers, written_ let go), the relink: a   *)
(* written object with its row and no written_ entry while the kernel      *)
(* still holds it, so nothing reconciles a mapping's stores at the last    *)
(* FORGET.                                                                 *)
(***************************************************************************)
EXTENDS MClifetime

EntryAsItWas(s) == {s.wr}
=============================================================================
