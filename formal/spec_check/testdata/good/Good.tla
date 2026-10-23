---- MODULE Good ----
\* Every check accepts this module with Good.cfg: the constants are all
\* assigned (one inherited, one instantiated, one replaced), every action
\* leaves nothing unconstrained, and Good.cfg checks every property.
EXTENDS Naturals, GoodBase
CONSTANTS N, Limit
VARIABLES x, y, z
vars == <<x, y, z>>
Inner == INSTANCE GoodInner WITH K <- N
MaxLimit == 3
Init == x = 0 /\ y = 0 /\ z = 0
Inc == x' = x + 1 /\ UNCHANGED <<y, z>>
SetY(v) == y' = v /\ UNCHANGED <<x, z>>
Branch == IF x < Limit THEN z' = 1 /\ UNCHANGED <<x, y>> ELSE UNCHANGED vars
Pick == \E v \in 0..N : SetY(v)
Pattern ==
    CASE x = 0 -> z' = 5 /\ UNCHANGED <<x, y>>
      [] OTHER -> UNCHANGED vars
Next == Inc \/ Branch \/ Pick \/ Pattern
Inv == x >= 0
Monotone == [][x' >= x]_vars
Spec == Init /\ [][Next]_vars
====
