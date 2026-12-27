# The kernel as the FUSE request specification

Written by: Sonnet 5.5 (2026-12-21), a worker for Product

Status: study, no code changed. Row F2003. Asked by russ, 2026-12-21, in
steps that this note follows to its end:

1. The request decoder should go live proved, not fuzzed ("I don't like
   fuzzing because it's nondeterministic. I'd prefer a more sound
   approach"), which led to a study of EverParse.
2. "We have the Linux source code, which is the reference implementation of
   the other side of the wire protocol. Could we use e.g. libclang to use
   Linux as the specification?" and "the golden file will rot over time as
   kernels move on and get new fuse features".
3. "Table-driven, no EverParse" (as relayed by Main): /dev/fuse bytes come
   from the kernel, not an adversary; the bug class that bit us (field
   mapping: SETATTR's uid/gid taken from the wrong place) is outside what
   EverParse proves; the kernel-as-specification work removes the
   hand-written description.
4. "The code which generates the grammar from it is going to need to be as
   generic as possible, so that it can have the best chance of successfully
   generate a grammar over future kernels too." And: "I said libclang, but
   is it the best tool for the job?"
5. "If Clang's dataflow framework crashes on some of our code, we can fix the
   dataflow framework. That's probably better than writing a new one from
   scratch." And: "I think I'd still rather not have the table be
   hand-written; similarly to the grammar, the wire format may change and it
   would be nice if the parser automatically updates."
6. After a later measurement of the Clang Static Analyzer (section 1.5.9):
   "Yes I agree to use Clang Static Analyzer." (russ, 2026-12-21). It
   replaces the dataflow framework of item 5 as the engine.

Marks: READ means read in a file this turn. INFERENCE means reasoned from
what was read. UNCONFIRMED means it needs running something this study did
not run: nothing was built or run, no compiler, no kernel build, no
prototype, no EverParse binary. Repository files are cited by path and
symbol (the repository is at main `e47eccd7d`), the kernel by path, function
and tag, external sources by URL and the date read (2026-12-21).

**Which kernel every READ is about.** The repository builds linux-6.12.122,
linux-6.18.68 and linux-7.3.9 (`MODULE.bazel`: `linux_6_12_tarball`,
`linux_6_18_tarball`, `linux_latest_tarball`) and vendors the uapi header
from tag v7.3 (`third_party/linux_uapi/README.md`). The local kernel tree
`~/Sources/linux` has only mainline tags: every READ claim about the kernel
in this note is about the base tags **v6.12, v6.18 and v7.3** (v7.3 and
v7.3-rc7 have no difference in `fs/fuse` or `include/uapi/linux/fuse.h`,
checked with `git diff --stat`), **not** about the pinned stable releases.
That the stable releases differ in nothing that touches a request's
construction is UNCONFIRMED; the real check unparses the three pinned
tarballs in a build action, which I cannot do, and it is in the first
slice's measurements (section 1.5.6). The README of `third_party/linux_uapi`
records that the header of v7.3.9 equals the one of v7.3-rc7. Function
names below carry the tag at which they exist.

## 0. The answer in brief

**The decisions (russ, 2026-12-21).** The engine is the **Clang Static
Analyzer**, run over the commands of the kernel's own build: "Yes I agree to
use Clang Static Analyzer." (russ, 2026-12-21), after the measurement of
section 1.5.9. The per-opcode table is **generated** from the kernel by the
extractor, not hand-written, so that "the parser automatically updates" when
the wire format changes. This replaces Clang's dataflow framework
(`clang/Analysis/FlowSensitive`), the engine this note chose earlier the same
day: SUPERSEDED. Its analysis stays in sections 1.5.3 to 1.5.8 as the
considered alternative and a fallback. The IR and JSON AST routes are
fallbacks too. The first slice is now a locator and extractor on the output
of the pinned clang's `-analyze` (section 1.5.11); the Clang analyzer
libraries (row 25.160c, being measured by the tools session) replace its dump
parsing later.

**The two findings that most change the plan if they are wrong**, as the
fact-check put them:
1. **Which opcodes are easy.** My earlier split (12, 16, 6, 4 and 3 opcodes)
   was drawn for v7.3 only and applied inconsistently. Redone by the analysis
   each opcode's construction needs, per kernel (section 1.4): at v6.18 and
   v7.3, 9 opcodes need only one function's assignments (class A), 12 an
   inlined same-unit helper (B), 5 a callee that completes and sends the
   request (C: MKNOD, MKDIR, SYMLINK, LINK and FSYNCDIR), 7 an `fuse_args`
   embedded in a larger struct (D: INIT, READLINK, READ, READDIR, READDIRPLUS,
   RELEASE, RELEASEDIR), 5 path conditions (E: WRITE, SETXATTR, IOCTL, and the
   COPY pair), and 3 never use `fuse_args` (F). At v6.12 the split is 13, 9,
   5, 7, 3 and 3 over 40 opcodes. Cumulative coverage by stage is 9, 21, 26,
   33, 38, 41 (v6.18, v7.3) and 13, 22, 27, 34, 37, 40 (v6.12). All counts are
   INFERENCE from my reading of the sites, not output.
2. **The framework needed Clang libraries that nothing in the repo builds**
   (SUPERSEDED for the first slice: the analyzer's `-analyze` is in the pinned
   `clang` binary and needs no library, section 1.5.9; the libraries stay the
   later step). The
   style matchers drive the prebuilt `clang-query` and `clang-tidy` binaries
   and link no Clang libraries; the pinned release's extraction drops the
   clang headers and static libraries; `third_party/llvm/README.md` says
   "Nothing in the tools is built from it yet: the only target is
   `//third_party/llvm:support`". Building clang's libraries from the pinned
   `llvm-project` overlay is part of the goal of the queued, unbuilt row
   25.160c (`docs/plan/efforts/dedup/AGENTS.md`), though not its title
   ("Static source-built clang-tidy"). It is the costly, unmeasured path.

**The framework (SUPERSEDED as the engine; its analysis is kept) can carry the
control-flow and heap-shape part, not arrays or integers.** READ at
llvmorg-22.1.8 (section 1.5.3): the framework has no
array storage location and no handler for array subscripts ("FIXME: Add
support for ArraySubscriptExpr"), integer values are opaque (`IntegerValue`
has no number, `sizeof` and `+` are not modelled: "because we don't model
integers"), unions are one location per member, context-sensitive analysis
is bounded (default depth 2, no recursion) and, per a reading I could not
confirm, runs the callee with a no-op analysis, so our own transfer function
would not run inside an inlined callee. So the arrays of `in_args[i]`, the
symbolic sizes and the callee instantiation are models we write on the
framework (normal use), with a small core patch for the callee case; an
array location in the core would be an invasive upstream change we avoid.
The crash recorded in `.clang-tidy` is a clang-tidy check's use of the
framework on C++ `absl::StatusOr`, not a crash on C (section 1.5.3).
Estimate: 4,500 to 7,500 lines of C++ in all, medium-to-high risk; the
fallback triggers are named in section 1.5.5.

**Layouts need no parser**: `sizeof` and `offsetof` assertions compiled
against each kernel's `fuse.h` (section 1.1). Between v6.12 and v7.3 no
request struct changed.

**The table is generated** (section 1.6): per opcode the fixed struct, whether
it ends the message, the parts that follow and the field that governs each
length, with the cross-field rules the engine can derive (WRITE's `size` is
the data argument's length because both are assigned `count`). The three
kernels' tables are merged: a disagreement on a shared opcode fails the build
unless the extractor can key it by the negotiated minor or a granted flag.
What cannot be derived is a short list of policy lines and an explicit
exception list for what the engine cannot read (WRITE's writeback path, and
the `dev.c` serialisers if the same engine cannot read them), each tied to a
kernel function.

**Field mapping, the bug class that bit** (section 2.3): the typed request's
field reads are generated from a small declaration list that names the
kernel struct once and the fields dcfs uses, so there is no hand-written
`.x = in.y` to mis-map; about ten derived conversions stay by hand.

**The decoder**: one bounds-checked reader (about 100 lines) driven by the
generated table, checked by an enumeration of about 4,300 classes (24,000 with
the header dimensions crossed; section 2.4), not a model checker (the repo
decided CBMC and ESBMC "handle C++20 and Abseil poorly" and that
"Exhaustive small-input tests cover pure functions").

**What pins the generator**: with the table and the enumeration oracle both
derived from the kernel, the independent check is the kernel-facts guest test,
which decodes real requests. It is tagged `manual` and runs weekly, not in the
default gate (section 3); that gap, and what must change, are named there.

**What needs russ or another session:** whether the generated table is checked
in (a regeneration test) or built on every build; the kernel-facts test in the
gate; the cost of the Clang libraries (row 25.160c). The libfuse goldens
retire with libfuse; the older note keeps them as a frozen record
(`docs/plan/notes/own-fuse-protocol-2026-12-19.md`, section 4.1), and this
note replaces that sentence.

## 1. The kernel as the specification, checked in the build

### 1.1 Part (a): struct layouts

**Which kernels and which header (READ).**

| What | Where | Protocol |
| --- | --- | --- |
| dcfs compiles against | `third_party/linux_uapi` (`MODULE.bazel` `linux_uapi_fuse_h`), Linux v7.3 | 7.46 |
| QEMU guest kernel | `MODULE.bazel:linux_6_12_tarball`, linux-6.12.122 | 7.41 |
| UML guest kernel | `MODULE.bazel:linux_6_18_tarball`, linux-6.18.68 | 7.45 |
| newest QEMU guest kernel | `MODULE.bazel:linux_latest_tarball`, linux-7.3.9 | 7.46 |

The header dcfs compiles against is the newest. `dcfs/fuse_wire.cc` has a
`static_assert` that `FUSE_KERNEL_MINOR_VERSION` equals `kFuseProtocolMinor`.

**Is each older header a prefix of the newer? Verified by diff at the base
tags (READ).** `git diff v6.12 v6.18 -- include/uapi/linux/fuse.h` is 106
insertions and 4 deletions; `git diff v6.18 v7.3` (7.45 to 7.46) adds
`FOPEN_IO_URING_ZERO_COPY`, `FUSE_HAS_IO_URING_BUFPOOL` and uring commands.
Every difference:

| Change | Kind | A request struct? |
| --- | --- | --- |
| `FUSE_KERNEL_MINOR_VERSION` 41, then 45, then 46 | constant | no |
| `fuse_init_out`: `unused[6]` becomes `request_timeout` and `unused[11]` (u16) | reply | no |
| `FUSE_COPY_FILE_RANGE_64 = 53` | opcode | added; `fuse_copy_file_range_in` is unchanged |
| `struct fuse_copy_file_range_out` | reply struct | added |
| `FUSE_NOTIFY_INC_EPOCH = 8`, `FUSE_NOTIFY_PRUNE = 9`, `struct fuse_notify_prune_out` | notify codes and struct | added; only `FUSE_NOTIFY_CODE_MAX` is removed |
| `FUSE_OVER_IO_URING`, `FUSE_REQUEST_TIMEOUT`, `FUSE_HAS_IO_URING_BUFPOOL` | init flags | added |
| `FUSE_DEV_IOC_SYNC_INIT` | ioctl number | added |
| `fuse_uring_*` structs; `fuse_uring_ent_in_out.padding` becomes `offset` | io_uring only | no (not on /dev/fuse) |

So at the base tags no `fuse_*_in` struct that /dev/fuse carries changed in
size or in a field. The header does not state "only grows at the end, gated
by the minor" as a rule; its changelog (the comment at the top of
`include/uapi/linux/fuse.h`) lists each change, and at 7.1 says "add padding
to messages to accommodate 32-bit servers on 64-bit kernels". The rule is
INFERENCE from the history of the file; the check below makes it a checked
fact per kernel.

**Why no generator is needed (INFERENCE from READ).** The table states each
length field as `offsetof(fuse_write_in, size)` and
`sizeof(fuse_write_in::size)`, and each struct size as
`sizeof(fuse_write_in)`: the header's own
declarations, so for the header dcfs compiles against there is no second
description to agree with. With the table generated (section 1.6) the
generator emits those expressions, not numbers, so the compiler resolves them.
For the guests' kernels, one translation unit including the table is compiled
once per kernel against that kernel's `include/uapi` (the unpacked tarball's
`include/uapi` and `arch/x86/include/uapi` on the include path), with
`static_assert` that every row's `sizeof` and `offsetof` equal the vendored
header's, for each opcode that kernel's header defines. Width and signedness
come from the member type. A renamed member fails `offsetof` in the compiler.
No libclang and no emitted layout description to drift.

**Opcodes.** A function over `enum fuse_opcode` with a `switch` that names
every enumerator and has no `default` fails to compile under `-Wswitch`
(warnings are errors) when a header gains an opcode, until the opcode is
classified served or unserved. Compiled against each kernel's header it
catches a new kernel's new opcodes at once (INFERENCE).

**Alignment, unions, flexible members (READ).** The changelog says padding
was added at 7.1 and the request structs carry explicit `padding` fields.
UNCONFIRMED: that every request struct's size is a multiple of 8; the
assertions pin whatever it is and the decoder reads by `memcpy`. The request
structs have no unions. The only flexible array is `fuse_supp_groups::groups`
inside an extension, which dcfs refuses. `fuse_forget_one` arrays are the one
array of a request (BATCH_FORGET).

### 1.2 Part (b): how every request is built

READ at the base tags. A request is a `struct fuse_args`: `opcode`, `nodeid`,
`in_numargs` and an array of `fuse_in_arg`, each a size and a value pointer.
The array `in_args` has **3 entries at v6.12** (`fs/fuse/fuse_i.h`) and **4 at
v6.18** (`fs/fuse/fuse_i.h`) **and v7.3** (moved to `fs/fuse/args.h`, which
does not exist at v6.12 or v6.18; `fs/fuse/req.c`, `notify.c` and `poll.c`
exist only at v7.3; `fs/fuse/dev_uring.c` from v6.18). The macro `FUSE_ARGS`
zero-initialises the struct, so an unset `in_numargs` is 0. `fuse_copy_args`
(`fs/fuse/dev.c`, all three tags) writes the arguments back to back after
`fuse_in_header`. The first argument is the opcode header, "Some op code have
that as zero size" (`fs/fuse/dev_uring.c:fuse_uring_args_to_ring`, v6.18 and
v7.3), which is what dcfs's `RawMessage::op_header` split relies on.

The opcode is set on 47 lines in v7.3, 47 at v6.18 and 46 at v6.12 (counted
per file under `fs/fuse` with `git grep -c` for the spellings `.opcode = `,
`args.opcode`, `->opcode = ` and `opcode = FUSE_`).

**(i) The regular pattern.** In one function: `args.opcode = X`, then
`args.nodeid`, then `args.in_numargs = N`, then for each `i` an `in_args[i]`
size of `sizeof(inarg)`, of the length of a name plus 1 or `strlen(name) + 1`,
or of a variable, and a value of `&inarg` or the name. In `fs/fuse/dir.c`:
`fuse_do_getattr`, `fuse_access`, `fuse_unlink`, `fuse_rmdir`, `fuse_mknod`,
`fuse_mkdir`, `fuse_symlink` and `fuse_link` (these four build `args` but a
callee sends it, see (iii)); in `fs/fuse/file.c`: `fuse_flush`, `fuse_lseek`
and `fuse_file_fallocate`; in `fs/fuse/inode.c`: `fuse_statfs` and
`fuse_send_destroy`; in `fs/fuse/xattr.c`: `fuse_getxattr`, `fuse_listxattr`
and `fuse_removexattr`; and FORGET as an ordinary request in
`fs/fuse/readdir.c:fuse_force_forget`. The size kinds are three: struct,
NUL-terminated name, variable (payload).

**(ii) Helpers (same translation unit).**
- `fuse_lookup_init` (`fs/fuse/dir.c`, all three tags) fills the caller's
  `args` through a pointer; it has no opcode parameter.
- `fuse_setattr_fill` (`fs/fuse/dir.c`) fills `args` through a pointer;
  `fuse_do_setattr` and `fuse_flush_times` send.
- `fuse_set_zero_arg0` (`fs/fuse/fuse_i.h`, v6.18 and v7.3 only) is a
  `static inline` writing `in_args[0]`; called from `fuse_lookup_init`,
  `fuse_symlink`, `fuse_unlink`, `fuse_rmdir`, `fuse_removexattr`, and in
  `dax.c`, `dev.c` (v6.18) and `notify.c` (v7.3).
- `fuse_create_open` (`fs/fuse/dir.c`) takes the opcode and builds and sends
  itself; called with `FUSE_CREATE` from `fuse_atomic_open` and `FUSE_TMPFILE`
  from `fuse_tmpfile`.
- `fuse_rename_common` takes the opcode and `argsize`; `fuse_rename2` calls it
  with `FUSE_RENAME2` and the size of `struct fuse_rename2_in`, or with
  `FUSE_RENAME` and the size of `struct fuse_rename_in`.
- `fuse_send_open` (`fs/fuse/file.c`) takes the opcode; `fuse_do_open` picks
  `FUSE_OPENDIR` or `FUSE_OPEN`.
- `fuse_fsync_common` (`fs/fuse/file.c`, not static) takes the opcode;
  `fuse_fsync` passes `FUSE_FSYNC`; `fuse_dir_fsync` in `fs/fuse/dir.c` (a
  different translation unit) passes `FUSE_FSYNCDIR`.

**(iii) Built in one function and completed or sent in another.**
- MKNOD, MKDIR, SYMLINK and LINK: `fuse_mknod`, `fuse_mkdir`, `fuse_symlink`
  and `fuse_link` build `args` and hand it to a callee that sets `nodeid` and
  `out_args`, appends the creation extension and sends: `create_new_entry`
  (all three tags); at v6.18 and v7.3 SYMLINK, MKNOD and LINK go through
  `create_new_nondir`, which calls `create_new_entry`; MKDIR calls
  `create_new_entry` directly. `create_new_nondir` does not exist at v6.12,
  where `fuse_mknod`, `fuse_symlink` and `fuse_link` call `create_new_entry`
  directly.
- Embedded in a larger struct and sent by another function:
  `fuse_prepare_release` fills the `fuse_release_args` of `fuse_file_release`
  (all three tags; it picks `FUSE_RELEASEDIR` or `FUSE_RELEASE` by a
  conditional expression; `fuse_release_common` only forwards `isdir`);
  `fuse_file_put` sends. `fuse_read_args_fill` (`fs/fuse/file.c`) fills the
  `ia->ap.args` of a `fuse_io_args`, called with `FUSE_READ` from
  `fuse_send_read` and `fuse_send_readpages` (and `fuse_do_readfolio` at v6.18
  and v7.3) and with `FUSE_READDIR` or `FUSE_READDIRPLUS` from
  `fuse_readdir_uncached` (`fs/fuse/readdir.c`: another translation unit).
  INIT: `fuse_new_init` (`fs/fuse/inode.c`, v6.18 and v7.3) allocates a
  `fuse_init_args` embedding `fuse_args` and `fuse_send_init` sends it; at
  v6.12 `fuse_send_init` builds and sends in one function.

**(iv) Shapes that differ between kernels, or are conditional.** These are
the evidence for fail-closed:
- LOOKUP: at v6.12 `fuse_lookup_init` sets `in_numargs = 1` and the size of
  `in_args[0]` to the name length plus 1; at v6.18 and v7.3 it sets
  `in_numargs = 3`, calls `fuse_set_zero_arg0`, sets the size of `in_args[1]`
  to the name length and gives `in_args[2]` the size 1 and the value `""`. The
  same wire bytes from two constructions, the NUL a separate one-byte
  argument. UNLINK, RMDIR, SYMLINK and REMOVEXATTR changed likewise (the
  zero argument 0 appeared in v6.18).
- SETXATTR (`fs/fuse/xattr.c:fuse_setxattr`, all three tags): the size of
  `in_args[0]` is a ternary on the connection field `setxattr_ext`, and
  `in_args[2]` has the size `size`, also assigned to `inarg.size`.
- WRITE (`fs/fuse/file.c:fuse_write_args_fill`, all three tags): a branch on
  `fc->minor < 9`; `in_args[1].size` and `write.in.size` both assigned
  `count`. `fuse_send_writepage` later sets `in_args[1].size` from
  `inarg->size`; for direct I/O the value of `in_args[1]` is set in
  `fuse_get_user_pages`.
- IOCTL: `fuse_do_ioctl` (`fs/fuse/ioctl.c`, all three tags): `in_numargs` is
  1, then a branch on `in_size` increments it; `fuse_priv_ioctl` sets
  `in_numargs = 2`.
- COPY: at v6.12 `__fuse_copy_file_range` sets one opcode,
  `FUSE_COPY_FILE_RANGE`. At v6.18 and v7.3 it sets
  `FUSE_COPY_FILE_RANGE_64` and, under a branch on `no_copy_file_range_64`
  reached by `goto fallback` after an `-ENOSYS`, `FUSE_COPY_FILE_RANGE`.
- Compat sizes by minor at the transport: `fuse_adjust_compat`
  (`fs/fuse/dev.c`, all three tags) rewrites the size of `in_args[0]` for
  CREATE and MKNOD below minor 12 (dead for dcfs, which requires minor 41).
- Extensions: `get_create_ext` (`fs/fuse/dir.c`, all three tags) appends one
  more argument (`is_ext`, `ext_idx` from `in_numargs++`) only if the
  connection fields `init_security` or `create_supp_group` are set, and
  `fuse_args_to_req` sets `total_extlen` to the size over 8. Its callers: at
  v7.3 and v6.18 `fuse_create_open` and `create_new_entry` (the latter under
  `if (args->opcode != FUSE_LINK)`), at v6.12 `fuse_create_open` and
  `create_new_entry` too. The extension is therefore appended after the call
  for MKNOD, MKDIR, SYMLINK, CREATE and TMPFILE, never for LINK. dcfs grants
  neither flag, so it refuses a nonzero `total_extlen`.

**(v) Not built through `fuse_args`.** `fs/fuse/dev.c` writes the header and
the body by hand (all three tags): INTERRUPT in `fuse_read_interrupt`, FORGET
in `fuse_read_single_forget`, BATCH_FORGET in `fuse_read_batch_forget` (the
header's `len` grows by `count` times the size of `fuse_forget_one`). FORGET
also in `fs/fuse/virtio_fs.c` (the virtio transport, not /dev/fuse).

**The sinks, per version (READ).** The function that takes a request to the
transport, found by what it reads (`in_args`), moved:
- **v6.12:** `__fuse_simple_request` and `fuse_simple_background` are defined
  in `fs/fuse/dev.c` and declared in `fs/fuse/fuse_i.h`; `fuse_simple_request`
  and `fuse_simple_idmap_request` are inline wrappers in `fuse_i.h`;
  `fuse_simple_notify_reply` is static in `dev.c`.
- **v6.18:** the same files and shapes, at other lines; `dev_uring.c` is new.
- **v7.3:** `__fuse_simple_request`, `fuse_simple_background` and
  `fuse_simple_notify_reply` are defined in `fs/fuse/req.c` (`fuse_i.h` keeps
  the inline wrappers `fuse_simple_request` and `fuse_simple_idmap_request`),
  and they end in `fuse_chan_send`, `fuse_chan_send_bg` and
  `fuse_chan_send_notify_reply` in `fs/fuse/dev.c`, which exist only at v7.3.

**Requests no served opcode needs, which the extractor still sees:**
CUSE_INIT (`fs/fuse/cuse.c:cuse_send_init`), SETUPMAPPING and REMOVEMAPPING
(`fs/fuse/dax.c`), STATX (`fuse_do_statx`), BMAP, GETLK, SETLK and SETLKW
(`fuse_lk_fill`), POLL, SYNCFS (`fuse_sync_fs`)
and NOTIFY_REPLY (`fs/fuse/notify.c:fuse_retrieve`, v7.3; `dev.c` before).
dcfs answers these `ENOSYS`. The extractor lists each as "not served" in an
explicit list, or fails on the first it cannot classify.

### 1.3 Parsing fs/fuse: how our kernels are built

Moved to section 1.5.2: it is the design input of the engine.

### 1.4 The served opcodes by the analysis each needs, per kernel

The earlier split was drawn for v7.3 only. The classes are defined by the
analysis needed to recover the opcode's grammar, and each opcode is placed in
the highest class it needs; the creation extension is a separate idiom
(section 1.2 (iv)), not a class. (INFERENCE throughout: my reading of the
sites.)

| Class | The analysis | Opcodes at v6.18 and v7.3 | N | v6.12 differs |
| --- | --- | --- | --- | --- |
| A | one function's assignments; symbolic sizes | GETATTR, ACCESS, FLUSH, LSEEK, FALLOCATE, STATFS, DESTROY, LISTXATTR, GETXATTR | 9 | adds UNLINK, RMDIR, REMOVEXATTR (no zero argument 0) and COPY_FILE_RANGE (one opcode): 13 |
| B | a same-unit helper evaluated at the call site: it writes through a pointer or takes the opcode as a parameter | LOOKUP, SETATTR, UNLINK, RMDIR, REMOVEXATTR, RENAME, RENAME2, CREATE, TMPFILE, OPEN, OPENDIR, FSYNC | 12 | without UNLINK, RMDIR, REMOVEXATTR: 9 |
| C | the args pointer is handed to a callee that completes and sends it, or the helper is in another unit | MKNOD, MKDIR, SYMLINK, LINK (sent by `create_new_entry`), FSYNCDIR (`fuse_fsync_common` from `dir.c`) | 5 | 5 |
| D | `fuse_args` embedded in a larger struct (`fuse_io_args`, `fuse_release_args`, `fuse_init_args`, `fuse_args_pages`): field-sensitive access paths, sent elsewhere | INIT, READLINK, READ, READDIR, READDIRPLUS, RELEASE, RELEASEDIR | 7 | 7 |
| E | path conditions decide the shape | WRITE, SETXATTR, IOCTL, COPY_FILE_RANGE, COPY_FILE_RANGE_64 | 5 | WRITE, SETXATTR, IOCTL: 3 |
| F | not a `fuse_args`: a dedicated reading of `dev.c` | FORGET, BATCH_FORGET, INTERRUPT | 3 | 3 |
| total | | | 41 | 40 |

Cumulative by class A, B, C, D, E, F: **9, 21, 26, 33, 38, 41** at v6.18 and
v7.3; **13, 22, 27, 34, 37, 40** at v6.12.

**Handled and not, per generalisation (v7.3 unless stated).**

- *Direct assignment, designated and compound initialisers (A).* Handled:
  `fuse_do_getattr`. No `struct fuse_args` is initialised with `.opcode =` at
  any of the three tags; `.opcode =` appears only on `fuse_in_header`
  initialisers in `dev.c` and `virtio_fs.c`. The framework's
  `VisitInitListExpr` handles record initialisers (section 1.5.3), so the form
  is covered if it ever appears.
- *Helpers through pointer parameters (B).* Handled: `fuse_lookup_init` and
  the zero-argument helper (two levels of writes through a pointer);
  `fuse_rename_common` with constants at the call sites. Not handled by
  inlining in one unit: a helper in another unit (`fuse_fsync_common` called
  from `dir.c`; `fuse_read_args_fill` from `readdir.c`): a summary is needed.
- *Macros after expansion.* Free with a Clang front end. A macro that varies
  by `CONFIG_*` is the configuration's choice, so the table is per kernel
  configuration.
- *Conditions on the minor or on flags (E).* One grammar per path state. What
  decides an atom: dcfs's minimum minor (41) decides every `minor <` atom in
  these files; each connection flag is set by a regular idiom in
  `fs/fuse/inode.c:process_init_reply` (a test of the INIT flag
  `FUSE_SETXATTR_EXT` sets `setxattr_ext`; `FUSE_SECURITY_CTX` sets
  `init_security`; `FUSE_CREATE_SUPP_GROUP` sets `create_supp_group`), so a
  flag atom maps to an INIT flag dcfs grants or never grants, and that map is
  itself extracted. Not decided by a flag: `no_copy_file_range_64`, state set
  at run time; both arms are real, so path states are kept apart (two
  grammars, one per opcode).
- *Loops (F).* No served opcode builds `in_args` in a loop; BATCH_FORGET's
  array is a loop of `fuse_copy_one` calls in `fuse_read_batch_forget`.
- *Symbolic sizes.* `sizeof(T)`, `strlen(name)` plus 1, the length of a name
  plus 1, `count`. The relation "the variable length is governed by header
  field F" holds when the size expression equals the right-hand side of an
  assignment to that field in the same value scope (WRITE: `count`;
  IOCTL: `in_size`; SETXATTR: `size`). Not handled: WRITE through
  writeback, `fuse_send_writepage`: `in_args[1].size = inarg->size` where
  `inarg` points into a container another function filled.
- *Builders by data flow, not by name.* The sink moved between v6.12 and
  v7.3 (section 1.2), so the definition is semantic: a function that reads
  `in_args` or `in_numargs` through a `struct fuse_args` parameter, closed over
  the call graph; a builder writes `opcode` and reaches such a call with the
  same object.
- *Embedding structs (D).* `ia->read.in` has type `struct fuse_read_in`, so
  READ and WRITE are told apart by type; `fuse_io_args` holds a union of the
  `read` and `write` members, each beginning with its opcode header. Not
  handled: an object carried through a queue (none found for a served opcode).
- *Raw requests (F).* Section 1.6 asks whether the same engine reads them.
- *Extensions.* "An optional trailing argument present iff `is_ext`", under
  the flag atoms: dead for dcfs. Not handled: the contents (a security-module
  call), which do not matter because dcfs refuses `total_extlen != 0`.
- *io_uring.* READ: it does not change the wire form of a body;
  `fuse_uring_args_to_ring` copies `in_args[0]` into the `op_in` region and the
  rest into the payload. CUSE is the regular pattern on another device,
  unserved.

**Why this is the strongest evidence for "generic".** `fs/fuse` changed its
construction a great deal between v6.12 and v7.3 while the wire form did not:
the zero first argument and `fuse_set_zero_arg0` (v6.18), LOOKUP's two forms,
`create_new_nondir` (v6.18), `fuse_new_init` (v6.18), the new sinks
(`fuse_chan_send` and `req.c`, v7.3), the move of `struct fuse_args` into
`args.h` and its `in_args` from 3 to 4 entries, and new files (`dev_uring.c`,
`notify.c`, `poll.c`). A matcher written against the spelling of v7.3 would
have broken at the previous kernel; an extractor that evaluates what is
written does not.

### 1.5 The engine: the Clang Static Analyzer

The ruling (russ, 2026-12-21): "Yes I agree to use Clang Static Analyzer."
Sections 1.5.1 (the requirements) and 1.5.2 (how the kernels are built) still
hold. Sections 1.5.3 to 1.5.8 are the analysis of the dataflow framework and
the survey, written before the measurement: **SUPERSEDED** as the choice, kept
as the considered alternative and as the fallback if the analyzer's measured
limits prove fatal. Where they speak of "the engine" or "the framework" as the
choice, read the alternative. The measurement and what follows from it are
sections 1.5.9 (the earlier run), 1.5.10 (why READDIR was not reached) and
1.5.11 (the revised first slice).

#### 1.5.1 The job, as requirements

- R1. The kernel is the specification: (a) the layouts of the uapi header of
  each kernel we build; (b) the per-opcode grammar from `fs/fuse`.
- R2. Generic by meaning, not by spelling (russ): follow the values written
  into `struct fuse_args` through assignments, initialisers, helpers, macros,
  conditionals on the minor or flags and loops; evaluate sizes symbolically;
  find builders by data flow into the send functions; read the requests
  serialised outside `fuse_args`.
- R3. Fail-closed: a value it cannot evaluate or a path it cannot follow
  fails the build naming the place, never a guess.
- R4. Deterministic, hermetic in Bazel on Linux executors (three CPUs,
  sandboxed, no network).
- R5. Our code is C++: no new Python or shell (`docs/style.md`, "new tools are
  C++" and the Python freeze).
- R6. A licence compatible with a build-time tool.
- R7. The repo's one-ABI rule for anything linked into a tool we build
  (`docs/style.md`, the "one copy of any library" item).
- R8. The table is generated and updates with the kernel (russ).

#### 1.5.2 How our kernels are built (the design input)

READ: both kernel families are built by the pinned clang, not gcc. The QEMU
kernels pass `LLVM=1 HOSTCC=clang` (`third_party/linux/qemu_kernel.bzl`); the
UML kernel passes `CC="clang --start-no-unused-arguments --ld-path=..."`
(`third_party/linux/linux.bzl`, `_UML_TOOLCHAIN`); `make olddefconfig` runs in
the same action. So the commands the kernel build records are clang commands
with the `.config` and generated headers of the tested kernel: no gcc flag
translation. Parsing `fs/fuse/*.c` needs the configured tree
(`include/generated/autoconf.h`, generated `asm/` headers, `CONFIG_*` macros
that gate code); the test kernels set `CONFIG_FUSE_DAX`, `CONFIG_FUSE_IO_URING`
and `CONFIG_FUSE_PASSTHROUGH` in `third_party/linux/required_options.txt`.
INFERENCE: a small `-D` and `-include` set cannot parse them; UNCONFIRMED,
not tried.

READ: the target `compile_commands.json` runs the kernel's script
`scripts/clang-tools/gen_compile_commands.py` with the make variable
`PYTHON3`; the script reads the `.*.cmd` files of the build directory (lines
of the form `cmd_...o := <command> file.c`; v6.12 and v7.3 alike). Building
`fs/fuse/` leaves those files for that directory (INFERENCE). The
kernel build action has no python3 (`third_party/linux/linux.bzl`, `_ABSENT`)
except where a kernel names it in `extra_used`, as the BTF kernels do (a
pinned python3.13 of `//third_party/debian`, "the kernel's own build
dependency, not Python of ours"). Avoiding that: our own C++ reads the `.cmd`
lines or the `make V=1` log. `linux_kernel(..., make_target, outputs)` takes a
make target and files of the build tree to keep
(`third_party/linux/linux.bzl:linux_kernel`), so the extraction action is a
sibling of it: unpack the tarball, configure with the same fragments, make
the target `fs/fuse/`, run the tool over the recorded commands. UNCONFIRMED:
the time, and
which flags a tool must drop from a `.cmd` line (the dependency output, `-o`
and `-c` are build artefacts).

READ (BTF): the QEMU kernels carry BTF
(`third_party/linux/required_options.txt`: `CONFIG_DEBUG_INFO_BTF=builtin`);
the UML kernels do not
(`third_party/linux/uml/base.config`: `CONFIG_DEBUG_INFO_NONE=y`).

#### 1.5.3 The framework at the pinned version, READ

The sources read are those of tag llvmorg-22.1.8 (the pinned version) at
`raw.githubusercontent.com/llvm/llvm-project/llvmorg-22.1.8/clang/...`,
`include/clang/Analysis/FlowSensitive/StorageLocation.h`, `Value.h`,
`DataflowEnvironment.h`, `DataflowAnalysisContext.h` and
`lib/Analysis/FlowSensitive/Transfer.cpp`, fetched and summarised by a fetch
tool on 2026-12-21; the quotations are from those summaries and the Transfer
reading is UNCONFIRMED against the source text (I did not clone it).

**What the crash recorded in `.clang-tidy` is.** READ: `.clang-tidy` says
"abseil-unchecked-statusor-access: crashes clang-tidy 22.1.8 in its dataflow
analysis of absl::StatusOr (statusor_internal.h), in any file that includes
it." The same sentence is in
`docs/plan/notes/clang-tidy-inventory-2026-10-23.md` and
`docs/maintainability.md`; `docs/plan/phases/25-style-convergence.md` says
"segfaults". No backtrace and no upstream issue is recorded. So it is a
clang-tidy *check* (a client of the framework, with a model of
`absl::StatusOr`) failing on C++ templates in an Abseil header. Whether the
fault is in the check's model or in the framework core is UNCONFIRMED. For
kernel C it implies little: no `StatusOr`, no templates, none of the C++
constructs that `Transfer.cpp` handles in `CXXConstructExpr`,
`CXXOperatorCallExpr` and friends. It does show that the framework at 22.1.8
can abort on real code, so fail-closed must treat an abort on a translation
unit as a build failure naming the file (the default for a crashing tool),
and the first slice measures the abort rate on `fs/fuse`.

**What it provides (READ):** `Environment` with a storage location per
variable, expression and field; `RecordStorageLocation` with a child location
per field keyed by the field declaration ("The child map is flat"), plus
synthetic fields; pointers as `PointerValue` to a location; joins at control
flow merges; the CFG fixpoint; flow conditions over boolean formulas;
`Environment::pushCall` and `popCall` for inline analysis of a callee
("Creates and returns an environment to use for an inline analysis of the
callee"); a `ValueModel` hook for join and widening; a `transfer` hook of the
client analysis; assignment of values to locations (`BO_Assign`), address-of
(a `PointerValue` to the operand's location), dereference, member access
(`BaseLoc->getChild(*Member)`), conditional operators (join of both arms) and
record initialiser lists.

**What it lacks, and what it says about itself (READ):**
- **Arrays.** `StorageLocation::Kind` has only `Scalar` and `Record`. In
  `Transfer.cpp`: "FIXME: Add support for ArraySubscriptExpr", "FIXME:
  Implement array initialization", "Until array initialization is
  implemented, we skip arrays". So `args.in_args[i].size = E` has no location
  for its left-hand side: the framework silently records nothing. This is the
  one that matters most for this job.
- **Integers.** `IntegerValue` "Models an integer" and has no number or
  expression; `VisitBinaryOperator` handles only assignment, `&&`, `||`,
  `==`, `!=` and the comma; there is no handler for `sizeof`; comments say
  "because we don't model integers" and "FIXME: If integer modeling is
  added". Literals get a value through `getIntLiteralValue`. So `sizeof(inarg)`,
  `strlen(name) + 1` and `count * sizeof(T)` get nothing from the framework.
  Two reads of one variable do give the same `Value`: identity is usable as
  symbolic equality ("this length is the same variable as that field").
- **Unions.** "Currently, the storage location of unions is modelled the same
  way as that of structs or classes": one location per member. For
  `fuse_io_args` that is what we want (`read.in` and `write.in` stay
  distinct); aliasing between the members is not modelled and not needed.
- **Calls.** "ContextSensitiveOpts: Options for analyzing function bodies when
  present in the translation unit, or empty to disable"; "fundamentally
  limited: some constructs, such as recursion, are explicitly unsupported";
  `Depth` defaults to 2; `transferInlineCall` runs only when the option is set
  and `canDescend` permits it. A callee defined in another translation unit
  cannot be inlined. UNCONFIRMED: that the callee is analysed with a no-op
  analysis, so the client's own transfer (our models) would not run inside it.
- **Soundness on calls.** The class comment: "This is unsound ...", "are not
  currently invalidated on function calls": a call that writes through the
  `args` pointer is not modelled as a write unless it is inlined.
- **C.** No claim either way; the CFG builder and the C-shared handlers
  (`BinaryOperator`, `UnaryOperator`, `CastExpr`, `CallExpr`, `DeclStmt`,
  `MemberExpr`) are not C++-specific. UNCONFIRMED on kernel C: GNU
  extensions, statement expressions, bitfields.
- **Solver.** `flowConditionImplies` "Returns false if the flow condition
  does not imply `F` or if the solver times out." Whether the timeout is a
  step count or a clock is UNCONFIRMED; if it is a clock, the extractor must
  not rest correctness on it (`AGENTS.md`, item 6 of "What protects the
  product"): use only implications that a count-limited solver decides, and
  fail closed on "unknown".

#### 1.5.4 Each shortfall: a model we write, an extension, or a blocker

| What the job needs | Shortfall | Our remedy | Kind |
| --- | --- | --- | --- |
| `in_args[k]` per index | no array location, subscripts unhandled | in the client's transfer, give each `ArraySubscriptExpr` on a tracked array a per-index element record, kept in our lattice keyed by (array location, constant index); give the member expression over it the field location | model (normal use); an array location in the core would be invasive (a third location kind through join, widen and copy), not needed |
| symbolic sizes | integers opaque | a side table in our lattice from `Value` to a symbolic expression (sum, product, `sizeof`, `strlen` call); equality by `Value` identity | model |
| comparisons on `fc->minor` and flags | `<`, `>=` unhandled | give each comparison a boolean atom of our own, record its meaning, add the assumption "minor is at least 41" and the granted-flag set to the flow condition | model |
| callee bodies | inline depth 2; client transfer maybe not run in callees; no cross-unit | either run our analysis inside inlined callees (a small core patch to `transferInlineCall`, upstreamable) or analyse each function once with symbolic parameters and apply its summary at call sites (our own driver) | patch or driver |
| unknown calls on tracked objects | not invalidated | our check: a call that receives a tracked `args` pointer and is neither inlined nor a known sink fails closed | model |
| the `fuse_copy_one` sequence of `dev.c` | none | record each call to a function that copies its second argument (a pointee type and a size expression) in a list in the lattice; join of lists of different length is a widening to "repeat" | model |
| diagnostics | none for "unevaluable" | every model that gives up records (location, reason); the driver exits non-zero with all of them | model |
| crashes on kernel C | unknown | measured in the first slice; fixed in a carried patch if they occur | patch (size unknown) |

**Carrying a patch.** The repo already carries patches against a pinned
upstream: `third_party/linux/0001-um-stub-static-stack.patch` and its
siblings. A patch against the pinned `llvm-project` would sit beside the
overlay in `third_party/llvm`, and be offered upstream. It departs from "In
general I'd prefer leaving our third-party dependencies unmodified"
(`docs/style.md`), which russ has now waived for this case. Cost: a rebase at
every LLVM pin move, and the repo's rule that a modified third-party file
meets our rules.

#### 1.5.5 Size, risk, fallbacks and triggers

INFERENCE. The models and driver: 4,000 to 6,500 lines of C++ with fixtures
(the array and integer models, the path conditions, the summaries, the call
sequence recorder, the output, per-rule known-bad and known-good sources in
the style of `tools/style_matchers/`); the patches: 200 to 1,000 lines. About
**4,500 to 7,500 lines in all**, the one figure used everywhere in this note.
Risk: medium to high. The framework is used here far from its main users
(C++ null-safety checks); array and integer models are ours; it has crashed
in this repo once on C++. Plus the build of the Clang libraries (row 25.160c),
which is a separate, unmeasured piece of work.

**Fallback order and the trigger.** 1. The framework with our models and the
patches above. 2. The JSON AST of the pinned `clang` (its option
`-ast-dump=json`) read by an evaluator of our own: no new library, keeps types,
names and locations, but we write the control flow and `sizeof` ourselves. 3.
The optimised LLVM IR read by our own tool: no new library, but the union
member and the pointee type are lost (READ and WRITE are both 40 bytes at the
same offset in `fuse_io_args`) and the shape depends on the optimiser. The
trigger to leave the framework is now: the framework **cannot be made to do X
even with a patch of acceptable size**, where X is any of
- (X1) track `in_args[k]` of a tracked `fuse_args` per index in our own state
  without a core change, or with a core change over about 1,500 lines;
- (X2) keep symbolic size expressions and value identity through joins;
- (X3) apply our models in a callee, by a core patch over about 300 lines or
  by summaries;
- (X4) run on the `fs/fuse` translation units of the three kernels without
  aborting, where the aborts cannot be fixed in a month;
- (X5) a count-limited decision procedure for path conditions.
A separate trigger concerns the build: if the Clang libraries cannot be built
from the overlay on the remote executors in a time russ accepts, go to
fallback 2.

#### 1.5.6 The first slice measures, so the choice is tested

(SUPERSEDED by section 1.5.11; the list of what to measure still applies.) A
locator, no evaluation, built on the framework: for each of v6.12, v6.18
and v7.3, and then for the pinned 6.12.122, 6.18.68 and 7.3.9 unpacked from
the tarballs (the check of S1: the difference from the base tags that I
could not read), parse every `fs/fuse/*.c` with the recorded flags and print
every store into a `fuse_args` or `fuse_in_arg` and every call that sends
one. It measures: (a) that the files parse standalone under the configured
tree (the parse failures per kernel); (b) the number of sites against the 47
(v6.18 and v7.3) and 46 (v6.12) opcode lines of section 1.2; (c) for each
site whether its size and value expressions are constant-evaluable by clang's
evaluator, a variable that is a parameter, or neither; (d) which sites need a
summary; (e) the aborts of the framework on these translation units (X4);
(f) the run time; (g) the cost of building the clang libraries from the
overlay; (h) whether the framework analyses a callee with our transfer
(X3). Estimate: a week for the locator if the libraries are usable and one to
two weeks if the overlay build of them has to be enabled first; two to three
months for the whole generic extractor. Guesses by analogy, not measurements.

#### 1.5.7 The survey, in brief

The findings of the wider survey, each tool against R1 to R8:

| Candidate | Verdict | Source |
| --- | --- | --- |
| libclang C API | too thin: no CFG, no dataflow, thin constant evaluation; skipped by `third_party/llvm/extract.py` | the repo's extraction (READ); the API from general knowledge (INFERENCE) |
| LibTooling and ASTMatchers with the dataflow framework | the choice (section 1.5.3) | above |
| Clang Static Analyzer | path-sensitive and inter-procedural ("path-sensitive, inter-procedural analysis based on symbolic execution", [the Static Analyzer page](https://clang.llvm.org/docs/ClangStaticAnalyzer.html), read 2026-12-21); budgets end paths silently; checkers written against analyzer internals; ranked below the framework | page, READ; the rest INFERENCE |
| LLVM IR | fallback 3 | INFERENCE |
| JSON AST | fallback 2 | INFERENCE |
| GCC plugins | our kernels are not built by gcc | READ |
| Coccinelle | GPL-2.0 ([github.com/coccinelle/coccinelle](https://github.com/coccinelle/coccinelle), read 2026-12-21); pattern based, cannot say what it missed | as stated |
| Smatch and sparse | active (last change 2026-05-05, [repo.or.cz/smatch.git](https://repo.or.cz/smatch.git), read 2026-12-21); checks are C inside Smatch with a database; states are ranges, not exact sizes; licence `GPL-2` file listed ([github.com/error27/smatch](https://github.com/error27/smatch)), exact text UNCONFIRMED | as stated |
| CodeQL | the CLI licence bars distribution and automated analysis of non-open codebases ([LICENSE.md](https://github.com/github/codeql-cli-binaries/blob/main/LICENSE.md), read 2026-12-21); closed engine | as stated |
| Frama-C, CIL, Joern, tree-sitter, pycparser | GNU C of the kernel, no macros or types, or Python (R5): out | not read, INFERENCE |

**For the layout half alone, the non-parsing routes:** `sizeof` and `offsetof`
assertions (section 1.1) are enough. BTF exists only for the two QEMU kernels,
DWARF for none (`CONFIG_DEBUG_INFO_NONE` for UML), and neither gives a grammar.

**What other people use.**
- *syzkaller.* READ ([`sys/linux/fs_fuse.txt`](https://raw.githubusercontent.com/google/syzkaller/master/sys/linux/fs_fuse.txt),
  read 2026-12-21; Apache 2): it defines a generic request header template,
  `type fuse_in[PAYLOAD]` (`len`, `opcode int32`, `unique`, `uid`, `gid`,
  `pid`, `padding`, `payload`, packed), used by the call `read$FUSE` with
  the buffer type `fuse_in[read_buffer]`, `read_buffer` being an array of
  `FUSE_MIN_READ_BUFFER` bytes (8192): the payload is an untyped buffer. There
  are 24 `write$FUSE_*` lines, 17 replies (`fuse_out`) and 7 notifications
  (`fuse_notify`). So there is no per-opcode request struct and no grammar of
  the requests the kernel sends; it does not help part (b). On how syzkaller
  keeps descriptions true to the kernel: `syz-extract` "generates a small C
  program that includes kernel headers" and prints constants, needing "kernel
  source checkout, which is configured for the corresponding arch" for a
  non-mainline subsystem
  ([syscall_descriptions.md](https://github.com/google/syzkaller/blob/master/docs/syscall_descriptions.md),
  read 2026-12-21); `syz-check` is named there only for "static checking of
  descriptions (e.g. missed flags or mistyped fields)", not how
  (UNCONFIRMED). The same shape as section 1.1.
- *Other implementations.* `fuser` (Rust) "does not just provide bindings, it
  is a rewrite of the original FUSE C library" and "speaks FUSE protocol
  7.47" ([github.com/cberner/fuser](https://github.com/cberner/fuser), read
  2026-12-21); `go-fuse` "follows the wire protocol closely"
  ([github.com/hanwen/go-fuse](https://github.com/hanwen/go-fuse), read
  2026-12-21). UNCONFIRMED how each derives its structs. I found no sign that
  any derives its request decoding from the kernel's `fs/fuse`.

#### 1.5.8 Compared with Main's earlier answer

Main named LibTooling with an evaluator of our own, and IR as the fallback.
Now: **agree** that LibTooling is the engine and the C API too thin;
**russ's change** builds on the framework rather than a new evaluator, and
the analysis above says the framework gives the CFG, joins, record and pointer
state and bounded inlining, and lacks arrays and integers, which are models on
it; **differ** on the fallback order (the JSON AST before the IR, for the
reasons in 1.5.5) and on two additions: layouts need no parser, and
syzkaller's description does not help the request grammar.

#### 1.5.9 The earlier measurement of the analyzer

Another worker for Product measured the analyzer on `fs/fuse` of the three
pinned kernels (6.12.122, 6.18.68, 7.3.9) later on 2026-12-21. Its scripts and
outputs are in the Product session's scratch, not in the repository. In this
section **READ** means I checked the claim in those kept outputs (the
`debug.Stats` lines in the `*.stderr` files and the `rep/*.txt` decodes of
the exploded-graph dumps); **REPORTED** means I relay the worker's report and
the kept files do not let me check it.

**Method.** READ: the pinned `clang`, version 22.1.8 (commit ca7933e4 of
llvm-project, installed in `@dcfs_llvm`), no new library. The kernel is
configured in a Bazel genrule with that clang as the compiler; the compile
command of each `fs/fuse/*.c` is taken from the build's own record (the kept
`cmd-*.txt` files hold it); the same command runs again with `--analyze` and
one exploded-graph dump per function (`ANALYZE (Path, Inline_Regular)` and
"writing to the newly created file ... .dot" in the kept stderr), and
`debug.Stats` prints, per function, the fields `Total CFGBlocks`,
`Unreachable CFGBlocks`, `Exhausted Block` and `Empty WorkList`. The dump
labels carry the program state as JSON, including the store: a script decodes
`opcode`, `in_numargs`, `in_args[k].size` and `.value` from the `fuse_args`
object at each call of `fuse_simple_request`, `fuse_simple_idmap_request` and
`fuse_simple_background`. The genrule was not kept (I rebuilt an equivalent
for section 1.5.10).

**What was bound (READ).** Across the kept decodes of the three kernels, 33
distinct opcodes are bound at a sink with no model of ours: LOOKUP, FORGET,
GETATTR, SETATTR, SYMLINK, MKNOD, MKDIR, UNLINK, RMDIR, RENAME, LINK, READ,
WRITE, STATFS, SETXATTR, GETXATTR, LISTXATTR, REMOVEXATTR, FLUSH, INIT,
GETLK, SETLK, SETLKW, ACCESS, BMAP, DESTROY, IOCTL, FALLOCATE, RENAME2, LSEEK,
SYNCFS, TMPFILE and STATX; `in_numargs` takes the values 0 to 4 (STATFS and
DESTROY 0; LOOKUP 1 and 3; RENAME 3; RENAME2 3; TMPFILE 2 and 3). The 6.18.68
set is partial in the kept files (36 decodes of the 45 of the other two
kernels), so the table of section 1.4 is not yet checked per kernel.

**What was not bound in the kept decodes (READ).** READLINK, OPEN, RELEASE,
FSYNC, OPENDIR, READDIR, RELEASEDIR, FSYNCDIR, CREATE, INTERRUPT,
BATCH_FORGET, READDIRPLUS and COPY_FILE_RANGE. Of these, REPORTED: READLINK's
`in_numargs` is a zero default binding that the decoder missed; OPEN and
OPENDIR (callers of `fuse_send_open`), FSYNC and COPY_FILE_RANGE were not
measured; RELEASE and RELEASEDIR were not run to completion; BATCH_FORGET's
loop is covered in part; IOCTL's `in_args[1].size` is an opaque call result
(the decodes show IOCTL with `in_numargs` 1 and 2, READ).

**The fail-closed signal (READ).** `debug.Stats` prints `Empty WorkList: no`
for a function that the analyzer did not exhaust. In the kept runs, 44 of the
60 per-function and whole-file runs of 6.12.122 and of 6.18.68, and 43 of 60
of 7.3.9, finished (`yes`); 14 did not, in each kernel: `fuse_copy_args`,
`fuse_dev_do_read`, `fuse_read_batch_forget`, `fuse_read_interrupt`,
`fuse_read_single_forget`, `fuse_create_open`, `fuse_do_setattr`, `fuse_mkdir`,
`fuse_mknod`, `fuse_do_ioctl`, `fuse_readdir_uncached` and the whole-file runs
of `ioctl.c` and `readdir.c`, plus `fuse_send_write_pages` (6.12.122,
6.18.68) or `fuse_symlink` (7.3.9). So a checker can fail closed on an
unfinished function from outside, with no change to the analyzer.

**READDIR and READDIRPLUS (REPORTED, then READ in 1.5.10).** The worker's
report: paths reach the inlined `fuse_read_args_fill(&ia, ..., FUSE_READDIR)`
but never the later `fuse_simple_request(fm, args)`, at 150,000 and at
1,200,000 nodes; inlining-depth limits and `ipa` modes other than `none` were
not tried. Section 1.5.10 finds a different reading of the same dumps.

#### 1.5.10 Why READDIR was not reached, measured

Asked by the maintainer: "Why could it not reach READDIR?" I rebuilt the
method in a scratch Bazel genrule (not committed; the kernel's `tinyconfig`
plus `CONFIG_FUSE_FS=y`, with `CONFIG_OBJTOOL=` given empty to `make`, the
pinned clang as `CC`, its compile line recorded and replayed with `--analyze`,
`-analyzer-display-progress`, the checker `debug.Stats`,
`-analyze-function=fuse_readdir_uncached` and `-analyzer-dump-egraph=FILE`,
each passed through `-Xclang`) and ran one option per run. The options are from
the pinned clang's own `-cc1 -analyzer-config-help` and `-cc1 -help`
output (READ): `ipa` (`none`, `basic-inlining`, `inlining`, `dynamic`,
`dynamic-bifurcate`; default "`inlining` in shallow mode, `dynamic-bifurcate`
in deep mode"), `mode` (`shallow`, `deep`), `max-nodes` (default 225,000 in
deep mode), `max-inlinable-size` (default 100 in deep mode),
`max-times-inline-large`, `unroll-loops`, `widen-loops`, `ctu-dir` and
`experimental-enable-naive-ctu-analysis`, and the `cc1` flags
`-analyzer-max-loop` (default 4), `-analyzer-inline-max-stack-depth` and
`-analyzer-opt-analyze-headers`. "Nodes" are the nodes of the dumped graph;
"Path ms" is the `ANALYZE (Path ...)` time (the dump's write time is not in
it); "send" is whether a node at the `fuse_simple_request` call exists;
"bound" is whether `rep.py`-style decoding finds `opcode`, `in_numargs` and
the sizes in the `fuse_args` object at that call. All runs: pinned clang
22.1.8, 6.18.68, `fuse_readdir_uncached`.

**Finding, READ from the dumps.** The send is reached in the default run, and
nothing is bound at it, because the callee that fills the request is not in
the translation unit:

1. `fuse_read_args_fill` is declared in `fuse_i.h` and **defined in `file.c`**
   at v6.12, v6.18 and v7.3 (`git grep` in `~/Sources/linux`; READ). `readdir.c`
   is analysed as one translation unit, so the call is evaluated as an unknown
   function: the analyzer invalidates the argument `ia` (a single `Default`
   binding `conj_$95{int, LC1, S1707296}` where the statement id 1707296 is the
   `fuse_read_args_fill(&ia, ..., FUSE_READDIR)` call, and 1707233 the
   READDIRPLUS call). At the send (`fuse_simple_request(fm, &ap->args)`, line
   412 of 6.18.68; 54 nodes in the default run) the `ia` cluster holds nothing
   else. No `ipa` mode changes this: `ipa=basic-inlining`, `inlining`,
   `dynamic`, `dynamic-bifurcate` and `mode=deep` all give the same graph
   (137,840 nodes); the callee is not there to inline.
2. In the default run the work list is not empty (`Empty WorkList: no`),
   at the default 225,000 and at `max-nodes=1000000`. READ from the leaf
   histogram of the dump: the paths that were still open are after the send,
   in `parse_dirfile` and `parse_dirplusfile` (lines 134, 136, 313, 316, 369,
   371 of `readdir.c`: loops over a reply length that is a fresh symbol after
   the call) and in the folio and page helpers (`page-flags.h`, `pagemap.h`,
   `dcache.h`). The graph also holds null-dereference sinks (`ff->open_flags`,
   `ff->fh`: `private_data` is an unconstrained pointer) which cut those
   branches only. INFERENCE: the budget is spent after the send; I did not
   count nodes per source line.

**What makes it reach and bind.** Put the definition in the translation unit:
a unity file that includes `fs/fuse/file.c` and then `fs/fuse/readdir.c`,
analysed with `-analyzer-opt-analyze-headers` (without it the included
function gets only `ANALYZE (Syntax)` and no path analysis, READ in a first
try). Then the send binds `opcode=28` and `opcode=44`, `in_numargs=1`,
`in_args[0].size=40` (`sizeof(struct fuse_read_in)`, `value=&ia.read.in`),
`out_numargs=1` and `out_args[0].size` (6.18.68 and 7.3.9: a symbolic value
of `clamp(ctx->count, PAGE_SIZE, max_pages << PAGE_SHIFT)`, a conjured
symbol or its expression; 6.12.122: the constant 4096). The smallest option
set that **also finishes**: the unity TU with `-analyzer-config mode=shallow`
or `-analyzer-inline-max-stack-depth 1`.

| Run (6.18.68) | Nodes | Path ms | Work list empty | Send | Bound |
| --- | --- | --- | --- | --- | --- |
| `readdir.c`, default | 137,840 | 5,387 | no | yes (54) | no: `ia` is one conjured binding |
| `ipa=none` | 1,552 | n/a | yes | yes | no |
| `ipa=basic-inlining` / `inlining` / `dynamic` / `dynamic-bifurcate` / `mode=deep` | 137,840 each | 3,536 / 5,421 / 3,531 / 1,949 / 5,428 | no | yes | no (same graph) |
| `mode=shallow` | 2,577 | 30 | yes | yes | no |
| `max-nodes=1000000` | not counted | 8,152 | no | not decoded | not decoded |
| unity, default | 139,720 | 5,966 | no | yes | **yes**, 28 and 44 |
| unity, `ipa=none` | 1,552 | n/a | yes | not decoded | not decoded |
| unity, `ipa=basic-inlining` / `inlining` | 139,720 each | 6,081 / 5,600 | no | not decoded | not decoded |
| unity, `mode=shallow` | 3,846 | 90 | yes | yes | **yes** |
| unity, `-analyzer-inline-max-stack-depth 1` | 3,846 | 92 | yes | yes | **yes** |
| unity, `-analyzer-inline-max-stack-depth 2` | 60,832 | 2,980 | yes | yes | **yes** (more states) |
| unity, `-analyzer-max-loop 1` | 31,097 | 1,135 | yes | yes | **yes** |
| unity, `max-nodes=1000000` | not counted | 22,219 | no | not decoded | not decoded |
| unity, `unroll-loops=true` | 140,373 | 5,771 | no | yes | **yes** |
| unity, `widen-loops=true` | 138,647 | 5,788 | no | not decoded | not decoded |

**The three kernels (unity, same options).** READ: with `mode=shallow` or
`-analyzer-inline-max-stack-depth 1` the function finishes and READDIR and
READDIRPLUS are bound on 6.12.122 (862 nodes at depth 1, 25 ms; line 374,
`out_args[0].size=4096`), on 6.18.68 (3,846 nodes, 92 to 168 ms) and on 7.3.9
(4,108 nodes at depth 1, 115 ms; line 409). Without `file.c` in the unit,
`mode=shallow` finishes and binds nothing on all three (0 sinks decoded). The
`readdir.c`-only default run does not finish on any of the three
(`Empty WorkList: no`: 6.12.122 2,612 ms, 6.18.68 7,373 ms, 7.3.9 3,552 ms).
The dump sizes show why a library checker is wanted later: the default run's
dump is about 270 MB compressed, the depth-1 run's about 2 MB.

**RELEASE and RELEASEDIR (READ, not settled).** `fuse_file_release`,
`fuse_release_common` and `fuse_file_put` run to completion on all three
kernels (6.18.68: 25,890 nodes, 1,297 ms; 28,270 nodes, 1,306 ms; 1,158 nodes,
35 ms; `fuse_prepare_release` 979 nodes, 36 ms). The sends are reached
(`fuse_simple_request` and `fuse_simple_background`, both called with
`ff->fm` and `args`, 120 nodes each at 6.18.68), but the object at the send
holds no opcode: its store is `Default Unknown` plus the `end` callback only,
and the pointee of `ff` carries a conjured default binding made much earlier
(`S68466`). That is the same signature as READDIR (an object invalidated
before the send), but with a different candidate: `fuse_file_put` calls
`fuse_file_io_release(ff, ra->inode)` (defined in `iomode.c`) when
`ra->inode` is set, which is every asynchronous release. Adding `iomode.c` to
the unity unit did not bind it (0 sinks decoded at all three kernels, work
list empty, 89,192 nodes at 6.18.68). The narrowest hypothesis I could not
settle: the `memset(ff->args, 0, sizeof(*ff->args))` of
`fuse_prepare_release` over a heap region of unknown extent leaves
`Default Unknown`, and the later field stores land where the decoder's offset
reading does not see them (they print `Direct None`). Which construct it is
needs a dump of one path with the store after each statement; I did not do it.

**What BATCH_FORGET and IOCTL would need (INFERENCE, not built).**
BATCH_FORGET is not a `fuse_args`: `fuse_read_batch_forget` copies the header
and then `fuse_copy_one` once per entry in a loop over `count`; a bounded
analysis visits the body a few times (`-analyzer-max-loop`), so the extractor
needs a **loop rule**: a call in the body repeats as many times as the loop's
bound symbol, which it reads from the header field in the state at the loop
test (`i < arg.count`). IOCTL's `in_args[1].size` comes from a call result:
it needs either the callee in the unity unit (if it is in `ioctl.c`) or a
**summary** of that callee (its result is a function of its argument); the
decodes show the size as an opaque conjured value when the callee is outside
the unit (REPORTED by the earlier worker, consistent with the READDIR cause).

**Unverified here.** Per-run node counts of the `max-nodes=1000000` runs
(dumps of 1.5 GB and 0.4 GB compressed); the decode of the
rows marked "not decoded"; any run on the pinned tarballs with the kernel's own
`defconfig` (I used `tinyconfig` and removed `objtool` from the build, because
the executor's tools lack `install`; the `fs/fuse` compile lines may differ
from the earlier worker's, which carried `-pg -mfentry` and a `defconfig`-like
set); `experimental-enable-naive-ctu-analysis`, which would replace the unity
unit if `clang-extdef-mapping` is in the pinned distribution (UNCONFIRMED);
and the earlier worker's statement that `fuse_read_args_fill` is "inlined":
at 6.18.68 it is not in the `readdir.c` unit, so either its build differed or
its dumps showed the call, not an inlined body (its `readdir` dumps are not
kept).

#### 1.5.11 The revised first slice

1. **A locator and extractor on `-analyze` dumps, first.** For each of the
   three pinned kernels, in a build action: the configured tree and the
   compile commands of the kernel's own build; a unity unit built from the
   files that define the callees which write `fuse_args` (the closure of the
   callee graph, so `file.c` for `readdir.c`); `clang --analyze` of the pinned
   binary with `mode=shallow` (or stack depth 1), the exploded-graph dump and
   `debug.Stats`; an extractor in C++ (`docs/style.md`: no new Python) that
   reads the dump's JSON and prints, for each send call, the opcode,
   `in_numargs` and each size and value as the table of section 1.6.1. It
   fails the build when a function's work list is not empty, when a send
   exists whose opcode is unbound, and when a builder of the closure is
   missing from the unit. The loop and summary rules of 1.5.10 come after.
2. **READDIR and READDIRPLUS first**, on the three kernels: the cause is
   found and the option set is measured (section 1.5.10), so the first
   generated rows are the pair that the earlier run could not produce.
3. **The Clang analyzer libraries replace the dump parsing later**: a checker
   called at the send reads the state directly, writes no gigabyte dumps and
   needs no JSON reading. They are built by row 25.160c, which the tools
   session is measuring; the slice does not wait for it.
4. The classes of section 1.4 follow, in the order of the opcodes the earlier
   run already bound (33 of 41), then RELEASE and RELEASEDIR (open, section
   1.5.10), then the loops (BATCH_FORGET) and summaries (IOCTL).

### 1.6 The generated table

#### 1.6.1 What the extractor emits

A generated C++ header, one row per (opcode, guard) per kernel, as constants
whose sizes and offsets are expressions over the uapi types, not numbers:

```c++
struct Row {
  uint32_t opcode;
  Guard guard;                // minor range and granted flags; default always
  uint32_t header_size;       // sizeof(struct), or 0
  uint32_t header_prefix;     // 0, or the compat size read when it applies
  After after;                // kExact, or kPrefix: nothing follows
  std::array<Part, 3> parts;  // names, data, array; the field that governs
                              // a length as (offset, width)
  Rule rules;                 // derived cross-field rules, e.g. the data
                              // length of part 1 equals header field F
};
```

For WRITE the extractor reads that the size of `in_args[1]` and the `size`
field of the header struct are assigned the same variable (`count`), and emits
"part 1 is data of length `fuse_write_in.size`". The `Part` kinds are
struct, NUL-terminated name, data governed by a field, array of elements
governed by a count field. The header is a function of the extractor's output
and the uapi header; it is checked in (a regeneration test) or built, a choice
for russ (section 0).

#### 1.6.2 Combining the three kernels

Each kernel gives a table. The merged table is their union by (opcode,
guard): an opcode only a newer kernel has (COPY_FILE_RANGE_64) appears once;
for an opcode two kernels share, the rows must be equal, or differ only in a
guard the extractor derived (a condition on the negotiated minor or on a
granted flag), in which case both rows are kept with their guards; any other
disagreement fails the build naming the opcode and the two kernels. A
version-dependent shape the decoder needs would key on the negotiated minor
and the granted flags, which the session already tracks as `Negotiated`
(`docs/plan/notes/own-fuse-protocol-2026-12-19.md`, section 2.2); today
`DecodeDeviceMessage` takes only `SessionState`, so it gains that argument.
dcfs's minimum minor (41) is an input: every `minor <` atom at or below 41 is
false and `>=` true, so only guards above 41 reach the table. At the base tags
none is expected: the shapes that differ (LOOKUP and the others with the zero
first argument) have equal wire bytes.

#### 1.6.3 What is derived, and what stays policy

| Rule of today's reader | Derived from the kernel? |
| --- | --- |
| `len` equals the message size; a message is at least 40 bytes | yes: `fuse_in_header` and `fuse_args_to_req` |
| the opcode header is a struct of this size | yes: `in_args[0]` |
| a struct that ends the message ("nothing follows") | yes: `in_numargs` is 1 and no extension; the row is `kPrefix` |
| accept a struct longer than `sizeof` when nothing follows (read by prefix) | **policy**: the kernel's own construction is exact; dcfs tolerates growth at the end because older and newer kernels may send a different size; held as one line in the reader with its reason |
| a name ends at its first NUL and nothing may follow the last part | yes: the argument kinds and the sum of the sizes |
| short bodies, trailing bytes after a payload | yes: exactness of the argument list |
| `total_extlen != 0` is refused | yes, with the grant set: the extension is appended only under `init_security` or `create_supp_group`, which dcfs never grants; the extension idiom gives the rule, the grant set decides it |
| a request before INIT, a second INIT | **policy** (a protocol rule dcfs holds, not in the construction) |
| unserved opcodes accept any bytes | **policy**: dcfs answers ENOSYS without reading them |
| SETATTR's `valid` bits (unknown bits accepted), GETATTR's `fh` under its flag, the COPY clamp | **dcfs's use of the bytes**: in the typed conversion, hand-written, not in the table |

So four policy lines remain in the reader, each with its reason in a comment,
and the typed conversion.

#### 1.6.4 What the engine cannot derive, and the exception list

The default is generation. The smallest explicit hand-written list, each
entry tied to the kernel function it stands for so that a change there fails
the build: (1) WRITE's writeback path (`fuse_send_writepage`: the aliasing of
`inarg->size` with the header's `size`); (2) the opcodes of `dev.c`
(FORGET, BATCH_FORGET, INTERRUPT) **if** the same engine cannot read them. Can
it? In `fuse_read_single_forget`, `fuse_read_batch_forget` and
`fuse_read_interrupt` the grammar is a sequence of calls to `fuse_copy_one`
(a pointer and its `sizeof`) after a `fuse_in_header` initialiser, and for
the batch, `ih.len` grows by `count` times the size of
`fuse_forget_one` while `arg.count` is assigned `count`, which gives the
governing field by the same-variable rule as WRITE. A call
recorder in the lattice (section 1.5.4) does it; the loop of
`fuse_copy_one` over the list is the one construct that needs the join of
lists of different lengths to widen to "repeat". INFERENCE; UNCONFIRMED until
tried: it is why class F is the last stage. Each entry of the exception list
stores a hash of the function's AST with locations stripped; the check fails
if the function disappears, its hash changes for a kernel, or the engine now
reads it (so the list only shrinks).

## 2. The decoder: one small reader driven by the table

### 2.1 The table's schema

The generated `Row` of section 1.6.1. In the older, hand-written view the
rows are: struct-only opcodes (`kPrefix`, no parts); name-only (LOOKUP,
UNLINK, RMDIR, REMOVEXATTR: no header, one name); struct then one name
(MKNOD, MKDIR, LINK, CREATE, TMPFILE, GETXATTR); two names (SYMLINK; RENAME,
RENAME2 after a struct); WRITE and IOCTL (struct then data governed by
`size` and `in_size`); SETXATTR (the 8-byte compat prefix, a name, data
governed by `size`); BATCH_FORGET (struct then an array governed by `count`).
These are now the generator's output, not text to maintain. The hand-written
accept and refuse table that the slice d worker writes into
`docs/plan/notes/own-fuse-protocol-2026-12-19.md` (section 2.7) stops being
the source of truth: it becomes documentation checked against the generated
table (a test compares them), or is replaced by a generated page; a second,
hand-kept copy would break "a behaviour is tested one way".

### 2.2 The reader's interface

```c++
struct Parsed {                    // no allocation, views into `message`
  std::span<const char> header;    // the opcode header, maybe empty
  std::array<std::span<const char>, 3> parts;  // names without their NUL,
                                                // data, or the array bytes
  size_t part_count;
};
enum class Refusal : uint8_t { kNone, kShorterThanHeader, kLenMismatch,
                               kExtension, kShortOpcodeHeader, kNoNul,
                               kLengthOverrun, kLengthUnderrun,
                               kBytesAfterLast, kBeforeInit, kSecondInit };
Refusal Parse(const Row &row, std::span<const char> args, Parsed &out);
```

The reader reads message bytes at only these places: the length or count
field (a `memcpy` of 4 or 8 bytes, widened to `size_t` before any product, so
a count times an element size cannot overflow, as `DecodeBatchForget` does
today), and the search for the next NUL by `std::string_view::find`.
Everything else is `span` arithmetic against sizes. About 100 lines. The typed
conversion becomes a function of `Parsed`.

### 2.3 The typed side and the field-mapping bug class

READ: today every field is read by `std::memcpy` into the uapi struct
(`dcfs/fuse_wire.cc:ArgReader`) and copied by name. `dcfs/fuse_wire.cc` holds
81 direct reads of the form `.x = in.y` (`grep` of `.field = in.field` and
the same inside a `static_cast`), of which exactly one renames:
`InterruptRequest.target = in.unique`. The others carry the kernel's name.
Besides these there are about ten derived or combined conversions:
INIT's `flags` joined with `flags2` under `FUSE_INIT_EXT`; GETATTR's optional
`fh` under `FUSE_GETATTR_FH`; SETATTR's `changes` from `valid`
(`ToAttrChanges`) and its optional `fh`; RELEASE's `flush` and `flock_unlock`
from `release_flags`; FSYNC and FSYNCDIR's `datasync` from `fsync_flags`;
WRITE's `cache` from `write_flags`; COPY's `length` from `len` with the
narrow clamp and the casts to `int64_t` of its offsets (and LSEEK's). The
offsets are never written by hand: the compiler resolves them from the
header, so the layout side of "a field read from the wrong place" is already
impossible. What remains is name selection: `RequestHeader` carries the
caller's `uid`, `gid` and `pid` from `fuse_in_header`, and `SetattrRequest`
the new owner's `uid` and `gid` from `fuse_setattr_in`.

**The answer: generate the plain reads, and keep the few derived ones by
hand with a test each.** A small declaration per typed request names the
kernel struct once and the fields it uses, for example the request
`SetattrRequest` from `fuse_setattr_in` with the fields `mode`, `uid`,
`gid`, `size`, `atime`, `atimensec`, `mtime`, `mtimensec`, `ctime` and
`ctimensec`. A generator (C++, run with a `--write` flag as `//tools:rules_gen`
is, or as a build step) emits `.mode = in.mode, ...` from the same token on both
sides, so no read of one struct's field into another's can be written; the
generated code does not compile if the kernel's header lacks the field. The
remaining hazard is the declaration list itself (a field dcfs needs but does
not list is a missing feature, not a mis-map), and the ten derived
conversions: each a named function with a distinct-value unit test (the
goldens' fixtures use distinct `kUid`, `kGid`, `kPid`). The rename of
`target` and the clamp are written once in the derived list. No clang-query
matcher is needed: I could not show one that compares two different structs'
member names (the existing style matchers only use `equalsBoundNode` on bound
declarations), so the matcher of the earlier revision is dropped. I could not
verify the incident (SETATTR's uid and gid) in the history of `fuse_wire.*`.

### 2.4 "Small enough to check exhaustively": the enumeration, counted

The reader's control flow depends on (opcode, message length, `len`,
`total_extlen`, session state, the length or count field's value, the positions
of NUL bytes in the tail). With a generated table the classes are generated
from it: the test iterates the rows and derives, for each, the header size
`S`, the number of names `k`, and the length-field offset and width; no
per-opcode list is kept in the test. The oracle is a second implementation of
the table's semantics, written in the test with `std::string_view` operations
and sharing no code with the reader.

The count, with each factor named (rows are the 41 served opcodes plus one
unserved opcode):

| Axis | Cases | Formula |
| --- | --- | --- |
| short messages | 40 | `L` = 0 to 39, once, whatever the opcode |
| length sweep | about 1,170 | sum over rows of `S + 9`: `L` = 40 to `40 + S + 8` with a non-NUL tail; the sum of header sizes `S` over the 41 rows is about 820 (INFERENCE: sizes from my memory of the header, not measured), plus 42 rows times 9 |
| name patterns | 1,778 | 14 name-bearing rows (LOOKUP, UNLINK, RMDIR, REMOVEXATTR, SYMLINK, RENAME, RENAME2, MKNOD, MKDIR, LINK, CREATE, TMPFILE, GETXATTR, SETXATTR) times 127 NUL patterns (every NUL or non-NUL byte string of 0 to 6 tail bytes: 2 to the 7th, minus 1) |
| length-field values | 126 + 762 | three data rows (WRITE, IOCTL, BATCH_FORGET) times 42 (7 tail lengths times 6 values: 0, t-1, t, t+1, 2^31, 2^32-1), plus SETXATTR: 127 name patterns times 6 values |
| `len` field | 3 per row | `L`, `L-1`, `L+1` at the valid length |
| `total_extlen` | 3 per row | 0, 1, 0xFFFF at the valid length |
| session state | 2 per row | before and after INIT |

**Summed**, the axes give about 40 + 1,170 + 1,778 + 888 + 123 + 123 + 82 + 10
= **about 4,200 cases**. The tail axes (names, length fields) are summed
rather than crossed with the length sweep because, by the table's schema,
behaviour below `40 + S` does not depend on tail bytes and at or above it does
not depend on how many header bytes were short (INFERENCE from the schema;
checked by the MSan variant below). The header axes (`len` times 3,
`total_extlen` times 3, state times 2: 18 per case) are cheap and are crossed
with the length sweep: 1,170 times 18 is about 21,000, so the test runs
**about 24,000 cases** in all, in milliseconds. Thousands, not millions.

Three layers, deterministic: (i) the enumeration against the oracle; (ii) the
same under ASan with the buffer allocated at exactly `L` bytes and under MSan
with the bytes that the class does not name left uninitialised (a branch on
any other byte is reported; MemorySanitizer exists in the repo, `.bazelrc`;
UNCONFIRMED that it catches this in practice); (iii) a `static_assert` over the
`constexpr` table that every part offset plus width lies inside its
`header_size`. A bounded model checker instead: CBMC is "4-clause BSD license",
"C89, C99, most of C11, C17, C23" with no C++ standard stated
([github.com/diffblue/cbmc](https://github.com/diffblue/cbmc), read
2026-12-21); the repo decided "CBMC and ESBMC handle C++20 and Abseil poorly
... Exhaustive small-input tests cover pure functions"
(`docs/plan/decisions.md`) and has none. Not recommended.

### 2.5 Tests the generated table and the enumeration make deletable

READ (`dcfs/fuse_wire_test.cc`, by test name). A test is deletable when the
enumeration covers its cases by construction, for every opcode instead of the
few the test names, and its `Weakens:` line names the check that subsumes it
(`AGENTS.md`, "What protects the product", item 4).

| Test | Deletable? | Why |
| --- | --- | --- |
| `AMessageShorterThanItsHeaderIsRefused`, `AHeaderWhoseLenIsNotTheMessagesIsRefused`, `AnExtensionIsRefused`, `OnlyInitComesBeforeInit` | yes | header axes |
| `AnOpcodeHeaderCutShortIsRefused`, `EveryOpcodeHeaderCutShortIsRefused`, `AGrownHeaderBeforeAPayloadIsRefused` | yes | the length sweep |
| `BytesPastTheLastArgumentAreRefused`, `ANameWithoutItsNulIsRefused`, `EveryNamedRequestTakesExactlyItsNames` | yes | NUL patterns |
| `ABatchForgetWhoseCountIsNotItsArrayIsRefused`, `AWriteWhoseSizeIsNotItsDataIsRefused`, `ALengthThatOverrunsTheMessageIsRefused`, `TheGrantedLongSetxattrHeaderIsRefused` | yes | length-field values and the compat prefix |
| `EveryFixedRequestIsAcceptedWhole` | yes | the accepted class, every row |
| `AnIoctlWithNoInputHasNoData`, `ASetxattrWithNoValueHasNoData` | partly | the length-0 class goes; the field-value assertions stay |
| `ALongerHeaderWithNothingAfterItIsReadByItsPrefix` | keep one case | it asserts that the grown and whole messages convert to the same request, which is conversion; and it tests the one policy line of prefix tolerance |
| every test of a converted value (`Setattr*`, `Releases`, `Reads`, `AWriteCarriesItsData`, `SyncsAndFlush`, `ANarrowCopyIsClampedAndAWideOneIsNot`, the INIT tests, `TheHeaderIsDecoded`, `AnUnknownOrUnservedOpcodeIsUnsupported`) | stay | they pin which field reaches which request field and the policy |

About 16 tests go. What the enumeration cannot do now: its oracle and the
reader both follow the same generated table, so it proves that the reader
implements the table, not that the table is right. The independent check on
the **generator** is (a) the extractor's own known-bad and known-good fixtures,
(b) the reviewed diff of the generated table when a kernel changes (if the
table is checked in), and (c) the kernel-facts guest test of section 3. The
gap, named honestly: a rule the kernel never exercises in the test workload (a
compat branch, the creation extension, a length-field case a real kernel does
not send) is checked by the extractor's reading alone.

## 3. The libfuse goldens, and what replaces them

READ: `dcfs/fuse_wire_request_golden.txt` has 56 case lines (56 distinct
names) of accepted messages in hex with libfuse 3.18.2's own decoding, and no
refusals. Its job is the switch: that `fuse_wire` decodes as libfuse did. It
does not pin the protocol, and it rots as kernels move (russ). It retires
when libfuse leaves the build (subject deleted, `AGENTS.md` item 4).

UPDATE (2026-12-22): the goldens are deleted, not retired by the extractor.
After libfuse left the build they were the recorded values of libfuse
3.18.2; russ ruled "The golden files will quickly rot. Delete them." The
commit "tests: delete the libfuse goldens" removes them and the tests that
read them, and says in its message what each was the only check of. What
each checked, what checks that property now, and what no longer does:

| Deleted | What property of dcfs it checked | What checks that property now | What does not check it any more |
|---|---|---|---|
| `dcfs/fuse_wire_request_golden.txt` and `FuseWireDecodesAsTheRequestGoldensRecord` of `//dcfs:fuse_wire_golden_test` | `fuse_wire` decodes each of 56 messages (every request type dcfs serves, one or more per opcode, INIT and INTERRUPT excepted) from bytes to the typed request, field for field as libfuse 3.18.2 handed them to its ops: node, caller, umask, the op's fields, sizes and clamps | `//dcfs:fuse_wire_test` (`FuseWireDecodeTest`: a test per request group built from the `<linux/fuse.h>` structs, the exact-size, short, grown and refused classes of every opcode in `FixedRequests`/`Named`); `//dcfs:fuse_layout_test` (the wire structs against the kernel header per tested kernel); the guest suites, which decode every message the kernel sends (xfstests, pjdfstest, the traced suites, and `kernel_facts_fuse_requests_test`, manual and weekly, which asserts 37 request C++ types) | That a field is mapped to the right member is checked only where a unit test writes a distinct value into that field and reads it back. A guest workload catches a wrong field only if it depends on that field (a swapped `off_out` of COPY_FILE_RANGE, a wrong `umask` of TMPFILE, a wrong `lock_owner` of RELEASE may pass every guest test). The extractor's per-opcode table and the exhaustive decoder check of this note (sections 1.6 and 2) are what are meant to close it |
| `TheRequestGoldensCoverEveryRequestDcfsServes` | every request type of `RequestBody` but INIT, INTERRUPT and UNSUPPORTED has at least one forged message | `TransactionCountTest.EveryRequestDcfsServesHasACase` of `//dcfs:dir_cache_fs_test` (every type has a case that sends it to `DirCacheFS`), kept as is | Nothing asserts that each type has a decode test in `fuse_wire_test`: a type added to `RequestBody` fails the transaction test, not a missing decode test |
| `dcfs/fuse_wire_golden.txt` and `FuseWireEncodesAsTheGoldensRecord` | the bytes of `fuse_wire`'s encoder for each reply kind (entry with infinite, zero, fractional and negative timeouts, attr, open, create, written, copied narrow and wide, lseek, xattr size, statfs, ioctl, errors including beyond the kernel's range, empty), READDIR and READDIRPLUS bodies, INVAL_INODE, and INIT replies for the offers of 6.12, 6.18 and 7.3, byte for byte as libfuse encoded them (INIT's minor excepted) | `//dcfs:fuse_wire_test` (`FuseWireEncodeTest`, `FuseWireDirentTest`, `FuseWireInitTest`, `FuseWireTimeoutTest`, `FuseWireErrorTest`: fields against the kernel's structs); `TheInitReplyIsTheEncodedChoiceForEachRecordedOffer` of `//dcfs:dir_cache_fs_test` (INIT reply on the wire equals `EncodeInit` of `ChooseInit`, for each recorded offer); `kernel_facts_fuse_init_test` (the offers); the guests, where the kernel parses every reply | Bytes no unit test names: padding, a field libfuse set that dcfs leaves zero, the exact INIT flags and limits chosen for an offer (the choice is checked against itself, not against a value). A wrong reply field is caught end to end only if a workload reads it (an attribute timeout, a `blksize`, a statfs field a test does not print) |
| `dcfs/fuse_lifecycle_golden.txt` and `SessionLoopLivesAsTheLifecycleGoldensRecord` | for each of the 341 sequences of up to four messages from INIT, INIT of major 6, DESTROY and another opcode: how many replies the session sent per message, and that `Destroy` ran at most once | `//dcfs:session_loop_test` (`SessionLoopOnInitTest`, `SessionLoopDestroyTest`, `SessionLoopFinishTest`, `SessionLoopDrainTest`: named cases, among them an INIT of another major, a DESTROY, a second finish); the guests' mounts and unmounts | The exhaustive enumeration: a sequence no named case spells is run by no test (I did not list which) |
| the dirent sizes 96, 32, 320 and 160 of `//dcfs:fuse_request_test` | `AppendDirEntries` and `AppendDirEntriesPlus` fill exactly the bytes of their entries | Kept, re-expressed: `FUSE_DIRENT_SIZE` and `FUSE_DIRENTPLUS_SIZE` of `<linux/fuse.h>` (the kernel's own macros) give the sizes; `FuseWireDirentTest.SizesArePaddedToEightBytes` | Nothing is lost |

What pins dcfs against the kernels afterwards:
1. **Layout agreement per kernel** (section 1.1).
2. **Grammar agreement per kernel**: the table is generated from each kernel
   and merged (section 1.6); a disagreement fails the build.
3. **The kernel-facts guest tests on each tested kernel.** READ:
   `test/qemu/guest/kernel_facts_fuse_requests_test.cc` drives scripted
   syscalls against the raw server of `fusewire/testonly/raw_fuse.h`, whose
   `Decoded` runs every message the kernel wrote through `DecodeDeviceMessage`
   and fails the test (`ADD_FAILURE`) on a refusal. It asserts 37 request
   **C++ types** (not opcodes: `RenameRequest` is one type for RENAME and
   RENAME2, `CopyFileRangeRequest` one for both copy opcodes; the file
   mentions the constants `FUSE_RENAME2`, `FUSE_COPY_FILE_RANGE_64` and
   `FUSE_DESTROY`, and asserts that no DESTROY is sent; I did not check
   per-opcode assertions), and INTERRUPT in
   `kernel_facts_fuse_interrupt_test.cc`. Its header says it covers "Linux
   v7.3-rc7, and v6.18 and v6.12 where a test says so".
   **It does not run in the default gate:** the target
   `kernel_facts_fuse_requests_test` in `test/qemu/BUILD.bazel` is tagged
   `manual` and runs in the weekly kernel-facts job. So today the
   kernel-facing check lags the gate by up to a week: a regenerated table that
   passes the gate has not yet been tested against a real kernel's requests.

What must change for this to be what pins dcfs: (1) the request-decoding
variants run on every tested kernel (6.12 and 7.3 under QEMU, 6.18 under UML),
with every opcode the table has a row for exercised, or the gaps listed;
(2) which of them run in the default gate and which weekly is russ's trade of
gate time against the lag (INFERENCE: the QEMU guests are the expensive part;
a UML variant for 6.18 is cheaper); (3) after slice d the real daemon uses the
decoder, so every request of every guest test passes through the reader and a
refusal is an `EIO` that fails a test: a large corpus already in the gate for
the kernels the guest tests run, but it is not scripted to cover every opcode.

## 4. A kernel upgrade, and the slices

### 4.1 A kernel upgrade, with a generated table

For a new pinned kernel (a new tarball and sha256 in `MODULE.bazel`, a row in
`tools/sbom/pins.json`, as `third_party/linux/README.md` says):
1. The build regenerates the table from the new `fs/fuse` and layouts against
   the new `fuse.h`. A new opcode gets a row and a typed-request decision; it
   is answered `ENOSYS` until dcfs serves it (the opcode `switch` of section
   1.1 fails until it is classified, then the row exists). A struct dcfs reads
   that grew fails a `static_assert` naming the row: a human raises
   `kFuseProtocolMinor` and the vendored header
   (`third_party/linux_uapi/README.md`, "Updating the pin").
2. A construction the engine does not recognise fails at that function: a
   human teaches the engine the idiom, or adds a cited entry to the exception
   list (a reviewed change; the list is shrink-only, so growing it needs the
   `Grows:` trailer).
3. A changed shape changes the generated table. If the table is checked in,
   the regeneration test fails with the diff for review; the enumeration's
   classes change with it and the test passes or fails by the reader's
   behaviour. What a human still decides: whether the changed shape is a
   protocol change dcfs must serve, the new typed field's declaration, and the
   policy lines.
4. Two kernels that disagree on a shared opcode with no derivable guard fail
   the merge.
5. The kernel-facts tests run on the new kernel (weekly, or in the gate if
   russ moves them): a refusal of a real request fails.

### 4.2 The slices

1. **The layout check.** The translation unit compiled against each
   kernel's header with `sizeof` and `offsetof` assertions of the types the
   table will use, the opcode `switch`, and the typed-request declarations
   with their generator (the field-mapping fix, section 2.3). Worth having
   alone: it pins the three kernels' layouts and removes the hand-written
   plain field reads. Deletes: nothing yet.
2. **The reader and the generated table for the simplest class.** Class A
   (9 opcodes at v7.3) from the engine's locator, with the reader and the
   enumeration; deletes the tests of section 2.5 for those opcodes.
3. **Classes B and C** (21 and 26 cumulative at v6.18 and v7.3): helpers and
   the callee that sends.
4. **Class D** (33), **class E** (38), **class F** (41), with the exception
   list shrinking at each. Each stage is a build check; the enumeration and the
   deletions of section 2.5 follow the opcodes covered.
5. Before all: the locator and extractor on `-analyze` dumps of section
   1.5.11, with READDIR as its first target.

The decoder runs on the generated table for the opcodes covered and on a
hand-written row for the rest, until stage F removes the last hand row; every
hand row is on the exception list.

## 5. Risks and unknowns

- **The engine is measured only in part.** The analyzer binds the opcode, the
  argument count and the sizes for most opcodes with no model of ours, and
  reports an unfinished function (sections 1.5.9 and 1.5.10); it needs a
  translation unit that holds the callees that fill the request, loops after
  the send, and READ's, IOCTL's and BATCH_FORGET's shapes are open. The Clang
  libraries are built nowhere in the repo (row 25.160c, being measured). The
  triggers X1 to X5 and the build trigger of section 1.5.5 belong to the
  superseded framework; the fallbacks of section 1.5.5 stay.
- **The pinned releases are not the tags I read** (section "Which kernel"):
  the real check is the first slice.
- **Parsing needs a configured kernel tree**; the flags come from the build's
  `.cmd` files (UNCONFIRMED how in a Bazel action).
- **The generated table is only as right as the engine.** Fixtures, the
  reviewed diff and the weekly kernel-facts test are the independent checks;
  a rule no workload exercises is checked by the extractor alone.
- **Counts and sizes are INFERENCE**: the class counts of section 1.4, the
  size of the engine (4,500 to 7,500 lines), the sum of header sizes in
  section 2.4.
- **Licence of reading kernel sources at build time (INFERENCE, not legal
  advice; russ decides).** `third_party/linux_uapi/README.md` argues for the
  header that line 1 of the file carries an SPDX identifier,
  `((GPL-2.0 WITH Linux-syscall-note) OR BSD-2-Clause)`, that "dcfs elects
  BSD-2-Clause" and that "The header holds structs and constants and no
  functions; it is used unmodified". `fs/fuse/*.c` is GPL-2.0 kernel source.
  The extractor reads it in a build action to derive facts and writes numbers
  and names: no kernel source is copied into the daemon or the repository. The
  kernel sources are already fetched, unpacked and compiled by the test builds
  (`docs/licenses.md`: the guest kernel is GPL-2.0-only and not shipped).
  LLVM's tools and libraries are Apache-2.0 with the LLVM exception,
  build-time only.
- **Unverified here:** every timing; the cost of the Clang libraries; the
  size of a kernel translation unit's AST; whether the framework analyses a
  callee with our transfer; whether MSan flags branching on unnamed bytes;
  whether every request struct is a multiple of 8 bytes; the SETATTR
  incident; which flags a tool must drop from a `.cmd` line; the licences of
  Smatch and Frama-C; how `fuser` and `go-fuse` derive their structs.

## Appendix: EverParse, considered and set aside

Set aside by russ (2026-12-21): the input is the kernel's, not an adversary's,
and EverParse proves nothing about field mapping. It stays in reserve for
input that is untrusted, of which dcfs has none. What was found, for the
record (READ: release v2026.12.16, source at
`github.com/project-everest/everparse` tag `v2026.12.16`, and the releases
list of `api.github.com/repos/project-everest/everparse`, read 2026-12-21;
line numbers below are of that tag):

- **What it proves.** `doc/3d.rst` lines 60-87: memory safety, arithmetic
  safety, double-fetch freedom, no heap allocation, "Functionally correct: The
  validator accepts all input arrays that contain valid representations of the
  message according to its specification, rejecting all others." Not proved:
  that the description is the real protocol; the entrypoint wrappers
  ("ordinary generated C glue around it, and are not themselves verified",
  `doc/3d.rst` lines 91-94); actions.
- **Constructs that fit the FUSE formats** (`doc/3d-lang.rst`,
  `share/everparse/tests/3d/*.3d`): `casetype` and `switch`, `where` and field
  refinements, `T f[:byte-size n]`, `[:byte-size-single-element-array n]`,
  `UINT8 z[:zeroterm]` and `UINT8 rest[:consume-all]` (last field);
  little-endian by default; parameters. UNCONFIRMED: the exact semantics of
  `[:zeroterm-byte-size-at-most n]`, and that a `[:zeroterm]` inside a
  byte-size window stops at the window.
- **The `refining` mechanism** (`doc/3d-lang.rst` lines 960-1007,
  `src/3d/StaticAssertions.fst` lines 63-121): `refining "H.h" { S as T }`
  emits a `sizeof` assertion for the type and an `offsetof` assertion for
  each fixed-size field, and errors if the 3D type has no fixed size or fixed
  prefix. Field names must match. The same check as section 1.1's compile.
- **Toolchain.** Linux x86_64 asset
  `everparse_v2026.12.16_Linux_x86_64.tar.gz`, 364,777,195 bytes, containing
  F\*, KaRaMeL and Z3 5.3.0 (`doc/3d.rst` lines 122-124,
  `lib/everparse/z3-version.Makefile`); built on Ubuntu 22.04 "so that the
  binaries also work on systems with an older glibc"
  (`.github/workflows/package-linux.yml`); the repo's remote image is Ubuntu
  24.04 (`.bazelrc`, `--remote_default_exec_properties`). F\* gives Z3 a
  deterministic resource limit: `z3rlimit` default 5 units of 500,000 each
  (`opt/FStar/src/basic/FStarC.Options.fst`,
  `opt/FStar/src/smtencoding/FStarC.SMTEncoding.Solver.fst`
  `convert_rlimit`), starts it as `z3 -smt2 -in` with no timeout option
  (`FStarC.SMTEncoding.Z3.fst` `z3_cmd_and_args`), and the generated F\* sets
  `--z3rlimit 32` (`src/3d/Main.fst`). Releases are all marked pre-release.
  Repository licence Apache-2.0; the runtime headers `EverParse.h` and
  `EverParseEndianness.h` carry "Copyright (c) Microsoft Corporation" and no
  licence line. UNCONFIRMED: byte-stability of the generated C, run time, the
  licences of KaRaMeL and Z3 as shipped, production users.
- **Alternatives of the same class** (not studied): Kaitai Struct, no proof;
  Nail, Narcissus (Coq), RecordFlux (SPARK) and Daedalus, which give some
  proof with a heavy toolchain.

## The sound extractor

Written by Claude Opus 5.5, 2026-12-22, for branch `sound-extract`
(lane-112). It replaces section 1.5's engine (the Static Analyzer) for
`struct fuse_args`. The code is `tools/fuse_extract/analysis.{h,cc}`; the
fixtures are `tools/fuse_extract/analysis_test.cc`. Function names below are
in `analysis.cc`; fixture names are tests of `AnalysisTest`. Revised the
same day after a reader's attack: its nine holes are closed by the
writer closure's four steps, the sticky escape, O3's choke point, O8's
callee rule, O9 and O10. Revised again after a second reader (F1 to F7):
unevaluated operands are marked from the operand down, a statement Clang's
CFG holds twice refuses its function, a path's fields and a guard's field
must be ones the function never stores, a guard's comparison must keep
the field's value, an `eq` must fit its field, a union holding a request
is a row, and a local root's send is derived only through the funnel
member that waits for the reply (O7, now a checked rule). Revised a third
time after a reader checked the table against the kernel source: a send
site is derived whole or not at all and the table says which opcodes'
rows are incomplete ("What complete means"), a qstr's `len` must be
unchanged and a store to a string's bytes through a cast is not a read
(step 4), the hand-built requests are rows, and the compat stage's row
needs every store inside a `minor < N` branch.

### What it computes

The *subjects* are the objects the analysis follows (`IsRoot`,
`IsSubject`, one predicate for the roots and for the funnel closure): a
*root* is a `struct fuse_args` of automatic storage, a local or a
parameter by value (a parameter's fields are its caller's, so its sends
are refused rows); in a summarised helper, the subject is its parameter
of type `struct fuse_args *`. For every root and every point where it
reaches a request, the engine computes the set of *shapes* it may have
there. A shape is one value per tracked slot plus the guard: the
literals every path that gave it had in common. The tracked slots
(`Slot`) are opcode, in_numargs, out_numargs, the flags in_pages,
out_pages, out_argvar, is_ext, ext_idx, noreply, page_zeroing and
page_replace, the sizes of in_args[0..3] and out_args[0..1], the values of
in_args[0..3] (only to check a strlen+1 size, D8 below), and two that are
not fields: `stage`, whether a post-funnel stage ran (O8), and
`synchronous`, at a send, whether a funnel member that waits for the reply
made it (O7). Every other
field of `struct fuse_args` is listed as untracked (`kUntracked`); a field
in neither list is an escape, so a new kernel field fails closed.

A send is structural, not named: a store of the object into the `args`
member of a `struct fuse_req` whose value is discarded (`SendStore`,
`ValueUnused`; fs/fuse/dev.c `fuse_args_to_req`, the one such store at
v6.12, v6.18 and v7.3, per the fact check). Every function that takes a
`struct fuse_args *` is analysed
by the same engine, with that parameter as its object: its *summary* says
whether its effect is derived and whether it sends (`Summarise`, `Compute`),
and where it is called its body is run from the caller's shape
(`ApplyCall`, O13). So the funnel (`__fuse_simple_request`,
`fuse_simple_background`, ..., and `fuse_send_ioctl` around them) is
whatever chain of calls contains a send, and a helper that fills the
object (`fuse_set_zero_arg0`, `get_create_ext`) is applied the same way.

Rows (`RowOf`):

```text
KERNEL FILE:FUNC#N derived | via=CALLEE | op=N[TEXT] | in=A;B | out=A |
    flags=... | compat=none|adjusted | guard=LIT && LIT|-
```

where an item is `N[text]` (or `N` when the text is the number),
`cstr[text]` (strlen+1 of a string the element's value is),
`bytes[len == arg0.STRUCT.FIELD]` (O11), `ext[text]` (O13), `chars[text]`
and `nul[text]` (O14) or `eq[text]`
(an integer variable the function never changes, whose every value the
field holds), with ` | caller=FILE:FUNC#N` after `via` where a call gives the
op (O15); or
`FILE:FUNC#N not derived: SLOT: REASON [| op=...]`; or
`FILE:FUNC not derived: ...` for an escape, a refused function or a
closure finding (`FILE:VAR` for a
file-scope initialiser). `#N` is the send's place among the sends of its
function in source order (`SendSites`).

A guard literal (`Engine::Literal`, `Negated`) is one of:

- a *resolved atom*: a field of `struct fuse_conn`, reached by a chain of
  fields from a variable the function never changes, through fields the
  function never stores (`PathOf`, `FieldUnchanged`: no member
  expression naming one, or a field overlaying one in a union, from any
  object, is other than read), alone, negated by `!`, or compared with an
  integer constant in a type that holds every value of the field
  (`Preserves`: a signed field compared as unsigned is opaque), printed
  against the declaration, not the source: `fm->fc->minor < 9` is
  `fuse_conn.minor < 9`, `!(fuse_conn.minor < 9)` on the other edge;
- `opaque`: any other condition, with no text a consumer could match.

A resolved atom means the field's value when the condition was
evaluated. The function's own stores to the field are checked (above);
callees and other threads may change it before the send, which is
assumed not to happen (inherent list, below). A literal from a callee
is resolved in the callee by the same rule: a condition on a callee's
`struct fuse_conn *` parameter resolves (`fc->minor < 9` in the callee
is `fuse_conn.minor < 9` of the connection its caller passes), one on an
integer parameter (`minor < 9`) is opaque. A consumer may prune a row
only on resolved atoms; `opaque` says only that some condition held.

### The lattice

- A value (`Value`) is `Const(n, text)`, `Strlen1(text, path)`, `Eq(text)`
  (in an in_args value slot, `Eq(path)`), `Wraps(text)` and `Address(L)`
  (O11), `Copied(text)`, the size of an element copied whole (O13), or
  `Top(reason)`.
- A state (`Shapes`) is a set of shapes, each with its guard literals.
  The join (`Merge`) is set union; one shape reached on two paths keeps
  the literals both have (intersection). Guards only inform: a row with
  fewer literals is weaker, never wrong.
- Bound: more than 32 shapes at a point (`kMaxShapes`) saturate it to one
  all-Top shape ("more than 32 shapes reach this point"), and a saturated
  point absorbs every later join. This is the widening.

### The transfer function

Each reference to the object is classified once, before the walk
(`BuildPlan`, `Checked`, `UseOf`, `PointerUse`, `ObjectUse`,
`AddressUse`, `CallUse`, `FieldUse`, `ElementUse`, `SlotUse`), into an
action keyed by the CFG element that performs it:

- Declaration: `= {}` or any initialiser that is all zero gives every
  slot `Const(0, "{}")`; no initialiser, or another one, gives Top
  (`InitialFields`). A parameter by value is Top at entry.
- Store to a tracked slot, `x.f = e` or `p->f = e` (and `.size` of
  `in_args[i]`/`out_args[i]` for a constant `i` within the array's bound):
  the value of `e` (`Classify`): an integer constant expression is
  `Const`; `strlen(x) + 1`, and `q.len + 1` of a `struct qstr q`, are
  `Strlen1` when the string (x, or q's `name`) is a path of fields from a
  variable the function never changes (`StringSize`, `PathOf`), else
  Top; an integer variable the function never changes is `Eq` (the
  unchanged variable, below); anything else is Top. A conditional
  operator is one alternative per arm, each with its condition as a guard
  literal (`Alternatives`). The value is fitted to the field's width; one
  that does not fit is Top. An `Eq` in a size whose field does not hold
  every value of the variable's type (a `size_t` in a 32-bit size, a
  signed `int` in an unsigned one) is `Wraps`, refused unless a field of the
  first argument holds the same (`Fit`, `Preserves`; O11).
- Store to `in_args[i].value`: the path it is stored from, `Eq(path)`, or
  the address of a local struct (O11),
  or Top (`StringOf`). A row's strlen+1 size is derived only when the same
  element's value slot holds the same path (`StringRefusal`).
- Compound store (`++`, `--`, `+=` and `-=` of a constant): computed when
  the slot holds a constant, Top otherwise; any other compound operator is
  Top (`Stored`, `Delta`).
- Store at an index the analysis cannot evaluate, neither a constant nor a
  slot that holds one (`Located`, O13): every size (or value)
  of that array is Top. A whole-element copy (`in_args[i] = ext`) is
  `Copied` for that element's size and Top for its value (Top for every one
  when `i` is not known). A whole-object store is Top for every slot.
- Call with the object: the callee's body run from each shape of the state
  (`ApplyCall`, O13); a value of the callee's own variables that it leaves is
  Top in the caller (`Returned`); its sends are sends at the call, `via`
  the callee. A callee without a derived summary (no body, recursion, its
  own escape or refusal) is an escape (`Resolve`, before the walk).
- A post-funnel stage named in `SliceOptions.stages` (the kernel's
  `fuse_adjust_compat`) is not analysed: it sets `stage`, which the rows
  of the sends after it show as `compat=adjusted`, and any store after it
  is Top ("stored after the post-funnel stage").
- Send: the shapes are recorded; then every tracked slot is Top (O7). A
  call made in a funnel member named in `SliceOptions.synchronous` marks
  the callee's sends `synchronous` (`ApplyCall`); the mark is carried up
  with the send's shape, and is not a store after the post-funnel stage. A
  local root's send without it is refused: "the request
  outlives the call" (`Refusal`, O7).
- Escape: any escape in the plan, wherever it is, refuses every send of
  the object: the walk is not run, each escape is a row, and each send of
  the object is a row "opcode: the object escapes: ..." (`Plan::Escapes`,
  `RowsOfRoot`). This is flow-insensitive on purpose (S1): an escape is
  the point where an alias is made, and the alias lives on, so a store
  through it after a later store or helper would be unseen. No kernel
  pattern found so far needs a finer rule: the kernel's own aliases of a
  local `fuse_args` are its funnel's (O7).
- Reads of any field, and stores to untracked fields, change nothing.

The walk (`Run`, `Transfer`, `Edges`) is a worklist over Clang's CFG built
once per function (`FactsOfFunction`) with `PruneTriviallyFalseEdges`
off, `AddImplicitDtors` on and every statement an element, to a
fixpoint. Branch literals come from `if`, `while`, `for` and `do`
terminators: the condition's literal on the first edge, its negation on
the second.

### Every kind is listed

Six readers each found forms of C the engine had not been written for, none
in today's kernel. The argument therefore begins with a check, not with a
reading: *every function that is analysed is made only of kinds the engine
has been written for*. `tools/fuse_extract/kinds.cc` holds a table for each
thing Clang enumerates: declarations, statements and expressions, casts,
unary and binary operators, the operand traits (`sizeof`), the type traits,
types, builtin types, attributes, builtin functions, the elements and the
terminators of a CFG, and the language options of a unit. Each line names
one kind and the place that handles it, or why it does nothing to a request.
Nothing else is taken: a function with a kind in no table is one row,
"the function is not analysed: `TEXT` is of a kind the analysis does not
list: KIND NAME", its objects escape, and a unit with an option in no table
fails the run (`UnlistedKind`, `UnlistedInCfg`, `UnlistedOption`;
`FactsOfFunction`, `Engine::Rows`, `KernelRows`). A kind Clang gains is in
no table. The options are compared as the flags Clang's frontend writes for
them (`CompilerInvocation::getCC1CommandLine`) with those of GNU C11 alone,
so an option Clang gains is seen, if it is one a flag gives.

*What is checked.* Every function with a body and every variable at file
scope, in every unit, headers of the whole kernel included, and of every
other declaration at file scope its own kind. So no rule says which
functions "touch" a request, and none can hide its touch in a form the rule
does not know (a cast from `void *`, a macro, a type spelled through a
typeof). Checking only fs/fuse's own functions, or only those that name one
of the records, was measured too and is not worth its argument: on 6.12.122 /
6.18.68 / 7.3.9 the check of everything (59714 / 86151 / 112845 functions and
variables) costs 2 / 2 / 7 rows, of which 0 / 0 / 1 in fs/fuse.

*What the walk sees* (`Walk`). Clang's own visitor over the whole
declaration, the code Clang adds included (an initialiser's semantic form),
looks a node up before it visits anything in it, so what the visitor makes
of a kind it does not know does not matter: the refusal came first. Beside
the visitor's nodes it looks up what the visitor leaves out: the type of
every expression and declaration, each step of its sugar, and what it points
to, holds as an array or takes as a parameter; qualifiers but const, volatile
and restrict; the attributes of a statement, of every declaration a name or a
type refers to; and the builtin a name is of. A record's fields are not
walked from the record: one that is used is an expression with a type, and
one that is not matters only if it holds a request, which `MayHold` answers
"yes" for any type it does not know.

*Two scopes.* The rules for one object run over the CFG; the funnel closure
(O3) looks at each node by itself, in no order. The attribute `cleanup` and
an asm goto are listed for the second, whose rules see the cleanup function
(`CalledIndirectly`) and the operands (`IsAssemblyGiven`); the CFG's element
and terminator they make are not, so a function with one follows no object.
That keeps `guard()`, `scoped_guard()` and `__free()` (0 / 4 / 9 functions of
fs/fuse, none with an object) from being rows without trusting them.

*Tests.* `kinds_test`: for each table a real form that is in none of its
lines refuses (`AKindInNoTableIsRefused`, `AKindInsideAnotherIsRefusedByItself`,
`AnOptionInNoTableIsRefused`, `ACfgKindInNoTableIsRefused`); and for every
line of every table, a source that uses each kind is refused once that line
is gone (`AKindWhoseLineIsGoneIsRefused`), which also fails for a line no
source uses.

The kernels' unlisted kinds are three builtins and types:
`__builtin_frame_address` (the address of the frame its locals are in; two
functions of the tracing and stack headers, every kernel),
`__builtin_counted_by_ref` (a pointer to a field no expression names: 7.3's
`kvmalloc_flex`, in `fuse_uring_set_up_zero_copy`), and `__counted_by` arrays
and a struct returned by value read by `.` in four of 7.3's block and ring
buffer headers.

### The writer closure: what code runs

Three notions of "what code runs" were trusted to agree (the statement
tree, the CFG's elements, an `Unevaluated` rule); a reference one of them
missed was a lost store. Now one argument, each step a function that
enforces it and a fixture that fails without it:

1. **Every reference is found.** `Census`, a
   `ConstDynamicRecursiveASTVisitor`, visits the whole `FunctionDecl`:
   type locations, parameter declarations, attributes and both forms of
   each initialiser included (`WholeTreeVisitor`, the base of every
   visitor of the package: a rule that saw only what is written missed
   the load of a record copied into a list, which Clang writes in the
   semantic form alone). `RefsTo`, `Roots`, `SendSites`, the closure and the
   unchanged-variable rule all read its node list; nothing walks
   `Stmt::children` to find references. Fixtures: `vm_eq` and `vm_param`
   in `AVariablyModifiedTypeRefusesTheFunction` (references inside
   types).
2. **Every action is applied, or is an escape.** A plan key (the
   statement an action is keyed by) that is not an element of the
   function's CFG would never be applied: it is an escape ("is not an
   element of Clang's CFG"; `Checked`, `Facts::elements`). Clang's CFG
   does not hold a `typeof` operand or a `sizeof` operand, references in
   which are no use (O12), nor an arm
   `_Generic` does not select (`CFGBuilder` visits through
   `Expr::IgnoreParens`, which steps over the selection), nor the
   argument of `__builtin_object_size` (clang/lib/Analysis/CFG.cpp,
   `CFGBuilder::VisitCallExpr`'s `OmitArguments`): a reference in
   one of them is in no element, so it is an escape. An element of
   the CFG that is not a statement is of a kind that is not listed; with
   `AddImplicitDtors` the cleanup function of a variable is one at each exit
   of its scope (`CFG.cpp` `addAutomaticObjDestruction`). And an action is
   applied once for each element its statement is, so a statement that is
   more than one element would be applied more than once: such a function is
   refused (`AddElement`; a
   GNU range designator `[0 ... 2] = e` repeats `e` in the semantic form,
   and C evaluates it once). Fixtures:
   `AReferenceTheCfgDoesNotHoldIsAnEscape`,
   `ACleanupFunctionRefusesTheFunction`,
   `AStatementTheCfgHoldsTwiceRefusesTheFunction`.
3. **What the CFG holds but C does not evaluate is refused.** A store (any
   action but a read) in the argument of `__builtin_constant_p`, or in the
   second of `__builtin_va_start`, the two arguments of the builtins listed
   that the CFG holds and the compiled code does not evaluate, is an
   escape. Every other line of the builtins' table says what CGBuiltin.cpp
   does with each argument: evaluates it once, or takes only a constant.
   It is marked from the operand down by the census's own visitor
   (`FirstUnevaluated`, `Below`, `Nodes::unevaluated`), so a store in a
   declaration's initialiser inside the operand (a statement expression's
   local) is marked too. What neither the tree nor the CFG shows is of kinds
   that are not listed: variably modified types (evaluated where they are
   declared), `returns_twice` functions, computed and asm gotos, deferred
   statements. Fixtures: `AStoreInAnOperandThatIsNotEvaluatedIsAnEscape`
   (both builtins, and a declaration inside one),
   `AVariablyModifiedTypeRefusesTheFunction`,
   `JumpsTheCfgDoesNotModelRefuseTheFunction`.
4. **The unchanged variable and path.** `Eq(x)`, a path's variable and a
   guard's variable must hold one value in the whole function
   (`Invariant`): an integer or a pointer that is a parameter, or a local
   whose initialiser is an element on no cycle of the CFG
   (`Facts::once`; one the CFG steps over, an `ExprWithCleanups`, is not
   known to run once), and every one of whose census references (types
   included) is a load. A path's variable must also not be stored through
   (`*b = x`), and each field of a path (a qstr's `name` and, for
   `.len + 1`, its `len` included) must be one the function never stores
   (`FieldUnchanged`): every member expression of the census naming it,
   from any object, is only read (`OnlyRead`), and so is every field that
   overlays it when it is a member of a union, directly or through
   anonymous records: any field held by value anywhere in the union
   (`Overlay`; v6.18's dentry keeps `d_name` in a union with `__d_name`,
   and a qstr's `len` shares one with `hash_len`). `OnlyRead`: the lvalue
   is loaded, decayed or a member's base, and the value it yields
   (`ValueOnlyRead`) is followed up through parentheses, casts,
   arithmetic, a conditional's arms and a comma's right to a consumer
   known to be harmless: a dereference or subscript that is only loaded,
   a `->` on the value as loaded, a direct call's argument (callees are
   not checked, assumption 9), a copy (an assignment's right, an
   initialiser, a return, an initialiser list), a comparison, a logical
   operator, a condition, an operand of `sizeof`, or a value its
   statement discards. A reference to the variable in an operand of `typeof`
   is no use (O12); a field named in one, from any object, is not a read, as
   its parent is a type, not a statement. Anything else, a store through
   `(char *)name + 1` or `((char *)name)[0]` or `b->s + 1` included, is
   not a read. Fixtures: `vm_eq`,
   `AVariableDeclaredInALoopIsNotUnchanged`, `str_moved`,
   `AStoreToAStringsPathRefusesItsSize`,
   `AStoreToAStringsLengthRefusesItsSize`,
   `AStoreToAStringsBytesThroughACastIsNotARead`,
   `AGuardResolvesOnlyWhenItsValueIsTheFields`.

5. **The order C leaves open is refused.** Two actions on the object under
   different operands of one expression, of an initialiser or of an assembly
   statement are an escape (`Unsequenced`, `IsUnordered`): the CFG has them
   in Clang's order, and C lets a compiler take another. A comma, a logical
   operator, a conditional and the statements of a statement expression are
   in order. Fixture: `ActionsNoSequencePointSeparatesAreAnEscape`.

What is left trusted: Clang's CFG for the edges of the code it holds, made of
the terminators listed (loops, gotos, switches, conditional and logical
operators), and the reason each line of the tables gives, which is
reviewed, not derived.

### The soundness obligations

Each names the function that enforces it and a fixture that fails without
it. "Deletion shown" means the enforcing code was removed in a scratch
edit, the fixture failed, and the edit was reverted (invocation ids in the
branch's commits and report).

1. **O1, writer closure.** Every store to the object is seen: every
   reference to a subject, wherever it is, is found and classified ("The
   writer closure: what code runs", steps 1 to 3; `BuildPlan` and the
   `*Use` functions). A store through another pointer can reach the
   object only through an alias, and every way to make one from a
   subject's references (its address, an element's or a field's address,
   the value of a send's store, a pointer parameter copied or changed) is
   an escape (O2), which refuses every send of the object wherever the
   store through the alias is. The one alias not made by a subject's
   reference is the request's, made by the send itself (O7). A
   whole-element copy is `kClobber` (`ElementUse`); helpers in headers are
   functions with bodies in the unit and are summarised. Fixtures:
   `AHelperThatStoresAFieldIsApplied` (fuse_set_zero_arg0),
   `AStoreThroughAPointerToAnElementIsAnEscape` (dev.c's `lastarg`),
   `AWholeElementCopyIsTheExtensionOnlyWhereTheShapeSaysSo`
   (get_create_ext),
   `AnAliasTakenBeforeAHelperStoresIsAnEscape`,
   `AnAliasFromTheSendsValueIsAnEscape`.
2. **O2, escape.** Any use the classifiers do not recognise is an escape
   (`ObjectUse`, `PointerUse`, `AddressUse`, `CallUse`, `ElementUse`,
   `SlotUse`, `Checked`, `Resolve`), and an escape anywhere refuses every
   send of the object (`Plan::Escapes`). Fixtures:
   `AsmThatNamesTheObjectIsAnEscape` (deletion shown: the fallback in
   `ObjectUse` made a read), `ACalleeWithNoBodyIsAnEscape`,
   `APointerLocalToTheObjectIsAnEscape`,
   `AHelperThatCallsItselfIsAnEscape`,
   `AnAliasTakenBeforeAHelperStoresIsAnEscape`,
   `ACallThatPassesTheObjectTwiceIsAnEscape` (`Checked`: one call, two
   parameters, each summary assuming no alias; deletion shown),
   `ASendThatIsAStatementExpressionsValueIsAnEscape` (`ValueUnused`;
   deletion shown). A callee's own `Eq` and `Strlen1` are Top in the
   caller: `ACalleesOwnValuesAreTopInTheCaller` (`Returned`; deletion
   shown).
3. **O3, funnel closure.** The funnel is found, not named (`SendStore`),
   and every callee's sends come with its summary, so a wrapper of the
   funnel that stores fields before it sends is applied, not refused
   (`fuse_send_ioctl`; this closes the previous design's "entry wrapper
   hole": no member of the funnel is classified by name, each is analysed,
   and only the named stages are not applied). The choke point is the
   field `fuse_req::args`: every use of it in every unit, functions and
   file-scope initialisers, is a load, a send of a subject the plan
   follows, or a row (`RequestRows`, `RequestUse`, `StoreUse`):
   - a store of anything but a subject or null, or whose value is kept;
   - its address, a compound store, any other form;
   - an initialiser (semantic form, nested lists, compound literals) that
     sets it to other than zero (`ArgsInitialised`);
   - a copy of a whole `struct fuse_req`, or of a type holding one, and a
     conversion of a request's address to an integer or to a pointer of
     another type, by which memcpy and the like could set it; so is the same
     conversion of the address of what holds a pointer to a request, whose
     bytes read as another pointer's reach the request
     (`RequestCast`, `HoldsRequest`, `MayPointTo`);
   - any member of a union whose type holds a request, or a pointer to
     what may hold one (`MayPointTo`), and any initialiser of one: another
     member overlays its args, or gives its address another type with no
     conversion (`UnionUse`; a transparent union's argument is such an
     initialiser, and one with no braces of its own is a list of the
     semantic form only, which the census visits);
   - assembly with an operand that is, holds or points to a request
     (`IsAssemblyGiven`), and a request's address, or an args pointer that is
     no subject, that a call passes to no parameter of a prototype
     (`Unmatched`: past a variadic callee's parameters).
     A request punned through `void *` is not followed (inherent list).

   A send, or a call whose effect is not derived, of an object that is
   not a subject is a row (`CallClosureRows`); so is a function that
   sends, or whose effect is not derived, that is called other than by a
   call expression anywhere in the units, by its address or as a cleanup
   function (`AddressTakenRows`, `CalledIndirectly`, `MaySend`).
   Fixtures: `ASendOfAnObjectThatIsNotARootIsARow` (deletion shown),
   `ARequestGivenAnotherObjectIsARow`, `ASenderWhoseAddressIsTakenIsARow`,
   `ARetryLoopWithAnIncrementAndASendInACallee`,
   `EveryOtherWayToSetARequestsArgsIsARow` (the file-scope initialiser,
   deletion shown), `EveryTypeThatHoldsARequestIsFollowed` (deletions
   shown for the array and record recursion and the pointer-to-integer
   conversion), `ACleanupFunctionRefusesTheFunction`,
   `AParameterByValueIsARoot`.
4. **O4, every path; loops.** Every block, and every edge, including the
   edges Clang marks unreachable (`Edges`: with pruning off, the edge past
   a switch whose cases cover every enumerator,
   clang/lib/Analysis/CFG.cpp `isAllEnumCasesCovered`); loops and backward
   gotos are a fixpoint. Termination: at each point the state only grows
   (union) and its guards only shrink (intersection) until it holds more
   than 32 shapes, when it saturates and absorbs every later join; values
   are finitely many below the bound. Fixtures:
   `ACoveredEnumSwitchKeepsThePathPastItsCases` (deletion shown: only
   reachable edges), `ABranchAndAnImpossiblePathAreBothShapes`,
   `AGotoBackAfterASendIsAFixpoint`, `ALoopPastTheBoundSaturates`.
5. **O5, uninterpreted constructs.** A value that is not a constant,
   strlen+1 or an unchanged variable is Top (`Classify`); a compound store
   on a non-constant is Top (`Stored`); inline assembly or an indirect
   call that names the object is an escape (O2). Statement expressions are
   on the CFG's paths. Fixtures:
   `AnIndirectCallAndAStatementExpressionAreTop`,
   `AStoreInAStatementExpressionIsFollowed`,
   `AsmThatNamesTheObjectIsAnEscape`.
6. **O6, all units.** A callee with external linkage is found in any unit
   given (`Engine::Definition`), by its symbol: the label an asm or a
   `#pragma redefine_extname` gives any of its declarations, else its name
   (`Symbol`; one that is also a static function's is not looked up). One
   with no body in any unit makes its callers escape (`Compute`). The
   obligation on the driver: give every translation unit of fs/fuse, and
   any other unit that calls or takes the address of an fs/fuse function
   taking `struct fuse_args *`. Fixtures:
   `ACalleeInAnotherUnitIsFound`, `ACalleeWithNoBodyIsAnEscape`.
7. **O7, after a send.** The request holds the object; every tracked slot
   is Top until the function stores it again (`Apply`, `kSend`). The
   request's alias must be dead when the funnel returns, or the
   function's later stores, and its return, would reach a live request:
   a checked rule. A local root's send is derived only when a funnel
   member that waits for the reply made it (`synchronous`, `ApplyCall`,
   `Refusal`); a send by any other member, the background and
   notify-reply funnels, refuses the row: "the request outlives the
   call". Which member waits is not a structural fact the analysis can
   check (it rests on `wait_event` and `FR_FINISHED`), so it is named per
   kernel in `SliceOptions.synchronous` and read from dev.c: at v6.12 and
   v6.18 `__fuse_simple_request`, at v7.3 `fuse_chan_send`, each of which
   calls `__fuse_request_send`, which sleeps in `request_wait_answer`
   until the request is finished (or removed from the pending queue
   before userspace read it), before it returns. The identity is by name:
   `KernelRows` fails when a named member is defined in no unit, and
   `extract_main` has no default (`--synchronous`, from the rows
   genrules' `KERNELS`). The member itself has the object and the live
   request both, from the send to its sleep: a store in it, or in what it
   calls, on a path after the send, or the post-funnel stage there, refuses
   its sends (`ApplyCall`, `WaitedFor`; none of the three kernels has one).
   One after the sleep is refused with it, as the analysis does not know which
   call sleeps. Fixtures:
   `AWaitingMemberThatStoresOnceItSentIsRefused`,
   `ASecondSendSeesOnlyTheStoresAfterTheFirst` (deletion shown),
   `AGotoBackAfterASendIsAFixpoint`,
   `ARetryLoopWithAnIncrementAndASendInACallee`,
   `ASendThatDoesNotWaitForTheReplyIsRefused`,
   `AWaitingFunnelMemberNoUnitDefinesFails`, and `stage_only` in
   `AStoreAfterThePostFunnelStageIsTop` (the mark is not a store after
   the stage).
   The previous design made only the slots some writer stores Top, from a
   whole-program writer scan. It was not built: it loses the same rows.
   `__fuse_copy_file_range`'s fallback send does not store in_numargs or
   in_args[0].size again, and fuse_do_ioctl's retry does not store
   noreply, is_ext and the like again; yet in_args[0].size is written by
   fuse_set_zero_arg0 and fuse_adjust_compat, and in_numargs by
   get_create_ext and fuse_do_ioctl. So a scan over all writers makes
   them Top too. Keeping them needs a points-to argument that only the
   request's consumers reach the object after the send. Until then the
   COPY_FILE_RANGE fallback and the ioctl retry are refused, and with
   them, as a site is derived whole or not at all, every shape of their
   send sites.
8. **O8, consumers and the transport stage.** The rows are the call-site
   stage. A named stage marks the rows (`compat=adjusted`) and is not
   applied; a store after it, direct or by a callee, whose run begins with
   the stage passed (`Stored`), is Top. Fixture:
   `AStoreAfterThePostFunnelStageIsTop` (deletion shown). The later stage must
   apply fuse_adjust_compat to those rows. Per the fact check, it runs only in
   the synchronous funnel (fuse_chan_send at v7.3). The later stage must
   also model the hand-built FORGET, BATCH_FORGET and INTERRUPT (dev.c,
   virtio_fs.c), which never pass through fuse_args (each a
   `not modelled: hand-built request` row of the table), and io_uring's
   split
   of in_args[0] from the payload (dev_uring.c, fuse_uring_args_to_ring).
9. **O9, strings.** A `cstr[x]` item says the element's size is the
   length of the string its value points to, plus its terminator. It is
   derived only when x is a path of fields from a variable the function
   never changes, through fields it never stores and not stored through
   (step 4), `.len + 1` is a `struct qstr`'s, its string is the qstr's
   `name` and its `len` is a field the function never stores (nor
   `hash_len`, which overlays it), and the same element's value is stored
   from that very
   path (`StringSize`, `StringOf`, `StringRefusal`). Fixtures:
   `AStringSizeNeedsTheSameStringAsItsValue`,
   `AStoreToAStringsPathRefusesItsSize`. Two assumptions remain (list
   below, 9 and 10).
10. **O10, guards.** Only resolved atoms are names a consumer may prune
    on (row grammar above, `Literal`); the function's own stores to the
    guarded field, from any object, make it opaque. Fixtures:
    `GuardsResolveOnlyToConnectionFields`,
    `AGuardResolvesOnlyWhenItsValueIsTheFields` (the comparison's type,
    another record's field and a non-constant bound, deletions shown; the
    stored field; a callee's `struct fuse_conn *` parameter, which
    resolves), and the guards of `ATernarySizeGivesOneShapePerGuard` and
    `ABranchAndAnImpossiblePathAreBothShapes`.

11. **O11, a counted payload.** An item `bytes[len == arg0.REC.F]` says the
    element's size is the 32 bits the field F of the first in argument's
    struct holds, as both reach the wire: xattr.c's `inarg.size = size;` and
    `args.in_args[2].size = size;`, where `size` is a size_t neither field
    holds in full, so that no item could name its value (`Fit`), and one that
    names a variable of the kernel's would say nothing to a consumer. It is
    derived when all of this holds (`Counted`):
    - the size slot holds an unchanged variable V (step 4), as its field
      converts it. The variable has one value in the function, so when it was
      stored does not matter; a value the field does not hold is `kWraps`,
      refused unless this rule takes it;
    - in_args[0].value is `&L`, L a local struct (no union) (`kAddress`);
    - F is a field of L itself that holds V on every path to the send
      (`HeldAt`, below), of the size field's width and signedness, so that C
      converts V to the same bits in both (C11 6.3.1.3);
    - in_args[0].size is a constant that covers F, so F is sent;
    - in_numargs is not 0, so the first argument is; and a request's element
      comes after it (the first element's own size is not its).

    *What L holds* (`StoresOf`, `HeldAt`) is a must-analysis over the same
    CFG: at each point the fields known to hold a variable's value, the
    intersection over the paths, empty at the entry and after L's
    declaration. `L.F = V` adds F; any other store to F takes it out, and a
    store to a part of a field, to the whole of L, and `memset(&L, ...)` take
    out everything. L has its own closure, as the object has: each reference
    to it is a load, a store by an assignment or an increment, an operand of
    `sizeof`, the first argument of a memset whose value is discarded, or the
    `&L` of a store to an in_args value whose own value is discarded. Any
    other (a field's address, an array field, a call, an asm) is an escape,
    and then nothing is known of L anywhere. So the one alias of L is the
    value the object holds, and it is not used: a load of an in_args value, or
    of an element or the object whole, in the function, or in any function it
    hands the object to, the stage included, and an effect that is not
    derived, make L unknown (`ValuesUsed`). What the transport does with the
    address, it does after the send, and only copies (list below, 5). Steps 2,
    3 and 5 of the closure hold for L's stores with the object's: one that the
    CFG does not hold, or C does not evaluate, or in no order with another of
    L or an action on the object, makes L unknown.

    The reply's size is the same rule (fuse_getxattr stores `size` in
    `out_args[0].size`): the room the request offers is the field's.
    Fixtures: `ASizeThatIsAFieldOfTheFirstArgumentIsCounted` and
    `ASizeIsCountedOnlyByAFieldThatHoldsIt` (each condition above, one near
    miss each). memset is known by its builtin, as strlen by its symbol (8).

12. **O12, an operand that is not evaluated is no use.** A reference inside an
    operand of `sizeof` or `alignof`, or inside a `typeof`, neither stores nor
    makes an alias, whatever expression it stands in: C evaluates no such
    operand unless its type is variably modified (C11 6.5.3.4p2; GCC and Clang
    say the same of typeof, which `__builtin_types_compatible_p` takes its
    types from), and a variably modified type has a kind no table lists, which
    refuses the function first. So the census marks every statement in such an
    operand, from the operand down (`Census`, `Nodes::inert`), and no rule is
    given a reference it holds (`RefsTo`): the kernel's
    `ARRAY_SIZE(args->in_args)`, which takes the address of an element in a
    typeof, is then no escape. What stays a use: the operand of
    `__builtin_constant_p` and `__builtin_object_size`, which are
    calls, and the arm `_Generic` does not
    select (steps 2 and 3 of the closure). The funnel closure (O3) keeps
    its own, stricter, view: a request's args named in a typeof is still a
    row. Fixture: `AnOperandThatIsNotEvaluatedIsNoUse`, with the near misses:
    a store beside the operand, in an index of the array whose size is taken,
    and in a variably modified operand.
13. **O13, a callee is run where it is called.** `get_create_ext` stores a
    count it finds, plus one, and an element at the index it found: over the
    caller's unknown values its summary is Top. So a callee's effect is not a
    summary over entry values composed with the caller's shape, but the run of
    its body from that shape (`ApplyCall`, `Evaluate`), a transfer function's
    ordinary meaning: every obligation holds in the callee as in the caller,
    with the caller's object for the parameter. It ends, as the calls form no
    cycle (`Summarise`; a callee in one has no plan that is run) and each run
    is the fixpoint of O4. A summary keeps what does not depend on the
    caller: whether the callee's effect is derived, whether it sends,
    whether it loads a value (O11), and which functions its calls reach. What
    the callee leaves in a slot of its own variables is not the caller's
    (`Returned`).

    *One frame a function.* A value names a variable by its declaration,
    not by the call whose variable it is, so all of the above holds only
    while no function runs twice at once on the chain of calls that hands
    the object down: its two frames would share their variables, and the
    first one's `op` be replaced by the second's argument. So a call is an
    escape when the function that makes it is among those its callee's calls
    reach with the object, by whatever parameter (`Resolve`,
    `Summary::reaches`); the root's own function is one of them. The kernel
    has no such chain. Fixture:
    `AFunctionTwiceOnTheChainOfCallsIsAnEscape`.

    Two forms are then constants (`Before`, `Located`): `x.f = x.g++`, the
    value g had, which is one less than the slot now holds, since the operand
    is an element before the store; and `x.in_args[x.g]`, the element g's slot
    names, if the slot is a constant within the array. The index is read when
    the store happens only if nothing in the statement changes it: a statement
    with another action on the object inside is a store at an unknown index.

    *The extension.* A whole element copied from a variable has a size no
    rule derives. When the shape says that element is the extension (is_ext is
    1 and ext_idx is its index) the item is `ext[text]`, and the row is
    derived: it says that the request has an extension there, of a computed
    size. Anywhere else the size is Top as before. So CREATE, MKDIR, MKNOD,
    SYMLINK, LINK and TMPFILE have two rows a site, one with `is_ext:0` and
    one with `is_ext:1`. A consumer must refuse the second, or show that it is
    not sent: `get_create_ext` makes one only when `fc->init_security` or
    `fc->create_supp_group` is set, which process_init_reply sets for the INIT
    flags FUSE_SECURITY_CTX and FUSE_CREATE_SUPP_GROUP alone; the guard is
    opaque, as the condition is on the size it computed. LINK's second row is
    not feasible (`args->opcode != FUSE_LINK`): conditions are not decided.
    Fixtures: `AWholeElementCopyIsTheExtensionOnlyWhereTheShapeSaysSo`,
    `AnIndexReadFromTheObjectIsItsElement`, `ACalleeSeesItsCallersShape`.

14. **O14, a variable is what it was given.** Two steps replace a variable
    that never changes by what it holds, so that a row names no variable of
    the kernel's where a consumer needs a number or a string.
    - *Its initialiser* (`InitialValues`): a local that never changes holds
      its initialiser's value, so `unsigned len = strlen(link) + 1`
      (fuse_symlink) stores strlen(link)+1, and
      `int opcode = c ? FUSE_SETLKW : FUSE_SETLK` one of two constants, each
      with the condition as a guard, as if the initialiser stood where the
      variable is loaded. It is used only when every arm is a constant the
      variable's type holds (C converts the initialiser to it), or a string's
      size and the variable is as wide as the size it is stored in, so that
      both conversions cut the same bits. A string's path may not change in
      the function, whichever moment its length was taken at (O9), and the
      variable's own rule (step 4) says the initialiser runs once. Of any
      other initialiser the variable stays what the row says.
    - *A callee's parameter* (`Returned`, `Argument`): a value the callee
      leaves that is its parameter's, unchanged there by step 4, is the
      argument's: a constant of the parameter's type or the caller's own
      unchanged variable, by the rules above; and a string's path from the
      parameter goes on from the argument's path, `p->name` of
      `&entry->d_name` being `entry->d_name.name`. The caller must keep that
      whole path unchanged too, the fields the callee read among them
      (`FieldUnchanged` in the caller), or a store of its own between the call
      and the send would be missed. To take the address of a field is no
      longer a use that may store it when a call's parameter points to const
      (`GivenAsConst`): what a callee does with a string it is given is
      assumed already (list below, 9). Refused, as before, "a value of its
      own": a local of the callee, an argument that is none of these, a
      parameter past the arguments, a pointer converted to another record's
      (the callee would read other bytes), and, for a path, a callee of
      another unit, whose fields are other declarations. The values of one
      call are replaced together, one alternative of each argument at a time.
      A string's size carries the width of the narrowest variable it went
      through, a local or a parameter (`NumberGiven`), and is refused in a
      size wider than that.
      Fixtures: `ALocalIsWhatItsInitialiserGives`,
      `ACalleesParameterIsItsArgument`, `ACalleesStringIsItsCallersPath`,
      `AStringsSizeKeptInANarrowerVariableIsRefused`.

    *A name and its NUL apart.* From v6.18 fuse_lookup_init sends the qstr's
    `len` bytes and then `""`, one byte: the items are `chars[name]`, the
    string's length without its terminator by the rules of `cstr` (O9, and
    assumption 10: no NUL before `len`), and `nul`, a size of 1 whose value is
    a string literal that starts with a NUL. Together they are one `cstr`; a
    consumer that sees `chars` and no `nul` after it cannot tell where the
    name ends. Fixture: `ANameSentWithoutItsNulIsNamedSo`.
15. **O15, an op given by a caller.** fuse_send_open, fuse_fsync_common,
    fuse_rename_common and fuse_create_open take the op as a parameter. The
    function sends whatever its callers give, so its site has one row for each
    call (`caller=FILE:FUNC#N`, the Nth call of it there) and each value of the
    arguments (`Expanded`): the parameter replaced as O14 replaces a callee's,
    a parameter that is a size with it (fuse_rename_common's argsize). This is
    complete only if every call is found: the calls of every unit by the
    symbol called (`CallsOf`; a declaration that no unit's definition answers
    but has the symbol counts as one); a function whose address is taken
    anywhere, or that an alias attribute gives another symbol, may be called
    with anything, and its site is refused; so is one
    with a call whose argument is not a constant or such a variable, or that is
    in a function with a kind no table lists, and one no unit calls. A unit
    not given may hold a call (ways to lose a path, 1), as it may hold a send.
    The site is derived whole or not at all, over all its calls. Fixtures:
    `AnOpcodeFromAParameterIsARowForEachCall`,
    `AnOpcodeNoCallGivesAConstantForIsRefused`.

### Objects a struct holds, and objects on the heap

Written before the code, from fs/fuse of v6.12, v6.18 and v7.3-rc7, and kept
as it was built; what is not built says so. Where each object that is not a
local `struct fuse_args` lives:

| op | the object | written by | sent by | its life |
|---|---|---|---|---|
| READLINK | `ap.args` of a local `struct fuse_args_pages`, dir.c `fuse_readlink_page`/`_folio` | that function; the initialiser sets other fields of `ap` | `fuse_simple_request` | the call |
| READDIR, READDIRPLUS | `ia.ap.args` of a local `struct fuse_io_args`, by a local pointer `ap` (6.12, 7.3) or `args` (6.18), readdir.c `fuse_readdir_uncached` | that function, `fuse_readdir_alloc_buf` (7.3), `fuse_read_args_fill` (file.c, another unit) | `fuse_simple_request` | the call |
| READ of one folio | `ia.ap.args`, file.c `fuse_do_readpage`/`_readfolio` | the initialiser (two flags), `fuse_read_args_fill` | `fuse_simple_request` | the call |
| WRITE through the cache | `ia.ap.args` of a local in a loop, file.c `fuse_perform_write` | `fuse_fill_write_pages`, `fuse_write_args_fill` | `fuse_send_write_pages`, which is given `&ia` | one turn of the loop |
| IOCTL | `ap.args`, ioctl.c `fuse_do_ioctl` | that function, `fuse_send_ioctl` | `fuse_send_ioctl`, again on a retry | the call |
| INIT | heap, `struct fuse_init_args`, inode.c: `fuse_new_init` returns it, `fuse_send_init` sends it (6.18: allocated in `fuse_new_init` or `fuse_send_init`, as the version has it) | these two | `fuse_simple_background`; from 6.18 `fuse_simple_request` when `sync_init` | freed by `process_init_reply`, the request's `end` |
| READ, WRITE by direct I/O | heap, `fuse_io_alloc` returns it to `fuse_direct_io`, whose pointer is given a new object each turn | `fuse_get_user_pages`, the two `_args_fill` | `fuse_simple_request` in `fuse_send_read`/`_write`, or `fuse_simple_background` in `fuse_async_req_send` | freed by `fuse_io_free`, or by `end` |
| READ ahead | heap, kept between two calls of the iomap layer in `data->ia` | `fuse_send_readpages` | both funnels | the pointer is in memory between the fill and the send |
| WRITE back | heap, `struct fuse_writepage_args`, put on the inode's `queued_writes` list | `fuse_writepage_args_setup`, then `fuse_send_writepage` (the payload's size) | `fuse_simple_background`, for what `list_entry` takes off the list | the list |
| RELEASE, RELEASEDIR | heap, `ff->args->release_args`, in a union with the reply of OPEN | `fuse_prepare_release`, at the last close | `fuse_file_put`, by whoever drops the last reference | the file's |

The rules, each the smallest found that is sound; each keeps to the
object's shape, which dev.c and dev_uring.c share, and to nothing of how a
request is copied out.

- **O16, a struct that holds the object** (all of the first five rows). A
  *carrier* is a struct (no union) that holds exactly one `struct fuse_args`
  by value, through structs alone, in no array: so its type gives the one path
  of fields to the object. A local carrier is a root, a parameter that points
  to one is a subject, and every reference to the variable is classified by
  its chain of fields: one that goes on along the path is a use of the object;
  one that leaves it is a use of a *neighbour*, whose load or store changes no
  slot, as C gives two members of a struct bytes of their own. The address of
  the struct, or of a part on the path, is the object's address: any use of it
  but the ones known (a callee's parameter, a send, a name, below) is an
  escape of the whole. The address of a neighbour is not the object's, but
  `container_of` could make it so: it is an escape too, unless the pointer is
  *contained*: a value of an element of the object itself, which only the
  transport reads, or a pointer whose every use, in the function or in the
  callee it is given to, is a load or a store through it. A function that loads
  an element's value could have that address back from it: when one that is
  handed the object does, and one gives an element such an address, the object
  escapes (`ValuesUsed`, `RowsOfRoot`). An initialiser's
  lists are read along the path; a field of the object they give a constant
  has it, one they give anything else is Top.
  (`FindWay`, `NamesOf`, `UseOf`, `NeighbourUse`, `NeighbourAddress`,
  `Contained`, `InitialFields`. Fixtures, of `carriers_test`:
  `AnObjectAStructHoldsIsFollowed`, `AStructFilledAndSentByCalleesIsFollowed`,
  `AStructThatEscapesIsRefused`, `AnObjectWithNoOnePathToItIsNotFollowed`,
  `AnInitialisersFieldsAreTheObjects`.)
- **O17, another name.** `struct fuse_args_pages *ap = &ia.ap;`: a local
  pointer initialised with the address of a part on the path, and only ever
  loaded, names the object wherever it is used. It is one value in the whole
  function, as what it is initialised from is, so no order is asked. Any other
  pointer (assigned later, chosen by a condition) stays an escape, and so does
  one made from a pointer that may be given another object, by its fields or by
  container_of. A neighbour is named in the same way
  (`inarg = &ia->write.in`). The plan of an object classifies the references of
  all its names, and the funnel closure (O3) asks the same table whether an
  argument is one (`NamesOf`, `NameGiven`; `AUseOfTheStructBesideTheObjectChangesNothing`).
- **O18, a count beside the object.** READ, READDIR and WRITE keep the
  first argument's struct in the carrier, and `*_args_fill` stores its
  parameter `count` in the struct's `size` and in an element's size. O11 asks
  this of a local struct in one function. Here the shape itself remembers the
  last neighbour field given an unchanged variable; a size that holds the same
  variable when its function returns becomes `bytes[len == arg0.REC.F]`, which
  names no variable, and any store that may touch that field (the unions of
  the carrier counted) makes it Top. A field beside the object is known by how
  many fields of the way are left where it leaves it, and its place in each
  record from there: two structs with no name are then not taken for one, and
  each unit's declarations give the same (`FieldOf`). The row asks, as O11
  does, that the first argument be that struct, sent as far as the field
  (`ApplyNeighbour`, `CountedBeside`, `CountedAsSent`, `Overlap`;
  `ACountBesideTheObjectIsTheFieldsWhileItHolds`,
  `FieldsOfStructsWithNoNameAreApart`).
- **O19, a reply whose room is not derived.** READLINK's reply may be
  `desc.length` bytes, a field of a struct whose address is kept. When
  `out_argvar` is 1 the last reply is of any size up to that, so its item may
  be `any[text]`: "of a size this row does not say". It says less, not
  something wrong, and is no match for a consumer: decoder_check_test names
  the ops whose reply it does not check. Only the last reply, only with
  `out_argvar` (`IsUnsaid`;
  `AReplysSizeIsLeftUnsaidOnlyWhenItMayBeShorter`).
- **O20, a size read back from a field.** fuse_priv_ioctl stores
  `inarg.in_size` in the element's size. That is the field's value, if no
  store that may touch the field can run after that load and before the send:
  the item is `bytes[len == arg0.REC.F]` by O11's other conditions. It is
  O11's must-analysis once more, with the statement that stores the size for
  the store that makes the field hold it (`ReadBack`;
  `ASizeReadBackFromTheFirstArgumentIsItsField`, of `lifetimes_test`).
- **O21, after a send that waited.** The object is the function's again when
  the send returns (O7). Who may have written it while the sender slept? Not
  the sender. Not anyone else by a name of the object: it is a local that does
  not escape, so its one alias is the one the send made, `fuse_req::args`
  (O1). So a writer has a pointer that came from there: the reader that
  copies the request out (dev.c, dev_uring.c), the one that copies the
  reply in, which shortens the last reply's size (`copy_out_args`), the
  `end` callback, or anything else that is given `req->args`. In whatever unit
  it is, it stores by an lvalue of C, whose last pointer is that one or was
  made from it, and the rule looks at every store of every unit given
  (`OthersSlots`, `StoredByOthers`): what the pointer is not known to be other
  than the request's object (`LoneObject`) makes the slot it names unknown.
  Known to be another's is: a name of a function's own object; one in a struct
  that holds the object, as `&ra->args`, where the object followed is in none;
  a parameter that no call, in any unit, gives one that may be the request's,
  of a function whose address is not taken (`Exposed`). A pointer to an element
  is a reply's when every store to it is `&x.out_args[i]`, else of either
  array. What the rule cannot see a store of, a conversion to another type of
  pointer, a function with no body, an address of a field, an asm, a member of
  a union that may hold such a pointer (`UsesObjectUnion`), changes that field
  or all. So a slot that nothing names keeps the value it had at the
  send; the others are Top, as all were before. Today others name one group,
  the sizes of a reply. The object must be a `struct fuse_args` in no struct:
  for one that is held, `Pointee` would need the holder's type, and no row
  needs it; all its slots are Top. Two things are not of the rule: the
  post-funnel stage's own stores, of which the row's `compat=adjusted` says
  that it holds where no branch of the stage ran; and a send that does not
  wait, after which the object is unknown for good (`Finished`, `Apply`).
  Fixtures: `AfterASendThatWaitedTheObjectIsAsItWas`,
  `AStoreByOthersIsWhatMayHaveChanged`, `OtherObjectsAreUnknownAfterASend`.
- **O22, an object made by an allocator.** A local pointer whose every store
  is NULL or an allocation known to give zeroed memory (`kzalloc`, by its
  function's name) of exactly the size of what it points to is a root: each
  store starts an object of zeros, or leaves none. New memory has no other
  name, so what the pointer had before, or has in another turn of a loop, is
  another object. What the macros expand to is read, not their names: a
  statement expression is its last value, and a variable is what each store
  gives it (alloc_hooks of all three kernels, v7.3's kzalloc_obj) when it is
  loaded once for each object it is given: at one place, which the CFG runs at
  most once, or which is the value of the statement expression that declares
  the variable (`LoadedOnce`). A load in a loop would give the same object
  again, as it was left. What gives a pointer its object in its initialiser is
  applied as the CFG holds it, without its parentheses, or refused
  (`Checked`). A helper that returns one such pointer, or NULL, on each of its
  returns gives its caller an object with the shape it has there
  (`fuse_new_init`, `fuse_io_alloc`), and its own row for that object asks
  nothing more. `kfree` ends the path of the object: a use after it is the
  kernel's own fault. The pointer may be compared and tested; `container_of`
  from the object back to its own carrier is a name (O17); any other use is
  an escape, as the address of a local is.
  A send that does not wait is derived for such an object only if, once it is
  sent, no path of the function or of what it calls stores in the object or in
  a field beside it that counts an argument, and the function does not return
  it. Which field counts is settled at the send, as the shape remembers one
  field alone (`ApplySend`). The bytes beside it that count nothing are an
  argument's, of which a row says nothing, or the reply's: process_init_reply
  gives INIT's reply to another function. A first argument that is a local
  struct is not followed past such a send, so no size is counted by a field of
  it (O11, O20: `SendRows`). The `end` callback, which the transport calls with
  the request finished, is no store before the copy.
  (`IsHeapRoot`, `MadeBy`, `MadeIn`, `IsZeroed`, `AllocatesZeros`,
  `ObjectMade`, `MayUndo`. Fixtures, of `heap_test`:
  `AnObjectOfZeroedMemoryIsFollowed`,
  `APointerGivenAnObjectEachTurnIsFollowed`,
  `OtherSourcesOfAPointerAreNotFollowed`, `UsesOfThePointerThatKeepTheObject`,
  `AnObjectWhosePointerIsKeptEscapes`,
  `AStoreAfterASendThatDoesNotWaitRefusesIt`,
  `AnAllocationLoadedAgainIsNotANewObject`,
  `AnInitialiserIsAppliedInAnyForm`,
  `ALocalStructCountsOnlyForASendThatWaits`,
  `AMakerWhoseObjectEscapesRefusesItsCallers`.)

- **O17 again, a name given later** (2026-12-23). fuse_readahead of v6.12 and
  v6.18 declares `ap` before it has an object and stores `&ia->ap` in it each
  turn. A pointer each of whose stores is the address of one part of one object
  names it where every path to each load of it ran such a store after the
  object's own pointer was last given one: a must-analysis over the CFG
  (`NameAssigned`, `NamedAtEach`). A conditional whose other arm is NULL is its
  one arm (`ButNull`): `args = ra ? &ra->args : NULL`. On the edge on which the
  object's own pointer is tested NULL there is no object (`NullEdge`).
  Fixtures, of `heap_test`: `APointerGivenTheObjectsAddressLaterNamesIt`,
  `APointerThatMayBeGivenAnotherObjectNamesNone`.
- **O20 again, what a variable held.** fuse_do_ioctl stores one value in a local
  and in a field of the first argument, `inarg.in_size = in_size = ...`, and the
  local in the size, all again on each retry. O11 asked for a variable that
  never changes. A field holds a variable's value from the store of it to the
  next of either (`HeldAt`, `VariableStored`); the size is the field's when the
  field held the variable where the size was stored and no path from there to
  the send stores in the field (`HoldsSince`, which follows the paths from that
  store alone: what a shape has of it, it has from the last time it ran). A size
  taken beside the object, `args->in_args[1].size = inarg->size`, is that
  field's until a store may touch it (`SizeBeside`). Fixtures, of
  `lifetimes_test`: `ARequestSentAgainWithOtherSizesIsFollowed`,
  `ASizeThatIsNoLongerTheFieldsIsRefused`.
- **O10 again, a condition on a variable** that such a field holds is a
  condition on the field: the row of an IOCTL with no payload says
  `!(arg0.fuse_ioctl_in.in_size)`, and a consumer knows that the field is 0
  (`VariableTested`, `Resolved`). That it is not 0 is said only when the field
  holds each value of the variable: a size_t of 2^32 is 0 in 32 bits.
- **O21 again, an object in a struct** that waited. Its slots are as they were
  but for what others may have stored in them, by the same rule with one more
  way to the object: container_of, from the request's pointer, to the struct it
  is in (`RequestsObject`, `kInAStruct`). A pointer to that struct read from
  memory is never to it, as it did not escape. What is beside the object is
  unknown. Fixture: `AStoreByOthersInAStructIsWhatMayHaveChanged`.
- **O23, an object whose pointer is kept** (2026-12-23). Read-ahead of v7.3,
  write-back and the releases keep the pointer in memory, in a field or by a
  list entry, between the stores that make a request and the send. A function
  that takes one from there may have any object of that struct. So the engine
  computes, for each struct, the shapes an object of it may have *whenever a
  function takes its pointer from memory* (`kept_`), as the least fixpoint of
  what all functions of the units do (`SettleKept`):
  - It is asked only of a struct of which some object is made, all zero, and its
    pointer stored in what is no local (`FindKeepable`); an object of any other
    is refused where its pointer is stored, as before.
  - A store of the pointer, a return of it, or a call given the address of what
    is beside the object (`list_add_tail(&wpa->queue_entry, ...)`) *keeps* it,
    as an object of the pointer's struct, or of each struct around that place on
    the way to the object, which container_of may give back (`Keeping`,
    `RecordsDown`). From then on its shape is a kept one whenever another
    function may run: at each call that may reach a function with such a pointer
    (`TouchesKept`), when the function's own pointer is given another object,
    and at its end (`Found`, `Keep`). After such a call it may have any kept
    shape (`LetOthersRun`).
  - A local pointer that is only ever given objects from memory, new ones or
    NULL is a root, as O22's: it starts with every kept shape (`Made::kTaken`),
    and its function's stores are applied in order, so the shape a release
    leaves is whole. A pointer used where it is read, `data.ia`, runs its callee
    from every kept shape (`RunOnKept`). A followed pointer that is given the
    object of another is given it as from memory: that store keeps it
    (`SubjectGiven`).
  - Every other expression of every function whose type is a pointer to such a
    struct, or to the union one is in, is a *handle* (`HandlesOf`), but for what
    only passes one on: a parenthesis, a conditional, a statement expression, a
    conversion to the same type. What becomes of a handle is one of one closed
    list (`UseOfPointer`; `UseOfMember` for `p->...`): it is only looked at; it
    is copied as what it is, so that whoever loads the copy has a handle again;
    it gives a followed name a part; it is given to a function known by name,
    which is run from every kept shape; a field is loaded; what is beside the
    object is stored in, as O18 says, or its address taken; another member of
    the union is stored in. Whatever else, by its kind or its place, makes every
    slot of the struct's shapes unknown, there and nowhere else (`Saturate`),
    and with it the shapes of each struct it is in or holds: an object may be
    found by a pointer to either (`alike_`). So does an object from anywhere but
    zeroed memory, and the value of an element of a kept object, loaded: that is
    the address of what may be beside the object. So the list of what is
    followed need not be complete for the rows to be right.
  - The plan of a pointer has the uses of that pointer alone. So where a
    function stores in an object by one pointer, or beside it what counts a
    size, or sends it, every followed pointer of the function that may be to it
    is refused when the function stores or sends by that one too, or gives it to
    a function, or when its
    object is a caller's as well: given to the function and not freed on each
    path, or given back (`FindMixed`, `Acts`, `Leaves`). By their types two
    pointers may be to one object when one's struct is in the other's on the way
    to it. What counts a size is in a struct that some function sends
    (`FindSent`).
  - A completion that does not free its object is run from the objects of every
    request found that names it, as the request leaves them, and what it does is
    a kept shape like any other's (`NoteCompleted`, `Complete`). A function that
    is given such an object and is called by a pointer in any other way may be
    given any: refused, unless it only sends, which has a refusal row of its
    own. Of one that frees the object on every path nothing is kept, and an
    object whose request has such a completion is found by others as it was: if
    that request was queued, a second one of the object frees it twice, the
    kernel's own fault, and if it was not, no reply changed it (`Found`).
  - An object of a kept struct is looked for where a pointer to that struct or
    to the union it is in leads. One in an array, in a struct that is no kept
    one itself, or in a variable that is no function's own makes the struct's
    shapes unknown (`RefuseUnrecognised`). So does one that container_of finds
    from a request's `args`, in the function that has it or in one it gives it
    to, but for a completion's own: that object may be one that was never kept
    (`RefuseRequests`).
  - Another member of a union the struct is in (`union fuse_file_args`) lies
    over the object: a store there, or its address, leaves the slots in its
    bytes unknown (`StoreOverlaid`), and memset of the whole to zero, by the
    pointer the object was reached by, clears them (`AddClears`).
  - The send of a kept object that is not waited for has a row only when its
    completion, `end`, frees it on every path (`FindFreeing`, `SendRows`): else
    others may take it from memory and store in it while the request has it.
  - **O24, what a send returned** (2026-12-24). A second send of an object that
    a request may still have is refused, always. fuse_send_writepage's, after
    -ENOMEM, is not one: the members return that constant only where they have
    sent nothing, and other constants after they have. So a shape holds the
    constant the last call given the object returned, and the variable that has
    it (`kResult`, `NoteResult`), and does not take the edge of a test it fails
    (`Taking`). Of a call that waited nothing is known: that is the reply's.

  *What was never filled.* The object of RELEASE is in the memory OPEN's reply
  was put in, and fuse_file_put sends it when the last reference goes: that
  fuse_prepare_release came first is the kernel's counting, no fact of a store,
  and it is not assumed. So the site has, beside the rows of RELEASE and
  RELEASEDIR, a row `opcode=0[never stored]` of the object as it was made and
  one `opcode=any[fuse_open_out.open_flags]`, of it with that reply in it, which
  says no more than that. They name no op and are counted among the rows that
  name none. Whoever uses the table shows what it does with one: dcfs answers
  opcode 0, and each value its own replies to OPEN have in that field, with
  ENOSYS (`AnObjectSentUnfilledIsNoOpDcfsServes`).

  Fixtures, of `kept_test`: `AnObjectAFieldKeepsIsFollowed`,
  `AnObjectTakenOffAListIsTheOnePutOnIt`,
  `AnObjectOnAnothersListIsSentByItsCompletion` (v6.12's tree and lists),
  `AnObjectSentByWhoeverDropsItLastIsFollowed`,
  `WhatOneFunctionStoresInAKeptObjectAnotherSends`,
  `AKeptObjectOthersMayStoreInUnseenIsRefused`,
  `AnotherNameOfTheObjectSentIsRefused`,
  `AnotherNameWhereTheObjectIsOnlyPassedOnIsRefused`,
  `APointerOverTheCountingFieldCounts`,
  `WhatACompletionKeepsOthersFind`, `AnObjectFoundFromItsRequestIsRefused`,
  `OthersMayStoreInAnObjectWhoseSendFailed`,
  `AKeptObjectItsCompletionLeavesIsNotSentInTheBackground`,
  `AKeptStructInWhatIsNotRecognisedIsRefused`,
  `ASizeReadBesideTheObjectIsItsFieldsUntilAStore`,
  `AUnionsOtherMemberIsBytesOfTheObject`,
  `WhatIsDoneByAPointerToAPartIsDoneToTheWhole`,
  `APointerGivenOneOfTwoObjectsMayBeToEither`,
  `AValueLoadedFromAKeptObjectIsAPointerBesideIt`,
  `AUnionsBytesOverAFieldNobodyKnowsAreAnyFields`.

Which ops each gives, on all three kernels but where it says: O16 to O19
READLINK, READDIR, READDIRPLUS, READ (the one folio) and WRITE (through the
cache); O20 fuse_priv_ioctl's IOCTL; O21 COPY_FILE_RANGE and
COPY_FILE_RANGE_64 (6.18 and 7.3; 6.12 has no fallback); O22 INIT, and READ
and WRITE by direct I/O. The rows that name no opcode are then 29 / 31 / 38.
`fuse_direct_io` gives rows no request has, as WRITE with `out_pages:1`: it
tests `write` in fuse_get_user_pages and again before the send, and the
engine does not relate the two.

O17's second half gives READ ahead on 6.12 and 6.18; O20's, O10's and O21's the
IOCTL of fuse_do_ioctl; O23 READ ahead on 7.3, WRITE back, RELEASE and
RELEASEDIR. The table then has a derived row for every op dcfs serves and no
refusal names one.

### The copy to the daemon

The rows start at the store of a request's `args`, because what is sent is only
there: the copy, in `fuse_dev_do_read`, has the request off a queue. So a
request that got to the daemon another way would be missed at that end. The
other end is read by itself (`CopyRows`, copies.cc, 2026-12-24): every place
where fs/fuse copies bytes to user memory is a row, with what they are, and one
that is in no class refuses.

- *Which way.* Every copy goes by a `struct fuse_copy_state`, whose `write` says
  the way. The store of it is followed to a constant, through the function that
  sets the state up; it goes down the calls that are given the state, and a
  function called by a pointer has both. What is not shown to be in is out.
- *What.* The bytes are followed back to who chose them. A queued request's
  header and arguments name the list the request is taken from, and the function
  that puts it there: the two ends meet in the row. The other classes are a
  request built by hand (`HandBuiltWire`), the pages a splice hands on after
  the copies filled them, and the ring of 6.18 and 7.3, not modelled. To follow
  the ring, dcfs would have to take its requests there: the same `req->args` by
  `fuse_uring_copy_to_ring`, the header as a second buffer, and payloads that
  are registered pages, in no copy at all.
- *Whose memory.* The daemon's operations are those of the misc device "fuse".
  Memory that no function they reach has, a call by a pointer being any function
  of that type whose address is taken, is a caller's own; a ring's entry is the
  daemon's wherever it is. A user pointer that such a function finds in memory
  is refused.
- *What the kernel's own functions do* with user memory is not derived, but of
  those that only read a field. The rest a person read, with dev.c's functions
  that use a state's pages, and the reading is data that is checked
  (`user_memory_read.txt`, `ReadIn`): what each does, all the functions read for
  it, and for each kernel the digest of their text. A changed body, or a
  function that is not there, fails the rows with the line to write once it is
  read. The first run asked for sixteen: the guests' kernels are stable
  releases, and what had been read were the tags they start from.

How much is copied is not in the rows: the functions that say it, from
`fuse_dev_do_read` down, are on the read list for their text alone. A state that
is cleared goes in only by `memset(X, 0, sizeof)`; whatever else has its address
may make it go out.

Open, for a kernel to come, as none of the three has any (F3090): requests given
by another file than /dev/fuse's own, behind an `anon_inode_getfd` or a changed
`f_op`; a mapping; an iov_iter or an iovec kept in memory and written where no
operation reaches; a user address kept as an integer; pages taken by a number
(`pin_user_pages_fast`). Left out: what goes to a `seq_file`
(`fuse_dev_show_fdinfo` in 6.18 and 7.3, `fuse_show_options` in all three),
which carries no request and is not read by /dev/fuse. A digest covers the
functions its line names and no others, a macro only where the line names it,
no config and no assembly.

Taken for granted: what an `ops` pointer of a pipe's buffer calls is one of the
kernel's own, those read with it; and that a function which takes a `void *` and
is given an iov_iter or the like (`kfree`) does not know it for one. Assembly
but `get_user`'s, a store by a user pointer and a conversion of one are refused
where the memory may be the daemon's.

### The rules of a reply

What the kernel holds the daemon's answers to is read from its source too
(`ReplyRows`, replies.cc, 2026-12-24): a daemon that breaks a rule is told
`-EINVAL` or `-ENOENT`, has the program told `-EIO`, or loses the inode. The
first rows paid at once with two rules from a stable release later than the rc
that was read by hand: in 7.3.9 LISTXATTR may give no name over 255 bytes
(`fuse_verify_xattr_list`), and a name that READDIRPLUS lists with a NUL in it
is not kept (`fuse_direntplus_link`).

- *What the daemon wrote* is a field of a struct that the uapi header has it
  write, wherever that struct lies, and what is made of one: locals, parameters
  and results that are given such a value, and, in dev.c, how long what it
  writes is. The header's names say who writes a struct (`_in`, `_out`); the
  others are listed (`kRecords`), and one that is not fails the rows.
- *A rule* is a condition on such a value whose two sides come to different
  ends. An end is what every path from there returns, by the function's own CFG
  with its constants, so that `err = -EIO; goto out;` is `returns -EIO`; and
  whether the inode is made bad. It is what the function returns, and not what
  anybody gets: `fuse_direntplus_link` returns `-EIO` for that NUL, and its
  caller forgets the node and lists the name all the same.
- *The other conditions* have a line each in reply_conditions.txt, so that the
  diff of a new kernel shows which is new. They are of these kinds:
  `fuse_dentry_settime` asks whether an entry is valid for no time at all;
  `fuse_change_attributes_i` whether the size is another than the inode's;
  `fuse_direct_io` whether a read came out short.
- *The rules a person read* are in reply_rules_read.txt, each with the functions
  it was read in and the digest of their text for each kernel, as
  user_memory_read.txt has (`ReadIn`): a changed function asks to be read again.
  They are those that the code above cannot see: an OPEN's flags and its backing
  id, which the kernel keeps in the inode and asks about later (iomode.c, the
  ones that matter most to dcfs), and which has the kernel open the backing file
  once more for each open; INIT's, whose function returns nothing and marks a
  field; and those of a helper outside fs/fuse.

Each rule of a reply dcfs sends has an answer in reply_answers.txt: a proof over
the encoder, a test, a flag not granted, an op not served, or, where dcfs's
types and tests hold nothing, where the value comes from, in a person's words.
`reply_answers_test` is red for a rule without one and for an answer without a
rule, so a new kernel's rule asks what dcfs does about it; and a condition that
comes to another end, or a rule whose words change, asks again, since both are
in its line. Which rules are about a reply dcfs sends is derived: a row's `for=`
is the ops of the requests its function makes, or those of its nearest callers
(`Askers`). The first proof is of the header of an answer to a request
(`reply_header`, tools/parser_proof): for every int that may be said to be an
errno, no kernel's `fuse_dev_do_write` refuses it, by the kernel's own
conditions, taken from the rows.

Not followed, each with its fixture (`TheLimitsOfWhatIsFollowed`), so that a
rule of these kinds is found by reading alone:

- a value the kernel keeps in a struct of its own and asks about later, or
  stores through a pointer;
- a helper outside fs/fuse that refuses (`vfs_setpos`), and what is found by a
  value, as an inode by its node id;
- a clamp, which is a condition with no rule at most (`max_pages`), and a mask,
  which is nothing at all (`attr->mode & 07777`): what the daemon said is
  changed, and nobody is told;
- an integer that is in no struct of the header, as the argument of
  `FUSE_DEV_IOC_BACKING_CLOSE`;
- what a function does with an error the daemon answered, but the range the
  header's must be in, as near every `if (err)` would be a row; and how long the
  last argument of an answer came out.

### What "complete" means

Every path of the CFG from the function's entry gives a shape at each send
it reaches, whether or not it can run: conditions are not decided, only
recorded. So a row may be infeasible (its guard says when it would hold),
and none that a path gives is dropped. Where the analysis cannot derive a
shape it says so in a row; it never drops one. Beyond 32 shapes at one
point the rows of the sends after it are refusals. Objects it does not
follow (one kept in memory between its fill and its send, as read-ahead's)
are refused at their sends by O3, not derived.

A send site is derived whole or not at all (`WholeSites`, after the third
reader found GETXATTR's size==0 arm in table.txt and its other arm only in
refusals.txt): when any shape of a site is refused, each of its derived
shapes is written as a refusal, "site not wholly derived", with its
fields; `NoSiteIsInBothFiles` in table_check_test checks it on the
checked-in files, `ASiteWithOneRefusedShapeIsRefusedWhole` in the engine.
What an opcode's rows promise is a row of the table per kernel
(`IncompleteRow`): the opcodes some refusal or hand-built request names,
and C, the number of refusals and hand-built requests that name no
opcode. An opcode's derived rows are the complete set of its shapes only
if it is not listed and C is 0; C is above 0 on every pinned kernel
(escapes, functions refused whole, objects not followed), so today no
opcode's rows may be called complete, only each row sound.

The table also has one row per opcode the kernel declares (`OpRows`,
opcodes.cc): the enumerators of `enum fuse_opcode` from the AST of that
kernel's own include/uapi/linux/fuse.h, each with its counts of derived,
refused and hand-built rows and a status computed from the counts alone.
What these rows promise: every opcode the header declares is a line of the
table, so a kernel upgrade that adds one adds a line, whether or not any
row names it (the case of a new op sent through an existing shared helper,
whose send is refused as "`opcode` is a parameter" and names no op); a row
that names a value the enum does not declare fails generation; the status
and the counts cannot disagree with the rows, being computed from them.
What they do not promise: `no row names it` says no derived, refused
or hand-built row names the op, not that the kernel never sends it, for a
row that names no opcode (C) may send any, and a source of fs/fuse the
config does not build has no row (RELEASE and RELEASEDIR are such ops on
all three kernels, and the kernel sends them). No status says an op's
rows are complete: that needs C to be 0 as well. An opcode the header never
declares is not seen at all: a send of a value the enum lacks fails
generation only if a row names it. A literal sent by an untyped copy is a row
of the copy ("The copy to the daemon", below), not of an op. An op's
meaning (the argument shapes, what the daemon must answer) is not in this
row; it is only a name and a number the header gives. Two enumerators of one
value both get a row and say so; CUSE_INIT (4096) and the two reserved
byte-swapped INIT values (up to 436207616) are kept as declared, and their
status is computed like any other's.
`IncompleteRow` is not redundant: its opcode list equals the ops whose
refused and hand-built counts are not both 0, but it also carries C, which
no op row can. Both read an `op=` with one parser (`OpFieldOf`, the first
` | op=` outside backticks, since a refusal quotes C source before its
field), and a field that is not a number fails generation.

A new op must stand out. Every row of a block starts with its kernel's
version, so in an upgrade the whole block changes and one new op is a line
among a hundred. So each kernel has one more row, its `ops compared with`
row (`OpCompareRows`, op_compare.cc), listing the ops added, removed and
renamed against the kernel before it in version order, `none` when there are
none; and `table_regen` prints, against the file it replaces (`Rebuild`,
which makes the new file and the report together so a test sees the report
go missing), what changed (`OpChanges`): the newest kernel of the new table
against the newest of the old, and every kernel of the new table that the
old lacks against the old kernel of its major.minor, else the nearest older
one, else the oldest, naming the old kernels dropped. The newest-to-newest
line alone would say `none` when a middle or the oldest pinned kernel is
replaced by a point release that gains a backported op (6.12.122 to 6.12.130
gaining op 53). Labels order as dotted numbers, then any other label after
them all, so that the order is total.

The requests the kernel builds by hand, outside `struct fuse_args` (dev.c's
`fuse_read_interrupt`, `fuse_read_single_forget`, `fuse_read_batch_forget`), are
found structurally (`HandBuiltRows`, survey.cc), and what each is on the wire is
read from its function (`HandBuiltWire`, hand_built.cc, 2026-12-23) by a closed
grammar (2026-12-24): each statement, in order, is one of a few forms, and each
expression in it one of theirs. First come the declarations and stores that give
each variable its value, once, and `if (VALUE) return -ERROR;`; then the copies:
the header, whole and zero but for what it was given; one struct, the same, if
that copy did not fail; and in BATCH_FORGET one struct for each link of a list,
in a loop of one form; then the return of the first error or of what the
header's `len` says, which must be what was copied, and is what read(2) gives
the daemon. A function called for what it does to something else is one of a
list (`kElsewhere`), and is given neither the state, nor the list, nor the
address of a variable of the function's own. What is left over, whatever it is,
gives the row `not modelled`, with it. As first written it looked for the forms
it knew and stepped over what touched none of the structs; the coverage work
found some twenty changes of the three functions that were derived and should
not have been, a goto among them. None is in v6.12, v6.18 or v7.3-rc7, and no
row changed.
Fixtures, of `hand_built_test`: `TheKernelsThreeAreDerived` and the
near misses of `ANearMissIsNotDerived`. The table says what an INTERRUPT is, not
when one comes: that none is read for a request already answered is dev.c's
(`fuse_request_end` takes it off the queue under the queue's lock) and dcfs's,
whose one thread both reads and replies, and a guest pins it
(test/qemu/guest/kernel_facts_fuse_interrupt_test.cc,
`AfterTheReplyNoInterruptIsReadable`).

A function whose copies are not derived, or that makes none, is found so: every
declaration that stores a `struct fuse_in_header`'s
`opcode`, by an assignment or an initialiser, other than from a
`struct fuse_args`'s opcode (`fuse_args_to_req`, the funnel's own header),
is a
`not modelled: hand-built request` row of the table with the opcode it
stores; any other use of the opcode but a load or an operand of `sizeof`
(an increment, its address taken, an asm's output) is such a row with the
opcode not derived, and stays in the table (the fourth reader's findings 2
and 3, the fifth's 4). An initialiser is read as Sema lays its
semantic list out, one element per named field (an unnamed bit-field has
none), which the coverage work found the analysis and the survey had
indexed by field instead. That every opcode a header holds was stored so,
or copied from another header, is the argument; a header's bytes written
by an untyped
copy from elsewhere are not seen (as item 13 below).

### Ways this could still lose a path

What could still make a wrong row, or hide a send, with nothing said. The
list is meant to be complete: a way that is not on it is a defect.

1. A unit not given (O6): a send from it is never seen, and an address
   taken there is not counted by `AddressTakenRows`. A unit is given if the
   compile log names it, for the one `.config` and the one architecture
   (x86-64) the tree was prepared with; a source the config leaves out is
   listed by name (`excluded_*.txt`) and has no row.
2. A wrong stage name: a function named in `stages` is not analysed, and
   its stores are lost unless the transport stage applies it. A name no unit
   defines fails the run; the name of another function than the stage would
   not.
3. Two units defining one external symbol: the first is used
   (`definitions_`), as no linked kernel could have both. A `gnu_inline`
   `extern inline` body is assumed to do what the function's other
   definition does; a weak function is not listed, wherever a declaration
   says it. What gives a symbol another body outside C is not seen: a linker
   script or option (`--wrap`, `--defsym`), an alias objtool or a post-link
   step makes, and code patched at run time (alternatives, static calls,
   ftrace, livepatch, a BPF program that changes a return value).
4. The untracked list (`kUntracked`) is reviewed, not derived: a field
   there that did change a request's shape would be lost. That none does
   (user_pages and zero_copy saying how pages are copied, not how many
   bytes) was not checked against the kernel for this section.
5. Another thread storing into the object before the send: the analysis
   is sequential. The kernel fills and sends a local object on one
   thread. So for the struct the first argument is (O11), which the
   transport only copies: its address is a `const void *` there.
6. Undefined behaviour of the kernel's own: a noreturn callee that returns
   or `__builtin_unreachable()` reached (Clang's CFG ends the path there), a
   function declared `const`, `pure` or the like whose body is not, a store
   past the end of another object that lands in the request's or the
   object's bytes, two unsequenced stores to one field.
7. Clang itself: its CFG for the edges of the code it holds, its constant
   evaluator for every number of a row (`Int`), its layout, and the tables of
   kinds ("Every kind is listed"): a line whose reason is wrong, or that
   Clang gives a new meaning under its old name (a listed attribute with a
   new effect, a new form of a listed statement), is believed. So is that
   the Clang that analyses, of the version pinned here, reads the source as
   the compiler that builds the kernel does: macros that ask the compiler
   for its version or its features are expanded for this one. The kernel
   may also be built by GCC, whose reading of the same source is assumed
   the same. Two differences are known. An attribute Clang does not know
   fails the run (`ParseUnit`), unless a pragma of the source hides the
   warning; one it knows and ignores where it stands says nothing, as
   `__attribute__((weak))` on a declaration after the body, which GCC obeys
   and Clang drops. And the order of evaluation C leaves open is refused for
   the object (step 5), but is Clang's for everything else a row rests on.
8. Names: the strlen+1 form matches the callee whose symbol is `strlen`
   (the kernel's may be a fortified inline), and O11's memset the one Clang
   takes for its builtin; `kfree` is known by its symbol to end what it is
   given, and `kzalloc_noprof`, `_kzalloc_noprof` in v7.3, to give zeroed
   memory of its first argument's size or NULL, and new (O22; the flags must
   be a constant without `___GFP_SKIP_ZERO_BIT`, where the unit has one), with
   `size_mul`, which multiplies two sizes; the post-funnel stages and the
   funnel members that wait for the reply are named in `SliceOptions`
   (one no unit defines fails the run), and the records `fuse_args`,
   `fuse_req`, `fuse_conn` and `qstr` are matched by their tag, and
   `fuse_req`'s `args` by its name.
9. A string's bytes changed between its strlen and the request's copy
   (O9): the analysis checks that the size and the value name the same
   path from an unchanged variable, and that the function itself stores
   no field of that path, through any object, nor the bytes through the
   path itself (checked, step 4). It does not check that no callee, no
   alias of the path's objects (a copy of the pointer, `char *p = b->s`)
   and no other thread changes those fields or bytes. For a dentry's
   name the VFS's locking is relied on: dir.c's `entry->d_name` is read
   with the parent directory locked by the caller (not checked here, an
   assumption).
10. A `struct qstr` whose `name` is not NUL-terminated at `len` (O9): a
    dentry's name is (fs/dcache.c `__d_alloc`: `dname[name->len] = 0`);
    any other qstr is an assumption.
11. The request's alias after a send (O7): now a checked rule. A local
    root's send is derived only when a funnel member named as waiting
    for the reply made it; a send through the background or
    notify-reply funnel is refused. What remains assumed is the name:
    that the named member (`__fuse_simple_request` at v6.12 and v6.18,
    `fuse_chan_send` at v7.3) does not return while the request it sent
    may still read the object, which is read from dev.c's
    `__fuse_request_send` and `request_wait_answer` by a person, not
    derived. The third reader checked it against v7.3: the waiter
    returns before `FR_FINISHED` only when `fuse_remove_pending_req` (or
    `fuse_uring_remove_pending_req`) finds the request still
    `FR_PENDING` under the queue's lock and takes it off the queue, so no
    reader has it or can take it; otherwise it waits in
    `wait_for_finish` for `FR_FINISHED`. On /dev/fuse a noreply request
    is ended in `fuse_dev_do_read` right after the read copies its
    arguments (the `!test_bit(FR_ISREPLY, ...)` branch), and the waiter
    waits for that end. Not verified: the io_uring abort path's copy of
    the arguments against the caller's stack (whether an aborted ring
    entry can still be copying when the waiter returns).
12. A guard's field changed between the test and the send (O10): a
    resolved atom names the field of the connection when the condition
    is evaluated. The function's own stores to that field, or to a field
    of the chain (`fm->fc`), through any object, make the literal opaque
    (checked). A callee, an alias, or another thread changing it is
    assumed not to happen; a `fuse_conn` field the kernel changes
    concurrently (at INIT) would make the guard stale.
13. A request punned through `void *` (or another untyped copy) whose
    args are written: following that needs points-to; the conversions
    O3 sees (a request's address to another pointer type or an integer)
    are rows, but a `void *` made elsewhere and written is not, nor is one
    made of the address of another field of the request. Nor is a pun one
    pointer further off: a union, or a conversion, of pointers to records
    that in their turn point to a request (`MayPointTo` follows a record's
    fields to no further pointer). The same holds of what others store in the
    object of a request that waits (O21): the address of a variable that holds
    a pointer to it, converted, is not seen, nor is a store by a pointer read
    from memory as a pointer of another type.
14. Assembly. In a function, one given the object, a request or a pointer to
    either is an escape or a row; one that reaches them with no operand (by
    a symbol, a register it does not name, the frame) is not seen. Outside
    every function it is a row in a file of fs/fuse, but for the entry of
    `EXPORT_SYMBOL` (`ExportsASymbol`); in any other file, a header of the
    kernel included, and in a `.S` file, it is assumed neither to send nor
    to define a function fs/fuse calls.
15. Who takes a kept object from memory while a request has it stores nothing
    there that reaches the wire: not in the object, and not in a field that
    counts an argument of it (O23). It would race with the reader that copies
    the request out, under no lock of theirs (dev.c, `fuse_dev_do_read`), a
    fault as in 6; a store by the function that sent it is checked (O22), and
    one whose completion does not free it is refused. They are taken: on 6.12
    `fuse_writepage_add` and `fuse_insert_writeback` find write-back's in a tree
    under `fi->lock`, and store in `next`, a pointer beside the object.
16. By hand (`HandBuiltWire`): that `fuse_copy_one` copies as many bytes as it
    is told, from where it is told, and is 0 when it did; and that the list a
    call gives has as many links as that call says in its `&count`
    (`fuse_dequeue_forget`), read from dev.c of v6.12, v6.18 and v7.3-rc7 by a
    person. A reply to one is no request's: `fuse_dev_do_write` finds none by
    its unique, or, of an INTERRUPT's, the one that was interrupted.
17. A store through another member of a union (O23) stays within that member:
    the transport puts no more in OPEN's reply than the size its row says, 16
    bytes.
18. Kept objects are shared between threads, and the engine has others run in a
    call that may reach a function with such a pointer, or a call by a pointer
    (`LetOthersRun`), and nowhere else. So it is assumed that no other thread
    stores in an object between two such calls: that who fills or sends one
    holds what keeps others off it, a lock (`fi->lock`), or its being on no list
    and in no struct others see. That releasing a lock lets others in is not
    modelled: `spin_unlock` has no body that reaches fs/fuse. The one place of
    the three kernels where that matters is fuse_send_writepage's, which
    releases `fi->lock` before it sends again after -ENOMEM: by then the object
    is off `fi->queued_writes`, and on 6.12, where it is in the tree still, what
    others do to it is item 15's. RELEASE's object is under no lock:
    fuse_prepare_release fills `ff->args` after it has released `fi->lock` and
    `fc->lock`, and what keeps others off is the file's reference count: only
    the open, the one release and the last fuse_file_put touch it, one after the
    other.
19. It is assumed that a function with no body in the units given, called while
    an object is kept, does not call back into them to store in that one. The
    list and the locks of the kernel's headers have bodies and are looked at.

The second reader's inherent list, as stated assumptions, each above:
other threads (5); callees or aliases of objects that are not subjects
changing a string's bytes, a path's fields or a guard's field (9, 12);
trusting Clang's CFG for its edges (7); identities by name, `strlen`,
the stages, the waiting funnel members and the record tags (8, 11); a
qstr's name NUL-terminated at its len (10); the untracked-field list
(4); undefined behaviour (6); punning a request through `void *` (13).
A later reader's are the config, the linker and patched code (1, 3),
the compiler that builds the kernel (7) and assembly (14).

### The first run on the pinned kernels (2026-12-22)

The engine ran on every translation unit of fs/fuse of linux 6.12.122,
6.18.68 and 7.3.9, from trees configured with the guests' own `.config`
(`linux_prepared_tree_run`, `make fs/fuse/`); `SplitUnits` fails by name on a
`.c` file that is neither compiled nor listed in `excluded_*.txt` as "not
built in this config" (cuse.c, dax.c, virtio_fs.c; and 6.18.68's notify.c, a
file its Makefile does not build). The output is `tools/fuse_extract/table.txt`
(the derived rows, the consumers of a request's arguments, the compat
minors: one block for each kernel, the rows being sorted) and
`refusals.txt` (every "not derived" row), both compared byte for byte by
`table_check_test`; `bazel run //tools/fuse_extract:table_regen` rewrites
them. `observed_check_test` sets each derived opcode's rows against
`fusewire/testonly/observed_shapes.txt` (15 observed keys on each kernel at the
first run; after the third reader's fixes 12 / 11 / 11 keys of 17 / 16 / 16
opcodes, nothing skipped, all explained; with one derived row changed by
hand it fails naming the key).

Two engine faults the kernels found, each fixed with a fixture: a
`static_assert` in a function body has a string literal with no type, which
the census asked the type of (a null `QualType` assertion); and a function
named in a `typeof` (include/linux/bitops.h's `__check_bitop_pr`) has a type
node, not a statement, for its parent (a null `Stmt` dereference). No row of
the table was found wrong against the source; the derived rows were read
against the kernel's structs for sizes (STATX 24/288, SETATTR 88/104,
COPY_FILE_RANGE 56/8 and the rest).

Counts (6.12.122 / 6.18.68 / 7.3.9): units analysed 11 / 15 / 19; send
sites with a row 46 / 47 / 47 (and four sends of create_new_entry, which are
reached only through the wholesale refusals of mkdir, mknod, symlink and
link). After the third reader's fixes (below): sites with a derived row 18 /
17 / 17, one shape each, 17 / 16 / 16 opcodes: UNLINK RMDIR STATFS
REMOVEXATTR FLUSH FORGET ACCESS BMAP DESTROY GETATTR POLL FALLOCATE LSEEK
SETATTR SYNCFS STATX, and COPY_FILE_RANGE on 6.12 only (it has no fallback
send there). "Not derived" rows: 53 / 58 / 58, at 28 / 30 / 30 refused sites;
the incomplete opcodes per kernel are LOOKUP FORGET SETXATTR GETXATTR
LISTXATTR INTERRUPT IOCTL BATCH_FORGET, and COPY_FILE_RANGE and
COPY_FILE_RANGE_64 from 6.18, with 45 / 47 / 47 rows naming no opcode. By
reason (the functions are in refusals.txt; before the third reader the
totals were 51 / 54 / 54 and the derived sites 20 on each):

| class | 6.12 | 6.18 | 7.3 | verdict |
|---|---|---|---|---|
| the noise sources of the last worker: value "used" by the narrow rule (a); cleanup, variably modified, returns_twice, goto refusals (c); local roots sent to the background or notify-reply funnels (d) | 0 | 0 | 0 | none occur in fs/fuse |
| (b) a request's address converted (the funnels' own bodies: `fuse_chan_send*`, `__fuse_simple_request`..., and `fuse_request_free`) | 4 | 4 | 4 | correct by design (the funnel is the one place that holds the request); a rule for harmless conversions is not worth 4 rows |
| (e1) the address of a callback taken (`args->end` callbacks, 6; `fuse_simple_background`, whose `EXPORT_SYMBOL_GPL` takes it) | 7 | 7 | 7 | correct by design until heap objects are followed |
| a non-root object handed to a function whose effect is not derived (`fuse_release_end`, `fuse_copy_out_args`, ...) | 7 | 8 | 8 | correct by design; goes with the heap objects |
| (e2) a root that is a member of a local struct (`ap.args`: ioctl, readpage, readlink) | 3 | 3 | 3 | later slice: a root that is a field path of a local aggregate |
| (e3) a send of `&ia->ap.args` or `&ap->args` (heap: READ, WRITE, READDIR, INIT, RELEASE...) | 8 | 9 | 9 | later slice: heap objects, with fuse_read_args_fill and the like summarised per parameter |
| (e4) a pointer local assigned from the object (`args = &ra->args`) | 5 | 5 | 5 | later slice: the alias rule of the second worker's list |
| (e5) the object escapes in `get_create_ext`: `ARRAY_SIZE(args->in_args)` takes the address of an element and the array in an operand of sizeof and typeof (CREATE, MKDIR, MKNOD, SYMLINK, LINK, TMPFILE) | 6 | 6 | 6 | removable by a small sound rule: a use in an operand of `sizeof`, `typeof` or `__builtin_types_compatible_p` that is not variably modified is not evaluated, so it is neither an alias nor a store (hypothesis from the row text, not built) |
| (e6) an opcode that is a parameter (`fuse_send_open`, `fuse_fsync_common`, `fuse_rename_common`) | 3 | 3 | 3 | later slice: a row for each caller (the parameter replaced by the caller's constant) |
| (e7) a callee's value of its parameter: `fuse_lk_fill`'s opcode (GETLK, SETLK, SETLKW); in 6.12 also `fuse_lookup_init`'s `name->len + 1` (LOOKUP) | 4 | 2 | 2 | small rule: `Compose` replaces a callee's `Eq`/`Strlen1` of a parameter by the caller's argument when that is an unchanged variable's path or a constant |
| (e8) a size that is not an unchanged variable: LOOKUP's `name->len + 1` (6.18 and 7.3, through fuse_lookup_init), IOCTL's `inarg.in_size` | 1 | 3 | 3 | the first with the row above; IOCTL's size is the counted payload (`rest == fuse_ioctl_in.in_size`), correct by design |
| O7: COPY_FILE_RANGE's fallback send after a send | 0 | 1 | 1 | correct by design until a points-to argument |
| (F4) a `size_t size` parameter stored in a 32-bit size: xattr.c's `fuse_getxattr` and `fuse_listxattr` (the reply's size when `size` is not 0) and `fuse_setxattr` (the value's size) | 3 | 3 | 3 | correct by design: the field holds `size` modulo 2^32; the VFS's bound on an xattr's size (`XATTR_SIZE_MAX`) is not in the function. A later rule could take a dominating `size > N` test as a range |
| site not wholly derived: the derivable shapes of a refused site (`fuse_getxattr#1` and `fuse_listxattr#1`'s size==0 reply of 8; on 6.18 and 7.3 `__fuse_copy_file_range#1`'s two first sends) | 2 | 4 | 4 | correct by design: a site is derived whole or not at all; they return with the F4 range rule and the O7 points-to argument |

After the second reader's fixes (2026-12-22) the table changed only by F4
(the row above: GETXATTR and LISTXATTR lose the shape with `eq[size]`,
SETXATTR both its shapes) and F6: every guard on a `fuse_conn.no_*` flag
(and `sync_fs`) became `opaque`, as each of those functions stores the
flag itself after the send (`fm->fc->no_flush = 1` on `-ENOSYS`,
file.c `fuse_flush`; likewise `fuse_access`, `__fuse_copy_file_range`,
`fuse_file_fallocate`, `fuse_file_poll`, `fuse_lseek`, `fuse_sync_fs`,
`fuse_getxattr`, `fuse_listxattr`, `fuse_removexattr`); the rule is
flow-insensitive, so a store after the send counts. No row changed by
F1, F2, F3, F7, the duplicate-statement rule or the synchronous rule.

After the third reader's fixes (2026-12-22) the table changed by A alone,
plus the new rows: GETXATTR and LISTXATTR (all three kernels) and
COPY_FILE_RANGE with COPY_FILE_RANGE_64 (6.18 and 7.3) moved wholly to
refusals.txt as "site not wholly derived"; each kernel gained three
`not modelled: hand-built request` rows (dev.c's `fuse_read_interrupt`
INTERRUPT, `fuse_read_single_forget` FORGET, `fuse_read_batch_forget`
BATCH_FORGET; virtio_fs.c, built in none of these configs, has a FORGET
of its own) and its
`incomplete opcodes` row. No row changed by B (a qstr's `len` stored), C
(bytes stored through a cast) or E (the compat stage's stores are all
inside its `minor < N` branches on every kernel, so its row stands).

After the fourth reader's findings and the coverage work (2026-12-22),
regeneration changed no row on any kernel (table_regen c2e2b74a): the
compat stage's store now defaults to any use of the object that is not a
read (finding 1), a header's opcode changed by `++`, `--` or through its
address is a hand-built row (finding 2) that stays in the table (finding
3), and initialisers are read by named field (the bit-field finding);
none of these occurs in the three kernels' fs/fuse. analysis.cc and
survey.cc are measured by `bazel coverage` (their Clang targets build
for it, uninstrumented), and every line and branch the extractor's
range adds is covered or deleted with the argument that no input
reaches it (the branch's commits).

A fifth reader (2026-12-22) traced that work by hand. Its findings are
fixed, each with a fixture that failed first: a variable of 128 bits or
more was taken to fit a 32-bit size (`Preserves`); a compat stage's call
that returns the object it was given was a read (`Renames`); a union with
no braces of its own, and a header's opcode in an asm's output, gave no
row. The branches the coverage work deleted were then read against one
rule: a deletion stands only if no C input Clang accepts can reach the
branch, by the language or by Clang's construction, not because today's
fs/fuse does not. Those that failed it refuse again (`Facts::once`,
`IsSubject`, `Carried`, `CallUse`), and `KernelRows` fails on a unit of
C++, Objective-C or C with blocks, where the arguments from C do not hold.
A kind of value, of action or of operator that is added does not compile
until it is placed (`FormOf`, `HasArm`, `AddendOf`: switches with no
default in `consteval` functions, which the coverage build does not map).

The tables of kinds (2026-12-22, "Every kind is listed") cost no derived row
on any kernel: regeneration added 2 / 2 / 7 refusals that name no opcode, one
of them in fs/fuse (7.3's `fuse_uring_set_up_zero_copy`), and changed nothing
else: every `op` row is as it was. By kind: `__builtin_frame_address` 2 / 2 / 2,
`__builtin_counted_by_ref` 0 / 0 / 1, `CountAttributed` 0 / 0 / 3,
`ExprWithCleanups` 0 / 0 / 1. A first count, with only the kinds the engine's
own code names, refused most of the kernel; what was then listed is each a
kind of the kernel's own macros with its place in the engine: sugar of types
(`__auto_type`, `typeof`, size_t, `btf_type_tag`), `_Generic` and
`__builtin_choose_expr` (READ_ONCE, get_user: `Checked`), `?:`, `__label__`
(wait_event), promises to the optimiser and warnings among the attributes, and
the library's and bit builtins, which are calls. With `__label__` left out,
9 / 10 / 9 functions more were refused, and still no derived row.
Seven forms known by then to be mishandled (follow-up F3047) are closed by the
tables (a cast to a union, a deferred statement, `_BitInt`, `_Atomic` in a
guard, a callee without a prototype) or by a rule each (O3's last item,
`FieldUse`'s decay, `FieldBits`, `MayHold`). Two more were found on the way:
a field of an element that is neither its size nor its value was not an
escape, and a local bound to a register by name was taken as unchanged.

A sixth reader (2026-12-22) checked every line of those tables against
Clang and found eight ways a wrong or a missing row was still possible,
each now a fixture and a rule: a request copied into an initialiser
(`WholeTreeVisitor`), a function under another symbol (`Symbol`), an
attribute on a later declaration, the argument `va_start` does not evaluate
(`FirstUnevaluated`), a union of pointers (`MayPointTo`), the order C leaves
open (`Unsequenced`), the sign of a narrow field (`Fit`) and an attribute
Clang does not know (`ParseUnit`). None occurs in the three kernels: no
derived row and no `op` row changed, and no refusal but the 3 / 3 / 4 new
ones of assembly outside every function in fs/fuse's files (the static calls,
the tracepoints' pointers and 7.3's BTF ids of fuse_trace.h, and
`module_init`'s entry), which the counts of rows that name no opcode include.

A seventh reader (2026-12-22) found that a pointer to a request whose own
address is converted was no row (`RequestCast`). The rule adds 3 / 9 / 10 rows
that name no opcode, none a send: `fuse_copy_init`'s memset of the copy state,
the ring entries of dev_uring.c given as a `void *` (to kfree, and kept in
`req->ring_entry`), and the glue the trace macros make. No other row changed.
The rule stays this wide: a narrower one would assume what a refusal says.
A later rule must judge these rows, a record that holds a pointer to a
request, converted to `void *` and back, by the type it is converted back to,
before the count of rows that name no opcode can reach 0.

The rules O11 to O15 (2026-12-22) give 16 ops their rows on every kernel:
SETXATTR (both structs), GETXATTR and LISTXATTR (both arms) by O11; LOOKUP,
MKNOD, MKDIR, SYMLINK and LINK by O12 to O14; CREATE, TMPFILE, OPEN, OPENDIR,
FSYNC, FSYNCDIR, RENAME and RENAME2 by O15 with them; and GETLK, SETLK and
SETLKW, which dcfs does not serve. That is 29 derived rows a kernel more, each
read against dir.c, file.c and xattr.c of v6.12, v6.18 and v7.3-rc7. The rows
that name no opcode are 42 / 50 / 57. What still names one and is refused: the
IOCTL of fuse_priv_ioctl (its size is read back from the struct's field) and
COPY_FILE_RANGE's fallback (O7). O16 to O22 (2026-12-22) derive those two,
and READ, WRITE, READDIR, READDIRPLUS, READLINK and INIT, whose object is on
the heap or a member of a struct ("Objects a struct holds", above). No row yet
derives RELEASE and RELEASEDIR, nor the hand-built FORGETs and INTERRUPT.

The consumers of a request's arguments are 5 / 7 / 8 functions
(`fuse_dev_do_read` is the `wire:dev` one; `fuse_args_to_req`'s total_extlen,
`fuse_send_one`, the uring copy and `fuse_uring_args_to_ring`,
`get_create_ext` and `free_ext_value` are not modelled). The compat stage tests
`minor < 4;9;12` on all three kernels, below the 46 dcfs replies with, and
every store it makes is inside one of those branches (`Unguarded`), so
every `compat=adjusted` row is compared in the cross-check.

Build facts: one action for each kernel (`rows_*`: prepare the tree and run
the tool on the executor), with the tool itself in the cache. Forced to
run again (`--noremote_accept_cached`, a changed `--action_env`) the
three actions took 2m24s, 7m14s and 3m50s of the client's wall time
(6.12, 6.18, 7.3, one after the other, the executor's queue included),
and gave byte-identical rows (the same `sha256sum` before and after). The
tool and its targets are plain-only and tagged `llvm_static_analyzer`, as
the other LLVM targets are, so CI builds them only in its LLVM job.

### What consumes the table: the decoders are checked against it (2026-12-22)

The maintainer ruled (2026-12-22, "ok to machine checking a hand-written
decoder") that `dcfs/fuse_wire.{h,cc}` stays hand-written and an exhaustive
test sets it against the table. That test is
`//tools/fuse_extract:decoder_check_test`; its other side is
`decoder_reference.{h,cc}`, about 90 lines that read a row's `in=` text
themselves (no code of `fuse_wire.cc`, none of `ParseDerivedRow`).

**What it compares.** For every op with a derived row the real
`DecodeDeviceMessage` and the reference say whether each message of a
finite set fits, and must agree. When both accept, the decoded request
must hold what the UAPI struct holds at the place the reference gives
(from bytes that are all distinct, so a field
read from the wrong offset or width differs) or, for a name, be a view
at that place. Not every field of a struct is in the decoded request.
Which are not, and why, is one table of the test (`LeftOutFields`), and the
test finds by itself which bits of each struct the comparison depends on, by
changing one bit of an accepted message at a time: a bit neither compared
nor in the table fails, as does one that is both. What it leaves out is
padding, unnamed bits of two flag words, SETATTR's `lock_owner`, and
`open_flags` of OPEN, OPENDIR, CREATE and TMPFILE. The one flag of that word,
FUSE_OPEN_KILL_SUIDGID, asks the server to clear setuid and setgid of a file
the open truncates. The kernel sets it in an OPEN only with O_TRUNC
(fs/fuse/file.c, `fuse_send_open`, v6.12, v6.18 and v7.3-rc7), which it takes
out of the flags unless the server was granted FUSE_ATOMIC_O_TRUNC, which
dcfs is not. In a CREATE it may be set (fs/fuse/dir.c, `fuse_create_open`),
but one is sent only for a name just found absent (`fuse_atomic_open`), so
there is no file to truncate (docs/design.md says the same).
The shape of an op is the one shape its derived rows give on the
three kernels (a size-0 `fuse_zero_header` item dropped); two
shapes fail the test. The tail rule is
`docs/rules/design/older-build-newer-kernel.md`: bytes after a final
struct, or after no item, are ignored; none after a name. The rows' reply
sizes (`out=`) are compared with the size of the encoder's return type
(GETATTR, SETATTR, STATFS, LSEEK, COPY_FILE_RANGE). Ops with a row that
dcfs answers ENOSYS (STATX, BMAP, POLL, SYNCFS) are checked to be
`UnsupportedRequest` on the same messages.

**The messages, and why they reach every branch.** A decoder is a few
reads of `ArgReader`, each looking at one thing: `Struct` and
`LastStruct` whether the struct's size is left, `Name` where the first
NUL of what is left lies, `End` whether anything is left. So a message
matters only by its length against the struct sizes, by where the first
NUL after them lies, and by what follows it. The set has every length
from 0 to twice the sum of the struct sizes plus 16 (below, at, and past
the size by up to its own size: the ignored growth), and after a full
struct part every string of 0 to 8 bytes over {NUL, not NUL}, all 2^n of
each length n. With at most one string in a shape that has every class
of (no NUL, first byte, a later byte) with and without a tail, each
having a member of 3 bytes or fewer; with two strings the first NUL, the
second and the tail need 3 + 3 + 2 bytes. That argument is about paths
(accept or refuse, and where each part lies), not values.

**Counted payloads.** SETXATTR's item `bytes[len == arg0.fuse_setxattr_in.size]`
is read as exactly that many bytes, no more and no fewer. The decoder looks at
one thing more, whether what is left is as long as the count, so the set has,
for every string of up to 8 bytes after the struct (each split into a name and
a payload), every count from 0 to 9, below, at and above each payload's length;
the counts at which adding a length in 32 bits wraps, and those around the
sign of an int; and payloads of 65,536 bytes with their count off by one each
way. In a reply (GETXATTR, LISTXATTR) the item is the most the reply may hold:
the size a handler is given is checked to be that field. That a handler
replies no more is `dcfs/dir_cache_fs.cc`'s, not checked here.

**A shape dcfs is not sent.** SETXATTR has two rows, by
`fuse_conn.setxattr_ext`, which the kernel sets for `FUSE_SETXATTR_EXT` alone.
The test
asks `ChooseInit` what it grants a kernel that offers every flag, compares the
row that needs the flag not granted, and requires of the other's messages, a
16-byte struct, that the decoder refuse each: read as the 8-byte form its name
is the added flags, ended by the padding, and more is left than the size says.
That rests on the padding being zero, which `fuse_setxattr`'s memset makes it
and no row says. The rows with an extension (`ext[ext]`, `is_ext:1`) are the
same: they need FUSE_SECURITY_CTX or FUSE_CREATE_SUPP_GROUP, which ChooseInit
grants no kernel, and the decoder refuses each message of theirs, a valid one
with some bytes after its last name.

**Values.** Where a decoder computes with a field the value matters, and
branch coverage does not say so: a decoder that tests bit 16 for bit 0, or
that always clamps, takes the same branches. The places the decoders
compute, and the values the test gives each: the flag words of GETATTR
(`FUSE_GETATTR_FH`) and SETATTR (the `FATTR_*` bits and `unnamed_bits`),
none, each of the 32 bits alone, and all, with every bit asserted seen set
and clear in an accepted message; SETATTR's `fh` presence (the same
words); COPY_FILE_RANGE's narrow clamp (`std::min(len, kNarrowCopyLimit)`),
0, 1, a value below, limit - 1, limit, limit + 1, 2^32 and all ones; the
casts of LSEEK's and COPY_FILE_RANGE's offsets to `int64_t`, 0, 1, 2^63 - 1,
2^63 and all ones; and every other field is a copy, read from distinct
bytes. A whole struct of 0x00, 0x7f, 0x80 and 0xff is tried too. The
place of an unchecked op (BATCH_FORGET's `array.size() != count * 16`) is not
in this list; WRITE's and IOCTL's counts are tried as SETXATTR's is (above),
and INIT's flag words as GETATTR's. GETXATTR's and LISTXATTR's `size` is
tried at 0 (the size query), 1, 65536 and all ones, with a valid name after
the struct. 104,430 messages in all, 8,373 of them accepted, in about two
seconds. The flag and
clamp values were each found by a decoder break that the first version of
the test missed (`.size = false`, bit 16 for GETATTR's bit 0, always
clamping, and `unnamed_bits` not excluding `FATTR_LOCKOWNER`); the
test now fails on each. The offsets' and the xattr sizes' were not found
that way: GETXATTR's were added when a reader saw that no value was tried
for a shape with a name, and `size == 0 ? 1 : size` passed until then.
`kNarrowCopyLimit` is spelled `0xfffff000` in the test, so that a wrong
constant in `fuse_wire.h` shows.

**What is not independent.** The table gives a struct's size, not its type
or fields. Which UAPI struct an op reads is the hand-written `Check` of the
test, and its field offsets come from the `<linux/fuse.h>` the decoder
includes (`third_party/linux_uapi`, 7.46): a wrong choice there is made by
the same person twice. The reference takes from that header too: where the
count of a payload lies, `offsetof` of fuse_setxattr_in's and
fuse_getxattr_in's `size` (`kCounts` in `decoder_reference.cc`), as
the row names the field and gives no offset. What is independent is the
table's sizes, strings, tail rule and which field counts a payload, read by
`decoder_reference.cc` from the row's text.

**Measured**, when the test was made (at b6fa0414e, before the rules O11 to
O15 gave more ops their rows). `bazel coverage` of `decoder_check_test` alone,
over
`dcfs/fuse_wire.cc`: 187 of 280 branches and 327 of 616 lines. The test's
probe of which opcodes are served calls the decoder with an empty and a
one-NUL message for every opcode, so the first read of a listed op is
reached too. What is not reached, by line of `fuse_wire.cc` at this commit,
and why:

- `Data` (224), `DecodeBatchForget` (300, 307), `DecodeSetxattr` (381, 382),
  `DecodeWrite` (389), `DecodeIoctl` (400): the counted payloads, which
  have no derived row (`eq[var]` names no struct field), so they are
  listed in `decoder_unchecked.txt`.
- `DecodeInit` (285, 287) and `case FUSE_INIT` (417): INIT has no row and
  is refused in the test's session state.
- The names after a struct or a first name (337, 345, 346, 461, 466, 474,
  489, 495) and the wide copy (373): ops with no derived row (the create
  family, RENAME, SYMLINK, LINK, TMPFILE) and COPY_FILE_RANGE_64, which
  are listed.
- `ReadInHeader` (792, 799, 840), `total_extlen` (841) and the session
  state (845, 848): the header's and the session's refusals, which are not
  facts of the table; `fuse_wire_test` has them.
- Not decoders: `ToOpenOut` (153), `ToWireTimeout` (597, 598),
  `ReplyError` (611, 619, 620), `EncodeCopied`'s wide arm (674), the
  dirent and INIT encoders (736, 754, 766), `DecodeRequestHeader` (819),
  `AwaitsReply` (824, 825) and `NamedValidBits` (829 to 835).

Every branch of `ArgReader`'s `Struct`, `LastStruct`, `Name` and `End`
paths that a checked op takes, and of the cases of the 11 fully checked
ops and the four partly checked, is reached. `decoder_reference.cc` is
fully covered by its own test (36 of 36 branches).

**What fails when a decoder gains a check the messages do not reach.**
Nothing, mechanically. Branch coverage of this test alone would catch a new
branch no message takes, but not a new condition on a value (above), and
no cheap way to assert it in the gate was found: the gate's coverage is one
report over all the tests, so a line this test does not reach is hidden by
another test that does, and an assertion about this test alone needs its
own `bazel coverage` and a reader of its lcov. What stands in for it: the
values list above (reviewed with each decoder change), the decoder
break-and-revert runs recorded with the commits, and the unit tests of
`fuse_wire_test` for the values it names.

**What "checked" means while C is above 0.** The table says no op's rows are
complete while some rows name no op (table.txt counts them). So the test shows
the decoders agree with every DERIVED shape of an op, not that the kernel sends
no other. An op is checked fully when every kernel that has it has a derived row
for it and no refusal or hand-built request names it: since 2026-12-23 all 41
served, and `tools/fuse_extract/decoder_unchecked.txt`, which only shrinks, is
empty: the test fails for a served op in neither place. What no row says is the
room of READLINK's reply (O19) and of an IOCTL's data
(`TheRepliesWhoseSizeIsNotCheckedAreTheseAlone`). A path that sends without a
wait, or sends what another function filled, is where a lost row would be least
noticed, so each known one is looked for by name on every kernel
(`EachKnownPathOfTheAsynchronousOpsHasARow`), and no refusal in a file that
sends READ or WRITE may leave its op unsaid
(`NoRefusalWhereDataIsSentLeavesItsOpUnsaid`).

**What is not done.** A row with a guard that is neither `opaque` nor on
`fuse_conn.setxattr_ext`, `fuse_conn.minor`, a field of the request that counts
its payload, or `fuse_conn.sync_init` and `fuse_conn.async_read` (who waits for
INIT and for a READ ahead, not what it is) fails the test: resolving another
against what dcfs replies in INIT is built with the first row that needs it. The
`compat minor < 4;9;12` row of every kernel is checked to be at or below
`kFuseProtocolMinor`. Replies of `out=-` ops are header alone in
`fuse_request.cc`, which this test does not read.
