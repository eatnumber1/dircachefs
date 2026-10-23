---- MODULE ParamApplied ----
\* An operator parameter applied: the analysis does not follow it.
VARIABLES x, y
Init == x = 0 /\ y = 0
Move(n) == x' = n
Run(F(_), v) == F(v) /\ y' = y
Next == Run(Move, 1)
Spec == Init /\ [][Next]_<<x, y>>
====
