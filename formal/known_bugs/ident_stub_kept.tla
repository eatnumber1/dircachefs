\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE ident_stub_kept ---------------------------
(***************************************************************************)
(* Not today's code: a guard against a fix that kept a stub's birth time   *)
(* when the probe gives none, which keeps the birth time of another        *)
(* filesystem once another is mounted at the name.                         *)
(*                                                                         *)
(* Put in by BtimeBugs = {"stub_keep"}, on MC_ident_stubs_btime_drop.cfg   *)
(* (row F332, case C5c; docs/plan/notes/btime-design-2026-11-02.md section *)
(* 5). Expected: Invariant StubBtimeIsItsBoundarys is violated.            *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
