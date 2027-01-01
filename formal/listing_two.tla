\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE listing_two -----------------------------
(***************************************************************************)
(* Two requests that list the directory of listing.tla at once (F4161).    *)
(* Each has a reading of its own, and both are told of each change of      *)
(* names. One that ends early leaves its reading in place of one that      *)
(* waits. The listing completed by one ends the other's reading: the rows  *)
(* of absent names are gone, so "no row" no longer says of a name that was *)
(* read that it is still as it was. (The code also knows which of the      *)
(* names changed, and lists none of those; here `listed` has both.)        *)
(*                                                                         *)
(* The requests are alike, so there is one more fill, `other`, and the two *)
(* change places (Switch): a step of listing.tla is the first one's. Both  *)
(* read the names in one order. Claimed are the invariants, and not that   *)
(* the reader comes to its end.                                            *)
(*                                                                         *)
(* Two things that matter only with two requests are here and not in       *)
(* listing.tla. A reading that begins once D was found changed makes every *)
(* known row unknown (RecordParts), also those that the other request has  *)
(* probed for its reply. And a request goes past some rows that are        *)
(* unknown, `past`: those of names that it found gone and could not record *)
(* (the cache's disk may be full). It is over once it has its reply.       *)
(***************************************************************************)
EXTENDS listing, Sequences

VARIABLES
    past,   \* the names whose unknown rows this request goes past
    other   \* the other request's fillv and past

twov == <<vars, past, other>>
NoOther == <<"none", {}, {}, {}, FALSE, {}>>

Switch ==
    /\ other # Append(fillv, past) /\ other' = Append(fillv, past)
    /\ fill' = other[1] /\ listed' = other[2] /\ ahead' = other[3]
    /\ mine' = other[4] /\ got' = other[5] /\ past' = other[6]
    /\ UNCHANGED <<there, rowv, readv, changes, forgets>>

\* The other reading is told that the names `names` changed. Neither request
\* goes past a row from then on: the kernel keeps a change of D's names out
\* while a program reads D, so one that found a name gone has had its reply.
BothHear(names) ==
    /\ past' = {}
    /\ IF other[1] = "none" THEN UNCHANGED other
       ELSE \E left \in Left(other[3], there') :
              other' = [other EXCEPT ![2] = IF complete THEN @ ELSE @ \cup names,
                                     ![3] = left, ![6] = {}]

\* A reading begins, or one that waits is gone on with before another begins.
\* One that begins after D was found changed believes no row that says a name is
\* there.
StartsAnew == fill = "none" /\ ~complete /\ forgets > 0
TwoStart ==
    /\ FillStarts /\ (fill = "none" => other[1] # "waits")
    /\ st' = IF StartsAnew
             THEN [n \in Names |-> IF n \in Present(Now) THEN "unknown"
                                  ELSE st[n]]
             ELSE st
    /\ UNCHANGED <<num, complete, lost, other>> /\ past' = {}

\* "asked_is_known": the request probes the first unknown row behind the last
\* that it probed, and goes past all before that from then on.
Behind == {n \in Unprobed(Now) \ past : \A m \in past : num[m] < num[n]}
AskedPart ==
    /\ FillPart
    /\ \E n \in Names :
         /\ st'[n] # st[n]
         /\ n \in Unprobed(Now) =>
               n \in Behind /\ \A m \in Behind : num[n] <= num[m]
         /\ past' = past \cup {m \in Names : num'[m] # 0 /\ num'[m] <= num'[n]}
TwoPart ==
    IF "asked_is_known" \in Bugs THEN AskedPart
    ELSE FillPart /\ UNCHANGED past
\* A name probed and found gone, and the cache cannot record it.
GoneUnrecorded ==
    /\ fill = "on"
    /\ \E n \in (ToProbe \cap In(Now, "unknown")) \ (there \cup past) :
         past' = past \cup {n}
    /\ UNCHANGED vars

\* A reply is the end of its request. (Its fill may go on, as another's.)
Replies == (ReadSomePast(past) \/ ReadEndPast(past)) /\ past' = {}

TwoInit == Init /\ past = {} /\ other = NoOther
TwoNext ==
    \/ TwoStart
    \/ FillReads /\ UNCHANGED <<past, other>>
    \/ (TwoPart \/ GoneUnrecorded) /\ UNCHANGED other
    \/ ReadingLost /\ past' = {} /\ UNCHANGED other
    \/ /\ ReadingWaits /\ past' = {}
       /\ other' = IF other[1] = "waits" THEN NoOther ELSE other
    \/ /\ FillCompletes \/ FillEnds
       /\ past' = {}
       /\ other' = IF complete \/ "others_go_on" \in Bugs THEN other ELSE NoOther
    \/ \E n \in Names : (Make(n) \/ Remove(n)) /\ BothHear({n})
    \/ \E n, m \in Names : Rename(n, m) /\ BothHear({n, m})
    \/ (ForgetAbsent \/ Recover) /\ past' = {} /\ other' = NoOther
    \/ ReadStart /\ UNCHANGED <<past, other>>
    \/ Replies /\ UNCHANGED other
    \/ Switch
TwoSpec == TwoInit /\ [][TwoNext]_twov

\* No read fails here: FillFails, ReadFails, Lose and LossFound are left out.
ASSUME ~ReadsFail

\* Reached (MC_listing_two_reach_both.cfg): each of the two is amid the names.
NoBothReadReached ==
    ~(fill = "on" /\ other[1] = "on" /\ ahead # {} /\ other[3] # {}
        /\ listed # {} /\ other[2] # {})
\* Reached (MC_listing_two_reach_past.cfg): a request gives a name from behind
\* an unknown row, whose name it found gone.
NoPastReached ==
    ~(reader = "on" /\ \E n \in past, m \in Names :
        st[n] = "unknown" /\ num[n] > off /\ m \in ReadyPast(past)
          /\ num[m] > num[n])
=============================================================================
