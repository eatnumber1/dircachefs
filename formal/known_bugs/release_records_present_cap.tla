\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE release_records_present_cap ---------------------
(***************************************************************************)
(* Not the code: the last release of a written file records the            *)
(* security.capability it read whatever it found, present included (row    *)
(* F3014: ReleaseCap without the absent-only rule).                        *)
(*                                                                         *)
(* Put in by ReleaseCap <- ReleaseCapRecordsPresent. Expected:             *)
(* CacheNeverWrong is violated: F, with the capability, opened for writing *)
(* and mapped, released, its last release records the capability present, *)
(* and a MADV_REMOVE through the mapping removes it on the backing alone.  *)
(***************************************************************************)
EXTENDS MC

ReleaseCapRecordsPresent(r) ==
    IF CapModelled /\ ~fm.dheld /\ CanFillF(r.fsnap)
    THEN {IF r.rdCap THEN "present" ELSE "absent"}
    ELSE {dbCur.fCap}
=============================================================================
