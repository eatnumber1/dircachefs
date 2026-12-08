# russ's words on F1338, as recorded

The two exchanges row F1338 quotes, copied verbatim from the Claude Code
session transcripts that hold them. Timestamps are the transcripts' (UTC).
Three characters are written in ASCII (docs/rules/style/ascii-only.md):
two typographic apostrophes as ' and an arrow as ->.

## 2026-12-02: the question that started F1338

Main's session (transcript da98411f, main checkout) asked russ, through
Claude Code's question dialog, at 2026-12-02T19:37:35Z:

> xfstests generic/130 (an append test) started failing on shard 6, natively
> too, without dcfs. Alpine's v3.24 branch moved the guest kernel from
> 6.18.65 to 6.18.66 on Dec 1, and our build follows the branch by your rule
> ("no exact-version escape hatch", because Alpine drops old versions).
> Brooks wants to pin the Alpine packages, because the kernel our tests run
> against changed silently, and pinning would also allow a clean
> before-and-after comparison. That contradicts your rule. My recommendation
> keeps the rule and fixes the silence: every guest test run records the
> exact kernel version in its captured output, so a kernel change is visible
> in any red run. The cause gets pinned down from the 6.18.65->66 kernel
> source diff instead, and the test goes on the excluded list with that
> commit named. Which?

russ answered:

> No Alpine pin because it disappears upstream. However I'm tired of
> problems caused by this. Let's revisit our choice of using Alpine at all,
> and maybe switch to Debian so we can pin a stable target.

## 2026-12-07 (2026-12-08T03:32Z): the ruling

Brooks's session (transcript 968b38c9, lane-25) set out options (a) to (d)
at 2026-12-08T03:29:16Z, recommended "(a), possibly reached through (d)
first", and closed:

> What I need from you is the choice of option, and whether to go in one
> step or two.

russ answered at 2026-12-08T03:32:17Z:

> Yes to Debian stable. One step
