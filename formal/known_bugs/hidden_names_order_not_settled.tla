\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE hidden_names_order_not_settled -------------------
(***************************************************************************)
(* Known bug (row F4184). A RENAME was refused and could not give the old  *)
(* file its name back, and a program closes that file. The RELEASE does    *)
(* not give the name back first, and removes the hidden name, the only one *)
(* that the file has: the file is lost.                                    *)
(***************************************************************************)
EXTENDS hidden_names_order
=============================================================================
