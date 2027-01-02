\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE hidden_names_order_name_stranded ------------------
(***************************************************************************)
(* Known bug (row F4184). With no order an RMDIR goes on to move a hidden  *)
(* name that a RELEASE has removed. It takes that for a move that was      *)
(* done, and dcfs knows a name that is not there.                          *)
(***************************************************************************)
EXTENDS hidden_names_order
=============================================================================
