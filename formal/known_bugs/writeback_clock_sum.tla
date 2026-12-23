\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE writeback_clock_sum -------------------------
(***************************************************************************)
(* The timer's wait as first designed (2026-12-23), the kernel's expiry, a *)
(* flusher's period, the backing's commit interval and a margin, on xfs:   *)
(* 70 s, for a point that sends a cache flush whatever is left. Expected:  *)
(* NeverWakes is violated: a high-water write and its commit right after   *)
(* the change, the disk asleep 60 s later, and the point at 70 s.          *)
(***************************************************************************)
EXTENDS writeback_clock
=============================================================================
