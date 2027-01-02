\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE sync_error_told_row_cleared ---------------------
(***************************************************************************)
(* Known bug (row F4257). The order ends once the error is noted in        *)
(* memory. A program's FSYNC is told it, and waits for the database. A     *)
(* sync point opens the file, is answered 0, and deletes the row. If dcfs  *)
(* is killed before the row is back, the next start knows nothing of the   *)
(* failure.                                                                *)
(***************************************************************************)
EXTENDS sync_error_told
=============================================================================
