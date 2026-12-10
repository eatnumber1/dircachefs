# Alpine skew: a package resolves against its own fresh index (F895)

## The failure

`alpine_package` took its package list from a separate repository,
`@alpine_index`, which downloaded the branch's signed APKINDEX files once and
kept them. Bazel re-fetches a repository only if its definition has changed (its
docs, as the fact check read them), so a lane kept the index it fetched first.
On 2026-11-13 a lane's cached index named an apk the mirror no longer had, and
`//tools/... --config=fast` failed with a repository fetch error on that apk (as
Main reported it; the build numbers were not re-checked). Any lane whose cached
index outlived a build on the mirror fails the same way, and two lanes on one
commit can hold different Alpine builds depending on when each last fetched.

Unblock for a lane (done; the old command, `@alpine_index` no longer exists):
`bazel fetch --force --repo=@alpine_index`.

## russ's ruling, 2026-11-13

Hoare proposed pinning content (a checked-in lock of index records with sha256,
a mirror of our own). russ kept the branch pin: his 2026-10-07 ruling stands,
"no alpine.lock, no exact-version escape hatch, no drift test", and "Alpine
advancing within the series must never fail a test or job". His reason for the
rule (russ, 2026-11-13, to Main): "The reason for the rule is because Alpine
does not have long-lived versions so if we don't move with it we will break when
our pinned version drops out". The lock design is kept on the unmerged branch
`keep-f895-alpine-lock` (a ref in lane-3's clone, never pushed) and not used.

## Intent and requirements

Intent: the branch is the pin, so Alpine moving within the series never breaks
a build. russ named no cost beyond the above.

Requirements, from that intent:

1. No stored state of ours may hold an Alpine version longer than Alpine keeps
   it. A cached index is such state.
2. A fetch resolves against what the mirror has now.
3. No new pin, hash, mirror or retry loop (russ's rulings; a retry loop goes to
   russ, no-retry-loops).
4. Every apk is verified as before (signature, control checksum, data hash).

## The change

`alpine_package` takes `branch` (and `repos`, `mirror`), downloads and verifies
the index into its own repository (`index.json`) and resolves against it in
the same fetch that downloads the apks. `@alpine_index` and the `index`
attribute are gone; `MODULE.bazel` names the branch once, `ALPINE_BRANCH`.
`@alpine_bubblewrap//:index.json` replaces the shared index in `bwrap_test`.
If an apk download still fails the message says to check the network and the
mirror and to fetch again; there is no retry.

Property: a fetch's resolution cannot name a build the mirror dropped before the
fetch began. No model in `formal/`, which is Hoare's judgment (2026-11-13, not
reviewed by russ): the rule [formal model
everything](/docs/rules/process/formal-model-everything.md) covers what is
stateful or concurrent in our components, and calls a stateful component missing
from the registry a gap nobody can see (`tools/repo_shape_models.txt` has no row
for `third_party/alpine`); Hoare judged that the change removes a stored
artifact and adds none, and that the repository cache is Bazel's.

Check against the intent: requirement 1 and 2 by construction (no index
repository exists to keep); 3 by the diff (no new kind of attribute: `branch`
and `repos` move from `alpine_index` to `alpine_package`; no hash, no new
mirror, no loop); 4 unchanged code paths in `apk.py`.

Residue, stated: two `alpine_package` repositories fetched at different times
may take different builds of one library. Each tree is self-consistent, within
the series, and russ's rule accepts the series moving.

## Other stores checked against the same test (russ's reason)

- Package repositories in Bazel's output base: unpacked trees, needing no mirror
  after the fetch; a refetch resolves again. Each also keeps the
  `APKINDEX-<repo>.tar.gz` files it downloaded (`alpine.bzl` never deletes
  them): the index the fetch resolved against, rewritten by every fetch and read
  by no later one. With `keep_apks` a repository also keeps the downloaded apks
  under `apks/` and exports them (`:apks`, used by the busybox and bubblewrap
  repositories): a stored Alpine version like the tree, fetched in the same
  fetch, and not read by a later fetch.
- `index.json` and `resolved.json` in a package repository: `index.json` is
  written and read in the same fetch to resolve, and no later fetch reads a
  stored one (each writes its own first). `resolved.json` is watched by the
  fetch of `@dcfs_llvm` (its patchelf input, `llvm.bzl`: a changed patchelf
  package refetches `@dcfs_llvm`, which asks the mirror for nothing) and
  afterwards by tests and tools; `bwrap_test` reads both files.
- CI: `.github/workflows/ci.yml` caches Bazel's disk and repository caches (read
  its cache comments); an `alpine_package` fetch there re-resolves against the
  live index, so (the `osv` job's comment in `ci.yml` says "what the test jobs
  download: the Alpine packages among them" and the cache comment at its top
  says "Alpine packages, the kernel sources"), a cached repository cache holds
  only what the fetch downloads; the page cited below ties caching to the
  checksum, and the source ("The cache invariant") has a no-sha256
  download written to the repository cache when it is enabled, so that cache
  would hold the APKINDEX and the apks, and no later fetch reads them by URL.
  `ci.yml` also says the repository cache is keyed by `MODULE.bazel.lock` alone
  and that a lock-file change restores the newest older copy, so it carries
  state across commits. The freshness of the fix depends on Bazel not serving
  the APKINDEX or an apk from the repository cache by URL when no sha256 is
  given (see "The cache invariant").

## The cache invariant

The fix needs a download with no sha256 to be fetched again by each fetch that
runs the rule (captures 1-2: across forced fetches; the guard: within one
fetch), not served from Bazel's repository cache by URL.

What the docs say: Bazel's `repository_ctx.download` page
(https://bazel.build/rules/lib/builtins/repository_ctx#download) says "By
default caching uses the checksum (`sha256` or `integrity`)". The fact check
read the page and confirmed the quote; the page does not say what happens with
no checksum.

What was tried: Bazel 9.2.0 (the pin in `.bazelversion`; the capture
`download-no-checksum-0-version.txt` records it), a throwaway workspace under
`.review/` of lane-17 (not committed). A repository rule downloads
`file://.../data.txt` with no checksum. One capture per command,
`download-no-checksum-1-one.txt` to `-4-plain-http.txt` in the `captures/`
directory next to this note, each with its command, working directory and exit
status. With the file `one`, a forced fetch read `one`; with `two`, a forced
fetch read `two`:

```capture=docs/plan/notes/alpine-pin-design-2026-11-13/captures/download-no-checksum-2-two.txt
DEBUG: /home/russ/Sources/dircachefs/lanes/lane-17/.review/dl_exp/ws/r.bzl:3:10: DOWNLOADED: two
```

After the file became `three` (the script set it; the capture holds the command
and its output, not the file), a `bazel fetch --repo=@r` without `--force` ran
no rule at all (no `DOWNLOADED` line in `-3-unforced.txt`), which is the old
failure's cause and why the index is now fetched inside the rule. A plain
`http://` URL with no checksum is refused:

```capture=docs/plan/notes/alpine-pin-design-2026-11-13/captures/download-no-checksum-4-plain-http.txt
Error in download: java.io.IOException: No URLs left after removing plain http URLs due to missing checksum. Please provide either a checksum or an https download location.
```

The guard: `//third_party/alpine:download_cache_test` reads
`@download_probe//:observed.txt`, which downloads one `file://` URL twice in one
fetch, with no sha256 and the content changed between, in both call shapes of
`alpine.bzl` (which uses `https://` URLs): blocking, as for the index, and
`block = False` then `wait()`, as for the apks. It must read `one`, `two`,
`one`, `two`. It passes (`cache-green-1-test.txt`, `cache-green-2-log.txt`: the
command and the test's log). It is red when the probe is made to pass the sha256
of `one` to every download (a one-off edit, not committed). The captures, in
order: the edit (`cache-red-1-edit.txt`, a diff), the forced fetch of
`@download_probe` with it (`-2-fetch.txt`), the `bazel test` run (`-3-test.txt`:
FAILED, but Bazel's own output does not show the log) and the test's log, read
by `cat` (`-4-log.txt`); `cache-0-version.txt` is `bazel --version`, 9.2.0, run
after them in the same lane. Each capture is the command's whole output under a
header made by a `bash` function that records the command, the directory, the
exit status and the date; nothing is filtered (`cache-red-2-fetch.txt` is empty
because that fetch printed nothing). The passing run (`cache-green-1-test.txt`)
was run with `--test_summary=short` on the command line, so it shows Bazel's
per-target PASSED line. The log of the red run says:

```capture=docs/plan/notes/alpine-pin-design-2026-11-13/captures/cache-red-4-log.txt
AssertionError: 'one\none\none\none\n' != 'one\ntwo\none\ntwo\n'
```

`@download_probe` is registered with `dev_dependency = True` (the keyword of the
repo-rule call; passed to `use_repo_rule` it was refused by Bazel, and the docs
list no such parameter there). Not shown: a re-fetch without `--force` (the
capture of the unforced fetch shows the rule did not run). F896 keeps the
fixture-mirror test of the rule itself.

The source: Bazel 9.2.0,
`src/main/java/com/google/devtools/build/lib/bazel/repository/downloader/DownloadManager.java`
(fetched from raw.githubusercontent.com at tag 9.2.0, 22396 bytes, sha256
`b596549ab960002609c5240e7dd2908abf343ca8e6ee11b2fe1872bf7f669d2d`), read by the
land foreman (Hamming) on 2026-11-13. The cache decision was read from the file
at that tag. In `downloadInExecutor` (:191), `rewriter.amend(originalUrls)`
(:216) comes before the cache decision; `isCachingByProvidedChecksum` starts
false (:238); then `if (checksum.isPresent()) {` (:240, closing at :322) holds
the `DownloadCache.getChecksum` short-circuit (:246), the
`if (downloadCache.isEnabled())` that sets the flag (:257-258),
`downloadCache.get(cacheKey, ...)` (:262) and the distdir loop (:282). So every
cache read, the distdir lookup included, is inside the checksum block. After the
block the write (:355-359) puts under the checksum when the flag is set, and
otherwise, `else if (downloadCache.isEnabled())`, calls
`downloadCache.put(destination, KeyType.SHA256, canonicalId)`: with no checksum
the result is put when the cache is enabled and never read on that path. The
condition of every cache read is the checksum, not the scheme; the file has no
scheme test.

The file's other cache read, `downloadCache.getBytes` (:414-417), is also
reachable only with a checksum. `DownloadCache.java` (`.../repository/cache/`)
was read only as a WebFetch summary by a model, unverified, which says: for the
no-checksum put (:359) the cache key is the SHA-256 of the content, with the
canonicalId as a marker checked only when it is non-empty.
`RepositoryCache.java` was not read.

The scheme: the one scheme check known is the refusal of a plain `http://` URL
with no checksum, known only from capture
`download-no-checksum-4-plain-http.txt` above; where it is made (`UrlRewriter`,
a `Downloader`) is unidentified, unread. That `https://` passes rests on
`alpine.bzl`'s `https://` downloads working, not on a test. So the `file://`
test covers the `https://` use only as far as the cache decision goes. Not read:
`UrlRewriter.amend`, which `downloadInExecutor` calls before the cache decision,
and the `Downloader` implementations.

What that means for the rule, per the source above: a download made with no
sha256 is written by `put` (the `DownloadCache` summary: it is stored when the
cache is enabled), and nothing reads it by URL, so a stored index is state no
later fetch reads. Omitting the sha256 is what the design depends on, and the
`repository_ctx.download` docs warn about it (the page says it is a security
risk to omit the SHA-256 as remote files can change, and that the build is at
best non-hermetic). The index is verified against the checked-in Alpine keys and
each apk against its signature and the index's checksums; being non-hermetic
within the branch is what russ's rule asks for (Hoare's reading, 2026-11-13, of
russ's ruling of the same day).

## Tests, first

`download_cache_test` guards the cache invariant above. `fresh_index_test` (red
on the old code: one failure for the shared index and one subtest per
`alpine_package` call, 1 + 12 by the tests in `fresh_index_test.py`; the message
of the commit "fresh_index_test pins each package to a branch" derives the count
13 as 1 + 12, because the red run, kept in lane-3's gitignored
`.review/f895-fresh-red.txt`, holds only Bazel's one-target summary and no
count, so the count here is derived, not captured; green in the last full run of
`//tools/...` and `//third_party/alpine/...`, not captured) pins that
`MODULE.bazel` has no `alpine_index` and every `alpine_package` names its branch
and no `index`. A repository rule cannot be unit-tested in Starlark here; the
behavior (a fetch against a mirror that changed after an earlier fetch) is
tested against a fixture mirror by `FreshFetchTest` in `fresh_index_test.py`
(row F896).
