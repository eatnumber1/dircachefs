# Effort: tracing (foreman: Floyd, was foreman-10)

An index of links, not copies: each rule is homed once in `docs/rules/`.
Marker for a load check: FLOYD-INDEX-LOADED.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| S0 | The design note; no code | merged | F498 |
| S0b | The flight-recorder model, `formal/flight_recorder.tla` | merged | F498 |
| S1.0 | The guest probe, `//test/qemu:flight_probe_test` | merged | F498 |
| S1.1 | Channel, survival and page-decoder guest tests, shared tracefs helpers | merged d68b019c | F498 |
| S1.2a | The flight stream library (frame format, decoder) | merged (a03202f5) | F498 |
| S1.2b | The guest reader (drain per-CPU pages into frames) | merged (43ce4126) | F498 |
| S1.2c | Two-boot file names: the file is named by the boot's log | merged (98ca33be) | F498 |
| S1.2d1 | The recorder's setup and stats records | merged (42246e35, review fold 626ac0e4) | F498 |
| S1.2d2 | The recorder program (`flight_recorder start`/`stop`), its init wiring, the `uname` record and the host stream check | merged (e69edff1) | F498 |
| S1.2e | The recorder's `flush` command, the kill test (a hung child's `sched_switch` in the file of a run ended by `--kill-on`) and the sched_switch filter fix | merged (96b4b671) | F498 |
| S1.2f | In order: the package-version record in the run log, the time-limit kill test (an expected-cut verdict in `test/qemu/scripts/run-qemu.sh`), the on/off verdict test; design in `docs/plan/notes/s1-2f-design-2026-11-18.md`. The host keep step is dropped (every run keeps its file, S6 decides deletion) and the trace spec moved to S4/S5 (Main, 2026-11-18) | queued | F498 |
| S2a | The request's `unique` published to the handlers and carried in `events::Request` | merged 839bed64 | F498 |
| S2b | `unique` in the recorder's trace line and the real receive point marked | queued | F498 |
| S3 | A non-fatal `trace_marker` sink; markers in order next to `fuse_request_send` | queued behind S2b | F498 |
| S4 | The decoder's JSON and `KernelTrace.tla` with known-bug cells, and the flight-recorder trace spec (moved from S1.2; its `gap: flight_recorder` line comes off with it) | queued (Opus: model work) | F498 |
| S5 | TLC checks the `KernelTrace.tla` input a validation run produces | queued behind S4 | F498 |
| S6 | Overhead under KVM settles the event set and the buffer size | queued | F498 |
| S7 | The recorder on in every guest | queued behind S6 | F498 |
| F182 | Model-to-code validation 1: a coverage ratchet on trace validation | queued | F182 |
| F183 | Model-to-code validation 3: a machine-checked event map | queued, with F182 | F183 |
| F184 | Model-to-code validation 2: tests that close the untraced list | queued, after F182 and F183 | F184 |
| F185 | Model-to-code validation 4 and 6: crash at every model step | queued, after F184 has started | F185 |
| F265 | Model follow-ups: redundant generic validation clauses, the global-bypass mutation | queued | F265 |
| F292 | Models that add actions but have no `*Trace.tla` | queued | F292 |

## Scope

Kernel tracing for validation: a flight recorder in every guest test (the
kernel's trace ring buffer streamed out of the guest and kept in the test's
outputs when a test fails, hangs or is cut), and validation across the
syscall boundary (kernel and dcfs events in one totally ordered stream,
extending `Trace.tla`). Also the model-to-code validation rows. Reports to
Main. The foreman's running log is a local handoff file, not in the
repository.

## Rules and rulings that bear on it

- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
  (escalate only; the inbox between foremen).
- Tests: [test first](/docs/rules/style/test-first.md),
  [tests run in QEMU guests](/docs/rules/style/tests-in-qemu.md),
  [everything through Bazel](/docs/rules/style/everything-through-bazel.md),
  [Bazel with KVM](/docs/rules/process/bazel-kvm.md); every command goes
  through `tools/agents/bazel_gate.py`.
- The kernel is the pinned Alpine linux-virt, cited at its pinned tag:
  [kernel pin](/docs/rules/design/kernel-pin-major-minor.md).
- Routing:
  [route before dispatch](/docs/rules/process/route-before-dispatch.md),
  [model choice](/docs/rules/process/model-choice.md). Free routes first;
  Opus on Max authors only protocol, formal-model, concurrency and guard
  steps; reviews follow [one quality
  bar](/docs/rules/process/one-quality-bar.md).
- No new shell, even scratch (russ, 2026-11-01): rewrite into C++. TCG and
  `-icount` only surgically, for a run that needs determinism.
- Merge with `tools/agents/land.py`; fixes are re-reviewed as
  [reviewed slices](/docs/rules/process/reviewed-slices.md) says.
- [Never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Design notes and models

- `docs/plan/notes/kernel-tracing-2026-10-31.md` (the design and the slices
  S0 to S7).
- `formal/flight_recorder.tla`, `formal/README-flight-recorder.md`.

## Open work, in order

1. S1.2, then S2b, S3, S4, S5, S6, S7 (the table above).
2. Rows in `docs/plan/followups/`: F182 to F185 (model-to-code
   validation, F182 first), F265, F292.

## Merged

The note, the model, the probe, channel and survival tests, the page
decoder and its guest test on real kernel pages, the request `unique` in
the events, and `qemu_cc_test`'s `cpus` attribute.

## Never end a turn idle with work queued

Before a turn ends, one holds: a run is in flight (its completion notice
wakes me); I have said in one line what blocks me; or the queue is empty.
