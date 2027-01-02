\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE hidden_names_order_after_reading ------------------
(***************************************************************************)
(* Known bug (row F4184), with no RENAME. The order begins after the last  *)
(* RELEASE has read which hidden names its file has: an RMDIR moves the    *)
(* name meanwhile, and the RELEASE removes the old name alone.             *)
(***************************************************************************)
EXTENDS hidden_names_order
=============================================================================
