# Follow-up rows

One row per file, `Fnnnn.tsv`: id, date opened, owner, when, text,
status, tab-separated.

## Row numbers

Each session numbers its new rows from its own range, so two sessions
never take the same number (three collisions on 2026-12-19, F1627, F1639
and F1645, each a renumber; agreed by Main (now Integration), Product
and Mechanization, 2026-12-20):

| Session        | Range         |
|----------------|---------------|
| Integration    | F2000 - F2999 |
| Product        | F3000 - F3999 |
| Mechanization  | F4000 - F4999 |

The owner of an open row is one of the three sessions, or russ: a row that
names anyone else is nobody's, and repo_shape refuses it. Work that will
not be done in the session's current range gets a row the day it is
found; a scratch list is not a record.

A worker uses its session's range. Rows below F2000 keep their numbers.
A session takes the next number above the highest of its own range.

Rows no longer sort by age: the highest number is not the newest. The
date column gives the order.
