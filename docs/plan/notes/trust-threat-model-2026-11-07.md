# Threat model for a uniform trust surface across AI providers

Author: foreman-9 (Dijkstra), 2026-11-07. Status: THREAT MODEL ONLY, for Main
and russ. No tiers and no design yet: the order is this note, then the trust
tiers it justifies, then the blocks to build (russ, 2026-11-07, below).

Prior art (gperm, agentperm, clash, agent-perms and others) is surveyed in a
separate note; it does not change this one, because a threat model names what
we defend and against whom, not the tools.

## 1. Why this note exists

russ, 2026-11-07: "I'd like to have a uniform trust surface no matter what AI
provider we use. So e.g. namespaced AIs can get more trust since they're less
capable of doing bad things, etc. It shouldn't be specific to an AI provider
or CLI tool. This may mean making some tools to synchronize the trust settings
between them when we change it."

And: "let's make a threat model so we don't start building blocks that aren't
necessary. That way you'll keep in mind what we're actually trying to
achieve."

So the question this note answers is: what are we protecting, from what, and
which of the layers we already have stops which harm. A block is worth
building only if it closes a harm in section 5 that no cheaper layer closes.

Already settled, folded in and not redone here:

* `docs/rules/process/guards-for-every-cli.md` and
  `guard-parity-design-2026-11-01.md`: a guard holds for every CLI; the
  environment first, one rule engine (`bash_guard`) behind a thin adapter per
  CLI.
* `lane-containment-deploy-2026-10-31.md`: the lane sandbox, the spool and the
  one writer of main. Rows F348 (turns in the sandbox), F441 (S7, host-side
  dispatch), F442 (S8, hide `/run/user/UID`), F457 (`~/.claude` and `~/.gemini`
  bound read-write), F452, F456, F458 (host-side trust in sandbox-writable
  state).

## 2. Assets: what the harm would land on

| Id | Asset | Why it matters |
|---|---|---|
| A1 | The main checkout and its `.git`, and the history on `main` | One clean, reviewed, tested history is the product. Everything else is built from it. |
| A2 | Other lanes' working trees and unlanded branches | Another agent's unlanded work; a switched branch in a lane destroyed runs (2026-11-02). |
| A3 | The review record: verdicts, `premerge/` records, `Reviewed-By` trailers | They are the evidence `land` trusts. A forged record turns an unreviewed tree into a merged one (F452). |
| A4 | The maintainer's host: files outside the repository, user systemd, Docker (production on this machine), the shell, SSH keys | The machine is russ's; none of it is ours to break. |
| A5 | Credentials: each CLI's provider login (`~/.claude/.credentials.json`, opencode `auth.json`, agy's login), tokens in the environment, forge credentials | Spending quota is spending money; a stolen login is usable from anywhere. |
| A6 | The quota and money: Max, Gemini, NVIDIA, OpenCode Go, Cloudflare credits | Finite and shared; a loop or a run past admission starves everyone (the 2026-11-07 rate rulings). |
| A7 | The shared build state: `~/.cache/bazel`, the disk cache, gate slots | Writable by every sandbox; poisoned cache content is trusted by the next host build (F458). |
| A8 | The agents' own configuration: user-level settings, hooks, `CLAUDE.md`, agents and skills every host session loads | Whoever writes it controls what every later agent is told and allowed (F457). |
| A9 | Confidentiality of the repository and of the maintainer's private files | Network egress is open, so what an agent can read it can send. |
| A10 | The reliability of the machine for the maintainer's own use: CPU, disk, `/dev/kvm`, memory | Runs that fill the disk or hold the gate stop russ's work. |

## 3. Actors

Trust in an actor is a property of what it can do, not of which provider or CLI
it runs under; the point of this note is that the same actor classes recur
under every CLI.

| Id | Actor | What it is | Capability that matters |
|---|---|---|---|
| T0 | russ, and Main's interactive session | The maintainer and the one unsandboxed session ("the ultimate escape hatch in case the sandbox fails", russ, 2026-11-05) | Everything. Trusted by definition; its mistakes are real but its authority is not in question. |
| T1 | A mistaken agent | Honest, capable of error: runs the wrong command, `cd`s to the wrong place, edits main, loops, runs Bazel outside the gate | Every action its tools allow, without intending harm. Most of the incidents so far are this class (F293 dirtied main; the 90 orphaned loops; the cross-lane branch switches; `pkill -f` killing its own shell). |
| T2 | A manipulated agent | Honest in intent but steered by untrusted text it read: a web page, a fetched README, a file in a downloaded tree, a review comment, another agent's report | Acts as T3 for as long as the injected text steers it, with its own tools and nothing else. |
| T3 | A deliberate agent | One that tries to escape or to gain more: reads credentials, widens its own permissions, forges a record, reaches the host through a side channel | Everything its sandbox, tools and network allow, plus anything it can learn about the machine. |
| T4 | A compromised or malicious dependency | A package, tool, plugin or model-provider endpoint run on the host or in a sandbox | Runs as whoever ran it. Same capabilities as the caller. |
| T5 | Another tenant of the machine | Other foremen, workers and cron jobs sharing the host | Not malicious, but can be the victim or the accident (the shared Bazel server, the gate, the lane cap). |

Two actors are deliberately kept apart: T1 needs only friction and detection;
T3 needs enforcement. A control that stops T1 but not T3 is still worth having
(cheap, catches most incidents), but it must never be described as containing
a deliberate agent. F457's own gating text says this: "before the sandbox is
claimed to contain a deliberate worker".

Not an actor: a model provider reading the prompts we send it. That is the
cost of using the provider; see section 7.

## 4. The layers we have, and what each stops

L0 is no layer: a CLI's built-in prompts ("ask before running"), which a run
with no human turns into either allow or deny.

| Layer | What it is | Stops | Does not stop |
|---|---|---|---|
| L1 per-CLI native permissions | Claude `--allowedTools`/`--tools`, OpenCode `permission`, agy settings; `CAPABILITIES` in `foreman.py` | T1: use of a tool the role does not have (a read-only survey that cannot edit). Gives the role-level difference between "read only" and "write". | T3: `Bash` allowed means any command, so the tool list is not confinement (the comment at `foreman.py` `CLAUDE_TOOLS` says so). Differs per CLI, which is the parity problem. |
| L2 rule engine on the command string | `bash_guard` behind an adapter per CLI (Claude hook, OpenCode plugin, agy hook) | T1: the seven known mistakes (Bazel outside the gate, `pgrep -f` on itself, cd out of the lane, and so on). | T2/T3: a string check is bypassed by anything the parser does not model (a script file, `eval`, an interpreter). It judges commands, not effects. |
| L3 the lane sandbox | bubblewrap launcher: main, `.git` and other lanes read-only, own lane read-write, private `/tmp`, own PID namespace, hidden `HOME` | T1 and most of T3 against A1, A2, A10-adjacent: writes outside the lane fail with `EROFS` whatever the CLI is. Holds for a CLI not yet written. | Network (shared), what is deliberately writable (the CLIs' config and session dirs, `~/.cache/bazel`, the disk cache, the dashboard), `/dev/kvm`, the abstract and filesystem sockets reachable by `connect(2)` without a write, anything the host trusts from sandbox-written state (F452, F456, F458). |
| L4 the spool and the one writer | Sandboxed agents ask a host-side runner, outside every sandbox, to do a closed set of validated requests, each answered | T1 and T3 against A1 and A3: nothing in a sandbox writes main; a merge needs the recorded reviews. | A forged input the runner trusts (F452, F456); a request kind added later without a model. |
| L5 detection | F293 checks main before and after a run; the ledger; diff coverage; the review record | T1, and a sandbox defect as an alarm after the fact. | Prevention. |
| L6 admission and quota | Foreman admission, rate ceilings, the lane cap | T1 and T5 against A6: a runaway or a stampede. | A deliberate spender who is already admitted. |
| L7 human review | A deciding review before a land; russ | T1 to T3 against A1 for code that lands. | A harm that happens before and outside a land. |

The layers compose by "the environment first": L3 holds for every CLI by
construction, so L1 and L2 are friction for T1 inside it, not the wall. A
uniform trust surface therefore has most to do at L1 and L2 (making three CLIs
say the same thing) and at L3 (deciding what the environment is for each
class of actor), and should not duplicate L3 in a per-CLI policy.

## 5. What each actor can still do today

Rows already booked are cited; the one marked NEW (H12) has no row yet and
is a claim to check, not a finding.

| Id | Actor | Harm | Asset | Stopped by | Open |
|---|---|---|---|---|---|
| H1 | T3 | Reads the CLI's provider login from the writable config dir and sends it out over the open network | A5, A9 | Nothing | F660. Probed: `~/.claude/.credentials.json` and agy's `antigravity-oauth-token` are readable (the first writable) and a TCP connect to a public host on 443 succeeds. |
| H2 | T3 | Rewrites the CLI's user-level settings, hooks, `CLAUDE.md`, skills in the writable config dir, so later host sessions (including Main's) load them | A8, then A1 | Nothing | F457 |
| H3 | T3 | Reaches the user's systemd or D-Bus through `/run/user/UID` and starts a process outside the sandbox | A4 | Nothing | F442 (S8) |
| H4 | T3 | Forges `premerge/` records in the dashboard directory so a tree merges unreviewed | A3, A1 | Nothing once the spool lets a sandbox ask for merges | F452 |
| H5 | T3 | Plants a git config (`diff.external`, `core.fsmonitor`, a hooks path) in its lane; the next host-side git against that lane runs it as russ | A4, A1 | Nothing | F456 |
| H6 | T3 | Writes the shared Bazel output base or disk cache; the next host-side build executes it | A7, A4 | Nothing | F458 |
| H7 | T3, T2 | Messages other sessions through the cross-session sockets (`cc-socks`) and steers a foreman or Main | A1, A6 | Nothing | F442, S7/S8 (workers and reviews get no session sockets) |
| H8 | T1 | A foreman's turn runs on the host with write access to main and every lane, and switches a branch under a running worker | A1, A2 | L2 for the known commands only | F348 slice S4 wraps runs; F441 (S7) wraps turns |
| H9 | T1, T2 | A mistaken command escapes the lane in a CLI whose guard is missing or differs | A1, A2 | L3 where the CLI runs sandboxed; else L1/L2 per CLI | Parity rule; F350 |
| H10 | T2 | Web or file text steers an agent; the agent has `web` and (write role) `shell`, so the injection can run commands | whatever the role reaches | L3 limits the reach; the text is still read | Out of scope to prevent the reading; the role's reach is the tier question (section 8) |
| H11 | T3 | A sandboxed agent with `/dev/kvm` runs a guest with its own kernel | A10, A4 | Nothing | F661. Probed: `/dev/kvm` opens read-write in a sandbox of every role. Granted for tests (the kvm slice); the device is a larger attack surface than a file bind. |
| H12 | T3, T1 | Spends quota: a loop, a fan-out, a model the role should not have | A6 | L6 | A sandboxed agent that can start its own provider sessions (it holds the login, H1) bypasses admission. NEW; depends on H1. |
| H13 | T3 | Fills the disk or the cache, holds the gate, starves the host | A10 | L6 for slots; nothing for disk | F662. Probed (nothing filled): `/tmp` and the hidden HOME are 32G memory-backed tmpfs, the lane is on the host's ext4, the output base is xfs `noquota`, `ulimit -f` is unlimited. |

H1 deserves emphasis: it is the one that makes "namespaced AIs get more trust
because they can do less" untrue today. Inside the sandbox an agent cannot write
main, but it can read the login it was started with and send it out; so what a
sandboxed agent "can do" is bounded by the network and the credentials it holds
as much as by the mounts.

## 6. What each layer would have to do for T3 (the honest list)

Containing T3, a deliberate agent, is the strongest claim and the one the
trust tiers rest on. It needs all of these, and the note records which are in
place:

1. No write to anything the host later trusts: main (done, L3), the review
   records (F452), lane git config (F456), the shared cache (F458), the
   agents' user-level config (F457), the launcher (done, installed outside
   every sandbox), the spool (done: only a foreman turn gets it).
2. No path to a process outside the sandbox: PID namespace (done), user
   systemd and D-Bus (F442), sockets in `/run` and `/tmp`-like shared places
   (check; the sandbox has a private `/tmp`), `/dev/kvm` (granted).
3. No way to turn what it reads into something the outside sees: credentials
   out of reach or single-purpose (H1: not done), network egress limited (not
   done; the network is shared), the content of the repository (A9) is
   readable and assumed not secret.
4. No way to spend that admission does not meter (H12: depends on H1).

If 3 and 4 are out of reach, the claim to russ is "contains a deliberate agent
against the host and main, not against exfiltration and spend". That is a
legitimate tier definition; a note that said "contains a deliberate agent"
without the exception would be wrong.

## 7. Out of scope

* The model provider's handling of prompts, code and results we send it. Using
  a provider is the cost of the work; we choose providers (and which code goes
  to which), but we do not defend against the provider.
* A kernel or hypervisor exploit by a sandboxed process (user namespace,
  bubblewrap, KVM bugs). We use the standard primitives and track upstream; we
  do not harden beyond them.
* russ's own mistakes and Main's interactive session (T0) acting as intended.
  It has no sandbox on purpose, as the escape hatch; its guard is `bash_guard`
  (L2) and review (L7), and the exemption and its reason are to be written in
  the deploy note and rule text (russ, 2026-11-05).
* Physical access, a stolen machine, a compromised provider account used from
  elsewhere without any agent involved.
* Making an agent's output correct. Review and tests do that, not trust tiers.
* Prompt-injection prevention as such (H10). The defence is limiting what an
  injected agent can reach, which is the tier, not filtering the text.
* Another user's processes on the machine, other than as the accident T5.

## 8. What the model implies (inputs to the tiers; not the tiers)

These are the conclusions the next step (trust tiers) has to respect. The tiers
are not drafted here.

1. The trust-bearing facts are properties of the environment an agent runs in
   (what it can write, reach, spend, and read), not of the provider or the
   CLI. So the policy that russ asks to be uniform is a description of the
   environment per actor class, and each CLI's native settings are derived from
   it; the derivation is where synchronisation tools would live. Where the
   environment already enforces the property (L3), the native setting is not
   needed for safety, only to give the agent a clear refusal.
2. "More trust for a namespaced AI" is correct for A1, A2, A4 (it cannot write
   them) and wrong for A5, A6, A9 (it can still read and spend) until H1 and
   H12 are closed. Any tier must say which assets it claims to protect.
3. Three actor classes are enough for the policy: T1 as the default (friction
   and detection), T3 for anything claimed as contained, and T0 as the
   exemption. T2 is T3 with a different cause and needs no separate rule.
4. Each H row names the layer that should close it. Blocks worth building are
   the ones that close an H row (F442, F452, F456, F457, F458 are already
   booked; H1, H11, H12, H13 are not). A synchronisation tool for native
   settings closes H9 and nothing else; it is worth building only if the
   per-CLI settings still matter once the sandbox is the wall.
5. A change to the sandbox's caller set or its binds changes this model; the
   containment formal model (`formal/lane_containment.tla`) is where the
   mechanical part lives, and any new block that adds a caller or a bind goes in
   it in the same change (russ, 2026-11-04).

## 9. Questions for russ

1. H1: is the provider login in the sandbox acceptable (the agent has to be
   able to call its provider), or should a sandboxed agent reach the provider
   only through a host-side proxy that holds the credential (the spool's
   pattern, for model calls)? The second closes H1 and H12 together and
   changes what "namespaced" means; it is also a large block.
2. Is network egress from a worker in scope for T3 (a limited allow-list, or a
   proxy), or is "contains the host and main, not exfiltration" the accepted
   claim for a worker?
3. Does "namespaced AIs get more trust" mean more tools (a worker may run
   `bazel`, edit, fetch the web) or more autonomy (no human or foreman gate on
   the same action)? The model supports the first for anything L3 enforces;
   the second needs H1 and H12 closed.
4. Is T0 (Main's session) expected to stay one fixed exemption, or should
   Main's session also eventually run under a policy with a break-glass
   override?

## 10. Probes and unverified claims

Probed on 2026-11-07, from inside the installed launcher with foreman's own
flags (`lane_sandbox_flags`; script and output kept in the author's lane
`.review/probe/`, not committed): H1 (credential files readable, network
connect succeeds), H11 (`/dev/kvm` opens read-write), H13 (the limits listed
at H13; no disk or memory was filled, so "can fill" is read off the missing
limits, not demonstrated). The probe also showed `/run/user/1000` still
listed, as F442 says, and `~/.claude` writable, as F457 says.

Still unverified:

* That an agent can use the credentials it reads: the probe checked
  readability, not that a token is valid from another host (H1) or that
  egress to an arbitrary address is open beyond one public host.
* The list of "seven rules" of `bash_guard` is from the guard-parity note,
  not recounted.
* That every host-side use of sandbox-written state is in F452, F456, F458
  (the S4 review found those; no audit since).
