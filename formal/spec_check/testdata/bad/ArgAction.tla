---- MODULE ArgAction ----
\* An action passed as an argument is not followed: a finding.
VARIABLES x, y
Init == x = 0 /\ y = 0
Run(A) == A /\ y' = y
Next == Run(x' = 1)
Spec == Init /\ [][Next]_<<x, y>>
====
