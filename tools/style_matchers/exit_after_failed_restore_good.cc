// Known-good input of exit_after_failed_restore.query: the real shape of
// ExitAfterFailedCredentialRestore (dcfs/backing.cc), which logs a literal
// and the Status it was given, flushes the sinks and exits.
#include <span>
#include <string>

#include "absl/log/log.h"
#include "absl/status/status.h"

namespace absl {

void FlushLogSinks();

}  // namespace absl

namespace dcfs {

namespace syscalls {

[[noreturn]] void _Exit(int status);
// Declared through a macro: tools/raw_syscalls_test.py reads a bare name
// followed by `(` as a call of the libc function.
#define DECLARE_STATUS_FUNCTION(name, ...) absl::Status name(__VA_ARGS__)
DECLARE_STATUS_FUNCTION(setfsuid, unsigned uid);
DECLARE_STATUS_FUNCTION(setgroups, std::span<const unsigned> groups);
DECLARE_STATUS_FUNCTION(setfsgid, unsigned gid);
DECLARE_STATUS_FUNCTION(capset, int sets);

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

absl::Status RaiseCapFsetid();

void RestoreRoot(std::span<const unsigned> groups) {
  ExitIfNotRestored(syscalls::setfsuid(0));
  ExitIfNotRestored(syscalls::setgroups(groups));
  ExitIfNotRestored(syscalls::setfsgid(0));
  ExitIfNotRestored(syscalls::capset(1));
}

void RestoreInCleanup() {
  [] { ExitIfNotRestored(RaiseCapFsetid()); }();
}

// A function of another name may do what it likes.
void SomethingElse(const absl::Status &status) {
  std::string text = status.ToString();
  LOG(ERROR) << text.size();
}

}  // namespace dcfs
