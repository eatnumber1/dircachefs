\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE ForemanInboxTrace -------------------------
(***************************************************************************)
(* Normalized-event trace contract of the inbox (foreman_inbox.tla). No    *)
(* code emits these events yet: MCforemanInboxTrace.tla holds synthetic    *)
(* traces, written by hand, and the step that rebuilds foreman_session.py  *)
(* on the inbox emits them (formal/README-foreman-inbox.md, "Trace         *)
(* validation"). No hidden Next steps are allowed between events.          *)
(* Events: <<action, process, argument>>; the process is a sender (a       *)
(* string) or a drainer's slot (a number). A retry or a sweep is named by  *)
(* the slot it takes, 0 if it takes none; a released drainer is 0 (they    *)
(* are not named). The argument is a name, a count, a slot (spawn), "got"  *)
(* or "busy", or 0 when unused.                                            *)
(***************************************************************************)
EXTENDS foreman_inbox
CONSTANT Events
VARIABLE l
traceVars == <<vars, l>>
TraceInit == Init /\ l = 1
E == Events[l]
\* A recorded turn_end covers the end of stdin that precedes it, which the
\* recorder does not see: CloseStdin and TurnEnd as one step.
TurnEndTrace(d) ==
    /\ live[d] /\ timer[d] # "held"
    /\ live' = [live EXCEPT ![d] = FALSE]
    /\ closed' = [closed EXCEPT ![d] = FALSE]
    /\ UNCHANGED <<releasedVars, inbox, mark, got, orphans, stray, crashes,
                   senderVars, dpc, batch, tags, ai, timer, lockVars,
                   ghostVars>>
Action ==
    CASE E[1] = "begin" -> Begin(E[2])
      [] E[1] = "seq_lock" -> SeqLock(E[2])
      [] E[1] = "count" -> Claim(E[2]) /\ spick'[E[2]] = E[3]
      [] E[1] = "store" -> Store(E[2]) /\ counter' = E[3]
      [] E[1] = "link" -> Link(E[2]) /\ spick[E[2]] = E[3]
                          /\ spc'[E[2]] = "try"
      [] E[1] = "exists" -> Link(E[2]) /\ spick[E[2]] = E[3]
                            /\ spc'[E[2]] = "clash"
      [] E[1] = "trylock" -> Try(E[2])
                             /\ (E[3] = "got") = (spc'[E[2]] = "spawn")
      [] E[1] = "spawn" -> Spawn(E[2]) /\ NewSlot = E[3]
      [] E[1] = "crash_sender" -> CrashSender(E[2])
      [] E[1] = "list" -> List(E[2]) /\ Cardinality(inbox) = E[3]
      [] E[1] = "read" -> Read(E[2]) /\ Len(batch[E[2]]) = E[3]
      [] E[1] = "ack" -> Ack(E[2]) /\ batch[E[2]][ai[E[2]] + 1][1] = E[3]
      [] E[1] = "clear" -> Clear(E[2])
      [] E[1] = "turn_end" -> TurnEndTrace(E[2])
      [] E[1] = "wait" -> Wait(E[2])
      [] E[1] = "release" -> Release(E[2])
      [] E[1] = "recheck" -> Recheck /\ Cardinality(inbox) = E[3]
      [] E[1] = "retry" ->
             /\ Retry
             /\ (E[3] = "got") = (drainHold = {} /\ drainHold' # {})
             /\ E[2] = IF E[3] = "got" THEN NewSlot ELSE 0
      [] E[1] = "crash_released" -> CrashReleased
      [] E[1] = "crash_drainer" -> CrashDrainer(E[2])
      [] E[1] = "orphan_end" -> OrphanEnd
      [] E[1] = "redrive" -> RedriveStep /\ NewSlot = E[2]
      [] OTHER -> FALSE
TraceNext == l <= Len(Events) /\ Action /\ l' = l + 1
TraceEnd == l = Len(Events) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ TraceEnd]_traceVars
=============================================================================
