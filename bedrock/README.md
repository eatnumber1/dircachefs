# bedrock

Small C++ libraries for programs that talk to Linux: system calls with typed
descriptors, `absl::Status` helpers, child processes and `/proc`. They depend
on Abseil and on nothing else of this repository
(`//tools:bedrock_deps_test`), so another project can use them without the
file system.

## Libraries

Each is a target of `//bedrock`, with a header of the same name unless the
table says otherwise. The header has the details.

| Target | What it is for |
| --- | --- |
| `syscalls` | One wrapper for each system call, in the namespace `syscalls`: a status that carries the errno, and `FileDescriptor` (`fd.h`), which owns a descriptor and gives no `int`. Also typed `ioctl` requests (`ioctl_requests.h`) and the clock of file times (`file_clock.h`) |
| `syscalls_process` | The same for processes and sockets: `fork`, `execve`, `posix_spawn`, `waitpid`, `kill`, `socket` |
| `status` | An errno in an `absl::Status` and back, builders for new errors, `LogIfFailed` for a failure that is nobody's to return |
| `ret_check` | `RET_CHECK` and its kind: an internal error where an invariant does not hold |
| `subprocess` | `RunProgram`: runs a program and reads its output |
| `fork_split` | `ForkSplit`: a fork whose two processes run separate functions |
| `termination_signals` | A flag that SIGHUP, SIGINT and SIGTERM set, for a daemon's loop, and a SIGPIPE that does not kill it |
| `environment` | The process's environment as a map |
| `proc_file` | A file of `/proc` or `/sys` as a string, and the mount table |
| `mountinfo` | A line of the mount table, taken apart |
| `proc_status` | A task's ids, groups and capabilities, from its `/proc` status file |
| `capability_set` | A set of `CAP_*` |
| `clock_reading` | The time, or the errno of the failure to read it, in two registers |
| `poll_timeout` | An `absl::Duration` as `poll(2)` takes it |
| `dirents` | The walk over what `getdents64(2)` returns |
| `escape` | Bytes, such as a file's name, as printable text and back |
| `span_of` | A `std::span` of a pointer and a count that a C interface gives |
| `msan` | What the kernel wrote, for MemorySanitizer |
| `concat` | `CONCAT`: two tokens pasted into one name |

`//bedrock/testonly` has the helpers for tests:

| Target | What it is for |
| --- | --- |
| `assert_ok_and_assign` | `ASSERT_OK_AND_ASSIGN` |
| `files` | Reads, writes, lists and removes files. Also a device-mapper device (`dm_device.h`) |
| `process` | Runs commands, and makes user namespaces |
| `syscalls_extra` | Wrappers of the system calls that only tests make |
| `thread_at_fsuid` | A thread with a given filesystem uid |
| `wrapper_calls` | Fails a test whose `-Wl,--wrap` fake never ran, when the test runs with `--dcfs_wrappers=suite` or `=scenario` |
| `own_filter` | For the guest tests of this repository: refuses a `--test_filter` that a target's own filter would override |

`backing_fd`, `backing_syscalls`, `credentials`, `fd_raw` and `fusectl` are
not open to other projects: they are about this repository's file system, or
a check here names each of their users.

## Using it

A package of this repository names the target in its `deps`, such as
`//bedrock:status`. A package of another Bazel module names
`@dircachefs//bedrock:status`; `test/non_root_module` is an example, and its
`MODULE.bazel` shows the lines that such a module needs, the C++ toolchain's
among them. This repository's `.bazelrc` does not reach it.

Everything is in the C++ namespace `bedrock` (`bedrock::ErrnoToStatus`,
`bedrock::syscalls::openat`). Each header also has a using-directive for
`namespace dcfs`, whose code writes the names unqualified. No other project
needs it, and it goes once that code is converted.

`//bedrock:status` also defines `ABSL_DEFINE_UNQUALIFIED_STATUS_MACROS` for
whatever depends on it, which gives Abseil's `RETURN_IF_ERROR` and
`ASSIGN_OR_RETURN` without their prefix.
