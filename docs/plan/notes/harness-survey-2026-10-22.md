# Harness Engineering Survey and dcfs Comparative Analysis (Step 25.71)

Run 2026-10-23 on Gemini Flash (gemini-3.8-flash-high) through
`foreman --single --read-only` after the Gemini pool reset; the Thursday run
never produced output. Sources were opened by the model; the orchestrator did
not re-check each citation.

## 1. Practice Comparison Table

| Practice | Source (Title, URL) | What It Claims & Evidence Given | What dcfs Does Today (Path:Line) | Rec | Why |
|---|---|---|---|---|---|
| **Pre-Tool Execution Guards (ACI)** | [SWE-agent: Agent-Computer Interfaces Enable Automated Software Engineering](https://arxiv.org/abs/2405.15793) | Custom ACIs restricting shell commands/formatting improve SWE-bench solve rate from 3.9% (raw bash) to 12.5% by blocking syntax and environment misuse. | `tools/agents/bash_guard.py:1-40`, `tools/agents/README.md:431-458`, `docs/plan/process.md:355-373`: PreToolUse hook intercepts Bash to refuse banned idioms (`pkill` self, dirty `reset`, non-pipefailed pipes). | Already done | PreToolUse hook deterministically intercepts known agent failure modes without crippling native shell capabilities. |
| **Context Hygiene & Output Suppression** | [SWE-agent](https://arxiv.org/abs/2405.15793) & [Harness engineering: leveraging Codex in an agent-first world](https://openai.com/index/harness-engineering/) | Massive compiler/test outputs flood context windows, causing attention drift, amnesia, and prompt truncation. | `docs/plan/process.md:557-585` (`rule-quiet-output`): `--config=agent` suppresses passing build output; agents test single targets and lint single TUs (`tools:style_check`). | Already done | Directs model attention strictly to actionable compiler errors/warnings while minimizing token consumption. |
| **Mechanical Test-First Gate (Fail-Before-Fix)** | [Harness engineering for coding agent users](https://martinfowler.com/articles/harness-engineering.html) | Cybernetic "sensors" must observe failure before repair; unverified fixes generate false confidence and regression debt. | `tools/test_first.cc:35-63,199-240`, `docs/plan/process.md:194-210`: `test_first_tool` checks slice commit 1 touches only test files and fails, while final commit passes. | Already done | Git-level gate enforces red-green cycle mechanically before any squash-merge reaches `main`. |
| **Vacuous / Weak Test Detection (Mutation Testing)** | [SWEPatchTest](https://arxiv.org/abs/2410.22014) & [CodeMonkeys](https://arxiv.org/abs/2501.14723) | Agent-generated tests frequently pass trivially (e.g. unasserted calls); evaluating tests against incorrect mutant patches weeds out vacuous tests. | `docs/plan/process.md:218-224` requires uncommitted mutation for tests on existing code; `docs/plan/review-findings.tsv` has 69 `test-gap` findings; `dispatch-ledger.tsv:bf-26.36` escaped 3 vacuous tests. | Adapt | Reviewers currently catch vacuous tests manually; automating mutation injection on test diffs addresses dcfs's primary defect escape mode. |
| **Multi-Session State Persistence (Initializer vs Worker)** | [Effective harnesses for long-running agents](https://www.anthropic.com/engineering/effective-harnesses-for-long-running-agents) | Two-part harness (`init.sh`, `feature_list.json`, `claude-progress.txt`) eliminates context amnesia across multi-hour tasks. | `tools/agents/README.md:381-407` (`setup_lane`), `docs/plan/process.md:52-69` (lanes), `tools/agents/README.md:149-169,460-505` (`plan.json`, `dashboard`), `docs/plan/process.md:168-193` (slices). | Adapt | Repo-level progress is tracked via `plan.json` and `log.md`, but intra-step slice handoffs rely on prose reports rather than a structured JSON task manifest. |
| **Linter-as-Architecture & Structural Boundaries** | [Harness engineering: leveraging Codex](https://openai.com/index/harness-engineering/) & [Harness engineering for coding agent users](https://martinfowler.com/articles/harness-engineering.html) | LLMs drift into code bloat and architectural decay; strict custom linters and structural tests enforce layering mechanically. | `tools/repo_shape.py:1-50`, `docs/plan/process.md:29-48` (`rule-mechanical-first`), `tools/test_first.cc:52-57` (`tools/style_matchers/`), `docs/plan/process.md:126-138` (invariants: no paths after startup). | Already done | Programmatic AST queries and boundary scripts enforce dcfs design invariants and reject rule violations pre-merge. |
| **Continuous Background Governance ("Garbage Collection")** | [Harness engineering: leveraging Codex in an agent-first world](https://openai.com/index/harness-engineering/) | Background agents continuously sweep codebases for doc drift, dead code, and style inconsistencies to maintain repo hygiene. | `docs/plan/process.md:763-777` (Gemini Flash/Argon sweeps for dead code and spec consistency); `docs/plan/process.md:587-628` (`dashboard_lanes.py clerk-queue` for mechanical doc batches). | Already done | dcfs utilizes low-cost Gemini Flash/Argon and Haiku clerk batches for automated repository-wide maintenance. |
| **Parallel Candidate Sampling & Test Voting (Best-of-N)** | [CodeMonkeys: Scaling Test-Time Compute for Software Engineering](https://arxiv.org/abs/2501.14723) | Parallel sampling of N trajectories filtered by generated tests and voting raises SWE-bench Verified solve rate from 35% to 57.4% ($4.60/patch). | `docs/plan/process.md:168-193` uses serial iteration on a branch; fixes sent via `SendMessage` (`process.md:164-165`); `tools/agents/foreman.py:643-705` runs sequential review/fix rounds. | Not for dcfs | Multi-trajectory sampling multiplies token spend against tight weekly quota caps (`process.md:423-455`); kernel/FUSE systems code requires architectural review over test voting. |
| **Rigid Hierarchical Pipeline without Agent Loops** | [Agentless: Demystifying LLM-based Software Engineering Agents](https://arxiv.org/abs/2407.01489) | A 3-phase pipeline (localize -> repair -> validate) solves 27.3% on SWE-bench Lite at $0.34/issue, beating complex agent loops by eliminating exploration. | `docs/plan/process.md:70-87` dispatch prompts constrain exploration; `tools/agents/foreman.py:674-683` supports single-turn `--single --read-only` execution. | Adapt | Complex protocol work requires multi-turn design, but isolated bugfixes and chores would benefit from a direct single-turn pipeline. |
| **Evaluator-Optimizer Multi-Agent Hierarchy** | [Building effective agents](https://www.anthropic.com/research/building-effective-agents) | Decoupling generation from evaluation via specialized agents improves rigor and prevents self-evaluation blindspots. | `docs/plan/process.md:96-157` (`dcfs-style-reviewer`, `dcfs-reviewer`), `.claude/agents/dcfs-style-reviewer.md:1-83`, `docs/plan/process.md:674-694` (`review-findings.tsv`). | Already done | Independent review roles evaluate every diff against written guides and log empirical findings before merge. |

---

## 2. Top Five Recommendations to Cut Escaped Defects and Cost

1. **Mechanized Mutation / Test-Validity Gate on New Tests**
   - *Why*: In `docs/plan/review-findings.tsv`, `test-gap` is the leading
     code defect category (69 findings; e.g. `removed_test.cc:262-265`
     `InodeOf` dropped stat status; `bf-26.36` escaped 3 vacuous tests in
     `dispatch-ledger.tsv`).
   - *Implied dcfs change*: Extend `tools/test_first.cc` or add a fast
     matcher (`tools:test_assert_check`) that validates that every test added
     in slice commit 1 performs non-trivial assertions on return statuses, or
     fails when a targeted mutation is injected.

2. **Mandatory Context Compaction for Multi-Round Implementers**
   - *Why*: `docs/plan/dispatch-ledger.tsv` shows long protocol steps
     consuming excessive tokens (`bf-25.28b`: 955k tokens; `bf-17.2e`: 576k
     tokens), with implementers reaching 450k tokens re-sending context every
     turn (`docs/plan/process.md:705-707`).
   - *Implied dcfs change*: Enable `--compact-above 50` by default in
     `tools/agents/foreman.py:873-900` for all multi-round Claude sessions,
     and insert automatic context compaction summaries before reviewer fix
     rounds.

3. **Structured Machine-Readable Sub-Slice Task Manifests
   (`feature_list.json`)**
   - *Why*: Anthropic's long-running harness shows that structured JSON
     feature lists prevent premature declarations of victory and lost task
     state across shifts.
   - *Implied dcfs change*: In `docs/plan/process.md:168-182`
     (`rule-reviewed-slices`), require the implementer's first slice commit to
     generate `.slice_tasks.json` containing granular checkboxes. `merge_lane`
     or `test_first_tool` mechanically checks that all items evaluate to
     complete before merge.

4. **Mechanize the Top "Could"-Class Review Findings**
   - *Why*: `docs/plan/review-findings.tsv` contains 229 findings marked
     `could` mechanize (status handling, naming, formatting, header guards).
     Reviewers spend high-value tokens catching repetitive violations
     (`process.md:650-653`).
   - *Implied dcfs change*: Prioritize phase step 25.39/25.47 to convert the
     top 5 repetitive findings into `tools/style_matchers/` rules or
     clang-tidy checks. Author agents run these locally
     (`process.md:466-474`), eliminating reviewer cycles.

5. **Single-Turn "Agentless" Pipeline for Mechanical Bugfixes & Chores**
   - *Why*: Agentless demonstrated that rigid single-turn execution
     (localize -> patch -> verify) reduces cost by 3-10x compared to
     open-ended agent dialogues.
   - *Implied dcfs change*: For localized bugfixes and mechanical chores,
     introduce a `foreman.py --agentless` mode: takes the issue description
     and file list, prompts for a unified patch in a single turn, and tests it
     immediately without multi-turn interactive conversation.

---

## 3. Where dcfs Already Goes Further Than the Literature

1. **Mechanical Git-Enforced Test-First Gate (`tools/test_first.cc`)**:
   - Literature evaluates test pass rates after patch generation. dcfs
     mechanically verifies the git commit sequence: commit 1 must modify
     *only* test targets and must fail on the pre-change codebase; commit N
     must make them pass.
2. **Orchestrated Multi-Model Economy & Dual-Quota Budgeting**:
   - Literature predominantly treats agents as homogeneous models. dcfs runs
     a heterogeneous pipeline (Opus for protocol/identity, Sonnet for
     implementation, Haiku for clerk batches, Gemini Flash/Argon for sweeps)
     while dynamically tracking weekly subscription quotas
     (`process.md:938-955`).
3. **Deterministic PreToolUse Shell Guardrails (`bash_guard.py`)**:
   - Industry harnesses either provide unrestricted bash or restrict agents
     to rigid CLI wrappers (SWE-agent). dcfs permits native shell commands
     while intercepting known hazardous patterns (`pkill` self,
     wrong-directory bazel, un-pipefailed pipes) via shlex AST analysis
     before execution.
4. **Persistent Physical Lanes with Warm Bazel Output Daemons**:
   - Academic harnesses spin up ephemeral, cold Docker containers per
     attempt. dcfs uses long-lived physical lane checkouts
     (`lanes/lane-1..8`) with dedicated warm Bazel servers and KVM-backed
     QEMU guest kernel test execution.
5. **Cryptographic Merge Verification of Maintainer-Gated Files
   (`gated_files_tool`)**:
   - Literature lacks governance controls for sensitive project assets. dcfs
     enforces that files like `coverage_baseline.txt` cannot merge without
     parsing verbatim quoted maintainer approvals from git history
     (`process.md:256-296`).

---

## 4. Unknowns and Unverified Claims

1. *CodeMonkeys / Parallel Sampling on Systems Code*: CodeMonkeys was
   benchmarked on Python repositories; whether test-based voting functions
   reliably on low-level C++ filesystems with QEMU kernel timing dependencies
   is unverified.
2. *Agentless Localization in Large C++ Monorepos*: Agentless relies on
   Python AST parsing and BM25 search; its accuracy on C++ codebases with
   extensive Bazel target graphs has not been benchmarked.
3. *Quantitative Defect Escape Rates in Anthropic's Long-Running Harness*:
   Anthropic's blog demonstrates qualitative project completion for web apps
   using `feature_list.json`, but does not provide defect escape metrics
   compared against slice-by-slice code reviews.
4. *Optimal Context Compaction Threshold*: While `foreman.py` implements
   `--compact-above PERCENT`, the optimal threshold balancing context loss
   against token savings for C++ systems tasks has not been empirically
   measured.

