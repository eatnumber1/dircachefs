\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE ForemanTrace ----------------------------
(***************************************************************************)
(* Normalized-event trace contract. Unlike GateTrace, existing run files do*)
(* not supply these events: see README-foreman.md. No hidden Next steps are*)
(* allowed between events. This checks fixtures, not production telemetry. *)
(* Events: <<action, run, role-or-notice, recipient>>; unused fields are "".*)
(* A start's fourth field is the foreman that starts the held run.        *)
(* Journals name the completion's recipient "Launcher": no journal records *)
(* a hold or a start, so a journal's launcher is the owner, foreman A.     *)
(***************************************************************************)
EXTENDS foreman, Sequences
CONSTANT Events
VARIABLE l
traceVars == <<x, l>>
TraceInit == Init /\ l = 1
             /\ \A lane \in Lanes : ~x.private[lane] /\ ~x.dirty[lane]
E == Events[l]
Named(name) == IF name = "Launcher" THEN "A" ELSE name
Action ==
    CASE E[1] = "admit" -> Admit(E[2])
      [] E[1] = "hold" -> Hold(E[2])
      [] E[1] = "start" -> Start(E[2], E[4])
      [] E[1] = "refuse" -> Refuse(E[2])
      [] E[1] = "reserve" -> Reserve(E[2], E[3])
      [] E[1] = "spawn" -> Spawn(<<E[2], E[3]>>)
      [] E[1] = "stop" -> RequestStop(E[2])
      [] E[1] = "honor" -> Honor(E[2])
      [] E[1] = "signal" -> Signal(<<E[2], E[3]>>)
      [] E[1] = "exit" -> ChildExit(<<E[2], E[3]>>)
      [] E[1] = "stopped" -> EndStop(E[2])
      [] E[1] = "complete" -> Complete(E[2])
      [] E[1] = "escalate" -> Escalate(E[2])
      [] E[1] = "deliver" ->
          /\ Deliver(<<E[2], E[3]>>)
          /\ <<<<E[2], E[3]>>, Named(E[4])>> \in x'.heard
      [] E[1] = "standDown" -> StandDown
      [] E[1] = "crash" -> Crash
      [] E[1] = "restart" -> Restart
      [] E[1] = "wakeable" -> Wakeable
      [] E[1] = "wait" -> Wait(Named(E[4]))
      [] E[1] = "limit" -> Limit(E[2], E[3], E[4])
      [] E[1] = "reset" -> ProviderReset
      [] E[1] = "resume" -> Resume(E[2])
      [] E[1] = "release" -> Release(E[2])
      [] E[1] = "merge" -> Merge(E[2])
      [] E[1] = "report" -> Report(E[2])
      [] E[1] = "clerk" -> Clerk(E[2], E[3])
      [] OTHER -> FALSE
TraceNext ==
    /\ l <= Len(Events) /\ Action /\ l' = l + 1
TraceEnd == l = Len(Events) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ TraceEnd]_traceVars
=============================================================================
