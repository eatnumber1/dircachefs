# Index of test rules

Read this before you write, change or run a test, or review one: what runs in
QEMU guests, test tiers, load-agnostic verdicts, coverage and fakes. Each line
is a ratified rule, in russ's words, or marked as an orchestrator ruling, with
the date where there is one and a link to the section that holds its reasoning.
`AGENTS.md` says which indexes to read for which task.

- Test first: write the test, show it failing on the current code, then fix;
  never weaken a test to make it pass.
  [style 2](/docs/rules/style/test-first.md),
  [design](/docs/design.md#rule-design-test-first)
- Every test of dcfs runs in a QEMU guest as root; only checks that need neither
  run on the host. [style 2](/docs/rules/style/tests-in-qemu.md),
  [design](/docs/design.md#rule-design-everything-in-qemu)
- No new shell for guest tests (from step 25.34): a new guest test is a
  `qemu_cc_test`, and a new guest script is thin glue (orchestrator ruling,
  2026-10-18). [style 4](/docs/rules/style/new-guest-script-thin-glue.md)
- Every guest script is used by a test, is a named helper or is sourced by
  another guest script (step 26.13), and every disabled guest check is named
  in README.md's Limitations (step 26.13).
  [style 4](/docs/rules/style/guest-scripts-used.md),
  [style 4](/docs/rules/style/disabled-checks-listed.md)
- Fakes, not mocks; test-only code lives in `*_test.cc` or `testonly/`, and
  syscall fault injection uses link-time `--wrap` fakes.
  [style 2](/docs/rules/style/fakes-not-mocks.md)
- A test helper does not reuse a production struct (orchestrator ruling,
  2026-10-18). [style 2](/docs/rules/style/test-helper-structs.md)
- Tests may crash on what is not under test, but ASSERT/EXPECT only the property
  under test (russ, 2026-10-09/11).
  [style 1.6b](/docs/rules/style/tests-may-crash.md)
- Coverage (from phase 7/8): new code arrives covered, error paths included, and
  the baseline is never lowered (russ, 2026-10-11: "You must not lower the
  coverage baseline. That's why it exists. Only ever increase it.").
  [style 2](/docs/rules/style/never-lower-coverage.md),
  [process](/docs/plan/process.md#rule-coverage-baseline)
- Test sizes are tiers: every test declares `size` and `timeout`; `small` runs
  constantly, `medium` before submitting, `large` and `enormous` in CI.
  [style 2](/docs/rules/style/test-tiers.md)
- A test's verdict does not depend on host load or speed (russ, 2026-10-17: "in
  general for all our tests I'm interested in them being load-agnostic").
  [style 2](/docs/rules/style/load-agnostic-tests.md)
- Shard with Bazel's `shard_count` (russ, 2026-10-18, step 5.12).
  [style 2](/docs/rules/style/shard-count.md)
- The kernel-facts pins test the kernel, not dcfs, so they run only weekly
  (russ, 2026-10-18). [style 2](/docs/rules/style/kernel-facts-weekly.md)
- Every kernel invariant dcfs relies on is pinned by a native `kernel_facts_test`
  case citing `path:line` (russ, 2026-10-18: "add a test").
  [style 2](/docs/rules/style/kernel-invariants-pinned.md)
- Test conventions: googletest fixtures, extend an existing test or write a new
  one by cost, matchers over booleans.
  [style 2](/docs/rules/style/googletest.md),
  [style 2](/docs/rules/style/extend-or-new-test.md),
  [style 2](/docs/rules/style/matchers-over-booleans.md)
- A test comment does not start with its step number (russ, 2026-10-17), and a
  test ported from a script is named by a behavior sentence (orchestrator
  ruling, 2026-10-18). [style 2](/docs/rules/style/test-comments.md),
  [style 2](/docs/rules/style/ported-test-names.md)
- Until we ship a red CI is not a problem; large-tier failures are fixed forward
  (russ, 2026-10-17). [process](/docs/plan/process.md#rule-red-ci-until-ship)
- Review is the bottleneck, so tests are placed in CI waves by what they catch
  before review (russ, 2026-10-18).
  [process](/docs/plan/process.md#rule-review-is-bottleneck)
- Test conventions, split out of larger rules: [Suite-wide test
  state](/docs/rules/style/suite-wide-test-state.md) (orchestrator ruling,
  2026-10-18).
- Conventions derived from the tree, not ratified rules: these texts had no
  marker, date or ruling before the split, so none is russ's ratified wording:
  [Test against the minimum
  kernel](/docs/rules/style/test-against-minimum-kernel.md), [EXPECT, not
  ASSERT](/docs/rules/style/expect-not-assert.md), [Test a debug string by its
  fields](/docs/rules/style/test-strings-by-fields.md), [The forged-request
  harness](/docs/rules/style/forged-request-harness.md), [Guest script line
  protocol](/docs/rules/style/guest-script-line-protocol.md).
