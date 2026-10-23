---- MODULE Dangling ----
VARIABLE x
Init == x = 0
Next == x' = x
Takes(a) == a = 0
Spec == Init /\ [][Next]_x
====
