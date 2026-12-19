\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE ident_relink_unrecorded_new_row -------------------
(***************************************************************************)
(* The control for row F1632: a resolve that finds an object a removed     *)
(* record holds makes it a new row and nodeid (UpsertInode matched only    *)
(* the database's rows), as before the row's fix. A LINK of the removed    *)
(* object whose record failed after the linkat (RelinkUnrecorded) leaves  *)
(* the name to it and its nodeid with no row; the lookup of the name then *)
(* hands out a second nodeid for it.                                       *)
(*                                                                         *)
(* Put in by "relink_unrecorded_new_row" in SubvolBugs. Expected:          *)
(* OneObjectOneNodeid is violated: look a up (o1, nodeid 1); unlink a (a   *)
(* removed record holds o1 for nodeid 1); link nodeid 1 to a, its record  *)
(* failing; look a up: a new row, nodeid 2, for o1.                        *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
