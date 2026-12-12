---
id: rule-no-timers
kind: local
mechanized: none
audience: [author, style-review, rules]
strength: rule
section: 1.11
order: 10
layout: block
title: No timers
index: code
index_order: 220
index_text: No timers in the codebase (russ, 2026-10-09: "Timers are inherently brittle."): wait on the event. In Church's reading (2026-11-20, row F1184), a periodic job is a timer and runs only what cannot signal; the dashboard's timer is on the quota meter reading, and what follows from it, the dashboard refresh among them, is chained off its completion (russ, 2026-11-20: "the timer should be on the thing that cannot refresh: the meter reading").
---

russ, 2026-10-09, on the restart race: "I don't like timers in our code.
They're necessary sometimes ... Timers are inherently brittle. If things are
slow, the system breaks. This system should work on everything ranging from an
idle 256 core supercomputer to a 1 core raspberry pi under 40 loadavg."

- **Wait on the event, and let the caller cancel.** To wait for another
  process, the kernel or a filesystem, block on what signals the change: a
  `pidfd` for a process's exit, a lock (`flock`, which the kernel releases
  when its holder dies), a `read` or `poll` with no timeout, an inotify watch.
  The wait ends when the thing happens or when the caller cancels it (a signal:
  Ctrl-C, systemd killing the helper); it never ends because a number of
  seconds went by. A slow machine then makes everything slower and nothing
  wrong.
- (Church's reading of russ's words below, 2026-11-20, not his words, the
  headline included:) **A periodic job is a timer, so it runs only what
  cannot signal.** This holds for every periodic job: a wait checked on
  each run of a periodic job ends when the job next runs, not when the
  thing happens, so piling a wait on one is a timer like any other. The
  dashboard's periodic job, for example, is on the thing that cannot
  signal, the quota meter reading; whatever follows from it, the
  dashboard refresh among them, is chained off its completion. A wait
  whose cause can signal is woken by that event: a screening's completion
  wakes what waits on it (russ, 2026-11-20: "For a while now I've been
  letting you cheat the no timers rule by piling things on the dashboard
  refresh. Time to stop that. Screening completion is an event, but
  you've been ignoring that event and waiting for a timer. A direct rule
  violation."; and then: "One adjustment: the timer should be on the
  thing that cannot refresh: the meter reading. The dashboard doesn't
  need a timer since the meter reading can signal once complete"). A
  check that every periodic job runs only what cannot signal is row
  F1189 of `docs/plan/followups/`; the Mechanically bullet below names
  it once it lands, and `mechanized:` stays `none`, since it covers this
  bullet only (`tools/rules_gen.py`).
- **A timeout is permitted only where the thing waited for cannot signal**, and
  then it is named and justified in a comment: say what cannot signal and what
  the duration is a bound on. In the daemon each use is an `allow` line of
  `tools/banned_symbols.txt` that names it.
- **A design's correctness never rests on a bound of time** (russ,
  2026-11-20: "I think I'd previously pushed you away from bounded delay
  assumptions because it's not actually bounded in reality. The kernel or dcfs
  or both can be slow such that the assumed bound is broken."). The kernel's
  writeback of an inode, a wakeup, a signal and a step of dcfs itself have no
  bound a model may assume. A clock may decide efficiency, never correctness:
  step 25.28f's `"aged"` sync point leaves the clock's test free in the model
  (`FsyncChoices` in `formal/dcfs_sync.tla`), and every invariant of
  `MC_sync_*_aged_free.cfg` holds whatever it decides.
- **No watchdog on a wait that can signal.** A worked case, 2026-12-11: a
  proposed limit on how long the history gate waits for a BuildBuddy
  executor was withdrawn under this rule. The remote service can signal, so
  the wait ends when it does or when the caller cancels; the gate instead
  shows what it is waiting on. russ had asked that every timer be justified
  against the rule: "Remember our rule against timers. Pretty much
  everything you're discussing is timers. Is that appropriate? Go read the
  actual rule, it's not a blanket ban on timers but you need to justify to
  me why this all makes sense or not."
- **Mechanically:** `tools/banned_symbols.txt` bans `sleep`, `usleep`,
  `nanosleep`, `clock_nanosleep`, `alarm`, `timer_create`, `timerfd_create`,
  `sqlite3_busy_timeout` and `sqlite3_busy_handler` in the shipped binary
  (`//tools:banned_symbols_test`). A SQLite lock that is not free is an
  immediate, clear error: one daemon owns a cache database (the `flock`
  `main.cc` takes), so a conflict is that check or a bug, never something to
  retry. `tools/repo_shape.py` refuses a bare `sleep` in a `test/qemu/guest`
  script (`//tools:repo_shape_test`), except `justified_sleep` in `lib.sh`
  for a test whose subject is time itself, and the ones still listed in
  `tools/repo_shape_sleeps.txt`, a list that only shrinks (plan step 6.5
  removes them). A guest script waits for a process with `wait`, a fifo read, a
  lock (`flock FILE true`) or a pidfd, not a loop of `sleep 0.1`.
