---- MODULE RecordArgument ----
\* A record argument that mentions a prime is a value, not an action; a
\* tuple of variables nothing uses is a helper, not a property.
VARIABLES x, y
Spare == <<x, y>>
Init == x = 0 /\ y = 0
Act(r) == x' = r.a /\ y' = y
Next == Act([a |-> 1, b |-> y'])
Spec == Init /\ [][Next]_<<x, y>>
====
