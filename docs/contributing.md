<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Setting up to contribute

A new contributor's path from a fresh clone to a working worktree. `README.md`
says what dcfs is and how to build and test it; this page covers the
checkouts that agents and humans work in. Every step names the file or tool
that does it.

## 1. Prerequisites

- **Bazel** needs no installation: `tools/bazel` downloads the
  [bazelisk](https://github.com/bazelbuild/bazelisk) that it pins and checks its
  hash, and that downloads the Bazel 9.2.0 of `.bazelversion`. Every library
  dependency (Abseil, SQLite) is fetched and built by Bazel; dcfs makes its own
  FUSE mount, so no libfuse is needed, at build or run time. Nor is a host
  compiler, linker, or C library header or static library: the compiler is
  LLVM's release and the glibc and kernel headers are a pinned Debian sysroot
  (`third_party/llvm/README.md`).
- **Network access** once per pin. QEMU, its qboot firmware,
  the guest's busybox and the mkfs tools (`mke2fs`, `mkfs.xfs`,
  `mkfs.btrfs`) are all pinned and built by Bazel, not installed on the
  host.
- **Access to `/dev/kvm`** for the QEMU test guests. Join the group with
  `sudo usermod -aG kvm "$USER"` and log in again. The guests inherit the
  groups of Bazel's long-lived server, so run `bazel shutdown` if a server
  started before you joined the group (`docs/running-tests.md`, "The `kvm` group
  and the Bazel server"). Without KVM the tests fall back to software
  emulation and run 2 to 9 times slower (`docs/running-tests.md`, "One-time
  setup").
- **Root.** dcfs runs as root and has no
  unprivileged mode (`docs/manual.md`, "Requirements"); the tests run in QEMU
  guests, so your own account stays unprivileged.
- The host tools below, and those of `docs/running-tests.md`, "One-time
  setup".

### Host requirements

Bazel builds everything else, but a few build and test steps still use the
host's tools. This is the complete list, kept honest by running the whole
suite in a fresh GitHub-runner-like container (`act`, see
[CI](ci.md)); `.github/ci/prepare.sh` installs these
packages on a CI runner, and `cpio` besides, which nothing uses any more
(`@bedrock//test/qemu:make_guest_image` writes the guests' archives itself).

| Package (Debian/Ubuntu) | Used by | Why it is not hermetic yet |
|---|---|---|
| `libc6`, `bash`, `coreutils` | Bazel's own actions, genrules and the tools that the build makes for itself | Bazel starts the host's shell. The compiler, the linker and LLVM's other tools need none of it: their C library is pinned with them (`third_party/llvm/README.md`) |
| `coreutils` (`truncate`), `curl`, `xz-utils`, `git` | scratch-disk images, fetching, archives | universal on build hosts |

## 2. The main checkout

Clone the repository to `~/Sources/dircachefs`. Nobody works in it: linked
worktrees are added from it, and any agent may move it to GitHub's `main` by
fast-forward only (`AGENTS.md`, "How a change lands").

## 3. Git worktrees

Each change is worked on in a linked git worktree (rule
`docs/rules/process/worktrees.md`). Keep the same worktree through review so
Bazel reuses its warm output base, and remove it after the change lands
(`tools/bazel shutdown` first, then `git worktree remove`). Keep few worktrees
open at once, since each runs its own Bazel server.

Add a linked worktree on a new branch from `main` for each piece of work:

```
git -C ~/Sources/dircachefs fetch origin main
git -C ~/Sources/dircachefs worktree add -b my-branch \
    /path/to/worktree FETCH_HEAD
cd /path/to/worktree
```

Enable the commit-message check once from a worktree (worktrees share
`GIT_COMMON_DIR/hooks`):

```
tools/bazel run //tools:install_hooks
```

### Local files (git-ignored)

- `user.bazelrc` at the root of each worktree, read by `.bazelrc` through a
  `try-import` and gitignored. It holds your machine's Bazel limits (`--jobs`,
  `--local_resources`), if it needs any. No `startup` line: how long a server
  idles and how much heap it may take is `.bazelrc`'s, the same in every
  worktree.
- `AGENTS.local.md` and `CLAUDE.local.md` at the root (`/*.local.md` in
  `.gitignore`): your machine's rules for agents. `CLAUDE.local.md` is one
  line, `@AGENTS.local.md`, which makes Claude Code load the other file.
  Copy both into each worktree that agents work in; a new worktree does not
  receive git-ignored files.

## 4. Claude Code: trust each worktree yourself

Skip this section if you do not use Claude Code.

Claude Code applies a project's `permissions.allow` rules (dcfs's are in
`.claude/settings.json`) only after you accept its workspace trust dialog for
the folder. Accept the dialog once per worktree, in an interactive `claude`
started in that worktree. Claude Code shows the dialog in interactive sessions
only: a `claude -p` run never shows it, and until you have accepted it
`claude -p` in that worktree does not apply the project's allow rules. Source:
[Project allow rules and workspace trust][trust].

[trust]: https://code.claude.com/docs/en/permissions#project-allow-rules-and-workspace-trust

The trust decision is yours. Nothing in this repository accepts it for you,
and nothing here should be changed to get around the prompt.

## 5. Other agent backends

The project's agents are the files under `.claude/agents/` (Claude Code;
its permission rules are in `.claude/settings.json`) and
`.opencode/agents/` (OpenCode; its permission allowlist is in
`.opencode/opencode.jsonc`, and `OPENCODE.md` has its notes). Your providers
and their credentials are your agent's own configuration, not part of the
repository.

## 6. Before you change anything

Read `AGENTS.md`, the process on one page, and `docs/rules/authors-guide.md`
for the rules the code is held to. Run Bazel from inside your worktree, never
from the main checkout for a worktree's work: a Bazel command started in the
main checkout builds the main checkout. Start Bazel as `tools/bazel ...`
(`tools/agents/README.md`).

Format changes with `tools/bazel run //tools:format` (the pinned clang-format)
before sending them; `tools/bazel test --config=fast //tools:format_test` fails
on an unformatted file. To make `git blame` skip the one-time reformat (7.6a),
run `git config blame.ignoreRevsFile .git-blame-ignore-revs`.
