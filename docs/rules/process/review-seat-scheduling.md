---
id: rule-review-seat-scheduling
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: review-seat-scheduling
order: 10
layout: block
title: Review seat scheduling
index: process
index_order: 121
index_text: After a reviewer says MERGE, send it nothing until every other seat has said MERGE, then one more round to the seats that have not read the latest code; `review_verdict.py next --commit TIP` says which (russ, 2026-11-16: "when doing reviews after a reviewer says MERGE stop sending to that reviewer until all others say MERGE").
---

   4d. (russ, 2026-11-16: "when doing reviews after a reviewer says MERGE stop
      sending to that reviewer until all others say MERGE. Then do another
      round with the reviewers that didn't see the latest code yet. That
      should stop Opus repeating themselves".) Seats and states (the
      reading of Hamming, the foreman who wrote this, 2026-11-16: not russ's
      words). A seat is a reviewer
      role that records verdicts (`review_verdict.ROLES`): `dcfs-reviewer`
      and `dcfs-style-reviewer` always, `dcfs-fact-checker` only when it has
      a record on the branch (the commits `main..TIP`). A seat's latest
      verdict is its highest round on the newest commit whose tree has one for
      it (verdicts are recorded by tree). A verdict is current for TIP when
      it is on TIP's tree, or carried to it: a rebase recorded with
      `--rebased-from` puts the entries on the new tree, and a mechanical
      carry (`mechanical_carry`) is current for every seat.

      The state of each seat for TIP, as `review_verdict.py next` prints it for
      `--commit TIP` (and `--main REV`), one line per seat:

      - `DONE role`: its latest verdict passes (`review_verdict.PASSING`) and is
        current. When every seat is DONE, `MAY MERGE` follows if land's own
        check (`judge`) passes the tip, and `NO MERGE: <its reason>` if not
        (a deciding MERGE below the review bar, a NITS-FIXED that does not
        stand): DONE is the seat's, not land's.
      - `FIX role: author fixes first`: its latest verdict on TIP's tree is
        FIX or BLOCK. Send it nothing; the author fixes.
      - `SEND role`: it has no verdict, or its latest verdict is FIX or BLOCK
        on an older tree (the fix is not yet read), or its latest verdict is
        a MERGE on an older tree and no other seat awaits a first look or a
        fix. That last case is the one round the seats that said MERGE on
        earlier code each get.
      - `HOLD role: MERGE on COMMIT, waits for ROLES`: its latest verdict is
        a MERGE on an older tree while another seat is SEND (no verdict, or a
        fix not yet read) or FIX. Send it nothing: it already said MERGE.

      Applying it is the foreman's duty: run `next` before every review
      round, and send a round to the SEND seats only. No tool sends rounds
      from a seat state yet: `tools/agents/foreman.py`'s review prompt
      builder has no tip, seat or record to ask, and the row's one-line
      change (F1023) does not fit it, so until the C++ foreman takes the call
      (F187 lists it) it is a step of the foreman's own routine.

      Why: a seat that already said MERGE and is sent the branch again
      repeats itself, spending a round and a model's tokens on a decision it
      has made, while the seat that has not read the code is the one the
      branch waits for. The cases are a table of facts git and the records
      hold, so the tool decides them; a foreman does not judge them by eye.
