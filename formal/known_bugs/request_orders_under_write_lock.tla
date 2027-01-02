\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE request_orders_under_write_lock -------------------
(***************************************************************************)
(* Known bug. An open that cannot be recorded asks for the order of the    *)
(* mark with the write lock held. Who makes the mark has that order, and   *)
(* waits for the write lock.                                               *)
(***************************************************************************)
EXTENDS request_orders
=============================================================================
