---- MODULE ModuleConstant ----
\* A per-module assignment (`K = [Inner] 2`): the checks do not read it.
CONSTANT K
VARIABLE x
Init == x = K
Next == x' = x
Spec == Init /\ [][Next]_x
====
