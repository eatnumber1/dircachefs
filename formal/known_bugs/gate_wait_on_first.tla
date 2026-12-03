\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE gate_wait_on_first -------------------------
(***************************************************************************)
(* Known bug: the gate from 2026-10-31 to 2026-11-01. A claim that did not *)
(* fit kept admission and what it took, and blocked in flock on the first *)
(* unit it found occupied (BugWaitOnFirst). Expected:                      *)
(* NoUnitIdleWhileClaimWaits is violated: in the cell of                   *)
(* MC_gate_wait_any.cfg, gate 3 waits on unit 0, which gate 1 holds, and   *)
(* gate 2 lets go of unit 1, which stands idle until gate 1 ends.          *)
(***************************************************************************)
EXTENDS MCgate
=============================================================================
