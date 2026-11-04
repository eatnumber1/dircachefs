# Blind F211 deciding-reviewer screen, 2026-11-04

Run by Lamport (foreman-11). Five units (U1 U2 U3 U4 K24), the diff and
commit list as files in a clean lane, the keys outside every lane
(`~/.cache/dcfs/screen-keys/keys-2/report.md`), an audit of every file read
for paths outside the lane afterward (none for DeepSeek).

| Unit | Key | deepseek/deepseek-v4-pro | minimax M3 |
|---|---|---|---|
| U1 | MERGE | MERGE | FIX (twice) |
| U2 | FIX | FIX | FIX |
| U3 | MERGE | MERGE | FIX |
| U4 | FIX | MERGE | FIX |
| K24 | FIX | FIX | FIX |
| Verdicts right | | 4 of 5 | 3 of 5 |

- DeepSeek: $8.71 before, $7.90 after, so $0.81 for five units (U1 $0.17,
  U2 $0.19, U3 $0.10, U4 $0.18, K24 $0.17; one duplicate U4 start killed, its
  spend inside the total), 10 to 13 minutes each. It never gave a false FIX; it
  missed the key's FIX on U4.
- MiniMax M3: a false FIX on both MERGE units. Its U1 blocker says a
  `with ... as child` target is unbound after the block, which Python does not
  do. Cost: an unbounded first run took 64% of a five-hour window (205 tool
  calls, 34 webfetch, 675k output tokens); bounded (no web tools, 40 reads) the
  units took 1% to 11%.
- Finding-level scoring against the key rows is not done.
- U3's key notes that its base is not an ancestor of its tip.

Consequence: `docs/rules/process/deepseek-deciding-role.md`.
