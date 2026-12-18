// Known-bad input of exit_after_failed_restore.query: each overload of
// ExitAfterFailedCredentialRestore does one thing more than log, flush and
// _Exit, or lacks an attribute. Each marked line is a finding.
#include <ostream>
#include <string>

#include "absl/log/log.h"
#include "absl/log/log_sink.h"
#include "absl/status/status.h"

namespace absl {

void FlushLogSinks();

}  // namespace absl

namespace dcfs {

namespace syscalls {

[[noreturn]] void _Exit(int status);

}  // namespace syscalls

constexpr int kMountExitFailure = 32;

void Helper();
std::string Describe(const absl::Status &status);

struct Counter {
  void Count();
  ~Counter();
  Counter operator+(const Counter &other) const;
};

struct Printable {};
std::ostream &operator<<(std::ostream &out, const Printable &printable);

// An extra free call.
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, int) {
  Helper();  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A member call.
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, Counter &counter) {
  counter.Count();  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A constructed local with a destructor (and its construction).
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, long) {
  Counter counter;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// An operator call.
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const Counter &left, const Counter &right) {
  Counter sum = left + right;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A call inside the log's arguments.
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, char) {
  LOG(ERROR) << Describe(restored);  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A logged operand that is not a literal, an integer or a Status: its
// operator<< is code of ours.
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const Printable &printable) {
  LOG(ERROR) << printable;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A lambda.
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, short) {
  [[maybe_unused]] auto log = [] {};  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A chained member of the log message that is not what LOG(severity) << ...
// expands to: ToSinkAlso and ToSinkOnly run a LogSink of ours, WithPerror
// formats errno (library code, but not what the plain statement does).
[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, absl::LogSink *sink) {
  LOG(ERROR).ToSinkAlso(sink) << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, absl::LogSink *sink, int) {
  LOG(ERROR).ToSinkOnly(sink) << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored, double) {
  LOG(ERROR).WithPerror() << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// No noinline.
[[noreturn]] void ExitAfterFailedCredentialRestore(  // HIT
    const absl::Status &restored, unsigned) {
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// No noreturn.
[[gnu::noinline]] void ExitAfterFailedCredentialRestore(  // HIT
    const absl::Status &restored, float) {
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

}  // namespace dcfs
