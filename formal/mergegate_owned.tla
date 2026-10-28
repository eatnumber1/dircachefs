\* SPDX-License-Identifier: MIT
--------------------------- MODULE mergegate_owned ---------------------------
(***************************************************************************)
(* Policy extension, not merge_lane's recorded interface. A group is the   *)
(* range's extensional set of steps, never claimed human ownership. See     *)
(* README.md, "Owned-red progress", for the finite/readiness abstraction.  *)
(***************************************************************************)
EXTENDS mergegate

GroupDocs(g) == \A s \in g : Docs[s]
GroupGlobal(g) == \E s \in g : Global[s]
GroupAffects(g) == UNION {Affects[s] : s \in g}

GroupBlocking(g) ==
    IF GroupDocs(g) THEN {}
    ELSE {t \in red : (t \in GroupAffects(g) \/ GroupGlobal(g))
                      /\ fixer[t] \notin g}

GroupDecided(g) ==
    IF GroupDocs(g) \/ BugIgnoreRed THEN {}
    ELSE {t \in red : (t \in GroupAffects(g)
                      \/ (GroupGlobal(g) /\ ~BugIgnoreGlobal))
                      /\ fixer[t] \notin g}

GroupAllowed(g) == GroupDecided(g) = {}

GreenAt(t, tip) == \E s \in tip : t \in Fixes[s]

(***************************************************************************)
(* Atomic validation/publication requires all results at the SAME content,  *)
(* landed \cup g. Partial/failing validation cannot publish or clear reds.  *)
(* A staged implementation must preserve this stable-base contract.         *)
(* Explicit fix/owned-red targets document the generic same-tip contract   *)
(* in README.md, "Owned-red progress". Content-truth GreenAt makes the      *)
(* represented fixes automatically green in the ready incident, so these   *)
(* requirements may be decision-redundant. GreenAt overrides model         *)
(* conflicts, but global groups already validate Targets, subsuming both  *)
(* sets in those configurations too. All tested results remain same-tip.  *)
(***************************************************************************)
ValidationTargets(g) ==
    IF GroupDocs(g) THEN {}
    ELSE GroupAffects(g) \cup UNION {Fixes[s] : s \in g}
         \cup {t \in red : fixer[t] \in g}
         \cup (IF GroupGlobal(g) THEN Targets ELSE {})

CandidateGreen(g) ==
    \A t \in ValidationTargets(g) : GreenAt(t, landed \cup g)

GroupLand(g) ==
    /\ g # {} /\ g \subseteq Sups \ landed
    /\ GroupAllowed(g)
    /\ CandidateGreen(g)
    /\ landed' = landed \cup g
    /\ bad' = IF GroupBlocking(g) = {} THEN bad ELSE bad \cup g
    /\ UNCHANGED <<red, fixer>>

GroupRefuse(g) ==
    /\ g # {} /\ g \subseteq Sups \ landed
    /\ ~(GroupAllowed(g) /\ CandidateGreen(g))
    /\ UNCHANGED vars

GroupStep(g) == GroupLand(g) \/ GroupRefuse(g)

(***************************************************************************)
(* green is observation at published main, not ownership/candidate proof.  *)
(* Current content is checked too: stale evidence cannot justify clearing.  *)
(* merge_lane.clear_red just pops the record; this is its actor contract.   *)
(***************************************************************************)
ClearGreenRed(s, green) ==
    /\ \E t \in Fixes[s] \cap red :
        /\ t \in green /\ GreenAt(t, landed)
        /\ ClearRed(s)
        /\ red' = red \ {t}

MergedTipGreen ==
    [][landed' = landed
       \/ (\A t \in ValidationTargets(landed' \ landed) :
               GreenAt(t, landed'))]_vars
=============================================================================
