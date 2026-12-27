// Known-good input of exit_after_failed_restore.query: the real shape of
// ExitAfterFailedCredentialRestore (dcfs/as_caller.cc), which logs a literal
// and the Status it was given, flushes the sinks and exits.
#include <span>
#include <string>

#include "absl/log/log.h"
#include "absl/status/status.h"

namespace absl {

void FlushLogSinks();

}  // namespace absl

namespace bedrock {

namespace syscalls {

[[noreturn]] void _Exit(int status);
absl::Status setfsuid(unsigned uid);
absl::Status setgroups(std::span<const unsigned> groups);
absl::Status setfsgid(unsigned gid);
absl::Status capset(int sets);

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

void RestoreRoot(std::span<const unsigned> groups) {
  ExitIfNotRestored(syscalls::setfsuid(0));
  ExitIfNotRestored(syscalls::setgroups(groups));
  ExitIfNotRestored(syscalls::setfsgid(0));
  ExitIfNotRestored(syscalls::capset(1));
}

void RestoreInCleanup() {
  [] { ExitIfNotRestored(syscalls::capset(2)); }();
}

// A function of another name may do what it likes.
void SomethingElse(const absl::Status &status) {
  std::string text = status.ToString();
  LOG(ERROR) << text.size();
}

}  // namespace bedrock
