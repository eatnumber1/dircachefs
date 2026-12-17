\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE adopted_phase3_cap_recorded --------------------
(***************************************************************************)
(* Not the code since review D1 of F1555: a setxattr of F's               *)
(* security.capability through dcfs records it in phase 3                  *)
(* (RecordPhase3Xattr) while a dead mount's writable open of F is adopted; *)
(* a write through that open removes it on the backing alone, and the     *)
(* record goes stale.                                                      *)
(*                                                                         *)
(* Put in by Phase3Cap <- Phase3CapUngated. Expected: CacheNeverWrong      *)
(* (CapOK) is violated: a writable open of F; the stop; the start adopts   *)
(* it; a setxattr of the capability records it; a write through the dead  *)
(* mount.                                                                  *)
(***************************************************************************)
EXTENDS MC

Phase3CapUngated(r) ==
    IF ~r.capf \/ ~CapModelled THEN dbCur.fCap
    ELSE IF r.rdCap THEN "present" ELSE "absent"
=============================================================================
