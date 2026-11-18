\* SPDX-License-Identifier: MIT
---------------------------- MODULE dcfs_phase1 -----------------------------
EXTENDS dcfs_ns_reads
(***************************************************************************)
(* Mutations: phase 1 (cache::BeginMutation and the Begin* functions).    *)
(***************************************************************************)

\* The "mark unknown" writes: each named row unknown, and (if `attrs`) D's
\* attributes unknown; D into the dirty set. BugRestoreComplete restores the
\* pre-per-name-state encoding: the row deleted and the listing marked
\* incomplete (MarkIncomplete bumps the epoch).
MarkUnknown(d, names, attrs) ==
    LET d1 == [d EXCEPT !.dent = [x \in Names |->
                                    IF x \in names
                                    THEN IF BugRestoreComplete THEN NoRow
                                         ELSE Unknown
                                    ELSE d.dent[x]],
                        !.attrValid = IF attrs THEN FALSE ELSE d.attrValid,
                        !.attr = IF attrs THEN 0 ELSE d.attr,
                        !.dirty = TRUE]
    IN IF BugRestoreComplete
       THEN [d1 EXCEPT !.complete = FALSE, !.epoch = d.epoch + 1]
       ELSE d1

\* Not the code (known_bugs/effect_before_syscall): a phase 1 that records
\* a removal's outcome (the names absent) before its syscall, instead of
\* marking them unknown. A configuration puts it in with MarkUnknown <-
\* MarkAbsentEarly.
MarkAbsentEarly(d, names, attrs) ==
    [d EXCEPT !.dent = [x \in Names |-> IF x \in names THEN Absent
                                       ELSE d.dent[x]],
              !.attrValid = IF attrs THEN FALSE ELSE d.attrValid,
              !.attr = IF attrs THEN 0 ELSE d.attr,
              !.dirty = TRUE]

\* One transaction, committed durably (kSync: a WAL fsync) unless D is
\* already durably dirty since the last sync point (the fast path, which
\* commits at normal durability). Then the mutation is in flight on D
\* (RegisterMutation). The caller records mseq = seq + 1. A mutation that
\* names names of D changes D's entries (`eseq`); one that names none (an
\* attribute change, a rename of D itself) does not. BeginWith takes phase
\* 1's writes as given: `new` is the cache after them.
\* With the merge (ListingMerges), each name the mutation names takes the
\* new value of `seq` as its stamp (`nseq`): a population whose snapshot
\* is older records none of them (ListingMayRecord).
\* P6-S7: a rename that names a name of E (cache::BeginRename of D and E)
\* touches E too, and commits at normal durability only if E is durably
\* dirty as well (Phase1Known: every id it marks is in
\* Context::dirty.durable; known_bugs/rename_cross_fast_path overrides it
\* with Phase1KnownD, D's alone).
Phase1Known(e) == durableD /\ (~e \/ ge.durable)
Phase1KnownD(e) == durableD
BeginWith(new, names) ==
    LET e == names \cap ENames # {}
        sync == ~Phase1Known(e) /\ ~BugPhase1NotDurable
    IN /\ Commit(new, sync)
       /\ durableD' = (durableD \/ sync)
       /\ seq' = seq + 1
       /\ inflight' = inflight + 1
       /\ eseq' = IF names # {} THEN eseq + 1 ELSE eseq
       /\ nseq' = IF ListingMerges
                  THEN [x \in Names |-> IF x \in names THEN seq + 1
                                        ELSE nseq[x]]
                  ELSE nseq
       /\ ge' = IF e THEN [seq |-> ge.seq + 1, inflight |-> ge.inflight + 1,
                           durable |-> ge.durable \/ sync]
                ELSE ge
       /\ UNCHANGED fm
BeginMutation(names, attrs) ==
    BeginWith(MarkUnknown(dbCur, names, attrs), names)

\* Mutation::End: no longer in flight. `entries`: the mutation changes D's
\* entries.
EndMutation(entries) ==
    /\ seq' = seq + 1 /\ inflight' = inflight - 1
    /\ eseq' = IF entries THEN eseq + 1 ELSE eseq
    /\ UNCHANGED <<nseq, durableD, ge, fm>>
\* Mutation::End of F's own mutation (a setattr of F, FSetFrom: after its
\* syscall, or at its interruption point).
FEndMutation == /\ fm' = [fm EXCEPT !.seq = @ + 1, !.inflight = @ - 1]
                /\ UNCHANGED <<seq, inflight, eseq, nseq, durableD, ge>>
\* Mutation::End of request r's mutation, which may be in flight on E too
\* (`emseq`, P6-S7): E is touched and released as D is.
EndMutationOf(r, entries) ==
    /\ seq' = seq + 1 /\ inflight' = inflight - 1
    /\ eseq' = IF entries THEN eseq + 1 ELSE eseq
    /\ ge' = IF r.emseq # 0
             THEN [ge EXCEPT !.seq = @ + 1, !.inflight = @ - 1] ELSE ge
    /\ UNCHANGED <<nseq, durableD, fm>>

\* BugRestoreComplete: the old phase 3's "MarkDirComplete(parent, true) if it
\* was complete before phase 1", applied to `d`.
Restore(r, d) ==
    IF BugRestoreComplete /\ r.was THEN [d EXCEPT !.complete = TRUE] ELSE d

\* The slot after phase 1 (and E's clock after it, for a rename across D
\* and E: `emseq`).
InFlight(r, next) ==
    [r EXCEPT !.pc = next, !.mseq = seq + 1, !.res = NoRes,
              !.emseq = IF Cross(r) THEN ge.seq + 1 ELSE 0,
              !.was = BugRestoreComplete /\ dbCur.complete]

\* F818, foreman Brooks's ruling, option (a): the listings whose wait holds
\* new mutations of D back (`hold`, ListingRefusal), until each has
\* recorded its listing or replied.
Holding == {q \in Procs : ps[q].hold}
\* Whether mutation r, about to begin its phase 1, must wait for a
\* listing first: one holds, and r is not already past such a wait (its
\* start, BlockedStart in dcfs_steps.tla, begins at once).
MustWaitForListing(r) == r.pc # "M_blocked" /\ Holding # {}
\* Instead of its phase 1, mutation r writes nothing and waits
\* (M_blocked) for one listing that holds (`by`), giving up the daemon's
\* thread. That listing's record (or reply) lets it start (Unblock),
\* whatever other listings hold by then: a wait the backing filesystem
\* would not impose. It waits for any listing that holds, so a mutation
\* that another listing's record lets start can make this one's listing
\* wait again, and this mutation with it
\* (limitations/listing_hold_defeated.cfg, blocker_hold_defeated.cfg).
\* The wait is an interruption point (InterruptPcs): interrupted there,
\* the mutation replies EINTR with nothing done (MC_interrupt_blocked.cfg).
BlockBehindListing(p, r) ==
    /\ \E q \in Holding :
         ps' = [ps EXCEPT ![p] = [r EXCEPT !.pc = "M_blocked", !.by = q]]
    /\ running' = None
    /\ UnchangedDB /\ UnchangedGuards

=============================================================================
