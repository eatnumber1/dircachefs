# Follow-up rows

One row per file, `Fnnnn.tsv`: id, date opened, owner, when, text,
status, tab-separated.

## Row numbers

Each session numbers its new rows from its own range, so two sessions
never take the same number (three collisions on 2026-12-19, F1627, F1639
and F1645, each a renumber; agreed by Main, Product and Mechanization,
2026-12-20):

| Session        | Range         |
|----------------|---------------|
| Main           | F2000 - F2999 |
| Product        | F3000 - F3999 |
| Mechanization  | F4000 - F4999 |

A worker uses its session's range. Rows below F2000 keep their numbers.
A session takes the next number above the highest of its own range.

Rows no longer sort by age: the highest number is not the newest. The
date column gives the order.
