// Known-bad input of status_without_builder.query: absl::ErrnoToStatus, and a
// return of a status made by an absl::...Error function.
#include <cerrno>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"

namespace dcfs {

absl::Status FromErrno() {
  return absl::ErrnoToStatus(errno, "open");  // HIT
}

absl::Status Fails(int value) {
  if (value < 0) {
    return absl::InvalidArgumentError(absl::StrCat("negative: ", value));  // HIT
  }
  return absl::OkStatus();
}

absl::StatusOr<int> Counted(int value) {
  if (value < 0) return absl::OutOfRangeError("negative");  // HIT
  return value;
}

absl::Status Either(int value, const absl::Status &passed) {
  if (value == 0) return value > 1 ? absl::AbortedError("one") : passed;  // HIT
  return value > 2 ? passed : absl::CancelledError("two");  // HIT
}

absl::StatusOr<int> EitherCounted(int value, absl::StatusOr<int> passed) {
  return value < 0 ? absl::DataLossError("neg") : passed;  // HIT
}

absl::Status Missing() {
  return absl::NotFoundError("no such thing");  // HIT
}

}  // namespace dcfs
