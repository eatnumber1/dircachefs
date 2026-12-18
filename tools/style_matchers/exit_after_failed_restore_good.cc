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

// The caller: its body is the one if, and the real call sites pass the call
// that restored (or failed to) as the argument.
void ExitIfNotRestored(const absl::Status &restored) {
  if (!restored.ok()) ExitAfterFailedCredentialRestore(restored);
}

absl::Status Restore(int value);

void RestoreRoot() {
  ExitIfNotRestored(Restore(0));
  ExitIfNotRestored(Restore(1));
}

void RestoreInCleanup() {
  [] { ExitIfNotRestored(Restore(2)); }();
}

// A function of another name may do what it likes.
void SomethingElse(const absl::Status &status) {
  std::string text = status.ToString();
  LOG(ERROR) << text.size();
}

}  // namespace dcfs
