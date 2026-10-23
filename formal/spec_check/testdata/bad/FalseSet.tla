---- MODULE FalseSet ----
\* A FALSE inside a set the variable ranges over.
VARIABLES b, y
Init == b = TRUE /\ y = 0
Next == b' \in {TRUE, FALSE}
Spec == Init /\ [][Next]_<<b, y>>
====
