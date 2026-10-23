---- MODULE HiddenOrphan ----
\* Hidden is named by no configuration and used only by Unused, which
\* nothing uses.
VARIABLE x
Init == x = 0
Next == x' = x
Hidden == x \in {0}
Unused(n) == Hidden /\ n = 0
Spec == Init /\ [][Next]_x
====
