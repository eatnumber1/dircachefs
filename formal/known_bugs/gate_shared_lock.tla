\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE gate_shared_lock --------------------------
(***************************************************************************)
(* Known bug, not the code: units locked with LOCK_SH, not LOCK_EX         *)
(* (BugSharedLock). flock(2) lets shared locks coexist. Expected:          *)
(* UnitsExclusive is violated: two gates hold one unit.                    *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
