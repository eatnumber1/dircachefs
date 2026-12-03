\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE MCforemanJournal --------------------------
EXTENDS ForemanTrace, ForemanJournal
(***************************************************************************)
(* Replays the journal of one real tools/agents/foreman.py run (the        *)
(* module ForemanJournal, which //formal:foreman_journals generates from   *)
(* the journal.jsonl a foreman_test run wrote). A journal is one run's, so *)
(* the model has one run on one lane. README-foreman.md, "Trace validation *)
(* and missing production events", says what foreman records.             *)
(***************************************************************************)
TraceLanes == [r \in 1..1 |-> 1]
=============================================================================
