Written by: Sonnet 5.5 (2026-12-24), a worker for Product

# crux-llvm adopted for the decoders: plan, build, trust, deletions

Row F3074. russ, 2026-12-24: "Yes to adopting crux-llvm." and "Don't forget
to delete tests which crux subsumes". It replaces the closed-list static check
of the row, which will not be built. The study behind it:
parser-proof-study-2026-12-23.md and parser-proof-third-party-2026-12-24.md.
Marks: (read), (measured) in lane 113, branch parser-proof-real, (inferred).

## What is proved, in four lines

All 41 served opcodes: for every message of every length up to a bound per
opcode (the table below), every byte symbolic, the decoder accepts exactly the
messages the header lets through and the table's row places, and decodes the
header and every field of the request to what the message holds (measured: 41
proofs, 0 disproved; goals from 231 to 6135 each). The header's own refusals
(`len`, `total_extlen`, a request before INIT, a second INIT) are in every
proof's expectation, and alone in three more. 14 planted breaks are found by
canaries (14 plants, and a proof of nothing); 82 runs with `check(false)` on
one side of a shape are found.

## The plan, as built

1. It lives in `tools/parser_proof`, its own package (a bitcode build, x86-64).
2. One `NAME_proof_test` per shape: `OPS` in BUILD.bazel for `harness_ops.cc`
   (41 opcodes, whose row is read by `decoder_reference` from the shape
   `table_header_gen` writes from `table.txt`), `harness_header.cc` for the
   header. Green only on "Valid",
   every goal proved (`verdict.cc`, with a test on canned outputs).
3. `shapes_test`: the decoder is probed for the opcodes it serves (0 to 4095);
   each needs a proof or a line of `unproved.txt` (empty now, shrink-only).
4. A row of the table that `ParseRowShape` cannot read, or that has no `op=` or
   `in=`, fails `table_header_gen` (a test of its own); a second plain shape of
   an opcode fails a `static_assert` in `harness_ops.cc`, except WRITE and
   SETXATTR, where dcfs asks for one (the 40-byte struct, the 8-byte compat
   prefix); the shapes with an extension are requests with `total_extlen` not
   0, which the header's proofs refuse and `row_shapes.h` counts.
5. RELEASE, RELEASEDIR and INTERRUPT take the table's rows now (main's
   extractor derives them), and so does BATCH_FORGET (a struct, then as many
   16-byte forgets as it counts; at most 4 are proved). Nothing is typed by
   hand; `static_assert`s tie each to the UAPI struct size.
   IOCTL has two rows: the struct alone, and with a payload `in_size` counts;
   the second is the first when `in_size` is 0, and the proof takes it. Only
   two kinds of row name no opcode, both of `fuse_file_put` (RELEASE's
   send): `opcode=0[never stored]` (the object is sent as it was made) and
   `opcode=any[fuse_open_out.open_flags]` (with an OPEN's reply in it); they
   are skipped, since no op's shape is theirs, and decoder_check_test's
   `AnObjectSentUnfilledIsNoOpDcfsServes` checks, for each row of the table,
   that dcfs serves no such opcode. Any other `opcode=` fails the generator.
6. Canaries (`plant_source`: one `expand_template` substitution in a copy of
   `fuse_wire.cc`), each green only if the tool disproves the check its tag
   names (`verdict`, `fh`, `header.uid`, `nodeid`, `width`, `memory`...).
7. On a machine without a crux binary (arm64) the targets are not built: the
   proofs are skipped there as incompatible.
8. The coverage and sanitizer builds skip every target (`HOST_ONLY_COMPATIBLE`).
9. A crux run ended by a signal (exit 137 from the outer `timeout -s KILL`)
   fails its action: it is not cached as an output.
10. Not proved: the table, what a request means, the compiler, the shipped
    object, and the decoder's behaviour for a bigger message than the bound.

## The build and what CI would pay

- Archives (measured: the repository cache's files): crux-llvm 37,385,245
  bytes, Z3 4.15.2 zip 52,492,407 bytes; 152 MB each unpacked. Both fetched
  with integrity hashes; licences BSD-3 and MIT (read).
- Fetched when `//tools:test_graph` is analysed, not only when a proof runs:
  its genquery scopes `//tools/parser_proof:every_test` (tools/test_roots.bzl)
  (read). Main (2026-12-24): the 90 MB are all right; the jobs restore them
  from the repository cache, fetched anew only when MODULE.bazel.lock changes.
  A cold GitHub runner's time to fetch and unpack is not measured: nothing here
  ran on one. Say so to Main.
- Where they run: the crux action and the test are skipped in the ASan, UBSan,
  MSan and `coverage_build` configurations (measured: building a `_crux` target
  and a proof test with each such config and
  `--skip_incompatible_explicit_targets` ran no action but one internal). The
  native tables run in all of them. On
  arm64 they are skipped by `TARGETS` (no crux binary).
- Run time and memory of the crux action of each shape (measured, remote
  executor, one run each: `.measure` output of each `_crux` target, which no
  test reads; CPU time is close
  to wall time, one thread). Longest first, proofs of the tree:

| proof | wall s | peak MB |
| --- | --- | --- |
| RENAME2 (two runs) | 124, 77 | 618 |
| RENAME | 62 | 617 |
| SYMLINK (two runs) | 106, 58 | 462 |
| BATCH_FORGET (4 forgets) | 8 | 728 |
| MKDIR, CREATE, SETXATTR | 8.1, 8.0, 7.3 | 354, 452, 453 |
| the other shapes | 1.7 to 6.4 | 243 to 453 |
| header, any opcode | 4 | 334 |

  The canaries: the slowest is the BATCH_FORGET swap, 45 s and 855 MB; the
  read-past-the-end plant peaks at 2574 MB (34 and 107 s in two runs). The
  any-opcode header plant took 195 s with every opcode symbolic; with the
  opcode assumed above 4095 (no decoder is reached after the header, and the
  plant, a check removed from the header, is still found) it takes 1.5 s. Four
  of the largest
  proofs at once would take about 2.6 GB, a canary pair with the memory plant
  under 6 GB: they fit 16 GB on 4 CPUs, so no resource tag is set. A run is
  one `genrule` action, which has no memory tag in Bazel; the outer limit is
  `timeout -s KILL 900`, over four times the slowest.
- Not measured: a cold run on GitHub's runner, and what libc++ and Abseil as
  bitcode cost there (the 195 s whole-package run measured earlier had them
  cached).

## The reader's findings, mended (what each is now)

1. Fields: the decoded header is compared in every harness (`CheckHeader`), and
   each request is bound whole (a structured binding), so a new field breaks
   the build; `width` and `unnamed_bits` are checked, with canaries.
2. Bounds: names and payloads of 255 bytes with the NUL beside them; two names
   510; SETXATTR's name, NUL and value 255 + 1 + 255; 4 forgets; a tail of 8
   bytes after a final struct. The earlier notes' "names to 255" and "the bound
   on names is gone" were false: the bound is the buffer, per shape, below.
3. Only the opcode is assumed; `len`, `total_extlen` and the state go into the
   expectation of every harness. The three header proofs are for a GETATTR, an
   INIT and (one way) any opcode.
4. `table_header_gen` fails on a row it cannot read; no shape is typed by hand.
A test of the generator (`caller=` was this class).
5. The opcode of a shape is the harness's own define (BUILD gives it once).
   Probing goes to 4095.
6. The message is the last n bytes of the buffer, so a read past its end leaves
   the allocation: measured by the canary `plant_a_read_past_the_end` (a read
   one byte past: "Error during memory load"). Inside the buffer, before the
   message, a read is not seen; the decoder reads forward only.
7. Vacuity: per shape, a run with `check(false)` where the decoder accepts and
   one where it refuses, both found (82 runs). A proof of nothing (a false
   assumption) is a canary of its own, green only if the verdict calls it no
   proof.
8. Canaries: a wrong accept, a read past the end, a header field, an
   uncompared field, the width, BATCH_FORGET's fields, each header check
   removed (for a GETATTR, and one for any opcode), a proof of nothing; each
   expects the check it names.
9-10. Done (above). 11. The archives: above; `c++abi_proof` is gone.

## What each proof assumes, and what lies beyond

Assumed by all: the header's opcode and nothing else of it; the stubs (the
digits and text of a refusal, `memchr` as the first-match contract, a forward
copy: `stubs.cc`); bitcode of Clang 22.1.8 at -O2 with libc++ built from
source, not the shipped object; the row as `table_header_gen` gives it. Beyond
all: a message longer than the bound; the errno and `ProducedByDcfs` of a
refusal (the stub makes a status of no text).
The bound is the longest message in bytes, `n`; goals are crux's (measured).

| opcode | row | bound n | goals |
| --- | --- | --- | --- |
| INIT | struct 64 | 112 | 865 |
| DESTROY, READLINK, STATFS | none | 48 | 231 |
| FORGET, ACCESS, OPEN, OPENDIR | struct 8 | 56 | 518 |
| INTERRUPT | struct 8 | 56 | 518 |
| LISTXATTR | struct 8 | 56 | 526 |
| GETATTR | struct 16 | 64 | 831 |
| FSYNC, FSYNCDIR | struct 16 | 64 | 542 |
| FLUSH, RELEASE, RELEASEDIR | struct 24 | 72 | 558-630 |
| LSEEK | struct 24 | 72 | 582 |
| READ, READDIR, READDIRPLUS | struct 40 | 88 | 582-614 |
| FALLOCATE | struct 32 | 80 | 614 |
| SETATTR | struct 88 | 136 | 1869 |
| COPY_FILE_RANGE, _64 | struct 56 | 104 | 710 |
| LOOKUP, UNLINK, RMDIR, REMOVEXATTR | name | 304 | 1153 |
| SYMLINK | 2 names | 560 | 2344 |
| MKDIR, LINK, GETXATTR | struct 8, name | 312 | 1766-1812 |
| MKNOD, CREATE, TMPFILE | struct 16, name | 320 | 1766-1889 |
| RENAME, RENAME2 | struct 8 or 16, 2 names | 568, 576 | 3227, 3303 |
| WRITE | struct 40, payload | 343 | 1758 |
| IOCTL | struct 32, payload | 335 | 1822 |
| SETXATTR | struct 8, name, payload | 567 | 2640 |
| BATCH_FORGET | struct 8, 4 forgets | 120 | 6135 |
| header: GETATTR, INIT, any | whole request | 56, 104, 48 | 15, 18, 1998 |

A name, a payload or a tail beyond the bound is the same loop with more bytes,
not proved: the decoder's `find` and `subspan` have no bound of their own.

What crux does not bear (each met, and shaped around): relative lookup tables
(`-fno-jump-tables`), pointer subtraction the optimiser speculates
(`-phi-node-folding-threshold=0` and two flags), `align` operand bundles
(dropped), `-O0` (a bitfield load of `std::string`), a copy of no bytes from
null, a symbolic number in text (stubbed), and an indirect call through a
function pointer: an `absl::FunctionRef` as the harness's check failed with
"Failed to load function handle" in the two proofs whose checks the optimiser
did not inline (SETATTR, BATCH_FORGET), so the expectations take the check as
a template parameter, a functor.

## What the proofs made needless (deleted, in the deletion commit)

14 plants, each against the tests before the deletion (red = the test failed
on it) and against its canary (found = the proof is red on the plant):

| plant | fuse_wire_test | decoder_check_test | canary |
| --- | --- | --- | --- |
| refusal when `dummy == 7` | green | green | found |
| a bit lost, bit 40 when bit 41 | green | RED | found |
| `mtime` from the wrong bit | RED | RED | found |
| narrow clamp one too high | RED | RED | found |
| refusal at a name of 200 | green | green | found |
| `total_extlen` not checked | RED | green | found |
| `len` not checked | RED | green | found |
| request before INIT accepted | RED | green | found |
| `End()` dropped (wrong accept) | RED | RED | found |
| read one byte past the end | green | green | found (memory) |
| header `uid` from `gid` | RED | RED | found |
| `unnamed_bits` inverted | RED | RED | found |
| width of a copy | RED | RED | found |
| BATCH_FORGET fields swapped | RED | green | found |

Four plants only the proofs see; none that a test sees and a proof does not.
After the deletion all 14 are still found: each canary is a test of this
package and passes. Four more plants, run over the tree after the deletion:
`Data()` returning InvalidArgument for Malformed (red: expectations_test; the
proofs of WRITE, IOCTL and SETXATTR go red too, though by crux's refusal of
the status's construction, not by its code), `NamedValidBits` with UID and GID
swapped (red: fuse_wire_test), `refused=1` on one kernel's GETATTR row (red:
decoder_check_test), and the guard of IOCTL's struct-alone row taken off (red:
only decoder_check_test's `EveryServedOpHasOneShapeDcfsIsSent`; every proof
stays green, as the reader said it would). What the commit deleted:

- `dcfs/fuse_wire_test.cc`: 45 decode tests of proved shapes, for lengths in
  the bound. Kept: `TheHeaderOfARefusedBodyIsDecoded` (a function the proofs
  do not read), `OnlyForgetsAndInterruptsAwaitNoReply`,
  `AnUnknownOrUnserved...`,
  `ANameLongerThanNameMaxIsTakenWhole` (300 bytes: beyond the bound),
  `NamedValidBitsAreTheKernelsBitsOfTheChanges` (a pure function, not a
  decode), the two sweeps (they run the decoder under ASan and on arm64 and
  check EIO, which the proofs' stub does not say) and the encoders.
- `tools/fuse_extract/decoder_check_test.cc`: `TheDecodersAgreeWithTheTable`
  and `TheReasonsOfTheFieldsLeftOutHold`, with the helpers they alone use.
  Kept: `EveryOpTheDecoderServesIsCheckedOrListed` (it reads the table's
  `refused=` and `hand-built=` counts, which no proof does), the comparable
  rows, page flags, paths not followed, shapes dcfs does not grant, the older
  minor, the ENOSYS ops and the reply sizes.
- What takes their place: `expectations_test` runs the proofs' own
  expectations (`CheckFields`, one per opcode, in `expectations.h`) natively,
  for each opcode and shape on a message of distinct bytes, and on messages to
  be refused with EIO (a byte short or long, a wrong `len`, an extension, the
  other state, a count one too many, a second NUL, a NUL inside a name), from
  exact-size heap blocks, so that ASan, UBSan, coverage and arm64 run the
  decoder on them; also a name of 300 bytes, a payload of 300, 6 forgets (past
  the proofs' bounds). The UAPI structs are bound whole there, each field
  named once and each one no request holds named `dropped_` with its reason, so
  a field added to one breaks the build; `TheReasonsOfTheFieldsLeftOutHold`
  is back in it (lock_owner and open_flags against FUSE_POSIX_LOCKS,
  FUSE_FLOCK_LOCKS and FUSE_ATOMIC_O_TRUNC, which dcfs does not grant).
- The 45 deleted tests of `fuse_wire_test.cc`, every name, by what covers
  it. P: the proof of the opcode(s) (its `_proof_test`, and the canary named);
  N: `expectations_test`, which runs the proofs' own `CheckFields`, with the
  messages named. "None of the four": the errno of a refusal, a second NUL,
  anything past the bounds, the sanitizer and arm64 builds are all N's (EIO
  and `ProducedByDcfs` asked of each refusal; a second NUL, a NUL inside a
  name and an empty name; names and payloads of 300, 6 forgets; exact-size
  blocks in every build), and the guests still run the real kernels'
  messages. The text of a refusal is session_loop_test's (what the loop logs).
  What the deleted tests had that this has not: their expected values were
  written by hand, apart from the decoder and from `expectations.h`; now
  `CheckFields` is the one measure for the proofs and the native test alike,
  so a field named wrongly the same way there and in the decoder passes both,
  and only the guests' real messages would show it. Accepted, with
  `NameEveryField` and a reader's eyes on each `CheckOp`.

1. TheHeaderIsDecoded, AMessageShorterThanItsHeaderIsRefused,
   AHeaderWhoseLenIsNotTheMessagesIsRefused, AnExtensionIsRefused,
   OnlyInitComesBeforeInit. P: the header proofs and every opcode's header
   expectation (canaries for `len`, `total_extlen`, the state). N: the
   message, a header cut short, len too long and short, an extension, the
   other state.
2. AnOpcodeHeaderCutShortIsRefused, BytesPastTheLastArgumentAreRefused,
   ANameWithoutItsNulIsRefused, ALengthThatOverrunsTheMessageIsRefused. P:
   every opcode's proof (the wrong-accept and name-of-200 canaries). N: every
   prefix of the message, a byte long, 9 bytes long, len too long; a count of
   2^32 - 1 is the proofs' alone (natively the count is one too many).
3. ABatchForgetWhoseCountIsNotItsArrayIsRefused,
   AWriteWhoseSizeIsNotItsDataIsRefused. P: the batch_forget and write
   proofs. N: a count one too many, every prefix.
4. ALongerInitIsReadByItsPrefix,
   ALongerHeaderWithNothingAfterItIsReadByItsPrefix. P: init and the opcodes
   whose row ends in a struct (a tail of 8). N: a byte long, 9 bytes long.
5. AGrownHeaderBeforeANameIsReadAsTheName, AGrownHeaderBeforeAPayloadIsRefused,
   TheGrantedLongSetxattrHeaderIsRefused, TheHeadersPaddingIsNotRead. P (the
   long SETXATTR header also by decoder_check_test's
   `AShapeOfAFlagDcfsDoesNotGrantIsRefused`). N: AGrownHeaderBeforeAPayload by
   a byte long; the others none, the shapes are not in the row.
6. EveryNamedRequestTakesExactlyItsNames, NamedRequests, AnEmptyNameIsAName.
   P: the name opcodes' proofs. N: each name's place, an empty name, a second
   NUL, a NUL inside a name.
7. RequestsWithNoArguments, Forgets, AnInterruptNamesItsTarget,
   AccessAndXattrs, Opens, Reads, Releases, SyncsAndFlush, FallocateAndLseek,
   MknodAndMkdirCarryTheUmask, RenamesAndLink, CreateAndTmpfile. P: each
   opcode's proof (the bit-lost, wrong-bit, header-field and
   field-nobody-compared canaries). N: every field of each message, with
   distinct bytes, all ones and all zeros, each struct bound whole.
8. GetattrHasAHandleOnlyUnderGetattrFh, InitJoinsFlags2OnlyUnderInitExt,
   SetattrCarriesItsValues, SetattrChangesAreTheKernelsBitsButLockownerAndFh,
   AValidBitNoChangeNamesIsAnUnnamedChange. P: the getattr, init and setattr
   proofs (the `unnamed_bits` canary). N: all ones and all zeros (FATTR_FH and
   FUSE_INIT_EXT each way), each bit of `valid` alone.
9. ANarrowCopyIsClampedAndAWideOneIsNot, ANegativeCopyOrSeekOffsetIsNegative.
   P: the copy_file_range proofs (the clamp and width canaries), lseek. N: all
   ones (an offset of -1, a length past the clamp).
10. AWriteCarriesItsData, AnIoctlCarriesItsInput, AnIoctlWithNoInputHasNoData,
    ASetxattrWithNoValueHasNoData, ABatchForgetOfNoForgetsIsEmpty,
    SetxattrHasTheShortHeaderAndItsValue. P: the write, ioctl, setxattr and
    batch_forget proofs. N: a payload of 5 bytes and of 300, none (a count of
    0), 3 and 6 forgets.

- Not to be deleted: the guests' kernel-facts tests (they pin what the kernel
  sends), session_loop_test (the loop answers a refused message EIO, warns
  once), dir_cache_fs_test and backing_syscalls_test (they build requests only
  to drive a handler); none asks only how a request is decoded (read, not run).

## Where else crux could be used in dcfs (no building)

One entry each: what would be proved; what it replaces or adds; whether crux
could (`std::string` is the risk: its appends and `reserve` ran in the decoder
only as empty strings, so a function that builds a string is untried).

- ForEachDirentName (dcfs/dirents.h): for any bytes, no read past the end,
  every name visited is a record's name and not `.` or `..`, a refusal exactly
  at a short head, a length under the head or past the end, a name without its
  NUL. Replaces the malformed-record cases of dirents_test; adds every byte.
  The same machinery as the decoder (`Load`, `find`, the refusal's text), a
  counting lambda for `visit`. Likely: the best next one.
- DeviceId::Serialize and Parse (dcfs/device_id.h): Parse of Serialize is the
  identity for every uuid and sub-volume; Parse refuses exactly the strings
  not 24 bytes; the bytes are the uuid then little-endian. Adds all values. A
  24-byte `std::string` (past the short-string size, so the heap): untried but
  small. The handle's bytes come from `name_to_handle_at`: nothing of ours to
  prove but the blob's storage, which is SQLite's.
- The relatime rule of TouchAtime (dcfs/metadata_cache.cc, a lambda inside a
  SQLite function): equals the kernel's `relatime_need_update`, and no signed
  overflow of `now - atime` for any value (a likely finding: crux checks it,
  the code does not). It needs the rule as a function of seven integers, which
  names it and shortens `TouchAtime`: simpler, not a seam. Goes to the
  pure-core trial, row F3082.
- EscapeBytes and UnescapeBytes (dcfs/escape.cc): Unescape of Escape is the
  identity for every byte string up to n, Escape is printable ASCII on one
  line, and Unescape accepts exactly what Escape makes. Adds all bytes to
  escape_test's cases. `std::string` appends and `reserve`, and a fork a byte:
  n of 4 to 6 (inferred).
- The fuse_wire encoders (EncodeEntry, EncodeAttr, EncodeOpen, EncodeCreate,
  EncodeWritten, EncodeCopied, EncodeLseek, EncodeXattrSize, EncodeStatfs,
  EncodeInit): each output byte at each UAPI offset is the field given, for
  all values. Adds all values to fuse_wire_test's cases. `Store` is a
  `bit_cast`: easy. `ToWireTimeout` uses `absl::Duration` arithmetic
  (untried); `EncodeIoctl` returns a string.
- MapsLineIsOn, MountinfoLineIs, UnescapeMountinfoPath, ForcedReadOnlyIn
  (dcfs/mount_holders.h, mounts_below.h): no read past a line's end, for any
  line of n bytes; the device fields compared whole; octal escapes decoded.
  Each needs a second reading by hand to prove agreement; only the no-overrun
  is free. A fork a byte of the line: 20 to 40 bytes (inferred).
- ParseWritebackValue (dcfs/backing.cc, in an anonymous namespace of a
  4000-line file): the result is `unit * unsigned(int32)` for every text
  `SimpleAtoi` accepts, and a refusal for the rest. Needs the function in a
  header, a product change; `SimpleAtoi`'s digit loop and `Duration`'s
  multiply are untried. Medium.

Out of reach: everything that calls SQLite, a syscall, a coroutine or the
kernel; and anything whose specification would be a second hand-written copy
of the same logic.

## Not done

A symbolic opcode against expectations (the one-way header proof only); the
bound beyond 255, 8 and 8 (native messages run past it, with the same
expectations); arm64 (no binary); CI's cold cost; coverage of fuse_wire.cc as
a whole (the gate judges the changed lines).
