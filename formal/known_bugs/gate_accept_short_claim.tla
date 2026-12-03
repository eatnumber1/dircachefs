\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE gate_accept_short_claim -----------------------
(***************************************************************************)
(* Known bug, not the code: a scan that did not reach the weight starts    *)
(* the client with what it has (BugAcceptShortClaim), the `len(held) !=    *)
(* units` check gone. Expected: ClaimIsWhole is violated.                  *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
