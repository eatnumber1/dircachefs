\* SPDX-License-Identifier: MIT
------------------------ MODULE readdir_retry_defeated ------------------------
(***************************************************************************)
(* A limitation (F818; foreman Brooks's ruling 2): without the kernel's    *)
(* lock, a readdir whose listing could not be recorded waits (RD_wait)     *)
(* until no mutation of D is in flight, then populates again; a mutation   *)
(* of D that starts during that population makes it wait again. The        *)
(* ghost `waits` counts, per slot, the waits of the request in it.         *)
(*                                                                         *)
(* Expected: ReaddirWaitsOnce is violated: a create in flight; the readdir *)
(* waits; the create ends; the readdir's wait ends and it reads D; a       *)
(* second create begins; the population cannot record; the readdir waits   *)
(* again. Once that create ends, the state is the first wait's but for the *)
(* counters (muts, stamp, seq, eseq, D's version) and which create failed: *)
(* each retry is taken, so no fairness of the readdir's own steps helps,   *)
(* and an endless stream of mutations of D, each starting while the        *)
(* listing populates, starves it. MC_readdir_liveness.cfg checks           *)
(* ReaddirReplies only where MaxMutations bounds the stream.               *)
(*                                                                         *)
(* That is the wait before foreman Brooks's ruling, option (a), which      *)
(* readdir_retry_defeated.cfg keeps (ListingWaitHolds <- NoListingHold).   *)
(* With the wait's hold on new mutations of D, the same bounds hold        *)
(* (MC_readdir_waits_once.cfg), and listing_hold_defeated.cfg (three       *)
(* slots) and blocker_hold_defeated.cfg (four: a mutation that waits for   *)
(* such a listing, BlockerWaitsOnce) are the limits of (a) as ruled.       *)
(***************************************************************************)
EXTENDS MC

VARIABLE waits

\* The slot's state goes to a listing's wait from elsewhere: a wait begins.
WaitBegins(p) == ps'[p].pc = "RD_wait" /\ ps[p].pc # "RD_wait"

DefeatInit == Init /\ waits = [p \in Procs |-> 0]
DefeatNext ==
    /\ Next
    /\ waits' = [p \in Procs |->
                    IF WaitBegins(p) THEN waits[p] + 1
                    ELSE IF ps'[p].pc = "idle" THEN 0 ELSE waits[p]]
DefeatSpec == DefeatInit /\ [][DefeatNext]_<<vars, waits>>

\* No request waits twice.
ReaddirWaitsOnce == \A p \in Procs : waits[p] <= 1
\* No listing that a mutation waits for (M_blocked) waits twice.
BlockerWaitsOnce ==
    \A p \in Procs :
        (ps[p].pc = "M_blocked" /\ ps[p].by # None) => waits[ps[p].by] <= 1

\* Slots p1 and p2 only list and the others only create (a state
\* constraint, CONSTRAINT SlotRoles): what blocker_hold_defeated.cfg
\* explores so that four slots fit its timeout. A violation found under it
\* is one of the full model; it only leaves out orderings of the same
\* slots' roles.
SlotRoles ==
    \A p \in Procs :
        ps[p].kind \in {None, IF p \in {"p1", "p2"} THEN "readdir"
                              ELSE "create"}
=============================================================================
