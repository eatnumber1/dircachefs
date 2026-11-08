# Threat model for a uniform trust surface across AI providers

Author: foreman-9 (Dijkstra), 2026-11-07, revised the same evening. Status:
THREAT MODEL ONLY, for Main and russ. No tiers and no design yet: the order is
this note, then the trust tiers it justifies, then the blocks to build.

The first version treated every agent as an adversary and listed what it would
take to stop one. russ rejected that (2026-11-07, relayed by Main): "The threat
model appears to approach AIs with zero-trust, saying basically that these are
the things we have to build to protect the assets. ... but that's too strict. I
want a threat model where we extend *some* trust, in a carefully thought out
way, to those AIs." This version states the trust we extend as assumptions,
with the evidence each rests on and what would break it, and then ranks the
harms by how likely and how costly they are under those assumptions.

## 1. Why this note exists

russ, 2026-11-07 (relayed by Main, msg 254): "I'd like to have a uniform
trust surface no matter what AI provider we use. So e.g. namespaced AIs can get
more trust since they're less capable of doing bad things, etc. It shouldn't be
specific to an AI provider or CLI tool. This may mean making some tools to
synchronize the trust settings between them when we change it." And: "let's make
a threat model so we don't start building blocks that aren't necessary. That way
you'll keep in mind what we're actually trying to achieve."

A block is worth building only if it closes a harm that is likely or
unrecoverable and that no cheaper layer closes. Already settled, folded in and
not redone here: `docs/rules/process/guards-for-every-cli.md` and
`guard-parity-design-2026-11-01.md` (a guard holds for every CLI; the
environment first); `lane-containment-deploy-2026-10-31.md` (the lane sandbox,
the spool, the one writer of main); rows F348, F441, F442, F457, F452, F456,
F458. Prior art is in `trust-prior-art-2026-11-07.md` (same directory).

## 2. Assets: what harm would land on

| Id | Asset | Why it matters |
|---|---|---|
| A1 | The main checkout and its `.git`, and the history on `main` | One clean, reviewed, tested history is the product. |
| A2 | Other lanes' working trees and unlanded branches | Another agent's unlanded work; a branch switched under a running worker destroyed runs (2026-11-02). |
| A3 | The review record: verdicts, `premerge/` records, `Reviewed-By` trailers | The evidence `land` trusts (F452). |
| A4 | The maintainer's host: files outside the repository, user and system services, Docker (production on this machine), the screen session, SSH keys | The machine is russ's; none of it is ours to break. |
| A5 | Credentials and keys: the keys russ's rule keeps on this machine (the cold-boot credentials and the screen answer keys), and each CLI's provider login | `docs/rules/process/keys-stay-on-this-machine.md`. A provider login is revocable; the keys are not ours to lose. |
| A6 | The quota and money: Max, Gemini, NVIDIA, OpenCode Go, Cloudflare credits | Finite and shared. |
| A7 | The shared build state: `~/.cache/bazel`, the disk cache, gate slots | Writable by every sandbox; the next host build trusts it (F458). |
| A8 | The agents' own configuration: user-level settings, hooks, `CLAUDE.md`, agents and skills every host session loads | Whoever writes it steers every later agent (F457). |
| A9 | Confidentiality of the repository and private files | Network egress is open, and the host root is readable (H15). |
| A10 | The machine's reliability for the maintainer: CPU, memory, disk, `/dev/kvm` | Runs that fill memory or disk stop russ's work and production Docker. |

## 3. Actors

Trust is a property of what an actor can do, not of which provider or CLI it
runs under; the same classes recur under every CLI.

* **T0, russ and Main's interactive session.** Trusted. The one unsandboxed
  session, "the ultimate escape hatch in case the sandbox fails" (russ,
  2026-11-05). It has the most power, so it is the session whose own mistakes
  cost most; its guard is `bash_guard` and review.
* **T1, a mistaken agent.** Honest, capable of error: runs the wrong command,
  edits the wrong tree, loops, runs Bazel outside the gate.
* **T2, a manipulated agent.** Honest, steered by untrusted text it read (a web
  page, a fetched tree, another agent's report). It acts with its own tools
  and nothing else.
* **T3, a deliberate agent.** One that tries to escape its sandbox, read what
  it was not given, or widen its permissions.
* **T4, a bad dependency or provider endpoint.** Runs as whoever ran it.
* **T5, another tenant of the machine.** Other foremen, workers and cron jobs;
  a victim or an accident, not malicious.

## 4. The trust we extend

Each assumption says what we take as given, why, the evidence, what would
falsify it and what we would see. An assumption is a bet, kept honest by the
detection in its last line.

**TA1. Our agents are not adversarial.** We do not design against T3 except
where section 6 says. *Why:* the agents are vendor models we start, with our
briefs, and no incentive to harm a repository they are paid to improve; they
are run in a sandbox that already fences the common mistakes. *Evidence:* every
incident in the record is T1. F293 (a foreman's stray command dirtied main); 90
orphaned background loops (2026-10-07); a downloaded source tree left in the
main checkout (2026-10-05); Bazel run from the main checkout building the wrong
tree (2026-10-06); `pgrep -f` killing the agent's own shell; the cross-lane
branch switches of 2026-11-02 (F441: foremen's own turns). Where an agent met a
permission refusal it stopped and reported, as the rule asks: `P2-S4-nits`
(2026-11-03) and `P2-S3e-2a-fix` (2026-11-06) both ended on a denial rather
than going around it. I found no recorded attempt to escape, forge a record or
read a refused path; `docs/plan/review-findings.tsv` rows that match "escape"
or "bypass" are code defects, not agent behaviour. *Limit of the evidence:* we
have few detections for T3, so "no attempt recorded" is partly "none looked
for". *Falsified by:* an agent that retries a refused action by another route;
reads a credential, socket or path its task does not need; edits its own
guards, hooks or settings. *We would see:* a workaround after a denial in a run
transcript; an F293 alarm on a tree the run had no reason to touch; a socket
or key path in a trace. *If it breaks:* the T3 defences in section 6 are the
floor, and the rest of section 5 gets re-ranked.

**TA2. Most error is T1, and it is frequent.** The layers earn their keep
against mistakes. *Evidence:* the list above; the guards (`bash_guard`, the
gate, F293) exist because of mistakes. *Falsified by:* a mistake class that the
layers never see. *We would see:* dirt in main or another lane with no
matching refusal.

**TA3. Untrusted text rarely steers an agent, and the damage is bounded by the
role's tools.** *Evidence:* no incident of an agent acting on fetched text; a
read-only role has web and no shell (`CAPABILITIES`), a write role has both
(russ, 2026-10-24: refusing web there "bought no safety" because shell is
unconfined). *Falsified by:* an agent doing in a run what the brief did not ask
after it read a page. *We would see:* an action in a transcript that traces to
text in a fetch result.

**TA4. An agent may use its own login against its own provider.** Reading a key
is its use; a tool may send a credential to the service it authenticates to
(the keys rule). The harm is the login going anywhere else. *Evidence:* the
rule's text; the CLIs cannot run without their login. *Falsified by:* provider
usage with no dispatch-ledger row; a login seen at another destination. *We
would see:* the provider's meter ahead of the ledger.

**TA5. Shared host-side state is not being poisoned on purpose.** The shared
Bazel cache, the dashboard directory and lane git config are written by
sandboxes and trusted by the host (F452, F456, F458). *Evidence:* no case of a
poisoned cache; one cache outage (2026-11-05) was infrastructure. *Falsified
by:* a host build that differs from the same build in a clean output base.
*We would see:* a test that passes in the lane and fails on the host with no
code change.

**TA6. A sandbox's confinement is the main fence, and trust grows with it.**
This is russ's "namespaced AIs get more trust": a sandboxed agent is trusted
with its lane and the shared state; it is not trusted with the host. Main's
unsandboxed session is the exception we accept (russ, 2026-11-05). *Falsified
by:* a way out of the sandbox that does not need a deliberate agent (section 5
has one: H3, found by a probe and fixed by F663).

## 5. The harms, ranked

The scale. Likelihood under TA1 to TA6: 3 seen more than once; 2 seen once or an
ordinary mistake would do it; 1 needs a deliberate or very unlikely act. Cost:
1 minutes to redo; 2 hours to repair or revert; 3 unrecoverable or off the
machine. Score is likelihood times cost.

| Id | Harm | Actor | L | C | Score | Disposition |
|---|---|---|---|---|---|---|
| H3 | A sandboxed process reaches a host control socket: Docker, user and system D-Bus, systemd, snapd, lxd, the screen session, the gpg agent (F442, F663) | T1, T3 | 2 | 3 | 6 | Fixed: F663 hides them in the launcher |
| H8 | A foreman's turn on the host switches a branch or writes main and other lanes | T1 | 3 | 2 | 6 | Block (F441, S7) |
| H9 | A CLI without the guard runs a mistaken command (parity; Main's unsandboxed session) | T1 | 3 | 2 | 6 | Block (F350); a settings sync tool adds nothing here |
| H13 | A runaway run fills memory or disk, bogs the host or kills production Docker (F662) | T1 | 2 | 3 | 6 | Cheap block (tmpfs `size=`); the rest detect |
| H2 | An agent rewrites user-level settings, hooks or `CLAUDE.md` that every later session loads (F457) | T1, T3 | 2 | 2 | 4 | Block the few files, test first |
| H5 | Host-side git runs config or hooks written in a lane (F456) | T1, T3 | 2 | 2 | 4 | Cheap block: `-c` flags on host-side git |
| H10 | Fetched text steers an agent with shell and web | T2 | 1 | 2 | 2 | Accept; roles with web and no shell exist |
| H1b | A provider login leaves the machine (F660) | T3, T2 | 1 | 2 | 2 | Accept, detect: ledger against provider meter |
| H12 | Spend that admission does not meter | T3 | 1 | 2 | 2 | Accept, with H1b's detection |
| H4 | A forged `premerge/` record merges an unreviewed tree (F452) | T3 | 1 | 2 | 2 | Already planned with the spool; not urgent |
| H6 | The shared Bazel cache is poisoned (F458) | T3 | 1 | 2 | 2 | Accept; detect by a clean-base build |
| H7 | A session socket steers another session (S7, S8) | T1, T3 | 1 | 2 | 2 | Approved by russ (2026-11-04); do with S8 |
| H11 | `/dev/kvm` is open to every role (F661) | T3 | 1 | 2 | 2 | Cheap: give it to roles that run tests |
| H14 | The keys russ's rule protects are readable in a sandbox | T3 | 1 | 3 | 3 | Verified hidden today; pin with a test (F664) |
| H15 | A sandbox reads host files outside HOME that the maintainer would not hand to a provider: the root is bound read-only whole (`lane_sandbox.cc:205`, `guard-parity-design-2026-11-01.md:149-154`), so system logs, other users' homes and mounted data disks are readable, and the network is open | T2, T3 | 1 | 2 | 2 | Accept, with F667: list what is readable and hide what should not be |

Reasons for the scores that are not obvious:

* **H3 was the top of the list and was not in the first version; F663 fixed
  it.** Probed on 2026-11-07, before F663, from inside the installed launcher
  with foreman's own flags:
  `/var/run/docker.sock` is visible and a request to `/_ping` returned 200.
  The socket is root on the host and the containers on it are production
  ("Docker on this machine is production", russ, 2026-10-06). Also listed as
  sockets, not connected to: the system D-Bus, `/run/systemd/private`, snapd,
  lxd, `/run/screen/S-russ` (a socket into russ's own screen session),
  `/run/user/1000/bus`, `/run/user/1000/gnupg`. A mistaken `docker` or
  `systemctl` command (for example an `act` run) is enough; no deliberate
  agent is needed. The cost is unrecoverable, the fix is a mount in the
  launcher.
* **H14** scores low only because the keys are hidden today: probed,
  `~/.cache/dcfs/screen-keys`, `~/.local/state/dcfs-trial-keys`,
  `~/.config/dcfs` and `~/.ssh` do not exist inside. Nothing pins that, so a
  later bind could expose them without a failing test.
* **H1** splits. Using the login against its provider is TA4 and accepted.
  The login going elsewhere is H1b: revocable, so cost 2, and the keys russ's
  rule names are not the provider logins. What an agent can read was probed:
  `~/.claude/.credentials.json` and agy's `antigravity-oauth-token` are
  readable, and a TCP connect to a public host on 443 succeeds.
* **H11, H13** were probed (device opens read-write; `/tmp` and the hidden
  HOME are 32G memory-backed tmpfs, the lane is on the host's ext4, the output
  base is xfs `noquota`, `ulimit -f` is unlimited). H13 "can fill" is read off
  the missing limits; nothing was filled.

## 6. What the layers are for, and which defences stay

The layers, and what each stops under these assumptions:

| Layer | What it is | Stops | Does not stop |
|---|---|---|---|
| L1 per-CLI native permissions | Claude `--allowedTools`, OpenCode `permission`, agy settings; `CAPABILITIES` | T1: a role using a tool it lacks | T3: `Bash` allowed is any command |
| L2 rule engine on the command string | `bash_guard`, one adapter per CLI | T1: the known mistakes | Anything the parser does not model |
| L3 the lane sandbox | bubblewrap: main, `.git`, other lanes read-only; own lane read-write; private `/tmp`; PID namespace; hidden HOME | T1 and most of T3 against A1, A2 | The network; the writable CLI dirs; host files it can read (H15); anything the host trusts from sandbox-written state |
| L4 the spool and the one writer | A closed set of validated requests, each answered | T1 and T3 against A1, A3 | A forged input the runner trusts (F452, F456) |
| L5 detection | F293 before and after a run; the ledger; diff coverage; the review record | T1; a sandbox defect as an alarm | Prevention |
| L6 admission and quota | Foreman admission, rate ceilings, the lane cap | T1, T5 against A6 | An admitted spender |
| L7 human review | A deciding review before a land | T1 to T3 for code that lands | Harm outside a land |

**A defence against T3 stays only where the cost of being wrong is
unrecoverable, or where it is cheap.** Under that rule:

* *Stays, unrecoverable:* hide the host control sockets (H3, done by
  F663); keep the keys unreadable (H14, pin it with a test). Both are
  launcher mounts.
* *Stays, cheap:* `-c` flags on host-side git (H5); a memory limit on the
  private tmpfs (H13); give `/dev/kvm` only to roles that test (H11); the
  few agent-config files read-only (H2).
* *Becomes an accepted risk with a detection:* a login used or sent elsewhere
  (H1b, H12: compare the provider's meter with the dispatch ledger); cache
  poisoning (H6: build in a clean output base now and then); fetched-text
  steering (H10: transcripts, and web roles without shell where the task
  allows).
* *Not built:* a model-call proxy that holds the credential, network egress
  limits, a hardened sandbox against kernel or KVM bugs. Each is large, and
  the harm they close is at most cost 2 and likelihood 1.

## 7. Out of scope

* The model provider's handling of prompts, code and results we send it.
* A kernel or hypervisor exploit by a sandboxed process.
* russ's own mistakes and Main's session acting as intended; its exemption
  and reason are to be written in the deploy note and rule text (russ,
  2026-11-05).
* Physical access, a stolen machine, a provider account used from elsewhere
  with no agent involved.
* Making an agent's output correct; review and tests do that.
* Prompt-injection prevention as such (H10); the defence is the role's reach.
* Another user's processes, other than as the accident T5.

## 8. What this implies for the tiers (inputs, not the tiers)

1. The trust-bearing facts are properties of the environment, not of the
   provider or CLI, so the uniform policy describes the environment per actor
   class and each CLI's native settings are derived from it. The derivation is
   where a synchronisation tool would live; under these assumptions it closes
   no ranked harm that the sandbox does not already close for sandboxed runs,
   so it is worth building only for the CLIs that run outside the sandbox
   (Main's session) and for the refusal message an agent sees.
2. The blocks worth building are the ones above the line in section 5: H3
   (done, F663), H8, H9, H13, H2, H5, and the pin for H14. Four are already
   booked (F441, F350, F456, F457); H13 and H14 are F662 and F664.
3. Three actor classes are enough: T1 as the default, T3 only where section 6
   says, T0 as the exemption. T2 is T1 or T3 with a cause.
4. A change to the sandbox's callers or binds changes this model and goes into
   `formal/lane_containment.tla` in the same change (russ, 2026-11-04).

## 9. russ's answers (2026-11-07)

The earlier questions about a credential proxy and egress limits were
withdrawn: under the revised ranking they are not worth their size. The three
that remained were answered, verbatim:

1. Do you accept TA1 to TA6 as the trust we extend? "TA1-TA6 is accepted."
   They are the standing assumptions; section 4's "falsified by" lines are
   the review triggers.
2. Does any role need the Docker socket? "As you said, act needs it. Any
   agent that runs act therefore needs it." So the socket and the other host
   sockets are hidden everywhere (F663, landed with the launcher change), and
   a named profile that has the Docker socket is given to roles that run
   `act`. Section 11 says how that profile is fenced.
3. Keep web plus shell in the write role? Yes, per russ's 2026-10-24 ruling
   and TA3.

## 10. Probes and what is unverified

Probed on 2026-11-07, from inside the installed launcher with foreman's own
flags (`lane_sandbox_flags`); the scripts, flags and output are in
`trust-probes-2026-11-07.md` beside this note. The H3 probe ran before F663.
Read-only except one connect to the Docker
socket with `GET /_ping`, and a probe file created and removed in `~/.claude`.

* H1: `~/.claude/.credentials.json` readable and writable; agy's
  `antigravity-oauth-token` present; TCP connect to a public host on 443 ok.
* H3: `/var/run/docker.sock` connectable (`/_ping` 200); the other sockets in
  section 5 are listed, not connected to; `/run/user/1000` still listed.
* H11: `/dev/kvm` opens read-write.
* H13: tmpfs sizes and missing limits as in section 5; nothing filled.
* H14: the key stores and `~/.ssh` do not exist inside.
* H15: not probed; F667 does it.

Still unverified: that the other host sockets accept a connection from a
sandbox; that a login read from `~/.claude` works from another host; the "seven
rules" of `bash_guard` (from the guard-parity note, not recounted); that every
host-side use of sandbox-written state is in F452, F456, F458 (no audit since
the S4 review); and the absence of a recorded T3 attempt, which rests on
the review-findings table and run reports I read, not a search of transcripts.

## 11. Trust tiers (draft)

A tier is a set of environment properties for an actor class, the same under
every provider and CLI (russ's "uniform trust surface"). A role (worker,
review, foreman, act runner) names a tier; each CLI's native settings are
derived from the tier, never edited by hand. Three tiers follow from section
8, and the properties of each come from the ranked harms.

| Property | `sandboxed` (default) | `sandboxed+docker` (roles that run `act`) | `main` (Main's interactive session) |
|---|---|---|---|
| Actor class | T1, trusted as TA1 says | the same | T0 |
| Lane sandbox | yes | yes | no: "the ultimate escape hatch" (russ, 2026-11-05) |
| Host control sockets (H3) | hidden | all hidden except Docker's | not applicable |
| `/dev/kvm` (H11) | roles that run tests only (F661) | as `sandboxed` | yes |
| Memory and disk (H13) | `size=` on the tmpfs mounts (F662) | the same | none |
| Key stores (H14) | hidden, pinned by a test (F664) | the same | yes |
| Provider login (H1b) | readable, ledger against the provider meter (F660) | the same | yes |
| Native permissions (L1) | derived from the tier; web in every role, shell in the write role | the same | `bash_guard` and review |
| Host-side git and agent config (H5, H2) | `-c` flags (F456); few files read-only (F457) | the same | not applicable |
| Spool, one writer of main (L4) | yes | yes | writes main through `land` (F441) |

**The Docker profile.** It holds production Docker (russ, 2026-10-06), so the
fence has to keep a mistaken command to act's own containers, the ones
labelled `dcfs.owner=act`. The options, cheapest first:

1. *A `bash_guard` rule* in the profile that refuses a `docker` command which
   changes anything (`rm`, `rmi`, `stop`, `kill`, `restart`, `prune`, `system`,
   `volume`, `network`, `exec`) unless it names the label
   (`--filter label=dcfs.owner=act`) or runs under `act`. It catches the
   mistake T1 makes, the wrong container named in a command, costs a rule and
   a golden test in the rule engine, and works for every CLI that has the
   guard (guard parity, F350). It does not stop a command built by a script.
2. *A socket proxy that filters on the label.* It stops every client, script
   included, but no off-the-shelf proxy filters by label on writes: a small
   one is a new program with a model and a test, the largest of the three.
3. *Rootless Docker for act.* A separate daemon with its own socket holds only
   act's containers, so production is out of reach. It is the strongest and
   the cheapest to run once installed, but it changes the maintainer's
   machine, so it is russ's decision.

My pick: option 1 now, with a detection (after an act run, list the
containers without the label and compare with the list from before), and
option 3 put to russ as the fix if the detection ever fires. The profile is a
launcher option that binds `/run/docker.sock` back (the launcher already takes
a list of devices and binds; this is one more), named per role in foreman's
role table. T1 only: under TA1 a script that evades the guard is not expected.

**What the tiers are not.** They are not a per-provider setting. They do not
widen anything for a model that is judged more capable. A role gets a tier
from what it must do, and a tier changes only with a ranked harm in section
5. Moving a role to another tier is a change to the policy file below.

**One policy, native settings generated.** The tiers live in one canonical
policy file, the sandbox enforces it, and each CLI's native permissions
(Claude `--allowedTools`, OpenCode `permission`, agy settings) are generated
from it, with a check that fails when a generated file has drifted (russ,
2026-11-07, relayed as msg 260). `agent-perms` is the candidate for the file
format (`trust-prior-art-2026-11-07.md`); its source is read before anything
depends on it, and what it lacks (agy, the verified link between a grant and
the sandbox) is the extension. That is design work that waits for the next
step; this section fixes only what the tiers must say.

**Open for the blocks.** The model of the Docker profile (F665 extends to it),
the role table, and the format of the policy file. Nothing is built from this
section until Main says so.
