\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE full_cache_two_at_once ------------------------
(***************************************************************************)
(* Known bug (row F4256).                                                  *)
(* An open that cannot be recorded overlaps the making of the mark: the    *)
(* code of today, once two requests run at once.                           *)
(***************************************************************************)
EXTENDS full_cache_two
=============================================================================
