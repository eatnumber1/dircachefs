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
(***************************************************************************)
EXTENDS listing

VARIABLE other  \* the other request's fillv

NoOther == <<"none", {}, {}, {}, FALSE>>

Switch ==
    /\ other # fillv /\ other' = fillv
    /\ fill' = other[1] /\ listed' = other[2] /\ ahead' = other[3]
    /\ mine' = other[4] /\ got' = other[5]
    /\ UNCHANGED <<there, rowv, readv, changes, forgets>>

\* The other reading is told that the names `names` changed.
OtherHears(names) ==
    IF other[1] = "none" THEN UNCHANGED other
    ELSE \E left \in Left(other[3], there') :
           other' = [other EXCEPT ![2] = IF complete THEN @ ELSE @ \cup names,
                                  ![3] = left]

TwoInit == Init /\ other = NoOther
TwoNext ==
    \* A reading that waits is gone on with before another begins.
    \/ FillStart /\ (fill = "none" => other[1] # "waits") /\ UNCHANGED other
    \/ (FillReads \/ FillPart \/ ReadingLost) /\ UNCHANGED other
    \/ ReadingWaits /\ other' = IF other[1] = "waits" THEN NoOther ELSE other
    \/ /\ FillCompletes \/ FillEnds
       /\ other' = IF complete \/ "others_go_on" \in Bugs THEN other ELSE NoOther
    \/ \E n \in Names : (Make(n) \/ Remove(n)) /\ OtherHears({n})
    \/ \E n, m \in Names : Rename(n, m) /\ OtherHears({n, m})
    \/ (ForgetAbsent \/ Recover) /\ other' = NoOther
    \/ (ReadStart \/ ReadSome \/ ReadEnd) /\ UNCHANGED other
    \/ Switch
TwoSpec == TwoInit /\ [][TwoNext]_<<vars, other>>

\* No read fails here: FillFails, ReadFails, Lose and LossFound are left out.
ASSUME ~ReadsFail

\* Reached (MC_listing_two_reach_both.cfg): each of the two is amid the names.
NoBothReadReached ==
    ~(fill = "on" /\ other[1] = "on" /\ ahead # {} /\ other[3] # {}
        /\ listed # {} /\ other[2] # {})
=============================================================================
