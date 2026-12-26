// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints the .deb files of a dependency set (debs_lock.h), the text of
// debs.lock and of trixie_*.lock:
//
//   bazel run //third_party/debian:lock_debs -- "$PWD"/MODULE.bazel.lock SET
//
// The path is absolute: `bazel run` starts the tool in its runfiles.
#include <fcntl.h>

#include <cstddef>
#include <span>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "third_party/debian/debs_lock.h"

namespace {

absl::StatusOr<std::string> Lock(const std::string &path,
                                 const std::string &set) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string module_lock, dcfs::ReadAll(fd));
  return dcfs::LockedDebs(module_lock, set);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> args =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  constexpr size_t kModuleLock = 1;
  constexpr size_t kSet = 2;
  constexpr int kNothingPrinted = 2;
  if (args.size() != kSet + 1) {
    absl::FPrintF(stderr, "usage: lock_debs MODULE.bazel.lock SET\n");
    return kNothingPrinted;
  }
  absl::StatusOr<std::string> lock = Lock(args[kModuleLock], args[kSet]);
  if (!lock.ok()) {
    absl::FPrintF(stderr, "lock_debs: %s\n", lock.status().ToString());
    return kNothingPrinted;
  }
  absl::PrintF("%s", *lock);
  return 0;
}
