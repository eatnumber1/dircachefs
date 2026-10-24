# Magic numbers, 2026-10-23

Plan step 25.72, part 0 (russ, 2026-10-20: "turn on
cppcoreguidelines-avoid-magic-numbers with the smaller list (0, 1, and 2)").
Slice 25.72a counts the findings of the check on today's tree before any
conversion, turns the check on, and lists every finding in
`tools/style_checks_allow.txt`. The next slices convert literals to named
constants that cite their source (`docs/style.md`
`rule-numbers-cite-their-source`) and take the lines off the list.

## The check and its options

The pinned clang-tidy 22.1.8 has one check under two names:
`cppcoreguidelines-avoid-magic-numbers` and its alias
`readability-magic-numbers` (`clang-tidy --list-checks -checks='*'`;
`--dump-config` shows the same seven options under both names).
Slice 25.72a enables `cppcoreguidelines-avoid-magic-numbers`, for these
reasons:

- it is the name russ wrote;
- `.clang-tidy` names the `cppcoreguidelines-*` checks it turns on one by one,
  while the `readability-*` glob would turn the alias on by itself, so the
  alias stays denied (`-readability-magic-numbers`, with the reason that
  `tools/style_checks.py` requires). With both names on, clang-tidy prints one
  diagnostic that carries both names
  (`[cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers]`), and
  `parse_tidy` makes one finding per name, so every number would need two
  allowlist lines.

The options of the pinned binary (`clang-tidy --dump-config`) and the values
`.clang-tidy` gives them. The defaults are the "other default ignores" the plan
entry rules out:

| Option | Default | `.clang-tidy` |
|---|---|---|
| `IgnoredIntegerValues` | `1;2;3;4;` | `0;1;2` |
| `IgnoredFloatingPointValues` | `1.0;100.0;` | empty |
| `IgnoreAllFloatingPointValues` | false | false |
| `IgnorePowersOf2IntegerValues` | false | false |
| `IgnoreBitFieldsWidths` | true | false |
| `IgnoreTypeAliases` | false | false |
| `IgnoreUserDefinedLiterals` | false | false |

So only the integers 0, 1 and 2 are written bare. Floats (no float literal
exists in our C++ today, so the empty float list costs nothing now), powers of
two, bit-field widths, octal mode bits and hex masks are all reported. A
literal that initializes a `const` or `constexpr` variable is not reported
(`tidy_good.cc` has them): that is where a number is named.

## How the findings were counted

The full-tree pass of `//tools:style_checks_test` (the five `style_findings`
targets: `//dcfs`, `//dcfs/testonly`, `//test/qemu`, `//bench` and `//tools`),
with the check on and the options above. A finding is one distinct file, line
and column, so a header that many translation units include counts once. The
result is the sum of the `cppcoreguidelines-avoid-magic-numbers` lines added to
the allowlist, one line per file and function, 902 findings in
85 files and 210 lines.
`tools/style_matchers/tidy_bad.cc` and `tidy_good.cc` are not in the pass and
not in the count (the style test does not read them): `tidy_good.cc` must have
no finding and `tidy_bad.cc` is marked.

A "test" is a file named `*_test.cc` or `*_test.h`, or under `dcfs/testonly/`
(test support) or `test/qemu/guest/` (every file there is a guest test).

## Per directory

| Directory | Findings | Files | In tests | Share in tests |
|---|---|---|---|---|
| `dcfs` | 592 | 53 | 450 | 76% |
| `dcfs/testonly` | 40 | 9 | 40 | 100% |
| `bench` | 63 | 4 | 0 | 0% |
| `tools` | 135 | 12 | 111 | 82% |
| `test/qemu/guest` | 72 | 7 | 72 | 100% |
| all | 902 | 85 | 673 | 75% |

## By kind and by value

| Kind | Findings |
|---|---|
| other decimal | 521 |
| power of two | 143 |
| octal (mode bits) | 129 |
| hex | 109 |

Distinct values: 168. The most common:

| Value | Findings |
|---|---|
| `3` | 102 |
| `1000` | 97 |
| `5` | 49 |
| `4` | 36 |
| `6` | 27 |
| `0755` | 20 |
| `10` | 20 |
| `0600` | 20 |
| `64` | 17 |
| `7` | 17 |
| `16` | 17 |
| `4096` | 14 |

## Top files

| File | Findings |
|---|---|
| `dcfs/dir_cache_fs_test.cc` | 208 |
| `tools/test_first_test.cc` | 96 |
| `dcfs/file_handle_test.cc` | 46 |
| `dcfs/device_id.cc` | 39 |
| `bench/dcfs_bench.cc` | 37 |
| `dcfs/metadata_cache_test.cc` | 35 |
| `dcfs/device_id_test.cc` | 34 |
| `dcfs/testonly/trace_recorder_test.cc` | 28 |
| `dcfs/backing_test.cc` | 24 |
| `test/qemu/guest/kernel_facts_test.cc` | 20 |
| `dcfs/syscalls_test.cc` | 18 |
| `test/qemu/guest/removed_test.cc` | 18 |
| `dcfs/metadata_cache.cc` | 16 |
| `dcfs/mounts_below.cc` | 14 |
| `bench/dm_delay.cc` | 12 |

The top ten files that are not tests:

| File | Findings |
|---|---|
| `dcfs/device_id.cc` | 39 |
| `bench/dcfs_bench.cc` | 37 |
| `dcfs/metadata_cache.cc` | 16 |
| `dcfs/mounts_below.cc` | 14 |
| `bench/dm_delay.cc` | 12 |
| `dcfs/escape.cc` | 9 |
| `dcfs/file_handle.cc` | 9 |
| `tools/gated_files.cc` | 9 |
| `tools/test_first.cc` | 9 |
| `bench/tree.cc` | 8 |

## Every file

| File | Findings | Test |
|---|---|---|
| `bench/dcfs_bench.cc` | 37 |  |
| `bench/dm_delay.cc` | 12 |  |
| `bench/process.cc` | 6 |  |
| `bench/tree.cc` | 8 |  |
| `dcfs/backing.cc` | 4 |  |
| `dcfs/backing_fault_test.cc` | 5 | test |
| `dcfs/backing_syscalls_test.cc` | 6 | test |
| `dcfs/backing_test.cc` | 24 | test |
| `dcfs/context.h` | 2 |  |
| `dcfs/device_id.cc` | 39 |  |
| `dcfs/device_id.h` | 1 |  |
| `dcfs/device_id_fault_test.cc` | 4 | test |
| `dcfs/device_id_test.cc` | 34 | test |
| `dcfs/dir_cache_fs.h` | 1 |  |
| `dcfs/dir_cache_fs_test.cc` | 208 | test |
| `dcfs/escape.cc` | 9 |  |
| `dcfs/escape_test.cc` | 9 | test |
| `dcfs/fd_test.cc` | 1 | test |
| `dcfs/file_handle.cc` | 9 |  |
| `dcfs/file_handle_test.cc` | 46 | test |
| `dcfs/fixed_string_test.cc` | 2 | test |
| `dcfs/fsck.cc` | 2 |  |
| `dcfs/fsck_test.cc` | 6 | test |
| `dcfs/fuse_ops_test.cc` | 6 | test |
| `dcfs/fuse_request_channel_test.cc` | 6 | test |
| `dcfs/fuse_request_test.cc` | 1 | test |
| `dcfs/instance_lock.cc` | 5 |  |
| `dcfs/instance_lock_test.cc` | 1 | test |
| `dcfs/main.cc` | 8 |  |
| `dcfs/metadata_cache.cc` | 16 |  |
| `dcfs/metadata_cache.h` | 1 |  |
| `dcfs/metadata_cache_test.cc` | 35 | test |
| `dcfs/migrate.cc` | 7 |  |
| `dcfs/migrate_test.cc` | 8 | test |
| `dcfs/mount_dcfs.cc` | 7 |  |
| `dcfs/mount_dcfs_test.cc` | 2 | test |
| `dcfs/mount_fds_test.cc` | 3 | test |
| `dcfs/mount_options.cc` | 1 |  |
| `dcfs/mounts_below.cc` | 14 |  |
| `dcfs/proc_file.cc` | 3 |  |
| `dcfs/proc_file_test.cc` | 1 | test |
| `dcfs/proc_status.cc` | 2 |  |
| `dcfs/proc_status_test.cc` | 1 | test |
| `dcfs/query_plan_test.cc` | 1 | test |
| `dcfs/ret_check_test.cc` | 2 | test |
| `dcfs/sqlite.cc` | 2 |  |
| `dcfs/sqlite_test.cc` | 2 | test |
| `dcfs/startup_channel.cc` | 1 |  |
| `dcfs/startup_channel_fault_test.cc` | 4 | test |
| `dcfs/startup_channel_test.cc` | 2 | test |
| `dcfs/status_test.cc` | 3 | test |
| `dcfs/subprocess.cc` | 3 |  |
| `dcfs/syscalls.cc` | 2 |  |
| `dcfs/syscalls_process_test.cc` | 2 | test |
| `dcfs/syscalls_test.cc` | 18 | test |
| `dcfs/testonly/checking_observers.cc` | 1 | test |
| `dcfs/testonly/files.h` | 2 | test |
| `dcfs/testonly/files_test.cc` | 1 | test |
| `dcfs/testonly/hypervisor.h` | 1 | test |
| `dcfs/testonly/invariant_checker.cc` | 1 | test |
| `dcfs/testonly/main_recorder.cc` | 1 | test |
| `dcfs/testonly/process.cc` | 1 | test |
| `dcfs/testonly/trace_recorder.cc` | 4 | test |
| `dcfs/testonly/trace_recorder_test.cc` | 28 | test |
| `dcfs/umount_helper.cc` | 3 |  |
| `dcfs/umount_helper_test.cc` | 7 | test |
| `test/qemu/guest/caller_capabilities_test.cc` | 8 | test |
| `test/qemu/guest/crashed_daemon_test.cc` | 3 | test |
| `test/qemu/guest/guest.cc` | 5 | test |
| `test/qemu/guest/guest_test.cc` | 8 | test |
| `test/qemu/guest/kernel_facts_test.cc` | 20 | test |
| `test/qemu/guest/removed_test.cc` | 18 | test |
| `test/qemu/guest/stacked_backing_test.cc` | 10 | test |
| `tools/banned_symbols_fixture.cc` | 2 |  |
| `tools/gated_files.cc` | 9 |  |
| `tools/gated_files_cli.cc` | 1 |  |
| `tools/gated_files_test.cc` | 1 | test |
| `tools/process_runner.cc` | 2 |  |
| `tools/process_runner_test.cc` | 4 | test |
| `tools/test_first.cc` | 9 |  |
| `tools/test_first_buildozer_test.cc` | 4 | test |
| `tools/test_first_cli.cc` | 1 |  |
| `tools/test_first_cli_test.cc` | 2 | test |
| `tools/test_first_main_test.cc` | 4 | test |
| `tools/test_first_test.cc` | 96 | test |

The same counts per function are the `cppcoreguidelines-avoid-magic-numbers`
lines of `tools/style_checks_allow.txt`.

## Exit codes and mask sources

The constants that name exit codes and modes cite this section. Each entry
says what was checked and how.

- **git 128** (`kGitFatal` in `tools/gated_files_test.cc` and
  `tools/test_first_test.cc`). Measured with git 2.43.0 (`git --version`):
  `git show HEAD:no/such/path` exits 128; `git cat-file -e HEAD:no/such/file`
  exits 128; `git rev-list --reverse HEAD --not nosuchrev` exits 128. The
  mechanism (git's fatal-error exit) was not checked against git's source.
- **bash `128+N`** (`kSignalStatusBase` in `tools/process_runner.cc`).
  Checked in the installed bash manual, section "Exit Status": "bash uses the
  value of 128+N as the exit status" when a command dies of fatal signal N.
- **Execute mask `0111`** (`kAnyExecute` in `tools/process_runner.cc`).
  Checked in `inode(7)`: `S_IXUSR` 00100, `S_IXGRP` 00010, `S_IXOTH` 00001.
- **Bazel exit codes** (`kBazelTestsFailed` and `kBazelPartialAnalysis` in
  `tools/test_first.h`). The lane runs Bazel 9.2.0 (`build-label.txt` in the
  local install base). The `ExitCode` enum of that install, class
  `com.google.devtools.build.lib.util.ExitCode` in `A-server.jar`, was read by
  reflection on its static fields with a source program run by `java -cp`:
  `TESTS_FAILED` has code 3, and `PARTIAL_ANALYSIS_FAILURE` has code 3.
  Among the classes of `com/google/devtools/build/lib/`, only
  `runtime/commands/QueryEnvironmentBasedCommand` names
  `PARTIAL_ANALYSIS_FAILURE` besides `ExitCode`, so a query that answers from
  the packages that loaded exits with it. `TESTS_FAILED` is named by
  `runtime/AggregatingTestListener`.
