---
id: rule-review-seat-scheduling
kind: local
mechanized: //tools/agents:review_verdict_test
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

   4d. (russ, 2026-11-16, answering "No" to whether an outage fix may
      land on its first correctness MERGE with style folded after: "when doing
      reviews after a reviewer says MERGE stop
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
      - `FIX role: author fixes or answers first`: its latest verdict on
        TIP's tree is FIX or BLOCK. Send it nothing until the author has
        fixed or answered its findings (declined, or a question); a round
        that reads those answers on the same tree is sent to it.
      - `SEND role`: it has no verdict, or its latest verdict is FIX or BLOCK
        on an older tree (the fix is not yet read), or its latest verdict
        passes (`review_verdict.PASSING`) on an older tree and no other seat
        awaits a first look or a fix. That last case is the round each seat
        that said MERGE on earlier code gets, each time the others have said
        MERGE.
      - `HOLD role: MERGE on COMMIT, waits for ROLES`: its latest verdict
        passes (`review_verdict.PASSING`) on an older tree while another
        seat is SEND (no verdict, or a fix not yet read) or FIX. Send it
        nothing: it already said MERGE.

      Applying it (Main's ruling, 2026-11-16, row F1023: not russ's words) is
      the duty of whoever sends review rounds, Main or a foreman: run `next`
      before every round, and send nothing to a seat it lists as HOLD, nor to a
      seat it lists as FIX until the author has fixed or answered its
      findings; a seat it lists as SEND gets the round, and a reviewer it
      does not list (a first fact check, a rules review) is sent as its own
      rule says. `review_verdict.py note-run` refuses a run of a seat that
      `next` lists as HOLD; when `next` cannot resolve the commit or read
      the records, `note-run` refuses nothing, and the duty above still
      holds.

      Why: a seat that already said MERGE and is sent the branch again
      repeats itself, spending a round and a model's tokens on a decision it
      has made, while the seat that has not read the code is the one the
      branch waits for. The cases are a table of facts git and the records
      hold, so the tool decides them; a foreman does not judge them by eye.
