<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Setting up to contribute

A new contributor's path from a fresh clone to a working lane. `README.md`
says what dcfs is and how to build and test it; this page covers the
checkouts that agents and humans work in. Every step names the file or tool
that does it.

## 1. Prerequisites

- **Bazel**, through
  [bazelisk](https://github.com/bazelbuild/bazelisk) (the repository pins
  Bazel 9.2.0 in `.bazelversion`). Every library dependency (Abseil,
  SQLite) is fetched and built by Bazel; dcfs makes its own FUSE mount, so
  no libfuse is needed, at build or run time. Nor is a host compiler,
  linker, or C library header or static library: the compiler is LLVM's
  release and the glibc and kernel headers are a pinned Debian sysroot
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
(`test/qemu/scripts/mkinitramfs.sh` packs with busybox's own).

| Package (Debian/Ubuntu) | Used by | Why it is not hermetic yet |
|---|---|---|
| `libc6` 2.36 or newer, `bash`, `coreutils` (`mktemp`, `realpath`, `rm`) | running the pinned clang, lld and llvm-nm (their ELF interpreter is the host's), and the toolchain's `cc_wrapper.sh` | the release's binaries are glibc programs and Bazel's own actions run on the host's shell and libc; everything else they need (libstdc++, libgcc_s, zlib, libxml2, ICU, liblzma; the glibc headers and static libraries and the Linux UAPI headers the targets build against) is pinned and fetched by Bazel (`third_party/llvm/README.md`, step 7.1b) |
| `python3` | the `osv` CI job's SBOM generator (`.github/ci/osv.sh`); Bazel's own Python is hermetic | universal on build hosts |
| `coreutils` (`truncate`), `curl`, `xz-utils`, `git` | scratch-disk images, fetching, archives | universal on build hosts |

## 2. The main checkout

Clone the repository to `~/Sources/dircachefs`. Nobody works in it: it is
where lanes are cloned from and where main moves by a fast-forward
(`AGENTS.md`, "How a change lands"). Lane checkouts are git-ignored
(`/lanes/` in `.gitignore`), so `git clean -fdX` in the main checkout deletes
them.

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
bazel run //tools:install_hooks
```

`//tools:install_hooks` (`tools/install_hooks.cc`) enables the commit-message
check in that checkout. Then, for each piece of work, from inside the lane,
point it at main's tip on a new branch:

```
git fetch -q ~/Sources/dircachefs main
git switch -C my-branch FETCH_HEAD
```

### Local files (git-ignored)

- `user.bazelrc` at the root of each lane, read by `.bazelrc` through a
  `try-import` and gitignored. It holds your machine's Bazel limits (`--jobs`,
  `--local_resources`), if it needs any. No `startup` line: how long a server
  idles and how much heap it may take is `.bazelrc`'s, the same in every lane.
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

## 5. Other agent backends

The project's agents are the files under `.claude/agents/` (Claude Code;
its permission rules are in `.claude/settings.json`) and
`.opencode/agents/` (OpenCode; its permission allowlist is in
`.opencode/opencode.jsonc`, and `OPENCODE.md` has its notes). Your providers
and their credentials are your agent's own configuration, not part of the
repository.

## 6. Before you change anything

Read `AGENTS.md`, the process on one page, and `docs/rules/authors-guide.md`
for the rules the code is held to. Run Bazel from inside your lane, never
from the main checkout for a lane's work: a Bazel command started in the
main checkout builds the main checkout. Agents start Bazel through
`python3 -I tools/agents/bazel_gate.py bazel ...` (`tools/agents/README.md`).

Format changes with `bazel run //tools:format` (the pinned clang-format)
before sending them; `bazel test --config=fast //tools:format_test` fails on
an unformatted file. To make `git blame` skip the one-time reformat
(7.6a), run `git config blame.ignoreRevsFile .git-blame-ignore-revs`.
