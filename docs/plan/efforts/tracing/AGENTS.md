# Effort: tracing (foreman: Floyd, was foreman-10)

An index of links, not copies: each rule is homed once in `docs/rules/`.
Marker for a load check: FLOYD-INDEX-LOADED.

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
  Opus on Max only for protocol, formal-model, concurrency and guard steps.
- No new shell, even scratch (russ, 2026-11-01): rewrite into C++. TCG and
  `-icount` only surgically, for a run that needs determinism.
- Merge with `tools/agents/land.py`; nits and docs-only findings merge
  without another deciding round.
- [Never push](/docs/rules/process/never-push.md);
  [stop on denial](/docs/rules/process/stop-on-denial.md).

## Design notes and models

- `docs/plan/notes/kernel-tracing-2026-10-31.md` (the design and the slices
  S0 to S7).
- `formal/flight_recorder.tla`, `formal/README-flight-recorder.md`.

## Open work, in order

1. S1.1 test 3: branch `f10-s15` (keep ref `keep/f10-s15`, two commits, not
   reviewed): the shared tracefs helpers and `flight_pages_test`, the
   decoder on real kernel pages on two vCPUs.
2. S1.2: the guest reader, init waiting for it, the virtio slot budget
   (numbers to Main first), flight-check verdict tests.
3. S2 and S3: `unique` in `events::Request`; a non-fatal `trace_marker`
   sink. S4 the kernel model; S6 overhead under KVM; S7 the recorder on in
   every guest.
4. Rows in `docs/plan/followups.tsv`: F182 to F185 (model-to-code
   validation, F182 first), F265, F292.

## Merged

The note, the model, the probe, channel and survival tests, the page
decoder, and `qemu_cc_test`'s `cpus` attribute.

## Never end a turn idle with work queued

Before a turn ends, one holds: a run is in flight (its completion notice
wakes me); I have said in one line what blocks me; or the queue is empty.
