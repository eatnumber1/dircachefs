\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE adopted_populate_cap_recorded -------------------
(***************************************************************************)
(* Not the code since review D1 of F1555: the lookup that records F's row *)
(* (RecordChild's RecordXattrs) records its security.capability while a   *)
(* dead mount's writable open of F is adopted; a write through that open  *)
(* removes it on the backing alone, and the record goes stale.            *)
(*                                                                         *)
(* Put in by ChildCap <- ChildCapUngated. Expected: CacheNeverWrong        *)
(* (CapOK) is violated: a writable open of F; the stop; the start adopts   *)
(* it; a lookup of F records the capability; a write through the dead     *)
(* mount.                                                                  *)
(***************************************************************************)
EXTENDS MC

ChildCapUngated(r, childOk) ==
    IF ~CapModelled \/ ~childOk THEN dbCur.fCap
    ELSE IF r.rdCap THEN "present" ELSE "absent"
=============================================================================
