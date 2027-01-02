\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE request_orders_hidden_before_error -----------------
(***************************************************************************)
(* Known bug. The last RELEASE of a file takes the order of hidden names   *)
(* before the order of its write error. A sync point has the latter, and   *)
(* its open of the file stats it, which waits for the former.              *)
(***************************************************************************)
EXTENDS request_orders
=============================================================================
