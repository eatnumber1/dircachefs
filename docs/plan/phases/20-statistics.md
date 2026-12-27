# Phase 20 — Statistics

Goal: show whether the cache is doing its job. No work before russ agrees
on a design. Questions to settle:
- What to count: requests answered from the cache vs. requiring the
  backing filesystem, per operation; fills; out-of-band detections;
  dirty-set size; backing syscall counts and latency; cache DB size.
- How to expose them: a file under `/run/dcfs/<instance-id>/`, a `dcfs
  stats MOUNTPOINT` command, a log line on a signal or interval, a virtual
  xattr on the mount root, or something else.
- Persistence: reset per run or kept in the cache DB.
- Cost: counters must not add backing I/O or measurable latency (Phase 10 (Benchmarks)
  benchmarks check).

As built (2026-12-27; russ chose "Build it as designed" on 2026-12-26):
`dcfs stats MOUNTPOINT [--format=prometheus]`, which asks the daemon through an
ioctl on the mount's root. It has the metadata requests and those that the cache
answered, and the spin-ups and the sleep of the source's disks with and without
dcfs, for five spin-down times (docs/design.md, "The spin-ups dcfs avoids"). The
counts are reset with each start. They add no I/O and no command to a disk. Not
built, since the question was spin-ups: counts by operation, fills, out-of-band
detections, the size of the dirty set and of the database, and latencies.
