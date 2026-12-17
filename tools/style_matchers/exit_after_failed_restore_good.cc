// Known-good input of exit_after_failed_restore.query: the real shape of
// ExitAfterFailedCredentialRestore (dcfs/backing.cc), which logs a literal
// and the Status it was given, flushes the sinks and exits.
#include <string>

#include "absl/log/log.h"
#include "absl/status/status.h"

namespace absl {

void FlushLogSinks();

}  // namespace absl

namespace dcfs {

namespace syscalls {

[[noreturn]] void _Exit(int status);

}  // namespace syscalls

constexpr int kMountExitFailure = 32;

[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored) {
  LOG(ERROR) << "cannot restore root's filesystem credentials, exiting: "
             << restored;
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A function of another name may do what it likes.
void SomethingElse(const absl::Status &status) {
  std::string text = status.ToString();
  LOG(ERROR) << text.size();
}

}  // namespace dcfs
