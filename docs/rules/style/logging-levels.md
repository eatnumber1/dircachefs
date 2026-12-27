---
id: rule-logging-levels
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.7
order: 20
layout: block
title: Log levels
index: style
index_order: 440
index_with: status-or-log
---

- When dcfs produces an error, dcfs must log the error at `ERROR`.
- When dcfs forwards an error, dcfs must not log the error at `ERROR`.
- When a state is degraded, dcfs must log the state at `WARNING`.
- dcfs must log each lifecycle event at `INFO`.
- When a request reaches the backing filesystem, dcfs must log the request at
  `VLOG(1)`.
- dcfs must log each request at `VLOG(2)`.
- dcfs must log each SQL statement at `VLOG(3)`.
- When a message builds a string, code must guard the message with
  `VLOG_IS_ON`.

<!-- background -->

**Levels (russ, 2026-10-08).**
- `FATAL` is not used: russ banned intentional crashes a day later
  ([no intentional crashes](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/no-intentional-crashes.md)).
- `ERROR`: the caller got an error that dcfs produced rather than one it
  forwarded from the backing filesystem, or dcfs refused to do its job:
  startup refusals, a failed reply or close, a cache-disk I/O error shown
  as `EIO`, a backing change that could not be recorded, a failed recovery
  probe.
- `WARNING`: nothing failed for the caller but state is degraded or
  surprising: an out-of-band change, recovery after an unclean shutdown, a
  loose cache mode, a missing kernel capability with a fallback.
- `INFO`: the lifecycle narrative: start (source, cache, mount point,
  options), the recovery summary with counts, each sync point with rows
  cleared and duration, shutdown clean or unclean with the reason, and the
  first backing access after an idle period.
- `VLOG(1)` (`--v=1`): one line per request that reached the backing
  filesystem, and why. `VLOG(2)`: every request with its reply. `VLOG(3)`:
  SQL statements and step counts. A message that builds strings is guarded
  with `VLOG_IS_ON(n)`: the hot paths stay cheap at the default level.
