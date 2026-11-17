# Alpine: a pinned build the mirror dropped (F1025)

## What happened

On 2026-11-16 a fetch of `alpine_lane_git` and `alpine_linux_virt` in lane-30
failed: `git-2.54.0-r0.apk` and `linux-virt-6.18.60-r0.apk` returned 404 from
`dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/`. The log (a grep of
`lanes/lane-30/.review/qwen-shape.log`):

```capture=docs/plan/notes/alpine-mirror-drops-2026-11-16/captures/lane30.txt
1:WARNING: Download from https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/git-2.54.0-r0.apk failed: class java.io.FileNotFoundException GET returned 404 Not Found
2:WARNING: Download from https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/linux-virt-6.18.60-r0.apk failed: class java.io.FileNotFoundException GET returned 404 Not Found
```

and its error, line 7 of the capture:

```capture=docs/plan/notes/alpine-mirror-drops-2026-11-16/captures/lane30.txt
7:Error in fail: git-2.54.0-r0.apk could not be downloaded from https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/git-2.54.0-r0.apk. Usually the index snapshot names a build the mirror no longer serves (it drops superseded builds within about a week): run `bazel fetch --force --repo=@alpine_index`. Otherwise check the network and the mirror.
```

Main confirmed the git apk with `curl -I`. On 2026-11-16 at 18:04 PST the
mirror still answered 404 for it:

```capture=docs/plan/notes/alpine-mirror-drops-2026-11-16/captures/apk-head.txt
HTTP/2 404
```

The index, read at 18:04 PST, was last modified at 00:38:41 GMT on
2026-11-17:

```capture=docs/plan/notes/alpine-mirror-drops-2026-11-16/captures/idx-head.txt
last-modified: Tue, 17 Nov 2026 00:38:41 GMT
```

and at 18:01 PST the index named the newer build:

```capture=docs/plan/notes/alpine-mirror-drops-2026-11-16/captures/index-git.txt
P:git
V:2.54.1-r0
```

### The cause is not established

Two candidates fit what was logged:

- **A base from before F895** (the F940 case). The error text in lane-30's log
  (line 7 above: it blames an index snapshot that names a build the mirror no
  longer serves) is the wording F895 removed (`captures/f895.txt`: `9a5be5d14`,
  2026-11-13; `captures/main.txt`: on 2026-11-16 at 18:15 PST `origin/main`'s
  `alpine.bzl` had 0 copies of it). A tree with the old wording resolves
  against a separate `@alpine_index`, which is kept until
  `bazel fetch --force` and so can name builds the mirror has since dropped
  (F940). Lane-30's HEAD at 2026-11-16 18:16:08 PST contains
  F895 (`captures/anc.txt`); its base when the log was written is unknown.
- **A stale index served by the CDN** beside files that were already gone. The
  index comes through the CDN's varnish caches (the `x-cache` and `age` headers
  of `captures/idx-head.txt`). Bazel's repository cache never serves it (no
  sha256, `_fetch_index`). Nothing captured shows a stale index.

Knuth and Main reported on 2026-11-16 that main `fd4308732` failed; that
report is not captured. The captures show only the apk 404s, so I have no
capture of main itself failing, and I did not read how the mirror
orders its publishing, so I do not say it deletes an apk before it publishes
the index naming the successor.

On 2026-11-16 main was green without a code change. A fresh
`bazel fetch --force` of `alpine_lane_git` at 2026-11-16 18:10:09 PST
resolved the newer build (`captures/fetch.txt`):

```capture=docs/plan/notes/alpine-mirror-drops-2026-11-16/captures/fetch.txt
			"version": "2.54.1-r0"
```

and `//tools:style_checks_test`, which needs the fresh repository, ran on
2026-11-16 at 18:21:28 PST with `--nocache_test_results` (not served from the
cache) and passed:

```capture=docs/plan/notes/alpine-mirror-drops-2026-11-16/captures/style.txt
Executed 1 out of 1 test: 1 test passes.
```

Only `alpine_lane_git` was fetched this way; the other eleven are not
captured.

Not measured: how long any window lasted, if there was one. The apk's
deletion time is not published, so it cannot be read afterwards.

## What no test can pin

There is nothing to fix test first: main's rule already fetches the index and
the apks in one fetch, as F895 made it, and a mirror whose index is older than
its files breaks any rule that trusts the index. A test of that would need a
fixture mirror (F896).

## Options for the pin to outlive a mirror that drops builds

russ's rulings stand until he changes them: the branch is the pin (2026-10-07,
"no alpine.lock, no exact-version escape hatch, no drift test"; 2026-11-13,
"keep the branch pin, fix only the skew"), and a retry loop goes to him
(`docs/rules/style/no-retry-loops.md`).

If the cause was a base from before F895, none of options 2 to 5 is needed:
the open question is F940(b), a guard that refuses a pre-F895 base, which Main
decides. Options 2 to 5 matter only if a fresh fetch of a current tree fails
against a current index, for which there is no capture.

1. **Leave it.** No change to the rulings, no cost. A fetch that fails says to
   fetch again, and the one made on 2026-11-16 at 18:10:09 PST worked. Risk: if
   the CDN can serve an index older than its files, a land presubmit that
   fetches fresh in that window fails, for a length not measured.
2. **Fetch again on a 404 (a retry).** Helps only if the index is replaced
   within the retry's time; otherwise it adds time to the same failure. Needs
   russ's leave (no-retry-loops).
3. **A copy of the pinned apks.** Two kinds:
   a. *A cache outside the tree* (for example under `~/.cache`), keyed by the
      apk's file name and checked as every apk already is: against the
      index's checksum and the Alpine key's signature (see
      `third_party/alpine/alpine.bzl:_alpine_package_impl` and its
      docstring). It records no sha256 and holds no version in the tree, so it
      is no lock, and it keeps following Alpine's rebuilds. It serves a
      machine that fetched the apk before it was dropped; a machine that never
      had it gets the same 404. Cost: a fall-back path in the rule and cache
      storage per machine. Whether a cache counts as a second source under
      the 2026-11-13 ruling is russ's call.
   b. *A vendored or locked copy* in the repository or in storage of ours,
      with a recorded sha256: the lock russ ruled out on 2026-10-07 and
      2026-11-13. It never 404s. Cost: the qemu and filesystem closures are
      binaries per bump (sizes not measured), and builds stop following
      Alpine's security rebuilds until someone bumps them.
4. **An archive mirror that keeps old builds.** Not checked: whether any
   mirror keeps superseded builds of a live release branch. If one exists, the
   rule falls back to it for a 404. Cost: a second mirror in the rule (the
   2026-11-13 ruling excluded a mirror), and trust in its availability.
5. **An apk from more than one mirror.** The first mirror's index already
   carries each apk's checksum, and the rule verifies an apk from any mirror
   against it, so no recorded checksum is needed. It helps only if some mirror
   still holds the old apk after the first dropped it; whether mirrors differ
   in how late they delete was not measured. Cost: the second mirror, as in
   option 4.

Recommendation: option 1, and Main decides F940(b). The cause of the logged
failure is not established, and the one candidate that points at a current
tree (a stale CDN index) has no capture. Every other option adds a fall-back
path or a second source to a rule russ kept simple on purpose. If a current
tree fails against a current index, record when the window opens and closes
first (F896's fixture mirror, or a timestamped probe of one apk URL), then
take 3a, the one that adds neither a lock nor a version in the tree, or 2.

Correction (Main, 2026-11-16): option 3, our own copy of the pinned apks, does
close the window; its cost is the lock and the stored binaries.

My split of option 3 (Hoare): 3b costs the lock and the stored binaries, which
russ excluded on 2026-10-07 and 2026-11-13. 3a is no lock by the text above;
it costs a fall-back path and per-machine storage, closes the window only on
a machine that already holds the apk, and whether it breaks the 2026-11-13
ruling is russ's call.

## russ's ruling (2026-11-16)

russ chose option 1: "Leave it (Hoare's rec)". Main's relay of the ruling
(2026-11-16, not russ's words): keep his rulings, measure first how long the
windows last, then revisit. The measurement is row F1027.

Mine, not the ruling's words: this keeps russ's 2026-10-07 and 2026-11-13
rulings, so if a window opens on a current tree, main is red for its length;
the report that main `fd4308732` failed (Knuth and Main, 2026-11-16) is
uncaptured. The probe in F1027 is a timestamped probe of the pinned apk URLs.
