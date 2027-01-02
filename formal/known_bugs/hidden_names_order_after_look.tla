\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE hidden_names_order_after_look --------------------
(***************************************************************************)
(* Known bug (row F4184). The order begins after the last RELEASE has      *)
(* looked whether its file has a name. It has, so no hidden name is to be  *)
(* removed; a RENAME takes it meanwhile, finds the file open and leaves    *)
(* the hidden name to that RELEASE.                                        *)
(***************************************************************************)
EXTENDS hidden_names_order
=============================================================================
