---- MODULE SameName ----
\* The configuration checks this module's Inv, not the Inv of the module it
\* instantiates, which no configuration names.
VARIABLE x
Inner == INSTANCE SameNameInner
Init == x = 0
Next == x' = x
Inv == x = 0
Spec == Init /\ [][Next]_x
====
