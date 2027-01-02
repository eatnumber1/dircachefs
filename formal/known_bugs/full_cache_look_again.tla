\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE full_cache_look_again ------------------------
(***************************************************************************)
(* Known bug (row F4256).                                                  *)
(* The open notes its file before it removes the mark, and the maker looks *)
(* for such files right before it makes one. The open may come in between. *)
(***************************************************************************)
EXTENDS full_cache_two
=============================================================================
