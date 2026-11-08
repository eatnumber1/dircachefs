# Prior art for a uniform trust surface (2026-11-07)

Author: foreman-9 (Dijkstra). Source: the read-only survey run
`P2-trust-prior-art3` (ollama-cloud/kimi-k3.1-pro through opencode), written
for `trust-threat-model-2026-11-07.md`. It is the run's report, unedited except
for line wrapping. It was not fact-checked: versions, star counts and dates are
the run's fetch-time claims. The source of `agent-perms` is read separately
before anything depends on it.

# P2 trust prior art

Primary documentation, READMEs, source, and repository/package metadata were
consulted. Stars and versions are fetch-time snapshots. "Enforcement"
distinguishes tool-gating from OS containment.

### 1. gperm -- `global-permission`

A Python profile synchronizer and CLI launcher. It has **no independent
enforcement engine**: `check` reports drift, `sync` writes native settings, and
`inline`/`exec` supply flags; the agent enforces them
([README](https://github.com/igtm/global-permission), [source
model](https://raw.githubusercontent.com/igtm/global-permission/main/src/gperm/model.py)).
It supports Claude Code, Gemini CLI, Copilot, Codex, OpenCode, and experimental
Antigravity. Global/project TOML defines approval, sandbox, trust,
tool/shell/URL rules; named profiles can be selected per agent, project, or
path. **State/license:** v0.0.3, 2026-03-10; 0 stars; MIT
([release](https://github.com/igtm/global-permission/releases/tag/v0.0.3)).
**Reuse:** profile resolution, import/check/sync structure. **Doesn't fit:** no
sandbox or hooks; Antigravity support is inferred rather than vendor-documented.

### 2. agentperm

A local hook mediator with structural shell-command analysis. It enforces
`allow`/`ask`/`deny`/`no-opinion` through host hooks, but explicitly is **not a
sandbox** ([README/security boundary](https://github.com/jacks0n/agentperm),
[capability
matrix](https://raw.githubusercontent.com/jacks0n/agentperm/main/docs/capabilities.md)).
Supports Claude Code, Codex, OpenCode, Gemini CLI, and Kiro. JSONC uses
capability rules such as `Shell(...)`, scoped `Read`/`Write`, and
`Python(readonly)`. Global plus directory policies preserve every deny; nearest
matching ask/allow wins. There are no confinement-linked trust tiers, and Gemini
hooks cannot distinguish Ask from Deny. **State/license:** v0.4.0, 2026-08-28;
last commit 2026-09-30; 0 stars; MIT
([release](https://github.com/jacks0n/agentperm/releases/tag/v0.4.0)).
**Reuse:** parser/DSL, `why`, adapters, capability matrix. **Misfit:**
bypassable hosts, no containment or native-settings synchronization. PyPI HTML
could not open; its [JSON metadata](https://pypi.org/pypi/agentperm/json) and
linked repository were readable.

### 3. clash

A Rust "universal safety harness" combining policy hooks with per-command
sandboxes. It enforces decisions and can attach Landlock/Seatbelt
filesystem/network restrictions; exec matching covers only the top-level command
([README](https://github.com/empathic/clash),
[docs.rs](https://docs.rs/crate/clash)). Claude Code is supported; Pi has an
extension; Gemini, Codex, Amazon Q, OpenCode, and Copilot are "protocol ready."
Starlark `.star` compiles to JSON IR, with reusable sandboxes and
user/project/session/harness layers. **State/license:** v0.7.2 and latest commit
2026-05-14; 35 stars; Apache-2.0; explicitly unstable
([release](https://github.com/empathic/clash/releases/tag/v0.7.2)). **Reuse:**
composable policy/sandbox model, audit/explain tooling. **Misfit:** immature
non-Claude integrations and no native-config sync.

### 4. agent-perms / `agent-permissions`

A vendor-neutral schema, evaluator, codecs, and MCP sync daemon. Enforcement
comes from its evaluator, generated native configuration, or an optional Claude
print-mode permission prompt--not the kernel
([README/schema](https://github.com/Mearman/agent-permissions)). Codecs cover
Claude Code, Codex, OpenCode, Crush, Oh My Pi, and Kiro; notably, sync does
**not** write Codex files. `.agents/permissions.json` plus local JSON provides
deny-first structured rules, profiles/inheritance, conditions, roles,
delegation, sandbox/network fields, and ceiling layers. **State/license:**
v6.6.2, 2026-10-02; last commit 2026-10-06; 3 stars; Apache-2.0
([release](https://github.com/Mearman/agent-permissions/releases/tag/v6.6.2)).
**Reuse:** strongest canonical-schema candidate, conservative
unsupported-capability errors, watch/sync machinery. **Misfit:** incomplete
target coverage and no proof that declared confinement is actually enforced.

### 5. Claude Code permissions + Anthropic sandbox-runtime (`srt`)

Claude's native tool gate plus a reusable whole-process sandbox. Claude Code
enforces JSON `Tool(spec)` allow/ask/deny rules, modes, and managed settings;
its built-in sandbox covers shell commands, while `srt` wraps arbitrary
processes with bubblewrap/proxies on Linux and Seatbelt/proxies on macOS
([permissions](https://code.claude.com/docs/en/permissions),
[sandboxing](https://code.claude.com/docs/en/sandboxing), [srt
README](https://github.com/anthropics/sandbox-runtime)). SRT JSON declares
filesystem reads/writes, domains, sockets, and credentials. Claude's sandbox
auto-allow mode directly implements "more confined, fewer prompts."
**State/license:** Claude package 2.1.319; release date not shown; license field
`SEE LICENSE IN README.md` ([npm
metadata](https://registry.npmjs.org/@anthropic-ai/claude-code/latest)). SRT
0.0.81, last commit 2026-11-06, 7,023 stars, Apache-2.0, beta. **Reuse:** SRT
and the approval/confinement coupling. **Misfit:** SRT has no tool-intent policy
or native-config synchronization.

### 6. OpenAI Codex CLI

A native agent combining approvals, OS sandbox profiles, and execution-policy
command rules. Codex-only enforcement uses bubblewrap/seccomp on Linux, Seatbelt
on macOS, and Windows mechanisms
([security](https://developers.openai.com/codex/agent-approvals-security),
[profiles](https://developers.openai.com/codex/permissions)). `config.toml`
carries approval/sandbox settings and beta named profiles with path
`read`/`write`/`deny` and network domains. Starlark `.rules` files provide
`prefix_rule` with `forbidden`/`prompt`/`allow` and inline match tests
([rules](https://developers.openai.com/codex/exec-policy)). Project trust,
profiles, and administrator requirements provide tiers. **State/license:**
v0.167.0, 2026-11-06; 133,591 stars; Apache-2.0
([release](https://github.com/openai/codex/releases/tag/rust-v0.167.0)).
**Reuse:** profile schema and execpolicy design. **Misfit:** single-CLI; complex
shell scripts are not split for rule evaluation.

### 7. Gemini CLI and Antigravity/`agy`

Two separate Google-native policy/sandbox systems. Gemini uses TOML
tool/argument/command rules with `allow`/`deny`/`ask_user`, priorities, approval
modes, and Default/Extension/User/Admin tiers; Workspace policies are currently
disabled ([policy engine](https://geminicli.com/docs/reference/policy-engine/),
[sandbox](https://geminicli.com/docs/cli/sandbox/)). Antigravity instead uses
JSON `action(target)` lists, global/project presets, and
`read_file`/`write_file`/`read_url` grants that directly construct sandbox
boundaries; confined commands can auto-run
([permissions](https://antigravity.google/docs/permissions.md),
[sandbox](https://antigravity.google/docs/sandbox/)). **State/license:** Gemini
v0.67.0, 2026-11-04, 108,771 stars, Apache-2.0
([release](https://github.com/google-gemini/gemini-cli/releases/tag/v0.67.0));
agy repository, license, stars, and commit history not found. **Reuse:** admin
precedence and permission-to-sandbox mapping. **Misfit:** incompatible formats
even within one vendor.

### 8. OpenCode

OpenCode's native application-level permission gate. It enforces decisions but
has **no OS sandbox**; shell retains host filesystem/process/network authority
([permissions](https://opencode.ai/docs/permissions/)). V2 JSONC uses ordered
`{action, resource, effect}` rules, last-match-wins, covering files, shell, web,
MCP, subagents, and external directories. `agents.<id>.permissions` append
agent-specific rules; managed policies can only hard-deny. **State/license:**
v1.19.5, 2026-10-28; active development; 225,310 stars; MIT
([release](https://github.com/anomalyco/opencode/releases/tag/v1.19.5)).
**Reuse:** action/resource normalization, shell scanner, agent scoping.
**Misfit:** no containment or cross-CLI sync; its V2 schema illustrates adapter
drift facing older gperm/agent-perms mappings.

### 9. Agent Client Protocol (ACP)

A JSON-RPC editor/client-to-agent protocol with standardized permission
requests. It **does not enforce policy or sandbox agents**: requests are
advisory, and clients may auto-answer according to their own settings
([security](https://agentclientprotocol.com/protocol/v1/security), [tool
calls](https://agentclientprotocol.com/protocol/v1/tool-calls#requesting-permission)).
It works for ACP-speaking agents/clients, not specific CLIs. Versioned JSON
Schemas define `session/request_permission` and allow/reject once/always
options; there is no tool/path/network policy language or trust-tier model.
**State/license:** stable protocol v1; last commit 2026-11-07; 4,595 stars;
Apache-2.0
([repository](https://github.com/agentclientprotocol/agent-client-protocol)).
**Reuse:** approval envelope and client-side decision hook. **Misfit:** policy
contents, persistence, synchronization, and enforcement remain unspecified.

### 10. cplt

A Rust multi-agent kernel sandbox with git/gh command guards. It enforces
process-tree filesystem, network, environment, and command restrictions using
Landlock/seccomp plus optional bubblewrap on Linux and Seatbelt on macOS
([README](https://github.com/navikt/cplt),
[configuration](https://raw.githubusercontent.com/navikt/cplt/main/docs/configuration.md)).
Supports Copilot, OpenCode, Gemini, agy, Pi, Claude, goose, DeepSeek Harness,
and shells. Global/local/repository TOML covers paths, domains, ports,
environment, and strict/standard/permissive/full-trust presets. Repository
grants require `cplt trust accept`; repository denies always apply.
**State/license:** release 2026-11-06; 143 stars; MIT
([release](https://github.com/navikt/cplt/releases/tag/2026.11.06-074203-2265661)).
**Reuse:** confinement backend, reviewed repository grants, command guards.
**Misfit:** no native permission-config translation; documented Linux carve-out
limitations.

## (a) Comparison

| Name | Enforces? | CLIs | Policy format | State | Fit |
|---|---|---|---|---|---|
| gperm | Native agents only | Six | TOML profiles | v0.0.3, 2026-03-10 | Sync-layer base |
| agentperm | Hooks, no OS | Five | JSONC DSL | v0.4.0, 2026-08-28 | Shell engine/adapters |
| clash | Hooks + OS | Claude mature; others partial | Starlark -> JSON IR | v0.7.2, unstable | Policy+sandbox reference |
| agent-perms | Evaluator/native, no OS | Six codec targets | JSON/JSON Schema | v6.6.2, active | Best schema/sync candidate |
| Claude + srt | Tools + OS | Claude; srt arbitrary | JSON | Active; srt beta | Containment+tier semantics |
| Codex | Tools + OS | Codex | TOML + Starlark | v0.167.0 | Profiles/exec rules |
| Gemini + agy | Tools + OS | Gemini, agy separately | TOML; JSON | Active/current docs | Sandbox mapping only |
| OpenCode | Tools only | OpenCode | Ordered JSONC | v1.19.5 | Action/resource model |
| ACP | No; advisory | ACP implementations | JSON-RPC/Schema | Stable v1 | Approval transport |
| cplt | OS + command guards | Nine plus shell | TOML presets/rules | 2026-11-06 release | Confinement/trust backend |

## (b) Recommended pieces and remaining gap -- five sentences

Use agent-perms' JSON Schema, profiles, conditions, ceilings, and conservative
codec failures as the canonical-format starting point, adding explicit
agent-class and confinement-tier fields. Use gperm's import/check/sync model or
agent-perms' watcher as the synchronization base, with agentperm's adapters and
structural shell analysis where native rules are insufficient. Use SRT for
bubblewrap/proxy containment and borrow cplt's reviewed repository grants and
command guards, treating ACP only as an optional approval transport. Clash and
Codex execpolicy provide valuable composable policy and testable command-rule
designs, but neither supplies a neutral whole-surface control plane. The
unfilled gap is one fail-closed system that binds provider-independent agent
identity and **verified active confinement** to tool/path/command/network
grants, translates without weakening or refuses unsupported rules, detects
native drift, and prevents unsandboxed interactive sessions from inheriting
sandboxed workers' autonomy.
