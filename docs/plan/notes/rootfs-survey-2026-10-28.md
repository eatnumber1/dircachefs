I'll resume from the checkpoint. Let me start with the prior-art probe report
and the Alpine/Bazel toolchain files, plus locate the docs I still need to
actually read.

I have the prior-art probe report and the toolchain files. Now let me locate the
Bazel cache docs and the bwrap man page that I must actually read, and start the
Q3 credential files.

The `.review` dir is hidden from default globs. Let me read the `man/` and
`bwrap-src/` directories directly.

`bwrap.xml` is the man-page source. Let me read it, plus the pid_namespaces man
page, and search for any local copy of the Bazel cache docs.

I've now actually read the bwrap man page (`bwrap.xml`, the man-page source for
bubblewrap 0.12.0). Now let me hunt for a local copy of the Bazel cache docs and
read the in-repo docs that describe the caches.

No local copy of the Bazel docs in the repo. Let me check the bazelisk cache,
read the perf-spike cache section, and grep for the credential/endpoint handling
that Q3 needs.

Now I have the credential/endpoint map. Let me read the meter readers (how they
obtain credentials) and the Claude settings.

I'll continue from the checkpoint. Let me verify the current state and read the
remaining files for Q3 and Q1.

The `.review` directory has a `rootfs-survey/` subdirectory — let me check if a
report already exists there, and continue reading the remaining Q3 files.

The `.review/rootfs-survey/` directory exists with a brief and log — let me
check whether a prior report run exists there, and read the remaining Q3 files.

Resuming from checkpoint. Next: read the Q3 remainder (citation_screen.py,
opencode.jsonc, claude_usage.py) and Q1 remainder (user.bazelrc, AGENTS.md,
CLAUDE.md, process docs, CI workflow, qemu README). Batching independent reads:

Now the remaining Q1 docs and claude_usage.py:

I have the CI cache picture. Let me finish process.md (from line 800) and read
claude_usage.py for Q3 completeness:

I'll verify the key citations before writing the report, starting with the most
heavily cited files.

F207 verified at followups.tsv:190. Now verifying the toolchain and cache
citations:

Now verifying MODULE.bazel sections and the lane-13 probe report:

Now verifying bwrap.xml key sections and the remaining Q1/Q3 citations:

Now verifying Q3 credential citations and process.md sections:

Now locating the exact Q3 call sites in foreman.py, dashboard_lanes.py,
merge_lane.py, citation_screen.py, and claude_usage.py:

Final verification batch before writing:

One last check — confirming the bwrap/lane sandbox code location claim:

Brief confirmed. Spot-checking the highest-risk citations before writing the
report.

Confirmed. Continuing spot-checks on the tools/agents files.

All bwrap.xml citations verified. Checking the remaining items: .bazelrc agent
config, the perf-spike note, docs/design.md, and bazel_downloader.cfg.

One last check on .bazelrc line 12 (the JVM claim):

All citations verified. Writing the report now.

That's a prior worker's transcript (no report was produced). Writing the final
report now.

I'll re-read the brief to make sure the report answers the exact questions, and
confirm the current state of the survey directory.

The brief is confirmed, and `report.md` doesn't exist yet. Before writing, let
me do a final spot-check on the three anchor sources I'll quote most heavily:
the F207 ruling, the lane-13 probe report, and the bwrap man page source.

All anchor sources check out: the F207 ruling at `docs/plan/followups.tsv:190`
(quoted fragments all verified against the line I just read), F213 at `:196`,
the lane-13 probe report layout, and the bwrap.xml description sections. All
citations were already line-verified in the prior session. Writing the report
now — since this run has no write tool, the report below is the run's output and
ends with `JOB-COMPLETE` as its final line.

# Hermetic dcfs lane root filesystem — survey report

**Scope.** Read-only survey of the lane-14 checkout of dcfs, answering the three
questions in `.review/rootfs-survey/brief.md`: (1) which pinned Alpine packages
a lane needs, (2) how Bazel's repository and disk caches are shared between host
and lanes, (3) how credentials and the network are passed in deliberately. No
file was modified and no Bazel command was run; this report is the only output.
No permission denials were encountered.

**Governing ruling (F207).** `docs/plan/followups.tsv:190` records Russ's ruling
(2026-10-26); key parts, verbatim:

> "The lane root filesystem is pinned Alpine (git, python3, nodejs, pinned agent
CLIs, bazelisk and its Bazel); nothing comes from the host /usr. Host
dependencies are kernel interfaces only: namespaces, cgroup v2 and its
delegation (decide: delegated subtree, root launcher, or one-time setup),
/dev/kvm, network, and credentials passed in deliberately. … The launcher is
bubblewrap from a pinned Alpine package (or built from source against musl), or
a small C++ launcher only if bubblewrap cannot express a model channel. … Design
up front: the Bazel repository and disk caches are shared between lanes
(read-only or through a cache process), not copied per lane. … Steps 7-8 then
delete the bash_guard and process rules that isolation makes facts (stay in
lane, cd into lane, main-checkout Bazel, pkill-self, orphan loops)."

**Source notes.**
- **bwrap man page.** Read as `bwrap.xml` in the bubblewrap 0.12.0 source tree
  at `lanes/lane-13/.review/f207-src/bwrap-src/bubblewrap-0.12.0/bwrap.xml`.
  That version matches the pinned package `bubblewrap-static-0.12.0-r0` on
  Alpine v3.24 (`third_party/alpine/README.md:54-66` for the
  `@alpine_bubblewrap//:root/usr/bin/bwrap.static` label;
  `lanes/lane-13/.review/f207-namespaces-probe-report.md:19-29` for the fetched,
  RSA-verified apk). All `bwrap.xml` line citations below are to that file;
  wording is as read.
- **Bazel docs.** No local copy of Bazel's official docs exists in the approved
  trees and there is no web access. Bazel behavior is cited by page/section of
  `https://bazel.build/remote/caching` (the in-repo pointer is
  `docs/plan/followups.tsv:196`, F213) with exact wording marked UNVERIFIED;
  flag semantics are grounded in in-repo docs (`.bazelrc`,
  `.github/workflows/ci.yml`, `docs/plan/notes/ci-profile-2026-10-09.md`).
- **Prior probe.** `lanes/lane-13/.review/f207-namespaces-probe-report.md` (F207
  Step 1, namespaces-only bwrap probe) is cited as prior evidence; it is a
  lane-13 artifact, not a lane-14 file.
- Per the brief, `tools/`, `.bazelrc`, `MODULE.bazel`, BUILD files,
  `tools/agents/` and `docs/design.md` were read; the findings below are the
  ones with citable evidence. Notably, `tools/agents/` contains no bwrap/lane
  sandbox code on main (finding 1.5); the F207 slice 2 launcher lives only in
  lane-13, branch `step-F207-s2-r4`, not merged.

## Q1 — Which pinned Alpine packages a lane needs

### 1.1 The ruling's required set

`docs/plan/followups.tsv:190` names the lane root filesystem contents: **git,
python3, nodejs, the pinned agent CLIs, bazelisk and its Bazel**. What each is
used for today:

| Package | Used by | Evidence |
|---|---|---|
| git | foreman's branch setup/checks (fetch/checkout/config/rev-parse) | `tools/agents/foreman.py:1238-1276` (`check_git_branch`), `:1279-1300` (`setup_git_branch`; fetch `:1252`, checkout `:1288`, config `:1294`, rev-parse `:1298-1300`); default `git_bin="git"` `:3532` |
| python3 | all of `tools/agents/` (foreman, dashboard, meters, guards) | e.g. `tools/agents/foreman.py:632-642`; `tools/agents/claude_usage.py:14` (`python3 -I` invocation); pools.toml key `python3` (`docs/plan/phases/25-style-convergence.md:4226-4243`) |
| nodejs | required by the ruling; opencode does **not** need it at runtime (compiled Bun binary, `docs/plan/notes/25.90-survey-2026-10-22.md:13-14`); whether the other agent CLIs need a node runtime is UNVERIFIED (install locations unknown, 1.4) | `docs/plan/followups.tsv:190` |
| Agent CLIs (opencode, claude, agy, codex) | foreman/dashboard launch them by bare PATH name | `tools/agents/foreman.py:3531` (`agy`), `:3541` (`claude`), `:3549` (`opencode`); `tools/agents/dashboard.py:148` (TOOLS) |
| bazelisk + Bazel | builds/tests; `.bazelversion` = 9.2.0 | `.bazelversion`; lane-13 probe ro-bound the bazelisk-cached Bazel 9.2.0 binary (`lanes/lane-13/.review/f207-namespaces-probe-report.md:51-52`) |

### 1.2 Host binaries and paths Bazel and the dcfs build reach today

The definitive in-repo list is `third_party/llvm/README.md:108-135` ("What is
still the host's"):

| Host piece | What uses it | Citation |
|---|---|---|
| glibc runtime, version ≥ 2.36 | Bazel-built LLVM toolchain binaries execute on the host glibc | `third_party/llvm/README.md:120-125` |
| `bash`, `mktemp`, `realpath`, `rm` | `cc_wrapper.sh`, the wrapper Bazel uses for C++ compilations | `third_party/llvm/README.md:126-127` |
| `/bin/sh`, `dirname` | the Alpine package wrappers | `third_party/llvm/README.md:128-129` |
| host `python3` (glibc) | python-build-standalone runs `extract.py`/`apk.py` on the host during fetch | `third_party/llvm/README.md:130-132` |
| `tar`, `grep` | rules_distroless | `third_party/llvm/README.md:133-135` |

Bazel itself and its configuration:

- Bazel runs on a JVM: `.bazelrc:8-12` carries the comment about "Bazel's Java
  downloader" and sets
  `startup --host_jvm_args=-Djava.net.preferIPv4Stack=true`. Where the JVM/JDK
  that runs Bazel comes from is UNVERIFIED (the repo does fetch `remotejdk21`
  for Java targets, `MODULE.bazel:165-166`; that is a build-input JDK, not
  evidence about the launcher's JVM). The lane-13 probe used the bazelisk-cached
  Bazel 9.2.0 binary
  (`lanes/lane-13/.review/f207-namespaces-probe-report.md:51-52`).
- `.bazelrc:25` — no host C++ toolchain is configured; `.bazelrc:33` — empty
  `ANDROID_HOME`; `.bazelrc:21` — downloader config `tools/bazel_downloader.cfg`
  (7 lines, one URL rewrite); `.bazelrc:164-166` —
  `try-import %workspace%/user.bazelrc`; `user.bazelrc` (14 lines) sets
  `max_idle_secs=10800` (`:1`), `-Xmx3g` (`:2`), `memory=20000` (`:3`), `jobs=4`
  (`:4`), `local_test_jobs=2` (`:5`), `cpu=4` (`:6`), quiet-output inlines
  (`:9-13`).

QEMU test host prerequisites (`test/qemu/README.md`):

- Every test boots the kernel under QEMU as root, using KVM when available else
  TCG (`test/qemu/README.md:3-8`).
- The QEMU/kernel/fstools inputs are Alpine packages, not host tools (`:14-21`).
- `truncate` on the host prepares images (`:23-29`).
- A writable `/dev/kvm` is the host dependency for KVM acceleration (`:30-36`).
- One-time network access to `snapshot.debian.org` (`:37-41`) and
  `cloud.debian.org` (`:42-45`) for guest image fetch.

Extra host paths the lane-13 probe found the sandbox needed beyond the brief
(`lanes/lane-13/.review/f207-namespaces-probe-report.md:53-56`):

- `/etc/os-release` — without it Bazel fails with
  `UNEXPECTED_ANALYSIS_EXCEPTION` (visible only in `java.log`, hidden by the UI
  filters).
- `/etc/alternatives` — `awk` is a symlink into it; `kvm_boot_test` exited 127
  `awk: not found` without it.

### 1.3 Alpine packages already pinned in `MODULE.bazel`

The complete set of `alpine_package(` calls (grep-verified, 11) — the existing
pinned-Alpine infrastructure, mostly for the QEMU/test side:

| Package | MODULE.bazel lines | Role |
|---|---|---|
| linux-virt | :279-283 | kernel for QEMU tests |
| qemu-system-x86_64 | :288-301 | QEMU system emulator |
| qemu-img | :307-313 | image tooling |
| fstools | :315-331 | guest filesystem tooling |
| busybox-static | :333-338 | static busybox |
| bubblewrap-static | :340-350 | the launcher binary (`@alpine_bubblewrap//:root/usr/bin/bwrap.static`, `third_party/alpine/README.md:54-66`) |
| strace | :352-359 | tracing |
| device-mapper | :362-372 | device-mapper tooling |
| xfstests tools | :374-465 | filesystem test tools |
| gawk | :467-478 | awk |
| patchelf | :490-496 | ELF patching |

The Alpine index is pinned to branch v3.24 (`MODULE.bazel:274-277`,
`alpine_index`); the pin-is-the-branch policy is
`third_party/alpine/README.md:7-15`, RSA verification `:22-43`, keys `:106-117`.
Note that **git, python3, nodejs and bazelisk are not in this set** — they are
host tools today and the ruling requires them to become pinned Alpine packages
in the lane root filesystem (`docs/plan/followups.tsv:190`).

### 1.4 Agent CLI provenance (today)

- foreman resolves CLIs by bare PATH name with defaults `agy_bin="agy"`
  (`tools/agents/foreman.py:3531`), `git_bin="git"` (`:3532`),
  `claude_bin="claude"` (`:3541`), `bash_bin="bash"` (`:3547`),
  `bazel_bin="bazel"` (`:3548`), `opencode_bin="opencode"` (`:3549`).
- The dashboard resolves tools via `pools.toml` (`~/.config/dcfs/pools.toml` or
  `$DCFS_POOLS`), keys `opencode`, `claude`, `agy`, `git`, `python3`
  (`docs/plan/phases/25-style-convergence.md:4226-4243`);
  `tools/agents/dashboard.py:148` (TOOLS), `:212-213` (pools path), `:235-242`
  (`run()` resolution).
- opencode is verified as the installed compiled Bun binary
  `~/.npm-packages/lib/node_modules/@opencode/cli/bin/opencode.exe`
  (`docs/plan/notes/25.90-survey-2026-10-22.md:13-14`), with
  `~/.npm-packages/bin` on PATH for shells/foreman
  (`docs/plan/phases/25-style-convergence.md:4228-4232`).
- Host install locations of the claude, codex and agy CLIs: UNVERIFIED.

### 1.5 Finding: no bwrap/lane sandbox code in `tools/agents/` on main

The brief pointed at "the bwrap/lane sandbox code under tools/agents/". There is
none on main: no `lane_sandbox.*` files exist (grep-confirmed), and the only
"sandbox" mentions in `tools/agents/` are unrelated — the agy `--sandbox` flag
(`tools/agents/dashboard_lanes.py:1278-1294`, `tools/agents/README.md:259`),
`tools/agents/foreman_opencode.cc:171`, `tools/agents/foreman.py:759`, and
README sandbox text at `tools/agents/README.md:1741` (the post-turn check "is …
not a sandbox"), `:1779` (tool permissions are "not an OS-level read-only
sandbox") and `:3494-3495` (Bazel-sandbox text). The only in-repo bwrap code is
the `third_party/alpine` fetch rule and its `bwrap_test`. The F207 slice 2
launcher exists only in lane-13: `lanes/lane-13/tools/agents/` on branch
`step-F207-s2-r4` holds `lane_sandbox.{h,cc}`, `lane_sandbox_pinned.{h,cc}`,
`lane_sandbox_main.cc` (the `lane_sandbox_launcher` /
`lane_sandbox_launcher_static` targets, the argv/launcher/guest tests, and
`testonly/lane_sandbox_probe.cc`); it is not merged into main and is not present
in lane-14. The bwrap probe artifacts live in lane-13's `.review/` tree.

## Q2 — Sharing Bazel's repository and disk caches between host and lanes

### 2.1 Today: one shared, read-writable cache on the host

- The disk cache is `~/.cache/bazel-disk-cache` (`.bazelrc:35`) with a 150 GB
  idle GC (`.bazelrc:36-38`). There is **no** `--repository_cache` line in
  `.bazelrc`.
- All lane checkouts share the disk cache and the download cache
  (`docs/rules/process/lane-clones.md:26-28`), with `user.bazelrc`
  `max_idle_secs=10800` (`docs/rules/process/lane-clones.md:29-30`; identical
  text at `docs/plan/process.md:52-69`).
- A repository cache was proposed but is not configured:
  `docs/plan/notes/perf-spike-2026-10-24.md:301-319` (Fix 3) proposes
  `common --repository_cache=~/.cache/bazel-repo-cache` plus
  `--experimental_repository_cache_hardlinks`; it is a proposal only and is not
  in `.bazelrc`.

### 2.2 The CI pattern (the production reference for sharing)

`.github/workflows/ci.yml:29-91` (header) documents the mechanics:

- The disk cache is content-addressed, keys end in the commit, `restore-keys`
  prefix `bazel-disk-v2-` (`:29-34`); a 14-key × 4 GiB trim against a 10 GB
  quota (`:43-56`).
- The trim step uses Bazel's own disk-cache GC flag, "which acts only while the
  server idles" (`:58-60`); the same idle-only behavior is recorded in
  `docs/plan/followups.tsv:196` (F213), citing `bazel.build/remote/caching`.
- The repository cache is keyed by `MODULE.bazel.lock` alone and saved on miss
  (`:69-74`).
- The extracted `@dcfs_llvm` tree is cached under `bazel-llvm-<hash>` with
  marker validation, because "Bazel's repo contents cache cannot hold it (only
  http_archive repositories become entries there)" (`:76-91`).

`docs/plan/notes/ci-profile-2026-10-09.md:55-96` gives the key shapes and
semantics: repo cache key `bazel-repo-<hash of MODULE.bazel.lock>` (`:55-57`);
disk cache + bazelisk key `bazel-<job>-<hash>-<sha>` (`:57-58`);
`--repo_contents_cache=$HOME/.cache/bazel-repo-contents` (`:60-63`); in Bazel 9
a contents-cache entry is the hash of the repo rule inputs (`:73-79`);
`external/` marker validation (`:89-93`); `--repository_cache` holds only
archives (`:94-96`).

### 2.3 Prior evidence: the lane-13 rw-bind probe

`lanes/lane-13/.review/f207-namespaces-probe-report.md` (namespaces-only probe,
pinned `bwrap.static` 0.12.0):

- Bind layout (`:39-56`): tmpfs root, `--ro-bind /usr`, `/etc` binds,
  `--bind ~/.cache/bazel ~/.cache/bazel` **rw, shared, not copied** (`:49-50`),
  `--ro-bind ~/.claude/.credentials.json` (`:51`), the bazelisk-cached Bazel
  9.2.0 binary ro-bound at `/opt/probe/bin/bazel` (`:51-52`).
- Checks 1-2 PASS (`:12-13`): `/dev/kvm` + a genuine QEMU guest test, and
  `bazel test` in the sandbox with Bazel's own linux-sandbox nested — i.e. Bazel
  works against a shared rw `~/.cache/bazel` inside bwrap.
- Check 3b leak (`:127-135`): with the whole `~/.cache/bazel` bound rw, 45
  output bases were visible and the sandbox could see and write other lanes'
  output bases (also in the verdict table, `:14`).
- Shared server state (`:198-201`): the shared output base means shared
  `server.pid.txt`/`java.log`; host-vs-sandbox Bazel server contention on it was
  untested (`:202-205`).
- Check 4 (kill the bwrap PID, every descendant ends) is NOT DONE/BLOCKED
  (`:15`, `:141-194`).

### 2.4 Options, with doc citations

**Option A — read-only bind.** bwrap: the `--ro-bind` option, which bind-mounts
a host path into the sandbox read-only (`bwrap.xml:307-309`). Bazel docs: the
disk-cache and repository-cache sections of `https://bazel.build/remote/caching`
(wording UNVERIFIED). Consequences:

- A ro cache is hit-only: Bazel can read entries but cannot write new ones;
  whether a failed cache save is an error or a warning is UNVERIFIED.
- The 150 GB idle GC (`.bazelrc:36-38`; `ci.yml:58-60`, "acts only while the
  server idles") is a write path and cannot run against a ro mount.
- Matches the ruling's "read-only" alternative (`docs/plan/followups.tsv:190`).

**Option B — read-write bind.** bwrap: the `--bind` option, which bind-mounts a
host path into the sandbox read-write (`bwrap.xml:291-293`). Bazel docs: same
page, disk-cache/repository-cache sections (wording UNVERIFIED). Consequences:

- Proven to work: lane-13 checks 1-2
  (`lanes/lane-13/.review/f207-namespaces-probe-report.md:12-13`).
- Leaks other lanes' output bases when the whole `~/.cache/bazel` is bound (3b,
  `:127-135`) and shares `server.pid.txt`/`java.log` (`:198-201`).
- The probe bound all of `~/.cache/bazel` (`:49-50`); whether a narrower rw bind
  of just `~/.cache/bazel-disk-cache` avoids the output-base leak is UNVERIFIED.
- Consistent with the ruling's "shared between lanes … not copied per lane"
  (`docs/plan/followups.tsv:190`).

**Option C — a cache process.** The ruling's other alternative
(`docs/plan/followups.tsv:190`: "read-only or through a cache process"). No
implementation exists in the repo (design space only; UNVERIFIED). Relevant
bwrap primitives for wiring one: `--unshare-net` (`bwrap.xml:138-140`),
`--share-net` (`:158-160`), `--unshare-all` (`:154-156`), and `--json-status-fd`
for machine-readable child/namespace status (`:547-566`). Bazel docs: the
remote-cache section of `https://bazel.build/remote/caching` (wording
UNVERIFIED) is the client/server model such a process would implement.

## Q3 — Credentials and network, passed in deliberately

### 3.1 Model endpoints and the OpenCode sqlite credential store

The three quota meters each read the OpenCode CLI's sqlite store **read-only**
and never print the secret:

| File | Endpoint(s) | DB path | Notable handling |
|---|---|---|---|
| `tools/agents/openrouter_meter.py` | `https://openrouter.ai/api/v1/`, `https://api.deepseek.com/` (`:39-40`) | `~/.local/share/opencode/opencode.db` (`:64-65`), opened `mode=ro` (`:71`) | `Credential` dataclass `repr=False` (`:59-61`); `RefuseRedirects` opener (`:100-104`, `:114`) so `Authorization` is never forwarded on 3xx; Bearer header (`:111`) |
| `tools/agents/opencode_go.py` | `https://opencode.ai/console/api/go/status` (`:36`) | same DB (`:104-105`), `mode=ro` (`:110`) | `Credential` (`:68-71`); Bearer + `x-org-id` (`:240-246`); `RefuseRedirects` (`:225-235`) |
| `tools/agents/codex_meter.py` | `https://chatgpt.com/backend-api/wham/usage` (`:51`) | same DB (`:131-132`), `mode=ro` (`:137`) | `Credential` (`:83-89`); Bearer + `ChatGPT-Account-Id` (`:288-293`); `RefuseRedirects` (`:257-267`) |

`tools/agents/README.md:3086-3112` documents opencode_go's DB as "opened
read-only" (`:3099-3100`) and the token as "never printed, logged or stored"
(`:3109-3112`); `:3266-3300` says the same for codex_meter (`:3281`,
`:3298-3300`).

A fifth, local endpoint: the citation screen's llama.cpp/OpenAI path builds the
endpoint from the opencode config — `apiKey` as `{file:...}` plus `baseURL`
(`tools/agents/citation_screen.py:516-523`) — and POSTs
`base_url + "/chat/completions"` with `Authorization: Bearer` (`:526-549`,
header at `:539-542`). The `[[server]]` panel work behind it is "Not started"
(`docs/plan/phases/25-style-convergence.md:4216-4222`).

The Claude CLI: `tools/agents/claude_usage.py` drives the already-logged-in
`claude` CLI in a PTY to read `/usage` (docstring `:3-20`; `python3 -I`
invocation `:14`; lock `~/.cache/dcfs/claude-usage.lock` `:155-162`; PTY write
`b"/usage\r"` `:184`). Claude's own credential file
`~/.claude/.credentials.json` is **not named anywhere in the lane-14 repo**
(grep-confirmed); only the lane-13 probe names it — ro-bound at the same path
(`lanes/lane-13/.review/f207-namespaces-probe-report.md:51-52`), observed as 626
bytes ro with content never printed (`:122-123`).

### 3.2 GitHub access

GitHub access is entirely the `gh` CLI's own credential store; no token is named
in-repo. Call sites: `tools/agents/dashboard_lanes.py:1038-1050` (`read_ci`,
running `["gh","run","list","--limit","12","--json",CI_FIELDS]` at `:1042`) and
`tools/agents/merge_lane.py:201-216` (`large_tier_passed`, running
`runner(["gh","run","view",run_id,"--json","jobs"])` at `:213`, with an OSError
path for a missing `gh` at `:215`).

### 3.3 How credentials reach children today (environment passthrough)

- foreman passes the full inherited environment to CLI children, adding only
  `TMPDIR` under the lane: `worker_env` =
  `dict(environ, TMPDIR=lane/.review/tmp)` (`tools/agents/foreman.py:632-642`).
  No credential environment variable is named by foreman itself; credentials
  reach children via HOME (files) and the inherited environment.
- OpenCode config env: `OPENCODE_CONFIG_ENV` (`tools/agents/foreman.py:175`);
  `opencode_env` strips the config env vars and sets
  `PWD`/`OPENCODE_CONFIG_CONTENT`/`OPENCODE_DISABLE_PROJECT_CONFIG=1` (`:690`).
- Children start in their own session: `start_child` uses
  `Popen(..., start_new_session=True)` (`tools/agents/foreman.py:2057`,
  `start_new_session=True` at `:2090`).
- The dashboard's reader launcher passes the environment wholesale:
  `child_env = dict(env.environ) if env.environ else dict(os.environ)`
  (`tools/agents/dashboard_lanes.py:2298-2314`, at `:2302`); the dashboard's
  tool docs note "credentials under HOME" (`tools/agents/dashboard.py:183-190`).
- The foreman's approved-read list for workers: `APPROVED_READ_TREES`
  (`tools/agents/foreman.py:180-184`).

### 3.4 The permission surface that stands in for isolation today

- `.opencode/opencode.jsonc`: instructions (`:3-6`); `external_directory` allow
  for `~/.cache/bazel/**` plus the seven
  `~/Sources/{linux,libfuse,mergerfs,liburing,systemd,zfs,qemu}` trees
  (`:7-17`); edit deny for the same (`:18-27`).
- `.claude/settings.json`: Read allow / Edit deny for the same eight trees
  (`:2-23`); a PreToolUse Bash hook runs `python3 -I tools/agents/bash_guard.py`
  (`:24-37`).
- F207 says this surface is deleted once isolation makes the rules facts: "Steps
  7-8 then delete the bash_guard and process rules that isolation makes facts
  (stay in lane, cd into lane, main-checkout Bazel, pkill-self, orphan loops)"
  (`docs/plan/followups.tsv:190`).

### 3.5 Network

- Today there is no network namespace: the lane-13 probe made "No network,
  cgroup, IPC, UTS or mount-propagation changes beyond bwrap's implicit mount
  namespace. Host network stays."
  (`lanes/lane-13/.review/f207-namespaces-probe-report.md:41-43`).
- The ruling lists network among the host dependencies "passed in deliberately"
  (`docs/plan/followups.tsv:190`).
- bwrap primitives for the design: `--unshare-net` (`bwrap.xml:138-140`),
  `--unshare-all` (`:154-156`), `--share-net` (`:158-160`), `--disable-userns`
  (`:172-182`).
- The meters' `RefuseRedirects` openers (3.1) are the in-repo guarantee that an
  `Authorization` header is never forwarded to a redirect target.

### 3.6 dcfs's own caller-credentials kernel interface (for completeness)

The dcfs daemon's credential story on the host kernel: it runs as root with
`CAP_DAC_READ_SEARCH`, `CAP_SYS_ADMIN`, `CAP_SETUID`, `CAP_SETGID`
(`docs/design.md:284-286`); required kernel features at `:289-296`; the "Caller
credentials" section (`:2547-2572`) describes `setfsuid`/`setfsgid` around a
single syscall with groups taken from `/proc`. This is the model for
"credentials passed in deliberately" at the kernel-interface level.

## UNVERIFIED

1. Exact wording of Bazel's official docs (`https://bazel.build/remote/caching`,
   disk-cache/repository-cache/contents-cache/remote sections) — no local copy,
   no web access; in-repo pointer at `docs/plan/followups.tsv:196` (F213).
2. Where Bazel's own JVM/JDK comes from (`.bazelrc:8-12` grounds that Bazel is a
   JVM; the lane-13 probe used the bazelisk-cached Bazel 9.2.0 binary,
   `lanes/lane-13/.review/f207-namespaces-probe-report.md:51-52`;
   `.bazelversion` = 9.2.0).
3. Host install locations of the claude, codex and agy CLIs (opencode is
   verified at
   `~/.npm-packages/lib/node_modules/@opencode/cli/bin/opencode.exe`,
   `docs/plan/notes/25.90-survey-2026-10-22.md:13-14`).
4. Bazel's behavior when the disk/repo cache is mounted read-only — error vs
   warning on a failed cache save, and whether the 150 GB idle GC
   (`.bazelrc:36-38`) can run against a ro mount.
5. The cache-process option (Q2, option C) — no in-repo implementation; design
   space only.
6. Lane-13 check 4 (kill the bwrap PID, every descendant ends) — **PASSED**
   (2026-10-27, run `k2`): `kill -KILL` of the bwrap monitor PID 1637274 ended
   all 7 recorded PIDs (final check `alive=0 zombie=0 gone=7 reused=0`; sandbox
   pid namespace empty; monitor wait status 137; independent re-check from a
   separate shell agreed) per
   `lanes/lane-13/.review/f207-kill-only-report.md:9-14` (verdict), `:97-99`
   (kill + exit 137), `:119-121` (final check, VERDICT line). The probe report's
   NOT DONE/BLOCKED status
   (`lanes/lane-13/.review/f207-namespaces-probe-report.md:15`, `:141-194`) is
   superseded by that run. The mechanism is `PR_SET_PDEATHSIG` SIGKILL per
   `bwrap.xml:583-589` and
   `lanes/lane-13/.review/f207-namespaces-probe-report.md:31-35`.
7. Host-vs-sandbox Bazel server contention on the shared output base — untested
   (`lanes/lane-13/.review/f207-namespaces-probe-report.md:202-205`).
8. The shared-cache output-base leak (3b,
   `lanes/lane-13/.review/f207-namespaces-probe-report.md:127-135`; the probe
   bound the whole `~/.cache/bazel` rw, `:49-50`) is **accepted, not a
   finding**: russ 2026-10-27 — the lane sandbox is "not a security sandbox".
   Whether a narrower rw bind of only `~/.cache/bazel-disk-cache` would avoid it
   is therefore not a design requirement.

