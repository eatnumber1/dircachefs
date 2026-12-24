// Known-good input of status_without_builder.query: a status passed on, an
// expected status made as a value and not returned, and dcfs's own
// helpers (written here as stand-ins).
#include "absl/status/status.h"

namespace dcfs {

absl::Status Other();
absl::Status ErrnoToStatus(int error_number, const char *what);
absl::Status InternalErrorBuilder();

absl::Status PassesOn() {
  absl::Status status = Other();
  return status;
}

absl::Status FromDcfs() { return ErrnoToStatus(5, "open"); }

absl::Status Built() { return InternalErrorBuilder(); }

absl::Status Matches(const absl::Status &status);

// An error that is an argument inside a return, and one made inside a lambda
// that is not what is returned: not the returned value.
absl::Status ReturnsWrapped() { return Matches(absl::NotFoundError("x")); }

int ErrorInsideALambda() {
  auto run = [] {
    absl::Status made = absl::InternalError("y");
    return made.ok();
  };
  return run() ? 0 : 1;
}

bool Expected(const absl::Status &actual) {
  absl::Status expected = absl::NotFoundError("expected");
  return actual.code() == expected.code();
}

}  // namespace dcfs
