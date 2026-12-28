\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE late_requests_found_recorded --------------------
(***************************************************************************)
(* What is found in a noted directory is recorded.                         *)
(*                                                                         *)
(* Expected: RowsTrue is violated: a create was killed in its second       *)
(* request, which sets the new file's attributes after the next run has    *)
(* found it.                                                               *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
