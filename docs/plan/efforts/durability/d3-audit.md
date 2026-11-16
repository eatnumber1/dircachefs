# D3 (24.8): first reading of the idle ext4 journal abort

Gray, 2026-11-16. Reading only: no model or test is changed yet, and no
guest run backs a claim below. It says what the kernel source gives and what
a guest run has to settle before the counterexample is built.

## What the source gives (Linux v6.12)

- `ext4_sync_fs` asks `jbd2_journal_start_commit`
  (`fs/ext4/super.c:6324`) and waits with `jbd2_log_wait_commit` only when
  that returns 1.
- `jbd2_journal_start_commit` (`fs/jbd2/journal.c:576`) returns 1 only when a
  transaction is running or committing; on an idle journal it returns 0.
- `jbd2_log_wait_commit` (`fs/jbd2/journal.c:648`) is the call that turns an
  aborted journal into -EIO (`fs/jbd2/journal.c:686`).

So by reading, a journal that aborted while idle (no transaction running or
committing) and whose filesystem was not made read-only or shut down gives a
`syncfs` that succeeds on 6.12 without the abort being looked at. That is the
window `docs/design.md` ("A crashed backing filesystem") hands to this step
for 6.13 and later too; the 6.13 change checks the shutdown flag, not the
journal's abort flag, which has to be read at v6.18 before the claim is made.

## What a guest run has to settle

1. How an idle ext4 journal is aborted from a guest with no shutdown flag and
   no read-only remount (`errors=continue`; `errors=remount-ro` makes
   `fstatvfs` see it). `FS_IOC_SHUTDOWN` sets the shutdown flag, which the
   gate already sees, so it is not the case. Candidates to try: an I/O error
   on the journal's block (device-mapper error target under the ext4), and
   whatever the 24.2 failure used to expose it (the row F39 handoff).
2. What `syncfs` and an fsync of the source's root return after it, on the
   pinned 6.18 and on 6.12 (the 6.12 tier, F613, is the only place a 6.12 run
   exists).
3. What a later write does (it fails, or is lost silently) and whether the
   data of an earlier sync point survives a crash.

## What follows

If 2 shows the abort unseen, the sync point cannot call the dirty set durable
after such a `syncfs`; the model gets an action for it first
(`formal/dcfs_sync.tla`, a stop the sync's backing call does not report), with
a known-bug entry whose counterexample is the first red, then the code.
