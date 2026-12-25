\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE kcache_unread_lookup_timeout --------------------
(***************************************************************************)
(* Not historical: a LOOKUP of a directory whose attributes dcfs does not *)
(* know and cannot read (row F3103) answered from the row with the usual  *)
(* attribute timeout, not zero. The kernel then serves the old attributes *)
(* with no request, the mode a permission check goes by included.         *)
(*                                                                        *)
(* Put in by Fixes without "unread_zero_timeout" (every other fix on),    *)
(* with Gaps = {"setattr_error", "unread_lookup"}. Expected:              *)
(* KernelServesCurrent is violated: lookup, create, a setattr that fails  *)
(* after changing the object (its record is unknown), the lookup.         *)
(***************************************************************************)
EXTENDS kcache
=============================================================================
