\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE hidden_names_order_taken_undone -------------------
(***************************************************************************)
(* Known bug (row F4258). With no order another change gives back the name *)
(* that a RENAME has taken, over the new file, which is lost.              *)
(***************************************************************************)
EXTENDS hidden_names_order
=============================================================================
