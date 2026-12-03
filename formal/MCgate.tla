\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------- MODULE MCgate -------------------------------
(***************************************************************************)
(* The gate model's configurations (MC_gate*.cfg) name the weights of the  *)
(* gates by one of these: TLC's configuration language has no tuples.      *)
(***************************************************************************)
EXTENDS gate

W22 == <<2, 2>>
W221 == <<2, 2, 1>>
W211 == <<2, 1, 1>>
W112 == <<1, 1, 2>>
W20 == <<2, 0>>

W2 == <<2>>
W11 == <<1, 1>>
W022 == <<0, 2, 2>>
W122 == <<1, 2, 2>>
W102 == <<1, 0, 2>>
W111 == <<1, 1, 1>>

\* No gate starts another, and gates 3 and 4 are started by 1 and 2.
Z1 == <<0>>
Z2 == <<0, 0>>
Z3 == <<0, 0, 0>>
Z4 == <<0, 0, 0, 0>>
\* Gate 2 is started by gate 1's program (a nested gate), and the others by no
\* gate.
P01 == <<0, 1>>
P010 == <<0, 1, 0>>

\* The load each gate's client puts on the host, in units, where it is not
\* the weight (Costs): an unmetered gate that is heavy, a nested `bazel test`
\* that no gate sees.
C22 == <<2, 2>>
C122 == <<1, 2, 2>>

\* The model keeps no timeouts (Timeouts <- Never).
Never == FALSE

\* The gate before 2026-10-31 (BugAdmitWhileWaiting <- Yes), the gate before
\* 2026-11-01 (BugWaitOnFirst <- Yes), and the gate as it is: a gate started
\* under a held claim is refused (RefuseUnderClaim <- Yes).
Yes == TRUE

\* How many Bazel clients each gate's supervisor runs under one claim (Steps).
S2 == <<2>>
S22 == <<2, 2>>

\* The gate that must have ended before gate i starts (Afters): gate 2 runs
\* after gate 1.
A010 == <<0, 1, 0>>

\* The slots directory each gate sees (Domains): both the host's, or the second
\* gate in a sandbox with a directory of its own.
D11 == <<1, 1>>
D12 == <<1, 2>>
=============================================================================
