# Follow-up rows

One row per file, `Fnnnn.tsv`: id, date opened, when, text, status,
tab-separated.

Rows have no owner column (russ, 2026-12-29, asked "Are the Product and
Mechanization sessions gone too? If so, I'd remove owners from the list
altogether instead of moving the items.": "yes, they're all gone"). A
row that waits for russ says so in its trigger (for example,
`when russ answers`). Work that will not be done in the current change
gets a row the day it is found; a scratch list is not a record.

## Row numbers

Everyone shares one range of numbers: a new row takes the next number
above the highest of all rows (F4154 was the highest when the session
ranges were retired).

If two branches take the same number, both add the same file path
(`docs/plan/followups/Fnnnn.tsv`) with different contents; git reports
an add/add merge conflict when the second branch reaches the merge
queue, and the later branch renumbers its row above the highest on
`main`.

Older rows keep their numbers (rows below F2000, and the former session
ranges F2000 - F2999, F3000 - F3999 and F4000 - F4999 agreed on
2026-12-20). Rows do not sort by age: the highest number is not always
the newest. The date column gives the order.
