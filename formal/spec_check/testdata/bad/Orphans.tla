---- MODULE Orphans ----
VARIABLE x
Init == x = 0
Next == x' = x
Checked == x = 0
Unchecked == x \in {0}
Eventually == <>(x = 1)
Spec == Init /\ [][Next]_x
====
