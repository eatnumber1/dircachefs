---
id: rule-deciding-measures
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: 2
order: 195
layout: bullet
title: Deciding measures are load-agnostic
index: tests
index_order: 145
index_text: A measure that decides a design or gates a merge is an exact count that host load cannot move; wall-clock time is reported, never decides (russ, 2026-11-07, on 25.28f.1: "Remember, it must not be load dependent"; for which reports: "Only deciding measures").
---

A deciding measure must be an exact count. A deciding measure must not depend
on the load of the host.

<!-- background -->

**A measure that decides is one that host load cannot move** (russ,
2026-11-07, on 25.28f.1's benchmark: "Remember, it must not be load
dependent"; asked whether that covers every performance report: "Only
deciding measures"). A measure decides when a design choice, a merge or a
gate's verdict turns on it: a bound a benchmark must meet, the figure that
picks one design over another, a regression check. Such a measure is an
exact count that is a function of the state and the calls alone (FUSE
requests, syscalls, bios at a tracepoint, fsyncs, pages written), taken as
[load-agnostic tests](/docs/rules/style/load-agnostic-tests.md) say.
Wall-clock time, CPU time and throughput may be reported beside it,
labelled as context, and never decide; a report that offers them does not
compare them with a bound or between designs. A count that load can move
does not decide either: a block device's `stat` file counts requests after
the block layer has merged them, so it moves with load whatever the timers
do; the sync-point measurement decides instead on counts taken at bio
submission and in the filesystem, with the timers that would add to them
turned off or deferred before the window
(`docs/plan/notes/sync-point-counts-2026-11-07.md`, sections 1.1 and 4). A
bound read from the source rather than measured (a cited kernel path that,
say, issues one to three flushes per `syncfs`) is stated in the report and
checked against the measured count, by a [kernel
facts](/docs/rules/style/kernel-invariants-pinned.md) test or by the
benchmark itself (russ, 2026-11-09, answering Brooks: "A bound read from
the source is stated in the report, and either a kernel facts test or the
benchmark itself checks that the measured count falls inside it. A misread
then shows as either a failed benchmark or a failed facts check"). A report
that measures nothing deciding (a profile, a census, an exploration) is
free to use time, and the rule does not cover picking a test's
[tier](/docs/rules/style/test-tiers.md) from its measured duration.

Why: a measure that moves with load makes the decision depend on what else
the host ran that hour, so the same change can pass one day and fail the
next, and a design can win by luck; the project's tests already hold that
line (load-agnostic tests), and this extends it to the measures that pick
designs and gate merges, and no further.
