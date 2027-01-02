\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE request_orders_hidden_before_exec ------------------
(***************************************************************************)
(* Known bug. The last RELEASE of a file takes the order of hidden names   *)
(* before the order of its execs. An open for writing has the latter, and  *)
(* stats the file (CountWriter), which waits for the former.               *)
(***************************************************************************)
EXTENDS request_orders
=============================================================================
