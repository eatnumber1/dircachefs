---
id: rule-design-protocol-model
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: design-protocol-model
order: 10
layout: block
title: The protocol model
index: protocol
index_order: 30
index_with: protocol-change-updates-model
---

`formal/dcfs.tla` is a TLA+ model of the write-through protocol described
above: the three phases of a mutation, fills and their guards
(`CanFill`, `Mutation::Owns`, the completeness epoch), the durable dirty set
and its fast path, sync points, crashes that keep any prefix of each disk's
unsynced writes, and `StartRun`/`RecoverDirty`/`FinishRun`. Requests
interleave at every backing syscall, as they will under coroutines. The TLC
model checker checks, within small bounds, that nothing served from the
cache disagrees with the backing filesystem (also after a crash and
recovery), that a mutation's records read unknown from phase 1 until phase 3,
that completeness never hides a name, and that recovery terminates. It also
checks what each request replies, in SibylFS's terms (call, effect,
return): a mutation's effect is its backing syscall and nothing else, and
it replies that syscall's result; an answer (an entry, a negative entry,
attributes) is one the backing filesystem gave at some instant between the
request's arrival and its reply; a listing is one the backing filesystem
gave at some instant in the request's window, served from the cache
(`CacheNeverWrong`) or read during the request, a read being what the
`getdents64` calls returned, taken as one step (`PDRead`): over several
calls a rename between two can give both names or neither, and POSIX
leaves a change during a listing unspecified (`readdir(3p)`). The model's
readdir is one reply, with no offsets: where its own population left the
directory listable it replies the cache's listing, an answer the backing
also gave, where the design replies the listing it read so that a stream
handle's first reply carries the backing's cookies; a handle's offsets
across calls, once F818's code step lands ("Offsets across calls" under
Readdir in [Population policy](#population-policy)), are the separate
model `formal/readdir_handles.tla`. `EAGAIN` and `EINTR` come only from a
request whose syscall, if any, did not succeed. Variants
that put back the historical bugs (from the audits: crash F1 and F3,
tri-state F1 and F4; found by the model: the gaps below, once fixed) must
produce counterexamples. `bazel test //formal/...`
runs all of it; `formal/README.md` explains the model, what it leaves out,
and how to read a counterexample.

The model describes the code as it is, but for the readdir merge, which it
checks ahead of F818's code step: today's `EAGAIN` for a directory still
not listable is `ListingMerges <- ListingAsToday` in `formal/Trace.cfg`,
`formal/trace_tests/recover_clears_dirty_first.cfg` and the known bugs
`readdir_reply_eagain` and `premise_listing_never_refused`. It found
three gaps that only today's
single thread and the kernel's per-directory lock kept unreachable, all
fixed since (plan step R4), and each now a known-bug variant: a sync point
cleared the dirty rows of mutations still in flight (see
[Sync points](#sync-points)); Readdirplus listed after a suspension point
without checking completeness again (see Readdir under
[Population policy](#population-policy)); and Rename's phase 3 trusted a
source resolved before its phase 1 (see the rule on resolves under
[Rules that hold now](#rules-that-hold-now-so-that-coroutines-need-no-redesign)).
The configurations that found them are now part of the real model.

Trace validation checks the other direction: that the code does what the
model says. Every step of the protocol the model has (a mutation's phase 1,
its syscall and its phase 3, a fill's read and commit, an answer served
from the cache, a sync point, a crash, recovery, shutdown) is reported
through `Context::events` (`dcfs/protocol_events.h`), which production
binaries implement as a no-op; testonly builds link a recorder instead
(`dcfs/testonly/`), which writes each step as a line of the trace of every
directory it concerns, with that directory's cached state after it.
`formal/Trace.tla` takes one model step per event and requires the model's
state to match the recorded one after each; TLC must find a behavior of the
model that matches the whole trace. The traces come from the forged-request
harness (`dcfs:dir_cache_fs_trace_test`: the interleavings coroutines will
produce, such as the stale-resolve races and mutations during a sync
point's syncfs) and from guest runs of the crash, power-loss, rename and
create tests; a build whose phase 1 skips marking a name unknown is
rejected at that phase 1. A step the model does not have (a link, a rename
across directories, an out-of-band change, a syscall error it does not
know) ends that directory's trace where it happens, and only such steps
may: a step the model forbids fails validation. Validation found places
where the code is more conservative than the model (recovery forgot more
dentries than the model's, which the model now has), listed with the event
table, the projection and the action coverage in `formal/README.md`
("Trace validation").

A second model, `formal/reval.tla`, covers what dcfs reuses across a
change of the backing filesystem's state that should have invalidated it:
a file's shared backing descriptor and its access mode, the write
descriptor beside a read-only one, the cached mode the kernel's
`default_permissions` check reads, and cached negative entries and
complete listings. Its invariant: a dcfs open succeeds exactly when the
backing filesystem would allow it at that moment, nothing dcfs holds
grants more than that (an open descriptor keeps the rights it was granted
with, as in POSIX), and every write dcfs makes has a descriptor that can
carry it. Variants put back Phase 23's bugs of this kind (the shared
descriptor reused without the GETFLAGS re-check, `chattr +F` forwarded,
the missing write descriptor and the one handed to the last writer). The
fix that was declined, re-checking only after a flag change through dcfs,
holds under exclusive access and fails without it; with changes behind
dcfs's back the model also shows what does not survive whatever the fix
(the cached mode and the cached directory answers), which is the
exclusive-access assumption stated as a checked one. Files' traces from
the forged-request harness are validated against it (`formal/README.md`,
"The revalidation model").

A third model, `formal/lifetime.tla`, covers nodeids (see
[Row lifetime](#row-lifetime) and
[mmap after close](#mmap-after-close-held-fd-workaround)): the kernel's
lookup counts (entry replies minus `FORGET`s, batched or not), open files,
and what dcfs keeps for each nodeid (its row, the removed record, the
`written_` entry and its held descriptor), through unlinks and renames over
an object, `DESTROY`, crashes and the start's sweep of unnamed rows. Its
invariants: a nodeid the kernel holds resolves to the object it was handed
out for (never to another, and not to `ESTALE` while the kernel's reference
keeps the object alive); a row or removed record goes only when nothing
references it; a held descriptor lasts at most from a written file's last
close to its last `FORGET` (or `DESTROY`, or dcfs's removal of its last
link; the cap may leave none); dcfs's count is the kernel's, so no `FORGET` is for a lookup it did
not count and nothing it keeps outlives the last `FORGET`; and after a
crash the start sweeps every unnamed row. Variants put back a non-final
`FORGET` dropping the held descriptor or the removed record, the pre-23.7
crash that left an `O_TMPFILE` row behind, and a `FORGET_MULTI` counted as
one, and three gaps the model found, fixed in step 12.4b: a stub's nodeid
handed out again while the kernel still holds it, and a removed object's
row surviving a crash between an unlink's syscall and its phase 3, or a
`DESTROY` with the unlinked file still open for reading (a clean shutdown,
after which the start did not sweep). Nodeids' traces from the forged-request harness are validated
against it (`formal/README.md`, "The lifetime model").

A fourth model, `formal/ident.tla`, covers identity (see
[Identity model](#identity-model)): what a nodeid and its generation stand
for, how a request (`OpenNode`: the handle, then `VerifyBackingIdentity`)
and an NFS client's handle (the kernel's inode, or `LOOKUP(nodeid, ".")`
and the kernel's generation compare) resolve, through inode-number
recycling, renames, crashes, power losses, cache wipes, stubs and changes
behind dcfs's back, for today's identity and for Phase 14's (nodeid = inode
number), and with what the filesystem lets dcfs see (the handle's
generation, `FS_IOC_GETVERSION`, the birth time). Its invariants: one
`(nodeid, generation)` never stands for two objects; a nodeid the kernel
holds, or a handle it accepts, reaches its object or `ESTALE`, never
another and never `EIO` (dcfs never replies with a generation other than
the kernel's inode has, which would make `fuse_iget` mark it bad); a handle
of an object that still exists is served, and a row whose object is gone
is caught at every entry point. Variants put back an `OpenNode` without the
identity check, a probe reading by name instead of through one descriptor
(in either order of handle and generation), generations from a counter, a
stub generation reused and row ids from `MAX(id)`. What it shows does not
hold is checked too: today a cache wipe, and a power loss that rolls back
rows recorded since the last durable commit, lose the handles of objects
that still exist (`ESTALE`, never another object); a filesystem with
neither generations nor birth times can take a recovered row over for a
recycled inode; and Phase 14's identity, with a recycling behind dcfs's
back, makes the kernel mark the old inode bad, and, for a held nodeid
whose row went, would reach the new object unless it checks the generation
it handed out (only `LOOKUP(".")` has the kernel compare). Each reopen
reports its outcome (`IdentityResolved`), and nodeids' identity traces
from the forged-request harness are validated against it
(`formal/README.md`, "The identity model").
