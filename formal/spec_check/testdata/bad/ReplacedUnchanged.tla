---- MODULE ReplacedUnchanged ----
\* Frozen lists both variables, but the configuration replaces it by Fewer,
\* which lists none: UNCHANGED Frozen then leaves y out.
VARIABLES x, y
Frozen == <<x, y>>
Fewer == <<x>>
Init == x = 0 /\ y = 0
Next == x' = 1 /\ UNCHANGED Frozen
Spec == Init /\ [][Next]_<<x, y>>
====
