---- MODULE NoSquare ----
\* A specification with no [A]_v has no next-state relation to check.
VARIABLE x
Init == x = 0
Spec == Init /\ []Init
====
