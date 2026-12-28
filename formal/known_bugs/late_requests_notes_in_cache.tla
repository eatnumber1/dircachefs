\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE late_requests_notes_in_cache --------------------
(***************************************************************************)
(* A start that makes an empty cache drops the notes too.                  *)
(*                                                                         *)
(* Expected: RowsTrue is violated: a later start with a new cache knows of *)
(* none.                                                                   *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
