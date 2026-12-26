# tools/sbom: SBOMs of the pins, for OSV-Scanner

Plan steps 5.3 and 5.3c. OSV-Scanner does not read `MODULE.bazel.lock`, so
`sbom.py generate` writes the pins as two CycloneDX 1.5 SBOMs in `osv/` (not
checked in), and the `osv` CI job scans them differently:

- `shipped.cdx.json`: what the dcfs binaries link. **Gates.**
- `testonly.cdx.json`: everything else we pin. Informational.

## What the scan covers

The `osv` CI job (every push to `main`, every pull request, and weekly on
Mondays, so new advisories reach unchanged pins) scans with the pinned
`osv-scanner-action` (`tools/sbom/README.md`). Only what the dcfs binaries
**ship** gates the job; everything else is scanned for information.

**Gated: the shipped dependencies**, the external repositories of the Bazel
dependency graph of `//dcfs:main` (`//dcfs:linked_deps`;
`bazel test //tools/sbom:sbom_test` fails when a linked repository has no entry
in `tools/sbom/pins.json` or a test-only one is linked): abseil-cpp, gloop (a
dependency of abseil-cpp) and SQLite, each pinned with the upstream git commit
of its release tag (`sbom.py verify-commits`, run by the job, checks the tag
still points at that commit). The binaries also contain the pinned toolchain's
static C++ runtime (libc++, libc++abi, libunwind, compiler-rt's builtins from
llvm-project 22.1.8), listed under `toolchain_runtime` in `pins.json`, and the
glibc startfiles (`Scrt1.o`, `crti.o`, `crtn.o`) that every dynamic link takes
from the toolchain's Debian sysroot (`libc6-dev`, under `shipped_debs`, scoped
to those files by `tools/sysroot_objects.txt`; the rest of glibc is the
installing host's, linked dynamically, F1627). OSV matches that package by name,
so the job also scans `shipped-debs.cdx.json`, and that scan gates too. The
sysroot's glibc is Debian 13's (trixie, 2.41-12+deb13u6); OSV holds records
against it, none fixed in trixie, and `osv-scanner.toml` ignores each by id with
one reason (it is about glibc code outside the startfiles; the config cannot
scope an ignore to a file) and an expiry date, so a new record fails the job.
The job fails on any finding in the git-commit scan that `osv-scanner.toml` does
not ignore; an ignore needs a reason and an expiry date, and an expired or
unexplained ignore fails the job. A self-check step scans a deliberately old
libfuse (3.2.0, CVE-2018-10906; `tools/sbom/testdata/`) with the very same
invocation and fails the job if the scanner reports nothing.

**Informational, never gating: the test-only dependencies** (the Debian
test image, kernel, QEMU, busybox, e2fsprogs, xfsprogs, btrfs-progs,
util-linux, urcu, inih, dtc, pjdfstest, googletest, google_benchmark,
TLA+ tools, act, Bazelisk, the Bazel rule sets). Their SBOM
(`testonly.cdx.json`) is scanned and the findings are printed in the job log,
but the step cannot fail the job.

Run it with `bazel run //third_party/act -- -j osv`.

How OSV matches each shipped project (observed with osv-scanner v2.6.0 and
`api.osv.dev`, 2026-10-06). OSV has no package ecosystem for C/C++
libraries: a `pkg:github/...` or `pkg:generic/...` purl in an SBOM, even with
a commit as its version, reports nothing. What OSV does hold for these
projects are advisories with `GIT` ranges (a repository URL and the commits
that introduced and fixed the bug), matched against a commit. osv-scanner
takes a commit only from a git root, so the job writes one detached git root
(`.git/HEAD` naming the commit, nothing else) per shipped project and scans
those with `scan source --include-git-root`. Proof that this path works:
libfuse 3.2.0 (commit `cfdca8c6...`) is reported as CVE-2018-10906 (libfuse
is no longer a dependency of dcfs: it is the scanner's self-check input).
What OSV holds per project:

| Shipped project | Matched by | OSV advisories for it today |
|---|---|---|
| SQLite 3.53.4 | git commit of the `sqlite/sqlite` GitHub mirror | yes, many (19 for 3.30.0); OSV's ranges name the `github.com/sqlite/sqlite` mirror of the fossil repository |
| abseil-cpp 20260817.0 | git commit | one (CVE-2025-0838). It is matched for commits on the main branch's history only: the release tags of older LTS branches (`20240116.0`, `20240722.0`) were *not* reported although CVE-2025-0838 affects them, so a vulnerable LTS pin would be missed; the pinned release is a newer one |
| gloop 20260708.rc1 | git commit | none (the repository is new; the scan matches when an advisory appears) |
| glibc 2.41-12+deb13u6 (the startfiles only, from the sysroot) | Debian package `glibc`, release trixie | the Debian tracker's advisories, fixed ones by the `+deb13uN` revision (all ignored by id with expiries, since none is about the startfiles) |

Not covered, by construction: a vulnerability OSV does not hold with a `GIT`
range (the scan reports what OSV holds; nothing is checked against NVD or
CPEs here).

The test-only dependencies are matched as before: the **Debian packages**
(`pkg:deb/debian/<source>@<version>`) against Debian's security tracker; the
other test-only pins (kernel, QEMU, busybox, ...) carry `pkg:github` or
`pkg:generic` purls that OSV does not match, and are listed in the SBOM for
completeness only. Several of those programs are also in the Debian rootfs,
whose copies are scanned.

## The shipped SBOM

Its members are the external repositories of the Bazel dependency graph of
`//dcfs:main`, the one binary that ships, which `//dcfs:linked_deps` (a
`genquery`) writes out. `//tools/sbom:sbom_test` reads that list and fails
when

- a linked repository has no entry under `shipped` in `pins.json` (nor one
  under `build_only`, for repositories that contribute no code: Bazel's
  tools, platform constraints, rules_cc);
- an entry under `shipped` or `build_only` is no longer linked;
- a shipped module's resolved version in `MODULE.bazel.lock` differs from
  the `version` recorded in `pins.json`;
- a shipped entry has no 40-digit git commit.

So a new linked dependency (or a version bump of one) cannot slip past the
scan: the fast tier fails until `pins.json` has its tag and commit. To add
or update one:

```
git ls-remote <repo> 'refs/tags/<tag>' 'refs/tags/<tag>^{}'   # the ^{} line, if any, is the commit
```

then put `version` (the resolved BCR module version), `repo`, `tag`,
`commit` and `osv` (`records` if `https://api.osv.dev/v1/query` with
`{"commit": ...}` for some older commit of that repository reports advisories,
else `no-records`) under `shipped`. For an `http_archive` that is linked, add
`"http_archive": true`; `version` is the commit then, and there is no `tag` if
no release is that commit. `python3 tools/sbom/sbom.py verify-commits`
(network; the `osv` job runs it) checks every pinned tag against upstream.

Why commits: OSV holds C/C++ advisories as `GIT` ranges over a repository's
commits, and has no package ecosystem to match a purl against (a
`pkg:github/...@<commit>` entry in an SBOM reports nothing; measured with
osv-scanner v2.6.0). The CLI takes a commit only from a git root, so
`sbom.py git-roots` writes `osv/shipped-git/<name>/.git/{HEAD,config,objects,refs}`
(a detached HEAD naming the commit; no objects) per shipped component, and the
job runs `osv-scanner scan source --include-git-root --no-ignore -r
osv/shipped-git` (`--no-ignore` because `/osv/` is in `.gitignore`).

The self-check fixture `testdata/seeded_vulnerable.cdx.json` is a shipped-format
SBOM with libfuse 3.2.0 (commit `cfdca8c6a0f901f409d0a66dd158bd6c8b470bb6`,
CVE-2018-10906); the job turns it into a git root with the same command and
scans it with the same arguments, and fails if nothing is found.

## The test-only SBOM

What goes in (a pin missing from this list fails `//tools/sbom:sbom_test`):

| Source | Entries | purl |
|---|---|---|
| `bazel_dep` in `MODULE.bazel` that is not shipped | the version named there | `pkg:github/...` or `pkg:generic/...` per `pins.json` |
| `http_archive`, `http_file` in `MODULE.bazel` | version from `strip_prefix` or the URL | per `pins.json` |
| `third_party/debian/debs.lock` and `trixie_host.lock`, `trixie_guest.lock`, `trixie_python.lock`, `trixie_xfstests.lock`, `trixie_xfstests_build.lock` (the `.deb`s Bazel fetches for each trixie dependency set of F1338, kernel build tools included; `//third_party/debian:version_check_trixie_*_test` check them against `MODULE.bazel.lock`; the SBOM reads their union, `//third_party/debian:sbom_debs`) | every `.deb`, under its **source package** name | `pkg:deb/debian/<source>@<version>?distro=trixie` |
| the `llvm_distribution` call in `MODULE.bazel` (`sysroot_debs`, `runtime_debs`; `third_party/llvm`) | every `.deb` of the toolchain's sysroot and runtime libraries, by the same table (`debian_sources.tsv`'s optional fifth column names a release other than bookworm: the rootfs's packages and the toolchain's trixie ones, `linux-libc-dev`, `libc6` and `libc6-dev`). The sysroot's glibc (`libc6-dev`, listed under `shipped_debs` in `pins.json`) is in the shipped SBOM too, scoped (property `dcfs:scope-note`) to the startfiles `Scrt1.o`, `crti.o` and `crtn.o` that every dynamic link takes (F1627; `tools/sysroot_objects.txt`, checked by `//tools:sysroot_objects_test`): glibc's libraries are linked dynamically and are the installing host's (and alone in `shipped-debs.cdx.json`, which the `osv` job scans by package: `git-roots` skips it); the rest are test-only | `pkg:deb/debian/<source>@<version>?distro=<release>` |
| `tools/agents/bazel_gate.py` | Bazelisk | `pkg:github/bazelbuild/bazelisk` |

Build-only .debs (the kernel build tools of `trixie_host`: bc, binutils,
bison, flex, m4, make, patch, perl and the dev libraries) are listed as
test-only until the SBOM has a build-only class. A package that is in a lock
and is also one of the sysroot's shipped `.deb`s (`shipped_debs` in
`pins.json`, libc6-dev) is reported once, as shipped.

Only the Debian entries are matched by OSV; the rest are carried so the SBOM
is complete.

`pins.json` maps each pin to its purl. `debian_sources.tsv` maps each
Debian binary package to its source package and source version, because
OSV's Debian advisories are per source package (`libc6` is `glibc`,
`mount` is `util-linux`); it comes from the `Packages` index of the pinned
snapshots (see third_party/debian/README.md), and the
test fails when a lock has a package with no row. When a Debian pin moves,
regenerate it (the rows of the trixie sets were made this way, and the same
rule reproduces all 137 existing rows of `debs.lock`):

```
# the Packages indexes of trixie and trixie-updates (archive/debian) and trixie-security (archive/debian-security), concatenated:
curl -fsSL https://snapshot.debian.org/archive/debian/<timestamp>/dists/trixie/main/binary-amd64/Packages.xz | xz -dc > Packages
# for each name_version in debs.lock: take Package, Source (name and optional
# "(version)") and Version; the source version is the "(version)" when given,
# else the binary Version without a "+bN" binNMU suffix
```

Run it locally (`.github/ci/osv.sh` does all of this and checks the ignores
and pinned commits; add `--graph bazel-bin/dcfs/linked_deps` after
`bazel build //dcfs:linked_deps` to check the pins against the graph, which
the test does):

```
python3 tools/sbom/sbom.py generate --out-dir osv
python3 tools/sbom/sbom.py git-roots --sbom osv/shipped.cdx.json --out-dir osv/shipped-git
```

## One copy of each library

The SBOM merges entries with the same purl, so it cannot say which pins are
two copies of one library. `tools/repo_shape.py` (`one_copy_of_each_library`,
`docs/rules/style/one-copy-of-each-library.md`) reads the same inputs before
they merge, with this directory's parsers: the modules `MODULE.bazel.lock`
selects, `MODULE.bazel`'s archives and toolchain Debian packages,
`debs.lock` and `pins.json`. `tools/repo_shape_libraries.txt` says which
library each pin supplies and whether it is linked or outside, and
`tools/repo_shape_one_copy.txt` lists the libraries that have a second linked
copy today, each with the row or plan step that removes it.

## Ignores

`osv-scanner.toml` lists accepted findings; `sbom.py check-ignores` (run by
`.github/ci/osv.sh` and by the test) fails on an entry without a `reason`,
without `ignoreUntil`, or with a date in the past.

## Pins

The scanner is the image of `google/osv-scanner-action` at the commit pinned
in `.github/workflows/ci.yml` (tag v2.6.0, commit
`a345acffa64b0eaede81a3d9aae6141214d9c8fc`; the action runs
`ghcr.io/google/osv-scanner-action:v2.6.0`). To update: look up the commit of
the new tag (`gh api repos/google/osv-scanner-action/git/ref/tags/<tag>`),
change both uses in the workflow and this file, and run
`bazel run //third_party/act -- -j osv`.
