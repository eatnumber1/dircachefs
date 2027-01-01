# A trim that a kill can end: made in a child process, not in pieces

Row F1485. Written by: Claude Opus 5.6 (claude-opus-5-6), 2027-01-01. Accepted
by the coordinator of that day; to be built once fusewire's ring server serves
dcfs, where a request can wait while others go on. Read in Linux v6.12, v6.18
and v7.3, which agree unless it says otherwise. What is pinned says so; nothing
else here has been run.

dcfs hands a `FITRIM` to the backing filesystem in one call, on its one thread.
Every other request waits for it, and a kill of the program that asked does not
end it, as the signal is the program's and not dcfs's.

## What one native call does

ext4, xfs and btrfs look for a SIGKILL that is pending on their own thread
(`fatal_signal_pending`), and for no other signal. (They also stop for the
freezer, as when the machine is suspended; a child of dcfs is frozen too.)

| | ext4 (`ext4_trim_fs`) | xfs (`xfs_ioc_trim`) | btrfs (`btrfs_trim_fs`) |
| --- | --- | --- | --- |
| Looks for it | after each free extent, before each group | after each 100 records of free space, after each allocation group | after each free extent, and each 1 GB of a long one |
| Ended so, it returns | 0, `len` the bytes so far | 0, `len` as if it were whole | an error, `len` the bytes so far (v7.3: as sent, if it was still in the block groups) |
| `len` of a whole trim | what it discarded | the range, cut to the disk's size | what it discarded, unallocated space included |
| `minlen` afterwards | as sent | raised to the disk's granularity | raised to the disk's granularity |
| A failure on the way | ends it; the range is not written back | it goes on; the last error; not written back | it goes on; the last error (v7.3: the first); written back |

The program never sees what an ended call returns. Its buffer can be seen, if
that is shared memory.

Pinned on each kernel that the tests run, by
`test/qemu/guest/kernel_facts_blocked_disk_test.cc`:
`SignalledTrimTest.OnlyAPendingSigkillEndsATrim` (a handled signal and a SIGQUIT
leave the trim whole, a SIGKILL does not).

## Why not in pieces

- On ext4 they trim less than one call. A group that was trimmed is skipped till
  a block in it is freed, unless the trim's `minlen` is below that of the last
  trim, which each call sets as it ends (`ext4_trim_all_free`,
  `s_last_trim_minblks`). After `fstrim -m 1M`, a plain `fstrim` goes over every
  group again; of its pieces, only the first would.
  Pinned: `TrimTest.Ext4TrimsLessInTwoHalvesThanInOneCall`.
- On btrfs the first piece discards all the space that no block group has,
  whatever its range (`btrfs_trim_free_extents`), so it can be as long as the
  whole trim. The later ones do not discard it again: btrfs remembers it till
  the unmount.
  Pinned: `TrimTest.BtrfsTrimsAllUnallocatedSpaceWhateverTheRange`.
  A piece's edge also cuts a free extent, and a part below `minlen` is skipped.
- On xfs a piece that cuts no extent is an allocation group, up to 1 TB, and
  each piece adds a forced write of the log.

A `copy_file_range` is made in pieces on ext4 (row F3081), as a short copy is a
valid result that the program goes on from.

## The child

Only a process can get a SIGKILL, never one thread of it
(`kernel/signal.c:complete_signal`). So the trim is made by a child process, and
dcfs kills the child when a SIGKILL is pending on the caller. The filesystem
then ends the call by its own look, in its own place.

- It has the backing's descriptor and what it answers through, and no other: a
  copy of `/dev/fuse` or of the cache's lock would outlive dcfs.
- It makes the one call with the caller's credentials and capabilities, as
  `FilesystemIoctlFd` does.
- It asks for a SIGKILL at its parent's death (`PR_SET_PDEATHSIG`) after it has
  the caller's credentials, as a change of them clears that
  (`kernel/cred.c:commit_creds`), and then looks whether its parent is still
  there. The parent is the thread that made it, so that thread must live as
  long as the session.
- The range that the call gets lies in memory that dcfs shares. What the
  filesystem wrote there is then the reply's, also if the child was killed.
- It holds the one write end of a pipe. Its end is then the end of a read,
  which the ring has; ringwork had no operation for a pidfd on 2027-01-01.
- If it died and dcfs did not kill it (an administrator, a lack of memory): EIO,
  and an ERROR in the log. If it cannot be started, the request fails with that
  errno, which a native trim has no like of.
- A trim reads and changes nothing that dcfs records, so any request may run
  beside it.

**When to kill it.** An INTERRUPT comes for any signal, so the cancellation that
it brings must not end a trim by itself. The question is whether SigPnd in the
caller's `/proc/<tid>/status` has SIGKILL. fusewire's `Killed` and
`IsShownKilled` ask for more: they count a SIGQUIT, and a second signal that
ends a program, of which the kernel makes no SIGKILL. fusewire needs this
question once the child is there to use it.

**What stays different.** A request gets one INTERRUPT. If a harmless signal
comes first, as Ctrl+Z sends, a later SIGKILL is told to nobody, and only a
timer could find it. That trim runs to its end. docs/limitations.md says so.

## To settle then: how the child is made

dcfs will have several threads, and another may hold any lock as the child is
made, malloc's too.

| | After the start, it may | What it costs |
| --- | --- | --- |
| `fork` alone | only make async-signal-safe calls until it exits: no allocation, no log, no `absl::Status` with a message. `RunAsCaller` allocates (`GetGroups`), so it needs a form of its own, with all its memory made before | The kernel copies dcfs's page tables, and while the child lives, each page that dcfs writes first costs a fault and a copy |
| A small process, started once before the threads and the cache | anything, as it has one thread | It runs always, with root's rights. It needs a protocol for the descriptor, the credentials and the answer. It must fork for each trim all the same, or be started again after each kill, then from a process with threads |
| `posix_spawn` of dcfs's own program for each trim, told to make one trim | anything: it is a new program with one thread | One execve. Nothing is copied, and the thread that starts it waits only till the execve. The credentials must be told to it, as an execve changes the capabilities |

The third looks best: `posix_spawn` is safe from a process with threads, and no
process is left between two trims. Not tried. To check: that
`/proc/self/exe` still starts after an upgrade has replaced the file, and how
much the start costs.

## Tests to write with it

- Through dcfs, on a suspended device-mapper disk, as the facts above. While the
  trim's first discard waits, a `stat` of another file is answered. Then SIGKILL
  to the caller, and one more request: its answer shows that the INTERRUPT was
  read, as the kernel gives it out first. After the resume the disk counts fewer
  discards than a whole trim makes; after a handled signal, as many.
- `//tools/parser_proof:ioctl_of_filesystem_proof_test` keeps what it says of
  the answer, with the child as a stub.
