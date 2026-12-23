\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE reader_release_records_absent_cap ------------------
(***************************************************************************)
(* Not the code: a reader's last release of a written file, which only a   *)
(* mapping may still write, records F's security.capability absent if it   *)
(* read it absent.                                                         *)
(*                                                                         *)
(* Put in by ReleaseCap <- ReleaseCapWhileMapped. Expected: CrashSafe is   *)
(* violated: F opened for writing and mapped, its last writable release    *)
(* (the capability present), a sync point clears its row, a MADV_REMOVE    *)
(* through the mapping removes the capability in memory only, and a        *)
(* reader's last release records it absent, with an access time's row,     *)
(* whose recovery forgets no capability. After the munmap the last FORGET  *)
(* finds F as that release read it, with no capability: no mark. A power   *)
(* loss brings it back on the backing.                                     *)
(***************************************************************************)
EXTENDS MC

ReleaseCapWhileMapped(r) ==
    IF CapModelled /\ ~fm.dheld /\ CanFillF(r.fsnap) /\ ~r.rdCap
    THEN {"absent", dbCur.fCap}
    ELSE {dbCur.fCap}
=============================================================================
