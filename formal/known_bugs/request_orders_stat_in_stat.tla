\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE request_orders_stat_in_stat ---------------------
(***************************************************************************)
(* Known bug. A stat asks again for the order that it shares already. A    *)
(* RENAME that came in between waits for the first share to end, and the   *)
(* second waits behind the RENAME.                                         *)
(***************************************************************************)
EXTENDS request_orders
=============================================================================
