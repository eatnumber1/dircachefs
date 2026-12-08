# Upstream patches we want (nothing is sent; russ decides)

The running list of changes to other projects' code (not the kernel: that
list is `kernel-patches.md`) that dcfs carries locally or would benefit
from, with the row that owns each and what dcfs does meanwhile. Started
2026-12-01 at russ's request: no upstreaming anything for now, and a
ledger of the changes we would want upstream instead (row F1322). Nothing on
this list is sent, mailed or filed until russ asks.

| # | Project and change | Why dcfs wants it | Owning row | Meanwhile |
|---|---|---|---|---|
| 1 | pynfs (pynfs-0.5, github.com/linux-nfs/pynfs): the NFSv4.0 tests LOCK18, LOCK19, LOCK21 and LOCK22 are expected to end on pynfs's own `str` + `bytes` `TypeError` ("can only concatenate str (not \"bytes\") to str"), on the plain export and the dcfs export alike | the four tests assert lock behaviour dcfs's NFS export must keep and would run on nothing | F1316 | Pending, not yet in the tree: step F1131 item i adds `third_party/pynfs` (the pin, a differential runner comparing a plain export with a dcfs export of the same backing) with a `baseline.txt` that lists the four as lost coverage and pins the TypeError text per entry. F1316 then patches the pin locally, test first, and the baseline lines go. The reproducer does not exist yet: F1316 adds it as a pynfs-side test, in which on the plain export the four end on the TypeError before the patch and pass after. A difference on the dcfs export after the patch is a finding about dcfs, not part of this entry |
| 2 | xfstests v2026.05.17 (github.com/kdave/xfstests) or xfsprogs 7.0.1 (`xfs_io`), or a musl/Alpine behaviour question: on musl 1.2.6-r3 `pwrite()` is `pwritev2()` with `RWF_NOAPPEND`, so `xfs_io -a -c "pwrite 0 10"` writes at offset 0 although the file is open `O_APPEND`, and generic/130's Append test fails natively (no dcfs) on 6.18.65 and 6.18.66 alike. The candidate upstreams are xfstests (the test's expectation or its use of `xfs_io -a`), xfsprogs (`xfs_io -a` could use `write()` or clear the flag), and musl or Alpine (whether `pwrite()` should pass `RWF_NOAPPEND`); which one owns the fix is not decided | the guest's Alpine userland makes generic/130 fail with no dcfs involved, so it is excluded (`test/qemu/guest/xfstests.excluded`) and its coverage of appends is off until the exclusion goes | F1356 (chooses the upstream, drafts the change, adds the reproducer test first; the patch is pending under it). F1338 (docs/plan/followups/F1338.tsv, Saltzer's: re-enable at the Alpine switch) | Evidence: `docs/plan/notes/F1335/investigation.md`; the disassembly captures `docs/plan/notes/F1335/captures/musl-1.2.6-r3-pwrite.objdump.log` (also `-pwritev` and `-pwritev2`); the native failures `docs/plan/notes/F1335/captures/g130-native-ext4-6.18.65.log` and `-6.18.66.log`. Not sent, filed or mailed to any of the three. Due for re-enable: at the Alpine switch (F1338) or when the xfstests pin moves to a release that passes it (step 6 of `third_party/xfstests/README.md`'s "Updating the pin"), whichever is first; a fix in xfsprogs or musl would arrive with an Alpine fetch and has no trigger of its own (F1356 gives one). russ's words, 2026-12-03, relayed by Brooks and recorded in row F1356: "The xfstests breakage is a good example where we'll likely want to upgrade when it gets fixed upstream". The reproducer is the native generic/130 run of `docs/plan/notes/F1335/report.md`'s Reproducer, with the exclusion removed; the patch is not written, so rule 3's draft patch waits on F1356 |

Rules for the list:
- An entry is a change we would send, not one we have sent. It leaves the
  list when a pin of the project carries it (the local patch is then
  dropped), or when russ drops it.
- Each entry names the pinned version it applies to, the reproducer (a
  test that fails on the pin and passes with the patch), and the row that
  makes the local patch. While the patch is pending, the entry says so and
  says that the row adds the reproducer test first.
- The draft patch or mail goes in `docs/plan/notes/` before russ sends
  anything. An agent never sends, files or pushes it
  (`docs/rules/process/never-push.md`).

Why pynfs is on this list although `external-fs-test-suites-2026-11-02.md`
(table, "pynfs ... Skip") concluded it should be skipped: that survey judged
pynfs as a wire-protocol suite of knfsd, which dcfs is not. Step F1131
item i uses it differentially instead (the same tests against a plain export
and a dcfs export of one backing, so a difference is dcfs's), which is a
different use of the suite, not a reading of the survey's table.
