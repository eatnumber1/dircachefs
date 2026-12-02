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
