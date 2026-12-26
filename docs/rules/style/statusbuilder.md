---
id: rule-statusbuilder
kind: local
mechanized: style_matcher:status_without_builder
audience: [author, style-review]
strength: rule
section: 1.6
order: 50
layout: block
title: Build a status with StatusBuilder
index: style
index_order: 360
index_with: error-handling-one-page
---

A status is built with `dcfs::ErrnoToStatus` or a builder of
`bedrock/status.h`, never `absl::ErrnoToStatus` or an `absl::...Error` (russ:
not `StrCat`).

<!-- background -->

**Build a status one of three ways (russ: StatusBuilder, not `StrCat`).**

1. A failed syscall or libc call: `dcfs::ErrnoToStatus(errno, what)`,
   immediately after the call, never `absl::ErrnoToStatus`: only the dcfs
   wrapper attaches the `kErrnoTypeUrl` payload that `GetErrnoFromStatus`
   and `StatusToErrno` read (`status.h:15-19`). An error the kernel should
   see as a given errno is built the same way (`ErrnoToStatus(ENOTDIR,
   "the source is not a directory")`, `backing.cc:462`).
2. Any other new error: a builder helper from `bedrock/status.h`. Abseil has
   no
   `absl::InternalErrorBuilder` and the like, so `bedrock/status.h` provides
   `InternalErrorBuilder()`, `FailedPreconditionErrorBuilder()`,
   `NotFoundErrorBuilder()`, `InvalidArgumentErrorBuilder()`,
   `AbortedErrorBuilder()`, `UnimplementedErrorBuilder()`,
   `AlreadyExistsErrorBuilder()` and `ResourceExhaustedErrorBuilder()`, each
   returning `absl::StatusBuilder(absl::StatusCode::kX, loc)` with `loc` a
   defaulted `absl::SourceLocation::current()` parameter, so the status
   records the caller's line:

   ```
   return InternalErrorBuilder()
          << "fuse_session_mount(" << mountpoint << ") failed";
   ```

   Not `absl::InternalError(absl::StrCat(...))` or any `absl::XError(...)`
   in production code. A code with no helper uses
   `absl::StatusBuilder(absl::StatusCode::kX)` directly.
3. Context on a status from elsewhere: `absl::StatusBuilder(status) <<
   "..."` or `RETURN_IF_ERROR(expr) << "..."` (tested,
   `status_test.cc`; used in `main.cc` and `device_id.cc`).

**StatusBuilder keeps the errno payload.** Verified three ways. The header:
`StatusBuilder(const Status &)` wraps the original status and `SetPayload`
only adds (`status_builder.h:162-175`, `:290-297`). The source: the built
result is made by `StatusRep::Clone(message, include_payloads=true, ...)`
(`status_builder.cc` `SetMessage`; `internal/status_internal.cc:216`). The
tests: `ErrnoPayloadTest.SurvivesStatusBuilderAnnotation` and
`...SurvivesAbslReturnIfErrorAnnotation` (`status_test.cc:86,94`) recover
`ENOENT` from an annotated `ErrnoToStatus`. So add context to an errno
status with `StatusBuilder`, never by rebuilding it with
`absl::Status(code, message)` (that drops the payload and `StatusToErrno`
falls back to its code table). Not verified: `.SetCode()` on an errno
status (nothing does it). The streamed text is joined as `original;
added`, so start it with words, not `;` or a space.

**Codes** (production constructor counts):
- `kFailedPrecondition` (16): a startup check failed (`main.cc:144,186,300`),
  the cache database is corrupt or belongs to another filesystem
  (`migrate.cc:54,75,301`, `backing.cc:483`), an object used in a state it
  cannot be (`sqlite.cc:335`).
- `kNotFound` (10): the cache has no such row; callers use
  `absl::IsNotFound` (`metadata_cache.cc:88`, `mount_fds.cc:25`).
- `kInternal` (5, and every `RET_CHECK`): a broken invariant, or a libfuse
  call that failed without an errno (`main.cc:483-531`): a bug in dcfs.
- `kInvalidArgument` (4): malformed input (`file_handle.cc:83`).
  `kAborted` (2): the inode changed since the mutation resolved it; the
  caller retries three times, then `EAGAIN` (`metadata_cache.cc:1413`,
  `dir_cache_fs.cc:824-831`). `kUnimplemented`, `kAlreadyExists`,
  `kResourceExhausted`: as named.
- `kUnavailable` is BUSY and LOCKED from SQLite (`EAGAIN`: retry). A
  failure of the cache database's storage (`SQLITE_IOERR`,
  `SQLITE_READONLY`) keeps the code and carries an errno payload `EIO`
  (`sqlite.cc`, item 1: an error the kernel should see as a given errno is
  built with that errno), so that a caller is not told to retry it.
- A status that reaches a FUSE reply and means something to the client
  carries an errno (item 1); without one `StatusToErrno` uses its code
  table (`kInternal` becomes `ELIBBAD`, `kFailedPrecondition` `EBUSY`): a
  diagnostic, not an answer.
