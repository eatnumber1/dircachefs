\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------------- MODULE MCview --------------------------------
(***************************************************************************)
(* Step 23.8b: MC.tla's View checked by TLC's worker count (a VIEW that    *)
(* merges only equivalent states gives the same distinct-state count       *)
(* whatever the number of workers), and its ground truth, UnfoldedView.    *)
(* The configurations are view_bisect/*.cfg; the targets atime_view_*_test *)
(* in BUILD.bazel. The bisection's other views are gone (README.md).       *)
(* known_bugs/view_fold.tla has a plant for each fold of View.             *)
(***************************************************************************)
EXTENDS MC

\* FSnapView's premise: no slot's snapshot of F's guard is ahead of it (so
\* only whether it is current matters, and the clock can be zeroed).
FSnapNotAhead == \A p \in Procs : ps[p].fsnap <= fm.seq

\* Every variable as it is, but for the number of D's epoch: MC.tla's
\* EpochView and ESnapView, and none of View's other folds. With no VIEW at
\* all the states are without end: a start that recovers D's dirty row moves
\* the epoch, and nothing bounds how often dcfs stops and starts over a row
\* that no sync point cleared (EpochView's comment).
UnfoldedView ==
    <<bCur, bSeq, EpochView(dbCur), {EpochView(s) : s \in dbOpts}, mode, seq,
      inflight, eseq, durableD, running, [p \in Procs |-> ESnapView(ps[p])],
      servedWrong, fm, stamp, muts, crashes, ge, bStop>>

\* The same with F's guard clock folded too (FSnapView, whose ground truth is
\* the pair above), where a writable open moves the clock: nothing bounds how
\* often F is opened for writing, so under UnfoldedView the states are without
\* end.
UnfoldedButClockView ==
    <<bCur, bSeq, EpochView(dbCur), {EpochView(s) : s \in dbOpts}, mode, seq,
      inflight, eseq, durableD, running,
      [p \in Procs |-> ESnapView(FSnapView(ps[p]))], servedWrong,
      [fm EXCEPT !.seq = 0], stamp, muts, crashes, ge, bStop>>

\* F's guard clock whole, while it is at most this: enough for a writable
\* open, its release, the held fill and the last FORGET, each of which moves
\* it, to overtake a snapshot (MC_mapping_clock.cfg, MC_cap_clock.cfg).
ClockBounded == fm.seq <= 4

\* The fold of the epoch itself, checked with no VIEW: every state whose
\* path moved D's epoch at most this often. A snapshot differs from the
\* epoch after one move, and stays below it after more.
EpochBounded == dbCur.epoch <= 3
\* The plants' (known_bugs/view_fold.tla; row F3063): 1, where a snapshot can
\* first differ, and one recovery more, whose start finds an epoch that is not
\* 0.
EpochBoundedSmall == dbCur.epoch <= 2
=============================================================================
