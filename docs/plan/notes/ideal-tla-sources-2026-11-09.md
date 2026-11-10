# Ideal.tla's sources: the SibylFS pin, its Lem definitions, an interface

Researched by: opencode/minimax-m3
Fact-checked by: yubaba/qwen3.8-27b (three rounds, through Hamming)

Slice a0 of plan step 12.16 (the reading-reference pin, the Lem definitions
per operation, and the module interface before any action is written). The
step's own text is `docs/plan/phases/12-formal-model-and-trace-validation.md:12-16-a-refinement-target`;
the amended entry and the slice split are
`docs/plan/phases/12-formal-model-and-trace-validation.md:12-16-amended-verify-against-sibylfs-then-retire-it`
and `docs/plan/phases/12-formal-model-and-trace-validation.md:12-16a-formal-ideal-tla-and-the-refinement-mapping`.

Every claim below cites either this repository (by symbol, as
`docs/rules/style/cite-by-symbol.md` says) or the SibylFS source at the exact
pin of section 1 (by `path:FIRST-LAST`, the external-source form of
`docs/rules/process/research-notes-fact-checked.md`). What could not be
verified is marked `UNVERIFIED`.

---

## 1. The pin

### 1.1 What is pinned

The **SibylFS specification source**, not the prebuilt checker that
`third_party/sibylfs/README.md` already pins: the Lem sources of the model.

- Repository: `github.com/sibylfs/sibylfs_src`, the default branch `master`.
- Commit: `30675bc3b91e73f7133d0c30f18857bb1f4df8fa`, committed
  2019-09-06 by Tom Ridge, the tip of `master`. The commit history of
  `master` reaches back through `8a7f53ba58654249b0ec0725ce3887840d6a1812`
  (2016-09-19) to the 2015 releases; the repository's only tag is `0.5.0`,
  and `CHANGES` records "0.5.0 (2015-10-02): * Initial public release".
- Tarball URL (the one GitHub makes of that commit):
  `https://github.com/sibylfs/sibylfs_src/archive/30675bc3b91e73f7133d0c30f18857bb1f4df8fa.tar.gz`
- sha256 of that tarball:
  `930ee8277095ddaf98adbdf31763d05d6b90d13f476621bd281a67e6c4ceab95`,
  computed from the download on 2026-11-09 (`sha256sum` and Python's
  `hashlib` on the same 319486-byte file; the two agree). GitHub publishes no
  digest for a source tarball, so this is ours to record.

The download lives under this lane's `.review/sibylfs/` (gitignored, per
`docs/rules/process/worker-readable-scratch.md`); nothing of it is vendored
into the tree. `third_party/sibylfs/README.md` is not touched by this note:
Brooks writes the pin there and in `MODULE.bazel` from it.

The relevant files inside the tarball, all under `fs_spec/src/`:

| Path | What it is |
|---|---|
| `fs_spec/src/t_fs_spec.lem_cppo` | the model itself (the Lem source, CPPO-preprocessed) |
| `fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo` | the machine-checked per-operation properties (the error sets, the success conditions) |
| `fs_spec/src/t_fs_spec_properties.lem` | the monad's lemmas |
| `fs_spec/src/t_fs_prelude.lem`, `fs_spec/src/t_list_array.lem`, `fs_spec/src/t_dir_heap.lem_cppo` | the prelude the model depends on |
| `fs_spec/src/posix/` | annotated copies of the POSIX.1-2013 text the model cites (`posix/rename.md ENOENT:1` and the like) |

`fs_spec/src/README` says what the pieces are: "The core spec is written in
Lem with CPPO preprocessing", and the aspects (`aspect_perms`) are turned on
by default, so the permission checks quoted below are in the default build.

### 1.2 The licence

The repository states its own licence in **`LICENSE.txt`** at the pin: the ISC
licence, with the copyright line

> "Copyright (c) 2013, 2014, 2015, Tom Ridge, David Sheets, Thomas Tuerk,
> Andrea Giugliano (as part of the SibylFS project)"

and the permission

> "Permission to use, copy, modify, and/or distribute this software for
> any purpose with or without fee is hereby granted, provided that the
> above copyright notice and this permission notice appear in all
> copies."

The file also names its source: "License source:
http://opensource.org/licenses/ISC", and adds the usual disclaimer of
warranty and liability. GitHub's own API answers the repository's licence as
`{"key": "other", "name": "Other", "spdx_id": "NOASSERTION"}`, because the text
is ISC with a wording of its own; the licence is nonetheless stated by the
repository and is clear. This is the same licence
`third_party/sibylfs/README.md` records for the checker's own code
("The checker's own code ... | ISC | `LICENSE.txt` of
`github.com/sibylfs/sibylfs_src`"), read from the same file; this note
confirms it at the source pin rather than at the checker's build.

What this licence covers is the *source*. The repository's `README.md` says
only a pointer to the project's site, `sibylfs.io` (which answered 403 on
2026-11-09), and `sibylfs.install` names the
three installed binaries (`fs_test/fs_test`, `fs_test/fs_test_posix`,
`fs_test/fs_test_check`). Whether a *use* of the source as a reading
reference (reading it, quoting it, translating its definitions by hand into
TLA+) is within what russ allows is his to say, not this note's: the
licence is stated and clear, so nothing here is `UNVERIFIED` on the licence
question; what russ decides is whether the reference use is acceptable and
whether the notice must travel with a hand translation that quotes the
Lem text.

**Not verified here:** whether any file of the repository other than
`LICENSE.txt` states a different or additional term, and whether the
`posix/` directory's copies of the POSIX.1-2013 text carry their own
(rights) notice: `UNVERIFIED`. The tarball was searched only for the licence
file named in `sibylfs.install` and the repository's README; the POSIX text
in `fs_spec/src/posix/` is a copy of The Open Group's published standard and
is not ours to relicense, but a note of that should be added to
`third_party/sibylfs/README.md` if the directory is ever vendored (this
note's plan is not to vendor it).

---

## 2. The Lem definitions that give each operation's allowed outcomes

### 2.1 The shape of the model, and why it matters here

SibylFS models every filesystem operation as **two phases**: a *checks* phase
that can only fail, and a *core* phase that does the work and cannot fail.
The two phases are stated in `fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:100-119`
(`operation_phases_ok`), whose comment says:

> "One important property of all fs-commands is that they happen in two
> phases. The checking-phase checks for errors and special conditions. Only
> if it does not detect a problem, the core-phase is executed which does the
> real work and cannot fail. ... Notice that this implies that sucessful and
> error/special states cannot be mixed and that it is always deterministic,
> whether an error / special state is reached. (which error is reached, might
> not be determined though)."

That comment is the model-level statement of the *call, effect, return*
shape (`formal/dcfs.tla:EffectAtSyscall`
and `formal/dcfs.tla:ReplyObservable`),
and it is the same shape `formal/Ideal.tla` will have: one action per
operation, whose outcome is either the success or one of a set of errors, and
never a mixture.

Three mechanisms in the model produce **nondeterminism** (several outcomes
allowed for one operation in one state). All three are places where
`formal/Ideal.tla` must allow a set of outcomes:

1. **A set of errors raised together.** `fsm_cond_raises`
   (`fs_spec/src/t_fs_spec.lem_cppo:2526-2528`) keeps every pair whose
   condition holds and offers all of them:
   `fsm_cond_raises_specials` (`fs_spec/src/t_fs_spec.lem_cppo:2516-2524`)
   filters the pairs whose condition is true and, if any is left,
   `fsm_raises_specials` (`fs_spec/src/t_fs_spec.lem_cppo:2503-2507`) returns
   *all* of them as alternative states. So an operation in one state may
   answer `EEXIST` **or** `ENOTEMPTY`, and the model does not choose.
2. **An explicit choice.** `fsm_choice`
   (`fs_spec/src/t_fs_spec.lem_cppo:2546-2549`) unions the results of two
   monads. It is used for the macOS-specific path-resolution quirks
   (`fsop_unlink`, `fsop_truncate`), which are not Linux's.
3. **A set of results returned at once.** `os_readdir`
   (`fs_spec/src/t_fs_spec.lem_cppo:5159-5223`) returns a *set* of states,
   one per name it may report, and the set of names it may report depends on
   the filesystem's own observation of the directory.

The model also has a **special** outcome kind beside success and error: a
`monad_special_state` (`fsm_special`,
`fs_spec/src/t_fs_spec.lem_cppo:2441-2443`), used for
implementation-defined and unspecified behaviour. For Linux, the only
special state left is `open` with `O_CREAT` and a mode carrying
implementation-specific permission bits
(`fsop_open_special_cond_linux`,
`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:589-600`). These are
not errnos; `formal/Ideal.tla` should either omit them (dcfs runs as root
and never passes such a mode) or give them a name.

The per-operation error sets are **machine-checked lemmas**, not just prose:
`operation_spec_fsop_rename`
(`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:939-992`),
`operation_spec_fsop_unlink` (`:1198-1229`), `operation_spec_fsop_mkdir`
(`:427-459`), `operation_spec_fsop_link` (`:345-387`),
`operation_spec_fsop_open` (`:608-671`), `operation_spec_fsop_stat`
(`:1087-1112`), `operation_spec_fsop_truncate` (`:1138-1172`),
`operation_spec_fsop_opendir` (`:1392-1424`),
`operation_spec_fsop_chmod` (`:1486-1511`),
`operation_spec_fsop_chown` (`:1529-1565`), `operation_spec_fsop_rmdir`
(`:1033-1071`). The whole set is tabulated once, per command, in
`ty_fs_command_possible_errors`
(`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:1783-1803`), proved
over-approximate by `fs_command_possible_errors` (`:1804-1809`).

Below, "the error set" is that tabulated set (the `OSp_error_no_other`
clause of each lemma), and "the condition" is the clause of the operation's
`checks` function that raises it. The `checks` functions are in
`fs_spec/src/t_fs_spec.lem_cppo`.

### 2.2 Rename (slice a1's operation)

- **Checks**: `fsop_rename_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:3723-3745`), which runs, in order,
  `fsop_rename_same_rsrc_rdst` (`:3701-3720`),
  `fsop_rename_checks_rsrc_rdst` (`:3523-3583`),
  `fsop_rename_checks_root` (`:3586-3600`),
  `fsop_rename_checks_subdir` (`:3603-3621`),
  `fsop_rename_checks_parentdirs` (`:3625-3654`) and
  `fsop_rename_checks_perms` (`:3657-3699`, under `aspect_perms`).
- **Core**: `fsop_rename_core` (`fs_spec/src/t_fs_spec.lem_cppo:3746-3782`).
- **The operation**: `fsop_rename` (`fs_spec/src/t_fs_spec.lem_cppo:3787-3803`).
- **Success**: the source resolves to a file and the destination to nothing
  (or to the same file); the source is moved with `fops_mvfile`, or a
  directory with `fops_mvdir`; the reply is `RV_none`.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:939-952`):
  `ENOENT`, `ENOTDIR`, `ENOTEMPTY`, `EINVAL`, `EISDIR`, `EEXIST`, `EACCES`,
  `EPERM`, plus whatever the two path resolutions raised.
- **Conditions**:
  - `ENOENT` when the source resolves to nothing
    (`fs_spec/src/t_fs_spec.lem_cppo:3529`, "no src file;
    posix/rename.md ENOENT:1"); also when the destination resolves to
    nothing and ends in a slash and the source is a file, on macOS (when
    the path is not a symlink) and FreeBSD only (`:3552-3561`, guard
    `:3559`); on Linux that case is `ENOTDIR` (`:3544`).
  - `ENOTEMPTY` **or** `EEXIST` when the destination is a directory with no
    parent (the root, or a disconnected directory) and the source is a
    directory (`:3649-3650`).
  - `EISDIR` when the source is a file and the destination is a directory
    (`:3542`, "renaming files into non-files"; `posix/rename.md EISDIR:1`).
  - `ENOTDIR` when the source is a file, the destination resolves to nothing
    and ends in a slash (`:3543-3548`); when the source is a directory and
    the destination is a file or an error (`:3567`); on Linux when the
    source or the destination is a symlink with a trailing slash
    (`:3569-3573`).
  - `ENOTEMPTY` **or** `EEXIST` when the destination is a directory that is
    not empty (`:3575-3583`, "link to a non-empty directory";
    `tr/6 ENOTEMPTY:1`). This is the model's one place where a rename has two
    possible errors for one state; the property lemma states both:
    `rename_spec (OSp_error EEXIST) && rename_spec (OSp_error ENOTEMPTY)`
    (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:973-975`).
    `formal/Ideal.tla` must allow both.
  - `EINVAL` when the destination is a proper subdirectory of the source
    (`:3619-3620`, "posix/rename.md EINVAL:1; similar to tr/7").
  - `EBUSY` on Linux and macOS when the source is the root directory
    (`:3592-3598`); `EISDIR` on macOS and FreeBSD in the same case. On
    Linux the rename of the root answers `EBUSY`.
  - `EACCES` and `EPERM` from the permission checks (`:3662-3699`).
- **Nondeterminism**: the `ENOTEMPTY`/`EEXIST` pair above. `fsop_rename`
  (`:3787-3795`) has no `fsm_choice`; its only arch branch is the macOS
  path mapping, `mac_os_x_map_rpath` (`:3793`), which Linux does not take.

### 2.3 Unlink

- **Checks**: `fsop_unlink_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:4028-4047`), with the permission part in
  `fsop_unlink_checks_perms` (`:4006-4025`).
- **Core**: `fsop_unlink_core` (`fs_spec/src/t_fs_spec.lem_cppo:4048-4056`).
- **Operation**: `fsop_unlink` (`fs_spec/src/t_fs_spec.lem_cppo:4059-4079`).
- **Success**: the path resolves to a file; `fops_unlink` removes the name;
  the reply is `RV_none`.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:1198-1210`):
  `ENOENT`, `ENOTDIR`, `EISDIR`, `EPERM`, `EACCES`, plus the resolution's
  errors.
- **Conditions**:
  - `ENOENT` when the path resolves to nothing (`:4034-4035`,
    "posix/unlink.md ENOENT:1").
  - `ENOTDIR` on Linux when the path ends in a slash and resolves to nothing
    (`:4036`).
  - `EISDIR` **or** `EPERM` when the path resolves to a directory
    (`:4037-4039`): the model offers both on Linux and `EPERM` always,
    with the comment "posix/unlink.md EPERM:1 * LSB has EISDIR; POSIX
    requires EPERM; FIXME parameterize". On Linux the two are both offered;
    `formal/Ideal.tla` must allow both unless the backing is pinned to one.
  - `ENOTDIR` on Linux when the path is a symlink with a trailing slash
    (`:4041-4042`).
  - `EACCES` and `EPERM` from the permission checks (`:4006-4025`).
- **Nondeterminism**: the `EISDIR`/`EPERM` pair for a directory.

### 2.4 Create (the open that makes a file)

SibylFS has no separate `creat`: creation is `open` with `O_CREAT`, so the
create operation is a case of section 2.10.

### 2.5 Mkdir

- **Checks**: `fsop_mkdir_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:2846-2864`), with the permission part in
  `fsop_mkdir_checks_perms` (`:2834-2844`).
- **Core**: `fsop_mkdir_core` (`fs_spec/src/t_fs_spec.lem_cppo:2888-2900`).
- **Operation**: `fsop_mkdir` (`fs_spec/src/t_fs_spec.lem_cppo:2902-2916`).
- **Success**: the path resolves to nothing; `fops_mkdir` makes the
  directory; the reply is `RV_none`.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:427-440`):
  `ENOENT`, `ENOTDIR`, `EEXIST`, `EACCES`, plus the resolution's errors.
- **Conditions**:
  - `EEXIST` when the path resolves to a file or a directory
    (`:2856-2857`, "posix/mkdir.md EEXIST:1").
  - `ENOENT` when the path's resolution failed with `ENOTDIR`
    (`:2852-2853`, "posix/mkdir.md ENOENT:4; probable POSIX spec error").
  - `EEXIST` on Linux when the resolution failed with `ENOTDIR` and the
    path resolved to something (`:2853`, `tr/22`).
  - `EACCES` from the permission check (`:2841`).
- **Nondeterminism**: with an `RN_error` resolution, the model offers the
  resolution's own error, and sometimes `ENOENT` or `EEXIST` beside it.

### 2.6 Link

- **Checks**: `fsop_link_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:2743-2799`), with the permission part in
  `fsop_link_checks_perms` (`:2731-2742`).
- **Core**: `fsop_link_core` (`fs_spec/src/t_fs_spec.lem_cppo:2800-2811`).
- **Operation**: `fsop_link` (`fs_spec/src/t_fs_spec.lem_cppo:2815-2824`).
- **Success**: the source resolves to a file and the destination to nothing;
  `fops_link_file` makes the link; the reply is `RV_none`.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:345-360`):
  `ENOENT`, `ENOTDIR`, `EEXIST`, `EPERM`, `EACCES`, plus the resolutions'
  errors.
- **Conditions**:
  - `EEXIST` when the destination resolves to a file or a directory
    (`:2758-2759`, "posix/link.md EEXIST:1").
  - `ENOENT` when the source resolves to nothing (`:2775`,
    "posix/link.md ENOENT:2"); also on Linux, macOS or FreeBSD, when the
    destination ends in a slash (`:2764-2766`).
  - `ENOTDIR` when the source is a file, the destination resolves to
    nothing and ends in a slash (`:2778-2779`, "posix/link.md ENOTDIR:4");
    on Linux, `ENOTDIR` **or** `EPERM` **or** `ENOENT` when the source is a
    symlink with a trailing slash (`:2775-2782`).
  - `EPERM` when the source is a directory (`:2783-2793`, "posix/link.md
    EPERM:2"): linking a directory is unsupported by the model
    (`arch_link_directories = false`, `fs_spec/src/t_fs_spec.lem_cppo:919`
    and `:1519`).
  - `EACCES` from the permission check (`:2739`).
- **Nondeterminism**: the `ENOTDIR`/`EPERM`/`ENOENT` triple above.

### 2.7 Setattr: chmod, chown, truncate

SibylFS has **three** setattr-like operations and no others; there is no
`utimensat` (section 4).

**chmod**

- **Checks**: `fsop_chmod_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:4093-4106`), permission part
  `fsop_chmod_checks_perms` (`:4080-4092`).
- **Core**: `fsop_chmod_core` (`fs_spec/src/t_fs_spec.lem_cppo:4107-4124`).
- **Operation**: `fsop_chmod` (`fs_spec/src/t_fs_spec.lem_cppo:4125-4140`).
- **Success**: the path resolves to a file or a directory and the caller may
  change its permissions; the reply is `RV_none`.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:1486-1495`):
  `EPERM`, `ENOENT`, plus the resolution's errors.
- **Conditions**: `ENOENT` when the path resolves to nothing (`:4097`,
  "posix/chmod.md ENOENT:1"); `EPERM` when the caller has no chmod
  permission (`:4084-4090`).

**chown**

- **Checks**: `fsop_chown_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:4154-4167`), permission part
  `fsop_chown_checks_perms` (`:4141-4153`).
- **Core**: `fsop_chown_core` (`fs_spec/src/t_fs_spec.lem_cppo:4168-4185`).
- **Operation**: `fsop_chown` (`fs_spec/src/t_fs_spec.lem_cppo:4186-4199`).
- **Success**: the path resolves and the caller may change its owner.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:1529-1538`):
  `EPERM`, `ENOENT`, plus the resolution's errors.
- **Conditions**: `ENOENT` when the path resolves to nothing (`:4158`,
  "posix/chown.md ENOENT:1"); `EPERM` without the permission (`:4145-4151`).
- **Note**: `chown` is the only setattr that changes the *owner*; the model
  has no `chown` variant that clears the owner and no `lchown`.

**truncate**

- **Checks**: `fsop_truncate_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:3947-3963`), permission part
  `fsop_truncate_checks_perms` (`:3937-3946`).
- **Core**: `fsop_truncate_core` (`fs_spec/src/t_fs_spec.lem_cppo:3964-3977`).
- **Operation**: `fsop_truncate` (`fs_spec/src/t_fs_spec.lem_cppo:3982-4005`).
- **Success**: the path resolves to a file and the length is not negative; the
  file is rewritten at the new length; the reply is `RV_none`.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:1138-1149`):
  `ENOENT`, `EINVAL`, `EISDIR`, `EACCES`, plus the resolution's errors.
- **Conditions**: `EINVAL` when the length is negative (`:3950`,
  "posix/truncate.md EINVAL:1"); `ENOENT` when the path resolves to nothing
  (`:3953`); `EISDIR` when the path resolves to a directory (`:3954`,
  "posix/truncate.md EISDIR:1"); `EACCES` without write permission
  (`:3941`).

### 2.8 Lookup (path resolution)

There is no `lookup` syscall; resolution is a *phase* the operations share,
and its outcome is a `res_name`.

- **The type**: `res_name` (`fs_spec/src/t_fs_spec.lem_cppo:565-570`):
  `RN_dir`, `RN_file`, `RN_none` (nothing there) or `RN_error` (a resolution
  error).
- **The resolver**: `alt_rr` (`fs_spec/src/t_fs_spec.lem_cppo:2227-2272`),
  reached through `resolve_relative` (`:2277-2289`) and `process_path`
  (`:2310-2327`).
- **Success**: the path resolves to a directory (`RN_dir`) or a file
  (`RN_file`); an operation that only needs the name then proceeds.
- **Error set**: the resolution raises `ENOENT`, `ENOTDIR`, `EACCES` (no
  search permission) and `ELOOP` (too many symbolic links). The conditions:
  - `ENOENT` when a component does not exist and is not the last one
    (`:2255`, "posix/rename.md ENOENT:2; posix/link.md ENOENT:1;
    posix/rmdir.md ENOENT:2"); `RN_none` when the *last* component does not
    exist (the same line), which is not an error but a resolution to
    nothing.
  - `ENOTDIR` when a component resolves to a file that is not a symlink and
    is not the last component (`:2270-2272`).
  - `EACCES` when the caller has no search permission on a component
    (`:2235-2239`, under `aspect_perms`).
  - `ELOOP` when more symbolic links have been followed than
    `SC_SYMLOOP_MAX` (`:2213-2214`).
- **Nondeterminism**: none in the resolver itself; the nondeterminism is in
  the operations that consume the result (an `RN_error` destination lets
  several errors through, as seen above).

### 2.9 Getattr (stat)

- **Checks**: `fsop_stat_checks` (`fs_spec/src/t_fs_spec.lem_cppo:3886-3896`).
- **Core**: `fsop_stat_core` (`fs_spec/src/t_fs_spec.lem_cppo:3898-3907`).
- **Operations**: `fsop_stat` (`fs_spec/src/t_fs_spec.lem_cppo:3909-3921`) and
  `fsop_lstat` (`:3923-3935`), which differ only in the resolution that
  precedes them (the last component is not followed for `lstat`).
- **Success**: the path resolves to a file or a directory; the reply is
  `RV_stats` of the object's attributes.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:1087-1095`):
  `ENOENT`, plus the resolution's errors.
- **Conditions**: `ENOENT` when the path resolves to nothing (`:3893`). The
  model's `fsop_stat_checks` carries no POSIX reference comment (unlike the
  other checks), and there is no `posix/stat.md` in the model's annotated
  POSIX copy: the `posix/` directory holds only the operations the model
  references.
- **What "the attributes" are**: the model's `ty_stats`
  (`fs_spec/src/t_fs_spec.lem_cppo:376-391`), whose fields include
  `st_kind`, `st_perm`, `st_uid`, `st_gid`, `st_size`, `st_atime`,
  `st_mtime`, `st_ctime`, `st_nlink`, `st_dev`, `st_ino`. The model
  abstracts the *numbers* (it uses a synthetic device and inode numbering);
  what `formal/Ideal.tla` needs is the *kind* (file or directory) and the
  permission bits, plus the timestamps as names for "changed".

### 2.10 Open, with its flags

- **Checks**: `fsop_open_checks`
  (`fs_spec/src/t_fs_spec.lem_cppo:3092-3108`), which runs
  `fsop_open_checks_rpath` (`:2995-3091`),
  `fsop_open_checks_flags` (`:2963-2994`) and
  `fsop_open_checks_perms` (`:2917-2962`).
- **Core**: `fsop_open_core` (`fs_spec/src/t_fs_spec.lem_cppo:3179-3188`),
  which runs `fsop_open_core_create_if_not_exists` (`:3131-3157`) and
  `fsop_open_core_truncate` (`:3159-3178`).
- **Operation**: `fsop_open` (`fs_spec/src/t_fs_spec.lem_cppo:3272-3287`).
- **Success**: the path resolves to a file or a directory the flags allow, or
  resolves to nothing and `O_CREAT` is given and the file is made; the reply
  is the entry (a file reference or a directory reference) and the flags in
  force.
- **Error set** (`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:608-621`):
  `ENOENT`, `ENOTDIR`, `EEXIST`, `EACCES`, `EISDIR`, `ELOOP`, plus the
  resolution's errors.
- **Conditions**:
  - `ENOENT` when the path resolves to nothing and `O_CREAT` is not given
    (`:3008-3010`, "posix/open.md ENOENT:1").
  - `EISDIR` when the path is a directory and the flags are `O_RDWR` or
    `O_WRONLY` (`:3013-3015`, "posix/open.md EISDIR:1"); on Linux also when
    the path is a directory and `O_TRUNC` is given (`:3018-3020`) and when
    the path is a directory and `O_CREAT` is given (`:3067-3068`).
  - `ENOTDIR` when the path is a file and `O_DIRECTORY` is given
    (`:3029-3031`, "posix/open.md ENOTDIR:1"); on FreeBSD when `O_CREAT` and
    `O_DIRECTORY` are given and the path resolves to nothing (`:3051-3053`).
  - `EEXIST` when the path resolves to a file or a directory and both
    `O_EXCL` and `O_CREAT` are given (`:3046-3048`, "posix/open.md
    EEXIST:1").
  - `ENOTDIR` when `O_CREAT` is given and the path ends in a slash (`:3049`,
    "posix/open.md ENOTDIR:2"); `ENOENT` in the same case when the path
    resolves to nothing or to an error (`:3066-3079`, "posix/open.md
    ENOENT:3").
  - `ELOOP` when `O_NOFOLLOW` is given and the last component is a symlink
    (`:3040`, "posix/open.md ELOOP:1"); on FreeBSD `EMLINK` in the same
    case (`:3042`).
  - `EACCES` from the permission checks (`:2921-2945`).
- **The flags, one by one** (the model's flag set is `open_flags`,
  `fs_spec/src/t_fs_spec.lem_cppo:266-286`; the Linux encoding is
  `linux_int_of_open_flag`, `:1301-1326`):

| Flag | The model's outcome | Where |
|---|---|---|
| `O_CREAT` | the file is made when the path resolves to nothing; `EEXIST` with `O_EXCL`; `ENOENT` without it | `fs_spec/src/t_fs_spec.lem_cppo:3046-3048`, `:3008-3010`, `:3131-3157` |
| `O_EXCL` | with `O_CREAT`, `EEXIST` if the path exists | `fs_spec/src/t_fs_spec.lem_cppo:3046-3048` |
| `O_TRUNC` | the file is emptied (`fops_write` of the empty string); on Linux `EISDIR` if the path is a directory | `fs_spec/src/t_fs_spec.lem_cppo:3159-3178`, `:3018-3020` |
| `O_APPEND` | **no effect on any outcome**: the model has the flag in its set and in the Linux encoding (`0O00002000`) but no check reads it | `fs_spec/src/t_fs_spec.lem_cppo:266-286`, `:1301-1326` |
| `O_NOFOLLOW` | `ELOOP` if the last component is a symlink | `fs_spec/src/t_fs_spec.lem_cppo:3040` |
| `O_DIRECTORY` | `ENOTDIR` if the path is a file | `fs_spec/src/t_fs_spec.lem_cppo:3029-3031` |
| `O_NOATIME` | **not in the model's flag set at all** | `fs_spec/src/t_fs_spec.lem_cppo:266-286` (the set has no `O_NOATIME`; the Linux encoding has it commented out at `:1324`) |
| `O_RDONLY`, `O_RDWR`, `O_WRONLY` | the access mode; a permission failure is `EACCES`; `EISDIR` for `O_RDWR`/`O_WRONLY` on a directory | `fs_spec/src/t_fs_spec.lem_cppo:2917-2945`, `:3013-3015` |
| `O_CLOEXEC`, `O_NOCTTY`, `O_NONBLOCK`, `O_SYNC`, `O_DSYNC`, `O_RSYNC`, `O_TTY_INIT` | in the flag set; no check reads them | `fs_spec/src/t_fs_spec.lem_cppo:266-286` |
| `O_EXEC`, `O_SEARCH` | POSIX-only; the Linux encoding maps them to nothing | `fs_spec/src/t_fs_spec.lem_cppo:1301-1326` |

The model's own statement that a successful open is deterministic and that
"the operation succeeds iff ..." is `operation_spec_fsop_open`
(`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:608-671`), with the
success condition in `fsop_open_success_cond` (`:501-553`) and the
Linux-specific simplification in `fsop_open_special_cond_linux` (`:589-600`).

### 2.11 Readdir

- **The operation**: `os_readdir`
  (`fs_spec/src/t_fs_spec.lem_cppo:5159-5223`). The directory is opened by
  `fsop_opendir` (`:3504-3510`), whose checks are `fsop_opendir_checks`
  (`:3476-3491`).
- **Success**: the reply is the next name, or `RV_none` at the end of the
  directory.
- **Error set**: `EBADF` when the directory handle is unknown
  (`fs_spec/src/t_fs_spec.lem_cppo:5170-5171`, "posix/readdir.md EBADF:1");
  `opendir` itself answers `ENOENT` when the path resolves to nothing,
  `ENOTDIR` when it resolves to a file, and `EACCES` without read permission
  (`fs_spec/src/t_fs_spec.lem_cppo:3480-3483`;
  `fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:1392-1400`).
- **Nondeterminism (the important one for slice a3)**: the directory handle
  keeps two lists, `dhs_must_report` and `dhs_may_report`
  (`fs_spec/src/t_fs_spec.lem_cppo:1124-1126`): "the entries of the directory
  that may, but does not need to be still reported". A name added during the
  listing goes on the *may* list, a name removed during it moves from *must*
  to *may* (`:5179-5190`). The reply set is therefore
  `dhs_must_report ++ dhs_may_report` (`:5195`), and the model offers
  **every** name in that set as an alternative outcome (`:5195-5209`). So a
  readdir may report a name that was removed during the listing, and may
  omit a name that was added during it. This is exactly the weakness the
  12.16a3 slice notes ("weak: entries added or removed during a readdir may
  appear or not"), and the model's mechanism for it is the two lists.

### 2.12 Fsync, fdatasync, syncfs

**SibylFS does not model them.** There is no `fsync`, no `fdatasync` and no
`syncfs` anywhere in the model: the model's command set
(`ty_fs_command`, `fs_spec/src/t_fs_spec.lem_cppo:766-795`) has none of
them, and the OS-level command set (`ty_os_command`, `:817-868`) has none
either. `SC_FSYNC` (`fs_spec/src/t_fs_spec.lem_cppo:649`) is a
`sysconf` selector, not a call. The only thing the model says about
durability is nothing at all: there is no crash, power-loss or durability
model anywhere in the two files (the words do not occur). The crash contract
therefore stays ours (plan step 12.8's regimes, with DFSCQ's metadata-prefix
and Ferrite's vocabulary), as
`docs/plan/phases/12-formal-model-and-trace-validation.md:12-16-a-refinement-target`
says: "The crash contract is not SibylFS's (it has none): 12.8's regimes stay
ours".

### 2.13 Rmdir, symlink, readlink, lstat, pread, pwrite

Corrected 2026-11-09 (Brooks, from russ's question): an earlier draft said
these are not in dcfs's operation set. They are: `MakeFuseOps`
(`dcfs/fuse_ops.cc:MakeFuseOps`) registers `rmdir`, `symlink`, `readlink`,
`read` and `write`, and the kernel serves `lstat` with dcfs's `lookup` and
`getattr`. Their definitions: `fsop_rmdir`
(`fs_spec/src/t_fs_spec.lem_cppo:3872-3884`), `fsop_symlink` (`:4356-4371`),
`fsop_readlink` (`:4397-4410`), `fsop_lstat` (`:3923-3935`),
`fsop_pread_rn` (`:3449-3463`), `fsop_pwrite_rn` (`:4296-4310`). The model
already folds them into its kinds: `symlink` (with `mknod`, `mkdir` and
`create`) is its `create` kind and `rmdir` (with `unlink`) its `unlink` kind
(`formal/dcfs_ns_mutations.tla:CSys`, `:USys`); a read of a file is
`FRead` (`formal/dcfs_atime.tla:FRead`), which stands for both the kernel's
passthrough read and dcfs's `dcfs/dir_cache_fs.cc:DirCacheFS::Read`. The
plan's 12.16a slices place each. dcfs's `mknod` has no SibylFS command:
neither `ty_fs_command` (`fs_spec/src/t_fs_spec.lem_cppo:766-795`) nor
`ty_os_command` (`:817-868`) names one.

---

## 3. The Linux variants SibylFS has, and the per-filesystem ones it does not

### 3.1 What the model varies on

The model varies on the **operating system**, not on the **filesystem**. Its
architecture record (`architecture`, `fs_spec/src/t_fs_spec.lem_cppo:912-925`)
has these fields: `arch_abs_path_slash_slash`, `arch_linux_non_posix`,
`arch_link_directories`, the open-flag and seek encodings, and
`arch_allows_dir_read`, `arch_group_from_parent_dir`,
`arch_allows_removing_from_protected_dir_if_writeable`. Four such records
exist: `linux_arch` (`:1515-1532`), `posix_test_arch` (`:1533-1548`),
`mac_os_x_test_arch` (`:1549-1563`) and `freebsd_test_arch` (`:1564-1577`).
Every one of the "deviation" clauses in the model is guarded by
`is_linux_arch env`, `is_mac_os_x_arch env` or `is_freebsd_arch env`.

**There is no per-filesystem flag anywhere in the model.** The words ext4,
xfs, btrfs and tmpfs do not occur in `t_fs_spec.lem_cppo` or in
`t_fs_spec_fs_command_properties.lem_cppo` except inside comments citing
the *traces* the rules came from (for example
`fs_spec/src/t_fs_spec.lem_cppo:3546` cites an `hfsplus_loop/rename` trace
directory). What the model calls "Linux" is one behaviour, validated
against several Linux filesystems.

This is the answer to the question the 12.16 entry asks ("the SibylFS
per-fs flag where ext4/btrfs/xfs deviate"): **SibylFS has no per-fs flag,
and the note says so rather than inventing one.** The rule
`docs/rules/style/fuse-keeps-backing-contract.md` (a FUSE operation keeps
the backing's contract) and the principle
`docs/rules/design/behave-like-backing.md` (the same results the backing
gives) mean that a deviation of ext4 from xfs is a deviation dcfs inherits,
but SibylFS cannot tell us about it. `formal/Ideal.tla` must therefore
either

- state the *Linux* outcomes (what SibylFS gives), leaving the
  per-filesystem difference to be checked by dcfs's own differential tests
  against the backing (`test/qemu`), or
- carry a constant per filesystem, which is a decision for the design
  review, not for this note.

### 3.2 The Linux variants there are, per operation

| Operation | The Linux variant SibylFS gives | Where |
|---|---|---|
| rename | `EBUSY` when the source is the root | `fs_spec/src/t_fs_spec.lem_cppo:3592-3598` |
| rename | `ENOTDIR` when the source or the destination is a symlink with a trailing slash | `fs_spec/src/t_fs_spec.lem_cppo:3569-3573` |
| rename | `ENOTDIR` (not macOS/FreeBSD's `ENOENT`, `:3552-3561`) when the destination resolves to nothing, ends in a slash, and the source is a file | `fs_spec/src/t_fs_spec.lem_cppo:3544` |
| rename | `ENOTDIR` when the source is a file, the destination is a directory and the destination ends in a slash | `fs_spec/src/t_fs_spec.lem_cppo:3564-3565` |
| unlink | `ENOTDIR` when the path ends in a slash and resolves to nothing | `fs_spec/src/t_fs_spec.lem_cppo:4036` |
| unlink | `EISDIR` (with `EPERM`) when the path is a directory | `fs_spec/src/t_fs_spec.lem_cppo:4037-4039` |
| unlink | `ENOTDIR` when the path is a symlink with a trailing slash | `fs_spec/src/t_fs_spec.lem_cppo:4041-4042` |
| link | `ENOENT` when the destination ends in a slash | `fs_spec/src/t_fs_spec.lem_cppo:2764-2766` |
| link | `ENOTDIR`/`EPERM`/`ENOENT` when the source is a symlink with a trailing slash | `fs_spec/src/t_fs_spec.lem_cppo:2775-2782` |
| link | `EEXIST` when the resolution failed with `ENOTDIR` and the path resolved to something | `fs_spec/src/t_fs_spec.lem_cppo:2754-2757` |
| mkdir | `EEXIST` when the resolution failed with `ENOTDIR` and the path resolved to something | `fs_spec/src/t_fs_spec.lem_cppo:2853` |
| open | `EISDIR` when the path is a directory and `O_TRUNC` is given | `fs_spec/src/t_fs_spec.lem_cppo:3018-3020` |
| open | `EISDIR` when the path is a directory and `O_CREAT` is given | `fs_spec/src/t_fs_spec.lem_cppo:3068` |
| open | `ENOENT`/`ENOTDIR` when `O_CREAT` is given and the path ends in a slash (the destination resolves to nothing, or to an error) | `fs_spec/src/t_fs_spec.lem_cppo:3049-3051`, `:3066-3079` |
| open | `ELOOP` when `O_NOFOLLOW` is given and the last component is a symlink (Linux's answer; FreeBSD's is `EMLINK`) | `fs_spec/src/t_fs_spec.lem_cppo:3040-3042` |
| open | the model does **not** check that `O_EXCL` comes with `O_CREAT`, that `O_TRUNC` comes with a write mode, or that exactly one access mode is given: those checks are guarded by "not Linux" | `fs_spec/src/t_fs_spec.lem_cppo:2966-2994`, `:608-671` |
| open | the only special state left on Linux is `O_CREAT` with implementation-specific permission bits in the mode | `fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:589-600` |
| resolve | a symlink as the last component is followed, whatever the trailing slashes; `O_NOFOLLOW` stops that | `fs_spec/src/t_fs_spec.lem_cppo:2190-2210` |
| resolve | a path component that is a file and not a symlink and not the last one gives `ENOTDIR` | `fs_spec/src/t_fs_spec.lem_cppo:2264-2272` |
| resolve | no search permission on a component gives `EACCES`, except for the empty component (`""`) | `fs_spec/src/t_fs_spec.lem_cppo:2235-2239` |

**What `formal/Ideal.tla` must allow**, per operation, is therefore: the
union of the outcomes in section 2 (the model's error set, with every
nondeterministic alternative allowed), *plus* the Linux-specific ones above
where they are not already in the set. The Linux ones that are **not** in
the model's tabulated error set, and so need saying: `EBUSY` for a rename
of the root (the tabulated set has no `EBUSY`); `EMLINK` (FreeBSD only, so
not for a Linux backing); `ELOOP` for `open` with `O_NOFOLLOW` (the tabulated
set has `ELOOP`, so it is in).

---

## 4. What SibylFS leaves out that dcfs's operation set has

| What dcfs has | What SibylFS has | Where the scope is stated |
|---|---|---|
| **Extended attributes** (`setxattr`, `getxattr`, `listxattr`, `removexattr`) | nothing: the words do not occur in the model | the model's command set `ty_fs_command` (`fs_spec/src/t_fs_spec.lem_cppo:766-795`) and OS command set (`:817-868`) name every operation the model has; neither names an xattr call |
| **`fallocate`** | nothing | as above |
| **`fsync`, `fdatasync`, `syncfs`** | nothing | as above; `SC_FSYNC` (`:649`) is a `sysconf` selector |
| **`utimensat` / `utimes`** | nothing: the model has `st_atime`, `st_mtime`, `st_ctime` in the attributes (`:376-391`) but no operation that sets them | the command set, as above |
| **Crash behaviour** (power loss, crash consistency, durability) | nothing | as above; and the 12.16 entry says so: "The crash contract is not SibylFS's (it has none)" (`docs/plan/phases/12-formal-model-and-trace-validation.md:12-16-a-refinement-target`) |
| **`EINTR` for a cancelled request** | `EINTR` is in the model's error type (`fs_spec/src/t_fs_spec.lem_cppo:139`) but **no operation raises it** | the error type lists every errno the model knows (`:126-165`); the raised set is the `OSp_error_no_other` clauses of section 2, none of which contains `EINTR` |
| **`EAGAIN`** | `EAGAIN` is in the model's error type (`fs_spec/src/t_fs_spec.lem_cppo:130`) but **no operation raises it** | as above |
| **`O_NOATIME`** | not in the model's flag set | `open_flags` (`fs_spec/src/t_fs_spec.lem_cppo:266-286`); the Linux encoding has `O_NOATIME` commented out (`:1324`) |
| **`O_APPEND`'s effect** | the flag is in the set and in the encoding, but no check reads it | `open_flags` (`:266-286`), `linux_int_of_open_flag` (`:1301-1326`) |
| **`renameat2`'s `RENAME_NOREPLACE` and `RENAME_EXCHANGE`** | the model has plain `rename` only: `FS_RENAME of (res_name * res_name)` | `fs_spec/src/t_fs_spec.lem_cppo:785`, and `ty_fs_command_to_fsmonad` (`:4459-4474`) |
| **`RENAME_WHITEOUT`** | nothing | as above |
| **`O_TMPFILE`** | nothing | as above |
| **`statx`, birth times** | `stat`/`lstat` only, with a `ty_stats` record that has no birth time | `ty_stats` (`fs_spec/src/t_fs_spec.lem_cppo:378-391`) |
| **`io_uring`** | nothing | the command set, as above |
| **Hard links to a directory, links across directories** | linking a directory is unsupported: `arch_link_directories = false` and the model answers `EPERM` | `fs_spec/src/t_fs_spec.lem_cppo:919`, `:1519`, `:2783-2793` |
| **`mmap`** | nothing | the command set, as above |
| **The synthetic metadata** (`st_dev = 2049`, `st_ino` from 0, directory size 9999) | the model uses it, so a *trace* of a real filesystem does not check | `docs/plan/notes/sibylfs-checker-12.18.md:verdict` (that note's finding, already recorded) |

**`UNVERIFIED`:** that the words "xattr", "fallocate", "fsync" and "crash"
do not occur anywhere in the repository's *other* Lem files
(`t_fs_spec_properties.lem`, `t_fs_prelude.lem`, `t_list_array.lem`,
`t_dir_heap.lem_cppo`) was not checked exhaustively; the claim above rests
on the command sets, which are exhaustive by construction (every operation
the model has is one of the `ty_fs_command` or `ty_os_command` constructors,
dispatched by `ty_fs_command_to_fsmonad`,
`fs_spec/src/t_fs_spec.lem_cppo:4459-4474`, and
`os_run_os_command`, `:5395-5461`).

**EINTR, the point the 12.16 entry makes.** The entry says "EAGAIN is not
an outcome the ideal spec offers for any operation (EINTR is, for a
cancelled request)". The model's own position is that it offers **neither**:
`EINTR` is in the error type but no operation raises it. So the ideal
spec's `EINTR` is *ours*, not SibylFS's: it is the 12.16 entry's own
addition, and the note records that it has no Lem definition to cite.

---

## 5. A proposed module interface for `formal/Ideal.tla`

Superseded in part (2026-11-09): an Opus 5.5 design review of this section
(GO WITH CHANGES) refuted parts of it, among them items 1 and 2 of 5.6 (the
linearization points, and where `EAGAIN` still comes from). The design the
slices build is the amended 12.16a entry,
`docs/plan/phases/12-formal-model-and-trace-validation.md:12-16-amended-verify-against-sibylfs-then-retire-it`;
the review's findings are in `docs/plan/review-findings.tsv` under 12.16a.

This is a proposal for the design review (Opus 5.5), not a specification.
No TLA+ file is written here.

### 5.1 The shape the model already has, which the ideal spec should have

The refinement mapping must exhibit **linearizability**: each dcfs
operation takes effect at one instant between its call and its reply
(`docs/plan/phases/12-formal-model-and-trace-validation.md:12-16-a-refinement-target`).
`formal/dcfs.tla` already has the machinery for the two halves of that:

- the **effect point**: `EffectAtSyscall`
  (`formal/dcfs.tla:EffectAtSyscall`) says that what other requests see
  of D changes only at a mutation's backing syscall, and `SyscallStep`
  (`formal/dcfs.tla:SyscallStep`) names the actions that are one;
- the **observation**: `ReplyObservable`
  (`formal/dcfs.tla:ReplyObservable`) says every reply is one the backing
  filesystem gave, with `ReplyWitnessed`
  (`formal/dcfs.tla:ReplyWitnessed`) and `ImmediateWitnessed`
  (`formal/dcfs.tla:ImmediateWitnessed`) as the two cases.

The ideal spec should have the same shape, and SibylFS's two-phase
structure (`operation_phases_ok`,
`fs_spec/src/t_fs_spec_fs_command_properties.lem_cppo:100-119`) is the
model for it: an action that either succeeds or raises one of a set of
errors, and never both.

### 5.2 CONSTANTS

Proposed, each with the reason it is a constant and not a definition:

| Constant | What it is | Why |
|---|---|---|
| `Names` | the set of names a directory may hold | the model's `Names`; dcfs's model uses one directory (`formal/dcfs_base.tla:Names`) |
| `Objects` | the set of object identities | an identity is never reused (`formal/dcfs_base.tla:Objs`) |
| `ObjKinds` | the kinds an object may have: a file or a directory | SibylFS's `RN_file`/`RN_dir` (`fs_spec/src/t_fs_spec.lem_cppo:565-570`) |
| `Errnos` | the errnos the ideal spec may answer | the union of the tabulated error sets of section 2, **without** `EAGAIN` |
| `OpenFlags` | the flags an `Open` may carry: `O_CREAT`, `O_EXCL`, `O_TRUNC`, `O_APPEND`, `O_NOFOLLOW`, `O_DIRECTORY`, `O_NOATIME` | the flags dcfs passes through (plan step 23.12's inventory, as the 12.16 entry lists them) |
| `BackingFlavour` | which Linux variant to assume, if the design review wants one | SibylFS has no per-fs flag (section 3), so this is *ours*; a decision for the review |
| `WithPermissions` | whether the permission conditions are modelled | SibylFS makes them an aspect (`aspect_perms`, `fs_spec/src/t_fs_spec.lem_cppo:1620`); dcfs runs as root (`docs/rules/design/root-required.md`), so the permission branches may be dropped, which is a decision |

### 5.3 The state

The abstract filesystem: names to objects, object kinds and attributes.
Proposed as three variables (or one record), named for what they are:

```text
\* The abstract filesystem's directory: a name to the object it holds, or
\* NoObj for a name that holds nothing.
entries       \in [Names -> Objects \cup {NoObj}]

\* What each object is: "file" or "dir".
kind          \in [Objects -> ObjKinds]

\* Each object's attributes, abstracted the way dcfs's model abstracts
\* D's: a stamp that changes with every change to the object.
attrs         \in [Objects -> AttrStamps]

\* The link count of each object (a link, an unlink and a rename change it).
nlink         \in [Objects -> Nat]
```

The attribute abstraction is dcfs's own: `formal/dcfs_base.tla:BStates`
abstrizes D's attributes to a stamp that changes with every change
(`formal/dcfs_base.tla:ver`), and `formal/dcfs_base.tla:AnswerOK` reads a
getattr's answer against that stamp. The ideal spec should use the same
abstraction, so that the refinement mapping can compare the two without
inventing an attribute model SibylFS does not have.

`nlink` is the one attribute dcfs's model does *not* have (the model tracks
one directory D and its names), but SibylFS's rename and unlink outcomes
depend on the link count in their permission conditions
(`fs_spec/src/t_fs_spec.lem_cppo:3675-3685`), and the 12.16a1 rename slice
will want it.

### 5.4 One action per operation

Each action takes the parameters of its operation and produces one outcome:
a success (the state after) or an errno (the state unchanged). Proposed
names, following dcfs's own action names where they exist
(`formal/dcfs_steps.tla:CreateSyscall`,
`formal/dcfs_steps.tla:UnlinkSyscall`,
`formal/dcfs_steps.tla:RenameSyscall`,
`formal/dcfs_ns_reads.tla:RDFrom`):

| Action | Parameters | Outcome |
|---|---|---|
| `Lookup` | a name | `found` (the object) or `notfound`; never an error in the ideal spec (a missing name is a successful negative answer) |
| `Getattr` | an object | `ok` (the attributes) or `ENOENT` |
| `Readdir` | a directory | `ok` (a set of names) or `ENOENT` |
| `Create` | a name, a mode | `ok` (a new object) or `EEXIST` / `ENOENT` / `ENOTDIR` / `EACCES` |
| `Mkdir` | a name, a mode | `ok` (a new directory) or `EEXIST` / `ENOENT` / `ENOTDIR` / `EACCES` |
| `Unlink` | a name | `ok` or `ENOENT` / `ENOTDIR` / `EISDIR` / `EPERM` / `EACCES` |
| `Rmdir` | a name | `ok` or `ENOENT` / `ENOTDIR` / `ENOTEMPTY` / `EEXIST` / `EPERM` / `EACCES` |
| `Link` | a source name, a destination name | `ok` or `ENOENT` / `ENOTDIR` / `EEXIST` / `EPERM` / `EACCES` |
| `Rename` | a source name, a destination name | `ok` or `ENOENT` / `ENOTDIR` / `ENOTEMPTY` / `EINVAL` / `EISDIR` / `EEXIST` / `EBUSY` / `EACCES` / `EPERM` |
| `Setattr` (chmod) | an object, a mode | `ok` or `ENOENT` / `EPERM` |
| `Setattr` (chown) | an object, a uid, a gid | `ok` or `ENOENT` / `EPERM` |
| `Setattr` (truncate) | an object, a length | `ok` or `ENOENT` / `EINVAL` / `EISDIR` / `EACCES` |
| `Open` | a name, a set of flags, a mode | `ok` (an object, the flags in force) or `ENOENT` / `ENOTDIR` / `EEXIST` / `EACCES` / `EISDIR` / `ELOOP` |
| `Sync` | a kind (`fsync`, `fdatasync`, `syncfs`) | `ok` only: SibylFS has no sync (section 2.12), so the ideal spec's sync action is ours, and the crash contract stays ours |

Two of these need care in the design review:

- **`Setattr` is three operations.** SibylFS has three separate functions
  (chmod, chown, truncate) with different error sets; one TLA+ action with
  a kind parameter, or three actions, is a design choice. Three actions
  keep each error set next to its citation.
- **`Open` carries the flags**, and the flags' outcomes are what section 2.10
  gives. `O_APPEND` and `O_NOATIME` have no outcome in SibylFS
  (section 2.10): `O_APPEND` has no check at all, and `O_NOATIME` is not in
  the flag set. For `O_NOATIME` the *backing's* rule is the only source
  (it suppresses the access-time update), and that rule is not SibylFS's.
  `formal/Ideal.tla` must either state it from the backing
  (`docs/rules/design/behave-like-backing.md`) or leave the access time out
  of the ideal spec's attributes, which the 12.16 entry already hints at
  ("Where the mapping needs a limitation (atime lag, close-to-open), the
  limitation is a named weakening in the ideal spec").

### 5.5 The observable view the refinement mapping uses

The mapping goes from `dcfs.tla`'s replies to the ideal spec's actions. The
ideal spec must expose a view of its state that the mapping can compare
with what dcfs served. Proposed:

```text
\* What a client observes of the abstract filesystem: each name's object
\* (or NoObj) and each object's attributes and kind.
View == [entries |-> entries,
         kind   |-> kind,
         attrs  |-> attrs,
         nlink  |-> nlink]
```

and the mapping compares, for each reply of a dcfs request, the ideal
spec's action taken with the same parameters at the instant of the reply.
The instant is the crux: the 12.16 entry requires the mapping to *exhibit*
the linearization point, and `formal/dcfs.tla:EffectAtSyscall` already
names the one step of a request at which the world changes
(`formal/dcfs.tla:EffectAtSyscall`). So the mapping is: for each dcfs
request, there is one `Ideal` action whose parameters are the request's, and
the ideal spec's state after that action equals what dcfs's reply says.

### 5.6 The open design questions

1. **How does the mapping exhibit the linearization point?** The dcfs
   model's reply is not the effect: a mutation's reply comes several steps
   after its syscall (the phase-3 recording and the attribute refresh), and
   an answer served from the cache is replied in the same step it is served.
   The mapping must therefore say *which* step of the dcfs request
   corresponds to the ideal spec's action: the syscall (the effect point,
   `formal/dcfs.tla:EffectAtSyscall`), or the reply. The property
   `formal/dcfs.tla:RenameObservedAtomic` already pins the rename case at
   the syscall, which suggests the syscall; but then the ideal spec's
   action for a *read* (a lookup, a getattr, a readdir) has no syscall of
   its own to be the action's instant, and the mapping for those must use
   the reply. So the mapping is per-operation-kind, and the design review
   should say so.
2. **How does EAGAIN show as a refinement failure?** The ideal spec has no
   `EAGAIN` (section 4), so a dcfs reply of `EAGAIN` has no ideal action
   to map to, and the refinement `Spec => Ideal!Spec` fails at that step.
   That failure is the expected-red `formal/limitations/atomicity_eagain.cfg`
   of slice a1: the config must be one TLC run that reaches an `EAGAIN`
   reply and expects the counterexample. **Two things have to be decided:**
   (a) the counterexample's *length* (the plan asks for it: "a TLC test that
   expects its counterexample (with its length)"), which depends on the
   bounds; and (b) whether the failing property is the refinement itself or
   a named weakening in the ideal spec, as the 12.16 entry allows ("Where
   the mapping needs a limitation (atime lag, close-to-open), the limitation
   is a named weakening in the ideal spec, as `formal/limitations/` does
   today"). `EAGAIN` is not a limitation of the *mapping* but a reply the
   ideal spec forbids, so it reads as a violation, not a weakening; the
   review should confirm that reading.
   Note also that dcfs's model produces `EAGAIN` in three places, not one:
   the readdir that could not populate (`formal/dcfs_ns_reads.tla:RDFrom`),
   the unlink that refused (`formal/dcfs_ns_mutations.tla:ReplyEagain`) and
   the rename that refused (`formal/dcfs_steps.tla:RenameWait` and
   `formal/dcfs_ns_mutations.tla:ReplyEagain`). The plan's a1 text names
   "unlink, rename and readdir". The expected-red config must therefore
   reach one of them, and the shortest is probably the readdir's.
3. **`EINTR`: SibylFS's or ours?** Section 4 shows SibylFS raises it
   nowhere, while the 12.16 entry says the ideal spec offers it "for a
   cancelled request". So the ideal spec's `EINTR` has no Lem citation. The
   review should decide whether the ideal spec states it (and cites
   something else, e.g. dcfs's own `docs/rules/design/design-cancellation.md`),
   or whether the mapping treats a cancelled request as *no operation at
   all* (the request never took effect), which is what
   `formal/dcfs.tla:ReplyWitnessed` already implies for `EAGAIN` and
   `EINTR` ("`EAGAIN` and `EINTR` come only from a request that had no
   effect").
4. **Does the ideal spec model permissions at all?** SibylFS's permission
   conditions are an aspect, and dcfs runs as root
   (`docs/rules/design/root-required.md`). If the ideal spec drops them,
   the error sets shrink (no `EACCES`, no `EPERM`), and the mapping gets
   easier; if it keeps them, the ideal spec needs a permission model that
   dcfs's model does not have. This is the biggest single decision in the
   interface, and it decides the size of every error set.
5. **One directory or a tree?** SibylFS's model is a whole tree with
   path resolution; dcfs's model is one directory (`formal/dcfs_base.tla`).
   The ideal spec could be a tree (then the mapping must resolve paths) or
   a flat directory with names (then a rename across directories is
   outside it, as the 12.16a slice split already says: "Out of scope:
   atomicity of a composite syscall (LOOKUP then UNLINK under the inode
   lock)"). The slice split's a3 also says the cross-directory rename is
   12.16b/12.20's business.
6. **`RENAME_EXCHANGE` and `RENAME_NOREPLACE`.** dcfs's model has them
   (`formal/dcfs_steps.tla:RenameFlags`), SibylFS does not (section 4). The
   ideal spec must either state them from dcfs's own model or leave them
   out; leaving them out means the mapping has no action to map them to,
   which is another refinement failure.
7. **Readdir's weak listing.** The model's two lists (`dhs_must_report`,
   `dhs_may_report`, `fs_spec/src/t_fs_spec.lem_cppo:1124-1126`) give
   exactly the weakness 12.16a3 wants ("entries added or removed during a
   readdir may appear or not"). The ideal spec's readdir action should
   therefore be *set-valued* in its outcome: "a set of names, any superset
   of the names that were there at the start minus those removed, and any
   subset of those added". The design review should confirm that shape,
   because a deterministic listing would be a *stronger* guarantee than the
   backing gives, which `docs/rules/design/behave-like-backing.md` forbids
   ("A guarantee the backing does not give is not given by dcfs either").
8. **What the ideal spec says about `O_APPEND` and `O_NOATIME`.** Neither
   has a SibylFS outcome (section 2.10). `O_APPEND` needs nothing in the
   ideal spec (it changes where writes go, not what an open answers);
   `O_NOATIME` needs the backing's rule, which is not in SibylFS at all.

---

## 6. What was not verified

- Whether any file of the SibylFS repository other than `LICENSE.txt`
  states a term, and whether `fs_spec/src/posix/` (a copy of the POSIX.1-2013
  text) carries a rights notice: `UNVERIFIED`.
- That the words "xattr", "fallocate", "fsync" and "crash" occur nowhere in
  the repository's other Lem files, beyond the command sets examined:
  `UNVERIFIED`.
- Whether ext4, xfs and btrfs differ in any way SibylFS's "Linux" variant
  hides: `UNVERIFIED` by construction, since SibylFS has no per-filesystem
  flag (section 3). The differential evidence is dcfs's own, in
  `test/qemu`, not SibylFS's.
- The behaviour of the model under the `aspect_perms` aspect as the
  **binaries** build it (the pinned checker's build turns the aspects on by
  default, per `fs_spec/src/README`): `UNVERIFIED` for the binaries; the
  source at the pin is what this note cites, and its aspects are on by
  default there too.
