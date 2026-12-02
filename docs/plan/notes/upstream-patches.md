# Upstream patches we want (nothing is sent; russ decides)

The running list of changes to other projects' code (not the kernel: that
list is `kernel-patches.md`) that dcfs carries locally or would benefit
from, with the row that owns each and what dcfs does meanwhile. Started
2026-12-01 at russ's request: no upstreaming anything for now, and a
ledger of the changes we would want upstream instead (row F1322). Nothing on
this list is sent, mailed or filed until russ asks.

| # | Project and change | Why dcfs wants it | Owning row | Meanwhile |
|---|---|---|---|---|
| 1 | pynfs (pynfs-0.5, github.com/linux-nfs/pynfs): the NFSv4.0 tests LOCK18, LOCK19, LOCK21 and LOCK22 end on pynfs's own `str` + `bytes` `TypeError` ("can only concatenate str (not \"bytes\") to str"), on the plain export and the dcfs export alike | the four tests assert lock behaviour dcfs's NFS export must keep and run on nothing today | F1316 | `third_party/pynfs/baseline.txt` lists the four as lost coverage, with the TypeError text pinned per entry; F1316 patches the pin locally, test first, and the baseline lines go |

Rules for the list:
- An entry is a change we would send, not one we have sent. It leaves the
  list when a pin of the project carries it (the local patch is then
  dropped), or when russ drops it.
- Each entry names the pinned version it applies to, the reproducer in the
  tree (a test that fails on the pin and passes with the patch), and the row
  that makes the local patch.
- The draft patch or mail goes in `docs/plan/notes/` before russ sends
  anything. An agent never sends, files or pushes it
  (`docs/rules/process/never-push.md`).
