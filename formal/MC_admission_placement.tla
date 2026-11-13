\* SPDX-License-Identifier: MIT
--------------------- MODULE MC_admission_placement ---------------------
(* Small witnesses, not calibrated models of a week.                     *)
EXTENDS Naturals, Integers
CONSTANT Case, Policy
VARIABLES now, starts, routes, dispatchedClass, plans, ideal,
          bestPlan, bestIntent

J == CASE Case = "unreserved" -> {"a"}
    [] Case = "competing" -> {"a", "b", "c", "d"}
    [] OTHER -> {"a", "b", "c"}
P == IF Case = "competing" THEN {"local"} ELSE {"local", "quota"}
H == IF Case = "competing" THEN 4 ELSE 3
E == [j \in J |-> CASE Case \in {"inheritance", "competing"} -> {"local"}
    [] Case \in {"precedence", "staggered"} -> {"quota"}
    [] Case \in {"surplus", "surplus_reverse"} -> P
    [] Case \in {"reset", "shared", "waits", "deadline"} -> {"quota"}
    [] j = "c" -> {"quota"} [] OTHER -> P]
A == [j \in J |-> CASE Case = "placement" /\ j = "c" -> 2
    [] Case = "staggered" /\ j = "c" -> 1 [] OTHER -> 0]
C == [j \in J |-> IF Case = "waits" THEN
    CASE j = "c" -> 1 [] j = "b" -> 2 [] OTHER -> 3
    ELSE IF Case \in {"inheritance", "precedence", "staggered", "competing"}
    THEN CASE j = "c" -> 1 [] j = "d" -> 2 [] OTHER -> 3
    ELSE 1]
D == [j \in J |-> IF Case \in {"inheritance", "competing"} THEN
    CASE j = "c" -> {"b"} [] j = "b" -> {"a"} [] OTHER -> {}
    ELSE {}]
X == IF Case = "shared" THEN {"c"} ELSE {}
K == [j \in J |-> [p \in P |->
    IF Case = "unreserved" \/ (Case \in {"precedence", "staggered"} /\ j = "c")
    THEN 2 ELSE 1]]
I == [p \in P |-> 0]
L == [p \in P |-> IF p = "local" THEN 3
    ELSE IF Case \in {"shared", "precedence", "staggered"} THEN 2 ELSE 1]
R == [p \in P |-> IF Case = "surplus_reverse" THEN
    (IF p = "quota" THEN 1 ELSE H)
    ELSE IF p = "local" \/ Case \in {"reset", "waits", "deadline"}
        THEN 1 ELSE H]
S == [p \in P |-> [t \in 0..(H-1) |->
    IF p = "local" /\ ((Case = "placement" /\ t = 0)
        \/ Case = "unreserved") THEN 0 ELSE 1]]
B == [p \in P |-> 1]
U == [p \in P |-> 1]
By == [j \in J |-> CASE Case = "waits" -> C[j]
    [] Case = "deadline" /\ j = "a" -> 1
    [] Case = "competing" /\ j # "d" -> 3 [] OTHER -> H]
Q == [p \in P |-> IF Case = "unreserved" THEN 2 ELSE 1]

model == INSTANCE admission_placement WITH
    Jobs <- J, Pools <- P, Horizon <- H, Eligible <- E, Arrival <- A,
    Class <- C, Depends <- D, Exempt <- X, Cost <- K, InitialUsed <- I,
    Ceiling <- L, Period <- R, Slots <- S, Budget <- B, Burn <- U,
    RequiredBy <- By, Quantum <- Q, Policy <- Policy

Spec == model!Spec
TypeOK == model!TypeOK
CeilingSafe == model!CeilingSafe
NoAvoidableWaste == model!NoAvoidableWaste
BoundedWait == model!BoundedWait
EventuallyServed == model!EventuallyServed
HorizonReached == <> (now = H)
ExemptFirst == (\E j \in J \ X : starts[j] >= 0) => starts["c"] >= 0
Inheritance == model!Inheritance
ClassPrecedence == model!ClassPrecedence
SurplusAware == model!SurplusAware
NoExpiringIdle == model!NoExpiringIdle
HighClassOutcome == now = H => starts["c"] >= 0
BlockerWins == now > 0 => starts["a"] = 0
HorizonOptimal == model!HorizonOptimal
RequiredJobBounds == model!RequiredJobBounds
=============================================================================
