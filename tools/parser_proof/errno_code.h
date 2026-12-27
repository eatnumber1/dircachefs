// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl::ErrnoToStatusCode without a branch. crux asks its solver about each
// branch, and the real one has one for each errno, in every question that dcfs
// asks a status about its code. errno_code_test.cc compares the two for every
// errno; errno_code_stub.cc is linked over the real one.
#ifndef TOOLS_PARSER_PROOF_ERRNO_CODE_H_
#define TOOLS_PARSER_PROOF_ERRNO_CODE_H_

#include <cerrno>
#include <cstddef>
#include <iterator>
#include <utility>

#include "absl/status/status.h"

namespace dcfs {

// The errnos that have a code of their own (absl/status/status.cc, 20260817).
// The others have UNKNOWN.
struct ErrnoAndCode {
  int error;
  absl::StatusCode code;
};
// NOLINTBEGIN(misc-include-cleaner): <cerrno> has them all, whichever header of
// the kernel's it takes them from.
inline constexpr ErrnoAndCode kErrnoCodes[] = {
    {.error = 0, .code = absl::StatusCode::kOk},
    {.error = EINVAL, .code = absl::StatusCode::kInvalidArgument},
    {.error = ENAMETOOLONG, .code = absl::StatusCode::kInvalidArgument},
    {.error = E2BIG, .code = absl::StatusCode::kInvalidArgument},
    {.error = EDESTADDRREQ, .code = absl::StatusCode::kInvalidArgument},
    {.error = EDOM, .code = absl::StatusCode::kInvalidArgument},
    {.error = EFAULT, .code = absl::StatusCode::kInvalidArgument},
    {.error = EILSEQ, .code = absl::StatusCode::kInvalidArgument},
    {.error = ENOPROTOOPT, .code = absl::StatusCode::kInvalidArgument},
    {.error = ENOTSOCK, .code = absl::StatusCode::kInvalidArgument},
    {.error = ENOTTY, .code = absl::StatusCode::kInvalidArgument},
    {.error = EPROTOTYPE, .code = absl::StatusCode::kInvalidArgument},
    {.error = ESPIPE, .code = absl::StatusCode::kInvalidArgument},
    {.error = ETIMEDOUT, .code = absl::StatusCode::kDeadlineExceeded},
    {.error = ENODEV, .code = absl::StatusCode::kNotFound},
    {.error = ENOENT, .code = absl::StatusCode::kNotFound},
    {.error = ENOMEDIUM, .code = absl::StatusCode::kNotFound},
    {.error = ENXIO, .code = absl::StatusCode::kNotFound},
    {.error = ESRCH, .code = absl::StatusCode::kNotFound},
    {.error = EEXIST, .code = absl::StatusCode::kAlreadyExists},
    {.error = EADDRNOTAVAIL, .code = absl::StatusCode::kAlreadyExists},
    {.error = EALREADY, .code = absl::StatusCode::kAlreadyExists},
    {.error = ENOTUNIQ, .code = absl::StatusCode::kAlreadyExists},
    {.error = EPERM, .code = absl::StatusCode::kPermissionDenied},
    {.error = EACCES, .code = absl::StatusCode::kPermissionDenied},
    {.error = ENOKEY, .code = absl::StatusCode::kPermissionDenied},
    {.error = EROFS, .code = absl::StatusCode::kPermissionDenied},
    {.error = ENOTEMPTY, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EISDIR, .code = absl::StatusCode::kFailedPrecondition},
    {.error = ENOTDIR, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EADDRINUSE, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EBADF, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EBADFD, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EBUSY, .code = absl::StatusCode::kFailedPrecondition},
    {.error = ECHILD, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EISCONN, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EISNAM, .code = absl::StatusCode::kFailedPrecondition},
    {.error = ENOTBLK, .code = absl::StatusCode::kFailedPrecondition},
    {.error = ENOTCONN, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EPIPE, .code = absl::StatusCode::kFailedPrecondition},
    {.error = ESHUTDOWN, .code = absl::StatusCode::kFailedPrecondition},
    {.error = ETXTBSY, .code = absl::StatusCode::kFailedPrecondition},
    {.error = EUNATCH, .code = absl::StatusCode::kFailedPrecondition},
    {.error = ENOSPC, .code = absl::StatusCode::kResourceExhausted},
    {.error = EDQUOT, .code = absl::StatusCode::kResourceExhausted},
    {.error = EMFILE, .code = absl::StatusCode::kResourceExhausted},
    {.error = EMLINK, .code = absl::StatusCode::kResourceExhausted},
    {.error = ENFILE, .code = absl::StatusCode::kResourceExhausted},
    {.error = ENOBUFS, .code = absl::StatusCode::kResourceExhausted},
    {.error = ENOMEM, .code = absl::StatusCode::kResourceExhausted},
    {.error = EUSERS, .code = absl::StatusCode::kResourceExhausted},
    {.error = ECHRNG, .code = absl::StatusCode::kOutOfRange},
    {.error = EFBIG, .code = absl::StatusCode::kOutOfRange},
    {.error = EOVERFLOW, .code = absl::StatusCode::kOutOfRange},
    {.error = ERANGE, .code = absl::StatusCode::kOutOfRange},
    {.error = ENOPKG, .code = absl::StatusCode::kUnimplemented},
    {.error = ENOSYS, .code = absl::StatusCode::kUnimplemented},
    {.error = ENOTSUP, .code = absl::StatusCode::kUnimplemented},
    {.error = EAFNOSUPPORT, .code = absl::StatusCode::kUnimplemented},
    {.error = EPFNOSUPPORT, .code = absl::StatusCode::kUnimplemented},
    {.error = EPROTONOSUPPORT, .code = absl::StatusCode::kUnimplemented},
    {.error = ESOCKTNOSUPPORT, .code = absl::StatusCode::kUnimplemented},
    {.error = EXDEV, .code = absl::StatusCode::kUnimplemented},
    {.error = EAGAIN, .code = absl::StatusCode::kUnavailable},
    {.error = ECOMM, .code = absl::StatusCode::kUnavailable},
    {.error = ECONNREFUSED, .code = absl::StatusCode::kUnavailable},
    {.error = ECONNABORTED, .code = absl::StatusCode::kUnavailable},
    {.error = ECONNRESET, .code = absl::StatusCode::kUnavailable},
    {.error = EINTR, .code = absl::StatusCode::kUnavailable},
    {.error = EHOSTDOWN, .code = absl::StatusCode::kUnavailable},
    {.error = EHOSTUNREACH, .code = absl::StatusCode::kUnavailable},
    {.error = ENETDOWN, .code = absl::StatusCode::kUnavailable},
    {.error = ENETRESET, .code = absl::StatusCode::kUnavailable},
    {.error = ENETUNREACH, .code = absl::StatusCode::kUnavailable},
    {.error = ENOLCK, .code = absl::StatusCode::kUnavailable},
    {.error = ENOLINK, .code = absl::StatusCode::kUnavailable},
    {.error = ENONET, .code = absl::StatusCode::kUnavailable},
    {.error = EDEADLK, .code = absl::StatusCode::kAborted},
    {.error = ESTALE, .code = absl::StatusCode::kAborted},
    {.error = ECANCELED, .code = absl::StatusCode::kCancelled},
};
// NOLINTEND(misc-include-cleaner)

// (Each row a constant: of a loop over the table the compiler makes branches.)
template <size_t... kRow>
constexpr absl::StatusCode CodeInRows(int error, std::index_sequence<kRow...>) {
  auto code = absl::StatusCode::kUnknown;
  ((code = error == kErrnoCodes[kRow].error ? kErrnoCodes[kRow].code : code),
   ...);
  return code;
}
constexpr absl::StatusCode ErrnoCode(int error) {
  return CodeInRows(error, std::make_index_sequence<std::size(kErrnoCodes)>());
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ERRNO_CODE_H_
