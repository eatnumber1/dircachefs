# OpenCode notes

The orchestrator (the session the maintainer talks to, which dispatches
and merges steps) reads `docs/plan/orchestrator.md` and the root
`*.local.md` files at the start of every session. Workers and subagents
read neither, except `AGENTS.local.md` (and `CLAUDE.local.md`, which only
imports it): those hold the maintainer's machine rules and load for every
agent.

OpenCode reads `AGENTS.md` itself; `CLAUDE.md` only imports it, so neither
is listed in the project config's instructions. Missing local instruction
files are skipped.

The project config uses strict JSON (also valid JSONC) so
`tools/agents/foreman_test.py` can check its external-tree permissions
against foreman's generated config with the standard JSON parser. Those
trees are read-only, approved by russ on 2026-10-25; Bazel test-log symlinks
resolve into its cache. Foreman disables project config, so it carries the
same allowances explicitly. See `opencode_config()` for the permission and
config documentation citations.
