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
trees have edit-tool denials, with read access approved by russ on
2026-10-25, and on 2026-11-14 for `~/.cache/dcfs-dashboard`; Bazel test-log
symlinks
resolve into its cache. Foreman disables project config, so it carries the
same allowances explicitly. See `opencode_config()` for the permission and
config documentation citations.

## Shell access is not a read-only sandbox

The [permission documentation](https://opencode.ai/docs/permissions/)
says `external_directory` applies to path-taking tools and "many bash
commands". It does not promise to check every bash argument or redirect.
It also says allowed external directories inherit workspace tool defaults,
and defines `edit` as covering `edit`, `write` and `patch`, not `bash`.

Residual risk for russ: writing workers still have `bash: allow` for builds
and tests. Their shell commands may modify an approved external tree even
though the edit tool cannot. Redirects, `sed -i`, scripts and indirect paths
are not proven safe by these config tests. External-directory checks, even
when applied, allow these trees and do not distinguish reads from writes.
The approved-tree read access is not permission to write there; workers must
still obey that constraint. This configuration is not filesystem isolation.

No shell-write probe was run against the approved trees. Denying bash would
also prevent lane builds and tests; command-pattern blacklists would not
reliably constrain arbitrary programs or indirect paths. Keep that residual
risk explicit rather than present such a blacklist as read-only protection.
