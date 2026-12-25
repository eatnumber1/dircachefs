Written by: Claude Opus 5.6 (2026-12-24), a worker for Product

# The pure core, a first trial: what a rename changes

Rows F3082 (the pure core) and F3094 (the request handlers). The question:
does a handler get simpler when its decision is a pure function of plain data,
and what proves that function best: crux-llvm, or a native test of every case?
All numbers were measured in lane 112 on f5822f3d1, unless said otherwise.

## What was done

`DirCacheFS::Rename` asked `dst_exists && !same_inode && !exchange`, or a part
of it, in six places. `PlanRename` (`dcfs/rename_plan.h`) decides once: from
the ids of the two directories and the two objects, and the flags, what the old
name holds after, which object is displaced, whether it is retired, whose
attributes are read again and whose the kernel drops. The handler does it.

- Cognitive complexity: 38 to 26 (clang-tidy; 23 had been estimated: a `switch`
  over three outcomes counts for more). What is left is not decisions: the
  stubs' refusals, the interruption, the failure path, phase 3's transaction.
- Lines: the handler 177 to 164, and 115 new ones in `rename_plan.{h,cc}`. The
  whole is longer; the decision stands in one place and can be read alone.
- Behaviour: the same tests, the same call order. The instructions per rename
  were not measured.

## The specification

What rename(2) says, carried out on a file system of two names: NOREPLACE fails
if something is there, two names of one object stay as they are, EXCHANGE
swaps, else the new name holds the source and the old one nothing or a
whiteout. Then what a cache has to do: record each name as it is after, and as
unknown only where it cannot know; read again and drop each directory and each
object whose entry changed, once; retire the one object that lost its name.

The same text was run two ways: natively over every case the function can tell
apart (3 destinations, 2 parents, each flag set of the 3 known flags and each
unknown bit: 222 calls), and by crux for every id and all 2^32 flags (30 paths,
5373 goals proved, 9 s, 512 MB). The test that lands says it in other words
(`dcfs/rename_plan_test.cc`), and was run against every break again.

## The breaks

Each planted alone, and run against today's tests (`dir_cache_fs_test`,
`rename_diff_test`, `rename_observer_test`), the native test and crux.

| break | today's tests | native | crux |
| --- | --- | --- | --- |
| a whiteout recorded as "nothing there" | found | found | found |
| an exchanged object retired | found | found | found |
| the old directory not read again | found | found | found |
| the new directory not read (a moved directory's link counts) | found | found | found |
| the new directory not dropped from the kernel | found | found | found |
| an exchange across directories reads one of them | found | found | found |
| an exchanged object not read | found | found | found |
| a replaced object not dropped from the kernel | found | found | found |
| one inode under both names: the old name "nothing" | no | found | found |
| one inode under both names, taken as replaced (a living file retired) | no | found | found |
| one inode under both names, taken for a change | found | found | found |
| a flag bit the kernel does not know, let through | no | found | found |
| EXCHANGE with WHITEOUT let through | no | found | found |
| EXCHANGE with nothing there goes on | no | found | found |
| ids compared in 32 bits | no | no, then found | found |
| NOREPLACE: what is there not marked before the call | no | no, then found | no |
| the failed call's names not looked up again | found | not in the plan | not in the plan |

- NOREPLACE with something there: the call fails with EEXIST and the failure
  path looks both names up again, so no answer was found that this break makes
  wrong. That path is the handler's, and only today's tests see it (the last
  line). But the plan's first half is carried out before the call, the object
  marked and held, and the specification had asked nothing of it: the reader's
  finding. The test that lands does.
- The three flag breaks change no answer: the backing refuses the same call
  with the same errno. They cost a phase 1, a durable commit, for nothing.
- The kernel sends no rename between two names of one inode. A stale dentry
  may; no test had it.
- The 32 bits: the native test's ids were 1 to 4. With ids that differ only
  above bit 32 it finds the break too. Somebody has to think of that; crux does
  not need anybody to.

## What crux needed

Three things beyond the decoders' build, none in the product code: the loop
vectorizer off for the harness ("Attempting to evaluate poison value"), local
variables zeroed there (a compare of `std::optional` reads the value before it
knows that there is one), and another list for `llvm-extract`, whose own names
functions of the decoder. The next function would need no more.
`std::optional`, a fixed array and an enum in plain data are no obstacle.

## The rule it speaks for

1. A decision over few cases (which ids are equal, a handful of flags, enums):
   a native test of every case against a specification written as the manual
   says it. It says as much as the proof, runs in every build, on arm64 and
   under the sanitizers, and is read by anybody. Its ids differ in high bits.
2. A decision over numbers, lengths, bytes or order, where the cases cannot be
   listed: crux. (Sums of times, seqs compared, a parser.)
3. The gain was the specification, not the tool: six breaks that no test of
   today sees are seen by either.

A proposal, no decision: it differs from what was agreed for the core on
2026-12-24 (every function of it with a crux proof), which russ has not given up
(row F3082 has his words). Rename lands with the native test alone, as a
behaviour is tested one way. The crux harness is not kept; this note says how to
make it.

One other scattered decision was seen, "who may still write this file"
(`IsKept`, `MayStoreUnseen`, `MayBePunched`, `MayRecordCapability`,
`CanFillXattrs`, `KernelMayWrite`): left as it is, since each is tied to its own
operator of `formal/dcfs_atime.tla`.
