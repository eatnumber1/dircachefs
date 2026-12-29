\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE listed_for_known -------------------------
(***************************************************************************)
(* A request that needs an object takes a listed name for a known one, as a *)
(* plain listing does. Put in by overriding Unprobed with dcfs_base.tla's  *)
(* UnprobedIfUnknown from the configuration.                               *)
(*                                                                         *)
(* Expected: ServedFromCacheIsCurrent is violated: a exists; a readdir     *)
(* lists the directory; a lookup of a is answered from its row, which says *)
(* nothing of the object.                                                  *)
(***************************************************************************)
EXTENDS MC
=============================================================================
