\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE writeback_clock_young ------------------------
(***************************************************************************)
(* Not the plan: a point covers every row the expiry has passed for,       *)
(* though the flusher that writes it wakes only within a period after.     *)
(* Expected: NotSooner is violated: a second change a little more than the *)
(* expiry younger than the point. (Put in by OldEnough <- ExpiryAlone.)    *)
(***************************************************************************)
EXTENDS writeback_clock

ExpiryAlone == expiry
=============================================================================
