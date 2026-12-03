\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE MCforemanTrace ---------------------------
EXTENDS ForemanTrace
(***************************************************************************)
(* Three runs witness completion, a stop during registration, and refusal.*)
(* These are synthetic events, NOT reconstructed from Python output.      *)
(***************************************************************************)
TraceLanes == [r \in 1..3 |-> r]
Lifecycle == <<
    <<"admit", 1, "", "">>,
    <<"reserve", 1, "worker", "">>, <<"spawn", 1, "worker", "">>,
    <<"limit", 1, "reading", 2>>, <<"reset", 0, "", "">>,
    <<"reset", 0, "", "">>, <<"resume", 1, "", "">>,
    <<"exit", 1, "worker", "">>,
    <<"reserve", 1, "reviewer", "">>, <<"spawn", 1, "reviewer", "">>,
    <<"exit", 1, "reviewer", "">>, <<"escalate", 1, "", "">>,
    <<"complete", 1, "", "">>, <<"merge", 1, "", "">>,
    <<"clerk", 1, "landed", "">>, <<"release", 1, "", "">>,
    <<"admit", 2, "", "">>,
    <<"reserve", 2, "worker", "">>, <<"crash", 0, "", "">>,
    <<"standDown", 0, "", "">>, <<"honor", 2, "", "">>,
    <<"spawn", 2, "worker", "">>, <<"signal", 2, "worker", "">>,
    <<"exit", 2, "worker", "">>, <<"stopped", 2, "", "">>,
    <<"report", 2, "", "">>, <<"release", 2, "", "">>,
    <<"restart", 0, "", "">>, <<"refuse", 3, "", "">>,
    <<"wakeable", 0, "", "">>,
    <<"wait", 0, "", "Main">>, <<"wait", 0, "", "Launcher">>,
    <<"deliver", 1, "ready", "Main">>,
    <<"deliver", 1, "escalation", "Main">>,
    <<"deliver", 1, "complete", "Launcher">>,
    <<"deliver", 1, "finished", "Main">>,
    <<"deliver", 2, "ready", "Main">>,
    <<"deliver", 2, "step-report", "Main">>,
    <<"deliver", 2, "finished", "Main">>
>>
WrongId == <<
    <<"admit", 1, "", "">>, <<"admit", 2, "", "">>,
    <<"reserve", 2, "worker", "">>, <<"spawn", 2, "worker", "">>,
    <<"stop", 1, "", "">>, <<"signal", 2, "worker", "">>
>>
ErrorReset == <<
    <<"admit", 1, "", "">>, <<"reserve", 1, "worker", "">>,
    <<"spawn", 1, "worker", "">>, <<"limit", 1, "error", 1>>,
    <<"reset", 0, "", "">>, <<"resume", 1, "", "">>
>>
EarlyResume == <<
    <<"admit", 1, "", "">>, <<"reserve", 1, "worker", "">>,
    <<"spawn", 1, "worker", "">>, <<"limit", 1, "error", 1>>,
    <<"resume", 1, "", "">>
>>
(***************************************************************************)
(* S2a (2026-11-03): foreman A holds its run and B, a third party, starts *)
(* it. ThirdPartyStart delivers the completion to A, the owner; in        *)
(* LauncherHears B hears it, as foreman.py woke the launcher, and the     *)
(* model rejects it. Both need TwoForemen.                                 *)
(***************************************************************************)
TwoForemen == {"A", "B"}
ThirdPartyStart == <<
    <<"hold", 1, "", "">>, <<"start", 1, "", "B">>,
    <<"reserve", 1, "worker", "">>, <<"spawn", 1, "worker", "">>,
    <<"exit", 1, "worker", "">>,
    <<"reserve", 1, "reviewer", "">>, <<"spawn", 1, "reviewer", "">>,
    <<"exit", 1, "reviewer", "">>, <<"complete", 1, "", "">>,
    <<"wakeable", 0, "", "">>,
    <<"wait", 0, "", "Main">>, <<"wait", 0, "", "A">>,
    <<"deliver", 1, "ready", "Main">>,
    <<"deliver", 1, "complete", "A">>,
    <<"deliver", 1, "finished", "Main">>
>>
LauncherHears ==
    [ThirdPartyStart EXCEPT ![14] = <<"deliver", 1, "complete", "B">>]
=============================================================================
