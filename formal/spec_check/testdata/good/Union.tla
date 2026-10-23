---- MODULE Union ----
\* Two configurations, each checking one of the two invariants: none is
\* orphaned.
VARIABLE x
Init == x = 0
Next == x' = x
Left == x = 0
Right == x \in {0}
Spec == Init /\ [][Next]_x
====
