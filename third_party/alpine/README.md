# Alpine packages (Phase 24)

The test kernel (`linux-virt`) and the host-side test tools (QEMU, the mkfs
tools, busybox) are Alpine's own packages, not source builds. This directory
holds the repository rules that fetch them and the keys that check them.

## The pin is the branch

`MODULE.bazel` names one Alpine release branch (`ALPINE_BRANCH = "v3.24"`, the
`branch` of every `alpine_package`). russ's reason (russ, 2026-11-13): "The
reason for the rule is because Alpine does not have long-lived versions so if we
don't move with it we will break when our pinned version drops out". His ruling
of 2026-10-07 stands beside it (`docs/plan/log.md`, the entry "russ
(2026-10-07): Phase 24 simplified"): "no alpine.lock, no exact-version escape
hatch, no drift test". So no stored state of ours may hold an Alpine version
longer than Alpine keeps it; an index kept between fetches is such state (F895,
below). A stable branch carries one kernel series and one major.minor of each
tool for its life (v3.24: kernel 6.18, QEMU 11.0, e2fsprogs 1.47, xfsprogs 7.0,
btrfs-progs 6.17, busybox 1.37), so the branch is the series. Alpine publishing
a new build inside the branch (a kernel 6.18.56, a tool's patch release) is
taken as it comes and must never fail a test or a job: no package version
appears in our tree, and nothing compares versions.

What each fetched repository took is in its `resolved.json` (name, origin,
version, branch, repo), which others read (the SBOM, `osv.sh` and `@dcfs_llvm`,
for example). Each sits in its repository under Bazel's output base.

## What the rules check

- `alpine_package` downloads each repository's `APKINDEX.tar.gz` and verifies
  its RSA signature against the keys in `keys/`, in the same fetch that
  downloads the apks. All repositories of the branch and all the packages of
  one `alpine_package` resolve against this one snapshot (two fetches seconds
  apart could otherwise disagree about a dependency); two `alpine_package`
  repositories fetched at different times may differ within the series, and
  each is a self-consistent tree.
  The branch must be a release branch (`vMAJOR.MINOR`: not `edge`, not
  `latest-stable`, which move), and the index's `DESCRIPTION` (aports' `git
  describe`, e.g. `v3.24.2-90-gc2cd9709075`) must start with the branch and a
  dot, so a mirror serving another branch's signed index at this URL is
  caught.
- `alpine_package` takes the branch's current version of each named
  package (and with `closure = True` of every dependency, found through the
  index's `D:` and `p:` fields), downloads each apk and checks three things
  before unpacking: the apk's RSA signature over its control segment, the
  index's `C:` checksum of that segment, and the control segment's
  `datahash` of the data segment. Anything unexpected fails the fetch with
  the reason.
- Everything runs in `apk.py` under the hermetic Python from `rules_python`:
  no host `apk`, `openssl` or `tar`. RSA verification is PKCS#1 v1.5 with
  Python's `pow` (standard library only; it handles public data, so no
  constant-time concern).

`//third_party/alpine:signature_test` checks that a tampered index, a
tampered apk (control or data segment), a signature by an unknown key and a
package missing from the branch are all refused, and that a real Alpine
package verifies against the checked-in keys. That package is not a file in
the repository (no binary blobs, `docs/style.md`, 3): it is the apk that
`@alpine_busybox` downloaded, which `keep_apks = True` leaves under
`apks/` and exports as `@alpine_busybox//:apks`. The test derives its
tampered variants from it at run time.

## bubblewrap

`@alpine_bubblewrap` is the branch's `bubblewrap-static` (no `tools`, no
`closure`: the program is statically linked, so no musl loader wrapper and no
dependencies). Use the label `@alpine_bubblewrap//:root/usr/bin/bwrap.static`;
it runs directly, with no host `bwrap`. It is pinned like every other package
here, by the branch (v3.24: bubblewrap 0.12), not by a version or a digest: an
Alpine rebuild inside the branch is taken as it comes, and `bwrap_test` checks
the version only for its shape. `//third_party/alpine:bwrap_test` checks that
the repository holds exactly that package, that the executable is the file of
the signed apk (kept by `keep_apks`, verified again against the checked-in
keys) and that it is static and runs from the Bazel tree. It does not use
namespaces; the launcher's own test does.

## Fetching, and getting a newer build

Bazel re-fetches a repository only if its definition has changed (its docs, as
the fact check read them; a fetch without `--force` ran no rule in the
experiment of the design note), and the rules read the network, so a developer
keeps the tree they fetched until they ask for a newer build, one repository at
a time:

    bazel fetch --force --repo=@alpine_linux_virt

A package repository fetches its own signed index and resolves against it in
that same fetch, with no cached index in between. There is no separate index
repository to go stale; the history is in
`docs/plan/notes/alpine-pin-design-2026-11-13.md` (F895). The index and the apks
are downloaded at different moments of the fetch, so a build the mirror drops
between the two can still fail the apk download; the failure says so and asks to
check the network and the mirror, or to fetch again. There is no retry loop.
`fresh_index_test` runs the fetch of `alpine_package` twice in one fetch
(`fresh_fetch_probe.bzl`, through `alpine_package_impl`) against a `file://`
mirror signed with the fixture's own key (`apk_fixture.py`), the second time
with the first build dropped and a new one in its place, and checks each fetch
names the build its own index lists. `alpine_package` itself takes no key
attribute: only the checked-in Alpine keys are trusted.

`download_cache_test` guards that a `file://` download with no sha256, in both
call shapes of `alpine.bzl` (blocking for the index, `block = False` for the
apks), is fetched again within one fetch (it passes, and fails when a sha256 is
given: captures in the design note). Why that stands for `https://`, and what is
not known: design note, "The cache invariant". Bazel 9.2.0's
`downloader/DownloadManager.java`, `downloadInExecutor` (:191), has every cache
read inside `if (checksum.isPresent())` (:240-322) and no scheme test; the test
covers a `file://` URL only, and `UrlRewriter` and the `Downloader`
implementations were not read.

CI does not restore the Alpine package trees: `ci.yml` restores a disk cache
(with `~/.cache/bazelisk`), a repository cache and the extracted
`+llvm_distribution+dcfs_llvm`, none of them the unpacked Alpine repositories
(the docs say caching uses the checksum and do not say whether it keeps a
download made with no sha256; the design note, "The cache invariant", says what
Bazel 9.2.0's `DownloadManager.java` does). It tests the branch's current
packages. A developer and CI may therefore differ within the series. On the
weekly schedule `fast` and the jobs that need it are skipped (`ci.yml`: the
`fast` job has its `if:` on the event name; presubmit, coverage, reproducible,
mutation-changed, full, xfstests, asan and ubsan have `needs: fast`; of `osv`,
`noisy` and `sanitizers-weekly` none has `needs: fast`; `osv` has no job-level
`if:`, and `noisy` and `sanitizers-weekly` have an `if:` that admits the
schedule, so all three run on it, and `osv` fetches the Alpine packages (see its
comment)); the comments of the `osv` and `noisy` jobs in `ci.yml` say what each
does with a failure, and an Alpine update that breaks a test may show on the
next push, in `osv`, in `noisy`'s report or in `sanitizers-weekly`.

Nothing here is recorded in `MODULE.bazel.lock` (`--lockfile_mode=error`): the
rules are `use_repo_rule` repositories, and the build runs with
`--lockfile_mode=error` and passes (Bazel's lockfile page covers module
extensions and says nothing of `use_repo_rule`). That the pin is the branch and
not a version is russ's reason above: Alpine does not keep old versions long.

### What stores an Alpine version, and for how long

The test for each store is russ's reason: does it hold a version longer than
Alpine keeps it, and does a fetch depend on it?

- The package repositories in Bazel's output base hold unpacked trees. A tree
  needs no mirror once fetched, and a refetch resolves again, so it never asks
  the mirror for a dropped build. Each also keeps the `APKINDEX-<repo>.tar.gz`
  files it downloaded (`alpine.bzl` never deletes them): the same index the
  fetch resolved against, rewritten by every fetch and read by no later one.
  With `keep_apks` a repository also keeps the downloaded apks under `apks/`
  (`:apks`): a stored version like the tree, from the same fetch and not read by
  a later one.
- `index.json` and `resolved.json` in each package repository record what that
  fetch resolved. A fetch writes `index.json` and reads it in the same fetch to
  resolve; no later fetch reads a stored one, each writes its own first.
  `resolved.json` is watched by the fetch of `@dcfs_llvm` (its patchelf input: a
  changed patchelf package refetches it, which asks the Alpine mirror for
  nothing) and afterwards by tests and tools; `bwrap_test` reads both files.
- CI does not restore the package trees (above). `ci.yml` keys its repository
  cache by `MODULE.bazel.lock` alone and restores the newest older copy on a
  miss, so that cache carries state across commits; the docs say caching uses
  the checksum; per the design note ("The cache invariant", unverified) Bazel
  writes a no-sha256 download there and never reads it by URL, so that cache
  holds the index and apks as state no later fetch reads.

## Changing the branch

Edit `ALPINE_BRANCH` in `MODULE.bazel` (a release is listed at
<https://alpinelinux.org/releases/>; Alpine's releases page says main is
typically supported for 2 years and community until the next stable release, so
a branch change is due about every year or two, an estimate). Then run the
suite: changing the attribute should refetch every package repository (expected,
since the definition changes; not shown here).

## The keys

`keys/` holds the three Alpine release signing keys that alpine-keys 2.6-r0
ships for x86_64 (the apks of v3.24 are signed by `6165ee59`), taken from
the alpine-keys package and checked against
<https://gitlab.com/alpine/aports/-/tree/master/main/alpine-keys/>:

| file | sha256 |
|---|---|
| `alpine-devel@lists.alpinelinux.org-4a6a0840.rsa.pub` | `9c102bcc376af1498d549b77bdbfa815ae86faa1d2d82f040e616b18ef2df2d4` |
| `alpine-devel@lists.alpinelinux.org-5261cecb.rsa.pub` | `12f899e55a7691225603d6fb3324940fc51cd7f133e7ead788663c2b7eecb00c` |
| `alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub` | `207e4696d3c05f7cb05966aee557307151f1f00217af4143c1bcaf33b8df733f` |

A new branch may be signed by a key not listed here; the fetch then fails with
"signed by key X, which is not one of the checked-in keys". Add the key (from
the new alpine-keys package or aports, checking it against both) and record
its hash above.
