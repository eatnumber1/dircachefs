// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_STATUS_H_
#define BEDROCK_STATUS_H_

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/types/source_location.h"

// RETURN_IF_ERROR and ASSIGN_OR_RETURN are Abseil's own aliases of the
// ABSL_ macros, enabled on purpose (russ, 2026-10-10) by the define the
// //bedrock:status target exports.
#ifndef ABSL_DEFINE_UNQUALIFIED_STATUS_MACROS
#error \
    "bedrock/status.h needs the //bedrock:status define (Abseil's short macros)"
#endif

namespace bedrock {

constexpr inline std::string_view kErrnoTypeUrl =
    "rus.har.mn/bedrock/status/errno";

// All syscall/libc failures in dcfs/ must be turned into a Status via this
// function (bedrock::ErrnoToStatus), never via absl::ErrnoToStatus directly:
// only this wrapper attaches the kErrnoTypeUrl payload that
// GetErrnoFromStatus()/StatusToErrno() and callers such as
// ReadGeneration() rely on to recover the original errno.
absl::Status ErrnoToStatus(int error_number, std::string_view message);
// The payload that marks an errno status as an answer dcfs produced itself,
// not one it forwarded from the backing filesystem (docs/style.md 1.7).
constexpr inline std::string_view kOriginTypeUrl =
    "rus.har.mn/bedrock/status/origin";
// ErrnoToStatus for an errno dcfs chose, because it failed or refused
// (EAGAIN after a retry budget, a cache-disk EIO, a refusal): the request's
// handler logs it at ERROR, where an errno forwarded from a syscall on the
// backing filesystem is logged at no level (ProducedByDcfs).
absl::Status ProducedErrnoToStatus(int error_number, std::string_view message);
// Whether `status` is an error dcfs produced: one with no errno payload (a
// StatusBuilder error, a SQLite failure), or built by ProducedErrnoToStatus.
// False for an errno forwarded from a syscall (ErrnoToStatus), which is the
// backing filesystem's answer.
bool ProducedByDcfs(const absl::Status &status);
// `status` marked as dcfs's own (a copy with the origin payload; OK stays
// OK), for a failure that is dcfs's although its cause carries an errno of
// the backing filesystem: a backing change that could not be recorded.
absl::Status MarkProducedByDcfs(absl::Status status);
// Builders for new errors that do not come from a syscall (docs/style.md
// 1.6). Abseil has no absl::InternalErrorBuilder and the like. Each returns
// an absl::StatusBuilder with the code, so the message is streamed:
//
//   return InternalErrorBuilder() << "fuse_session_new failed";
//
// `loc` defaults to the caller's line, which the status then records.
inline absl::StatusBuilder InternalErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kInternal, loc);
}
inline absl::StatusBuilder FailedPreconditionErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kFailedPrecondition, loc);
}
inline absl::StatusBuilder NotFoundErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kNotFound, loc);
}
inline absl::StatusBuilder InvalidArgumentErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kInvalidArgument, loc);
}
inline absl::StatusBuilder AbortedErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kAborted, loc);
}
inline absl::StatusBuilder PermissionDeniedErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kPermissionDenied, loc);
}
inline absl::StatusBuilder UnimplementedErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kUnimplemented, loc);
}
inline absl::StatusBuilder AlreadyExistsErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kAlreadyExists, loc);
}
inline absl::StatusBuilder ResourceExhaustedErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kResourceExhausted, loc);
}
inline absl::StatusBuilder OutOfRangeErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kOutOfRange, loc);
}
inline absl::StatusBuilder DataLossErrorBuilder(
    absl::SourceLocation loc = absl::SourceLocation::current()) {
  return absl::StatusBuilder(absl::StatusCode::kDataLoss, loc);
}

absl::StatusOr<int> GetErrnoFromStatus(const absl::Status &status);

// The errno `status` carries (ErrnoToStatus), to ask whether it is a given
// one; 0, which is none, for OK and for a failure that carries none (the
// cache's own, say). For the errno to reply, StatusToErrno.
int CarriedErrno(const absl::Status &status);

absl::StatusOr<int> ErrorNameToErrno(std::string_view error_name);
std::string ErrnoToErrorName(int error_number);

// Returns the errno corresponding to `status`: the errno payload
// (kErrnoTypeUrl, as set by ErrnoToStatus) if present, otherwise a fixed
// StatusCode->errno mapping. Returns 0 for absl::OkStatus().
int StatusToErrno(const absl::Status &status);

// A failure that may happen and is not the caller's to return: logged with
// what is lost (`what_is_lost`, a non-empty string literal: the style check
// failure_dropped refuses anything else), the result of a best-effort call.
// One log line on a failure, nothing on success beyond the test of ok(). A
// loop's caller, or a path a hostile peer can repeat, uses the rate-limited
// form of the tree (LOG_EVERY_N_SEC(WARNING, 60)) in its own failure branch
// instead of this: this one logs every failure.
void LogIfFailed(const absl::Status &status, std::string_view what_is_lost);

template <typename T>
void LogIfFailed(const absl::StatusOr<T> &result,
                 std::string_view what_is_lost) {
  LogIfFailed(result.status(), what_is_lost);
}

// `status`, but OK if its errno is `expected`: the one failure that a call may
// give and that is none to its caller (an unlink of a file that is not there,
// a signal to a process that ended). So the caller has one path:
// LogIfFailed(OkIfErrno(call, ENOENT), "what is lost").
absl::Status OkIfErrno(const absl::Status &status, int expected);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_STATUS_H_
