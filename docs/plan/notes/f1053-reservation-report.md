# F1053: does reservation-report need to write?

Row: `docs/plan/followups/F1053.tsv`. Before this change
`admission.reservation_report` opened `admission_reservations.transaction`,
called `Ledger.reconcile(now)` and so rewrote the ledger
(`admission_reservations.write`) on every report.

## 1. Does a reconcile on demand change admission's answers?

No. It does only what the next `check` does anyway, with one difference
that no decision reads.

- **No early release.** The report calls `reconcile(now)` without
  measurements, so `measurements` is `admission_reservations.NOT_READ` and
  `evidence` is None: the "meter covered" branch, the only one that drops
  a charge before its window ends, never runs. The model says the same:
  `formal/admission_reservation_release.tla:ReadMeter` releases only at
  "the next check, which reads the measurements; an expiry pass
  (NOT_READ) releases nothing".
- **No late release.** The only charges an expiry pass drops are those
  with `now >= window_end`. `admission.reserved_decision` starts with its
  own `ledger.reconcile(now)` before it prices or counts anything, and
  `Ledger.reserved` is read only after that, so a charge the report
  dropped is one the check would drop before deciding. `admission.pick_view`
  reconciles a copy in memory and needs nothing written either.
- **No new coverage breaches.** A held charge gets its
  `coverage uncertain` event at its first reconcile, and `Ledger.reserve`
  ends with `self.reconcile(now)`, so every charge has its event when it is
  written. The report adds none.
- **The difference: `seen`.** `reconcile` stamps `seen = now` on each
  event whose reservation was in the ledger at the start of the pass
  (`held`), then deletes events whose `seen` is `EVENT_RETENTION` old. A
  report run after a reservation's last window ended, before the next
  check, stamps `seen` at the report's time and deletes the reservation;
  the next check no longer sees it held. So the event leaves the ledger
  up to the gap between that report and that check sooner than it would
  have. Events are reported, not weighed: `reserved_decision`,
  `_headroom_decision` and `admit` read charges (`Ledger.reserved`), never
  `breaches`.

Three side effects outside admission's answers. First, the write takes
the ledger's exclusive lock (`api_credit.locked`), so a report briefly
held off a concurrent `check`. Second, it created files:
`api_credit.locked` first makes the ledger's directory and any parent
it lacks (`api_credit.make_directory`), then opens the ledger's lock
file (`reservations.json.lock`) with `O_CREAT`, both on every run; and
the write made the ledger itself when none existed. Third,
`deferred_launch.bucket_state` reads the raw file, so a report that
dropped an expired charge also changed the state it compares; that charge
is already marked past its end there (`before(window_end)`), and the next
check drops it the same way.

The code settles this, so no separate test of the `seen` difference was
written.

## 2. Should a report write at all?

No (Erlang's recommendation, and the reading above agrees): nothing needs
the write on demand, since every `check` reconciles first, and a command
named "report" that rewrites shared state surprised its readers (the
Concierge, which writes no shared state of its own,
`docs/rules/process/concierge-read-only.md`, ran it four times on
2026-11-17, a count from `docs/plan/followups/F1053.tsv`).
`reservation-report` now reads the ledger with
`admission_reservations.read`, reconciles in memory and prints; it takes
no lock, since `admission_reservations.write` replaces the file whole. No
`reservation-reconcile` command was added: nothing calls for an expiry
pass on demand.

## Tests

`tools/agents/admission_reservations_test.py`:
`test_a_report_leaves_the_ledger_byte_for_byte_unchanged` reports once
before the reset (where a write would stamp `seen`) and once at it (where
a write would drop the expired charge) and compares the file's bytes;
`test_a_report_without_a_ledger_creates_none`.
