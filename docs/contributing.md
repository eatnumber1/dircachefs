<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Setting up to contribute

A new contributor's path from a fresh clone to a working lane. `README.md`
says what dcfs is and how to build and test it; this page covers the
checkouts that agents and humans work in. Every step names the file or tool
that does it.

## 1. Prerequisites

- **Bazel**, through [bazelisk](https://github.com/bazelbuild/bazelisk): the
  repository pins Bazel in `.bazelversion`, and Bazel fetches and builds
  every dependency and toolchain (`README.md`, "Requirements").
- **Access to `/dev/kvm`** for the QEMU test guests. Join the group with
  `sudo usermod -aG kvm "$USER"` and log in again. The guests inherit the
  groups of Bazel's long-lived server, so run `bazel shutdown` if a server
  started before you joined the group (`README.md`, "The `kvm` group and the
  Bazel server"). Without KVM the tests fall back to software emulation and
  run 2 to 9 times slower (`README.md`, "One-time setup").
- **Root.** dcfs runs as root and has no
  unprivileged mode (`README.md`, "Requirements"); the tests run in QEMU
  guests, so your own account stays unprivileged.
- The host tools `README.md` lists under "Host requirements" and "One-time
  setup".

## 2. The main checkout

Clone the repository to `~/Sources/dircachefs`. That path is the default of
`DCFS_MAIN_REPO`, which the agent tools (`tools/agents/README.md`) read to find
the main checkout; set the variable if you clone elsewhere. Lane checkouts are
git-ignored (`/lanes/` in `.gitignore`), so `git clean -fdX` in the main
checkout deletes them.

## 3. Lanes

A lane is a long-lived `git clone` of the main checkout at
`~/Sources/dircachefs/lanes/lane-N`, for any number N (rule
`docs/rules/process/lane-clones.md`). Its `origin` is the local path, so
fetching never touches the network, and its refs are its own. It keeps its
Bazel output base and server between steps, which is why a lane is reused
and a fresh clone per job is not (`docs/rules/process/warm-lanes-only.md`).
Do not use an agent tool's worktree isolation; use the lanes.

Create a lane once, by hand, since no tool does:

```
git clone ~/Sources/dircachefs ~/Sources/dircachefs/lanes/lane-1
cd ~/Sources/dircachefs/lanes/lane-1
echo 'startup --max_idle_secs=10800' > user.bazelrc
```

then, for each step, from inside the lane, point it at main's tip on a new
branch:

```
bazel run //tools/agents:setup_lane -- --lane 1 --branch step-N.M
```

`tools/agents/setup_lane.py` fetches `main` from `DCFS_MAIN_REPO`, runs
`git checkout -B BRANCH FETCH_HEAD`, and sets `core.hooksPath` to
`tools/githooks` (the commit-message check). It refuses, and changes nothing,
when the lane does not exist, has no `user.bazelrc`, has uncommitted or
untracked files, or has something working in it (an agent the dashboard has
recorded there, or a process whose working directory is inside the lane).

### Local files (git-ignored)

- `user.bazelrc` at the root of each lane, read by `.bazelrc` through a
  `try-import` and gitignored. It holds your machine's Bazel limits (`--jobs`,
  `--local_resources`) and `startup --max_idle_secs=...`, which keeps a
  lane's server warm between steps and lets it exit when idle.
  `setup_lane.py` insists that it exists. The `echo` above writes the one line
  `docs/rules/process/lane-clones.md` requires; add your own `--jobs` and
  `--local_resources` limits to it.
- `AGENTS.local.md` and `CLAUDE.local.md` at the root (`/*.local.md` in
  `.gitignore`): your machine's rules for agents. `CLAUDE.local.md` is one
  line, `@AGENTS.local.md`, which makes Claude Code load the other file.
  Copy both into each lane that agents work in; a clone does not receive
  git-ignored files.

## 4. Claude Code: trust each lane yourself

Skip this section if you do not use Claude Code.

Claude Code applies a project's `permissions.allow` rules (dcfs's are in
`.claude/settings.json`) only after you accept its workspace trust dialog for
the folder. It keys the trust on the git repository root; a lane is a full
clone and so its own root, so the trust you gave the main checkout does not
cover it. Accept the dialog once per lane, in an interactive `claude`
started in that lane. Claude Code shows the dialog in interactive sessions
only: a `claude -p` run never shows it, and until you have accepted it
`claude -p` in that lane does not apply the project's allow rules. Source:
[Project allow rules and workspace trust][trust].

[trust]: https://code.claude.com/docs/en/permissions#project-allow-rules-and-workspace-trust

The trust decision is yours. Nothing in this repository accepts it for you,
and nothing here should be changed to get around the prompt.

## 5. Optional agent backends

The repository drives agents through `tools/agents/foreman.py` on three
backends: the Claude Code CLI, OpenCode and agy (Antigravity). Only what the
repository documents is repeated here; the details are in
`tools/agents/README.md` ("foreman"):

- OpenCode: the project's agents are the files under `.opencode/agents/` and
  its permission allowlist is in `.opencode/opencode.jsonc`; your providers
  and their credentials are OpenCode's own configuration
  (`~/.config/opencode/opencode.json`), not part of the repository.
- Claude Code: the project's rules are in `.claude/settings.json`, and the
  agents and skills under `.claude/`.
- agy: its transcripts are under `~/.gemini/antigravity-cli/brain`.
- The model chain per role is read from `~/.config/dcfs/model_chains.toml`
  (or `$DCFS_MODEL_CHAINS`), which is yours.

## 6. Before you change anything

Read `AGENTS.md`, and the indexes it names for your kind of task. Run
Bazel from inside your lane, never from the main checkout for a lane's work:
a Bazel command started in the main checkout builds the main checkout.
