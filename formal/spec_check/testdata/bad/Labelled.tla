---- MODULE Labelled ----
\* A construct the analysis does not model (a label) is a finding.
VARIABLES x, y
Init == x = 0 /\ y = 0
Next == Here:: (x' = 1 /\ y' = y)
Spec == Init /\ [][Next]_<<x, y>>
====
