// Known-bad input of exit_after_failed_restore.query: each overload of
// ExitAfterFailedCredentialRestore does one thing more than log, flush and
// _Exit, or lacks an attribute, and trips the one rule named above it (no
// other: //tools:style_matchers_test, deleting a rule of the query must turn
// a line here unreported). Each marked line is a finding.
#include <ostream>
#include <string>

#include "absl/log/log.h"
#include "absl/log/log_sink.h"
#include "absl/status/status.h"

namespace absl {

void FlushLogSinks();
// Only to give a call a default argument (the real one has none).
void FlushLogSinks(int level, int extra = 0);

}  // namespace absl

namespace bedrock {

namespace syscalls {

[[noreturn]] void _Exit(int status);
absl::Status setfsuid(unsigned uid);

}  // namespace syscalls

constexpr int kMountExitFailure = 32;

void Helper();
int Number(const absl::Status &status);
absl::Status Make();
absl::Status Wrap(absl::Status status);
extern const absl::Status kOther;

enum Unscoped { kA };
enum class Scoped { kB };
std::ostream &operator<<(std::ostream &out, Unscoped value);
std::ostream &operator<<(std::ostream &out, Scoped value);

// Converts to int, and so prints as one through the stream.
struct Convertible {
  operator int() const;
};

template <int>
struct Tag {};

// Has a destructor: a temporary of it is a bound temporary.
struct Counter {
  void Count();
  ~Counter();
};

struct Plain {
  Plain operator+(const Plain &other) const;
};

// A user-provided constructor, no destructor.
struct Built {
  Built();
};

struct Dtor {
  int value;
  ~Dtor();
};

struct Printable {};
std::ostream &operator<<(std::ostream &out, const Printable &printable);

#define BAD(...)                                                     \
  [[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore( \
      const absl::Status &restored, __VA_ARGS__)

// A free call.
BAD(Tag<1>) {
  Helper();  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A member call.
BAD(Counter &counter) {
  counter.Count();  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// An operator call.
BAD(const Plain &left, const Plain &right) {
  (void)(left + right);  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A call through a function pointer.
BAD(void (*function)()) {
  function();  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A call inside the log's arguments.
BAD(Tag<2>) {
  LOG(ERROR) << Number(restored);  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A logged operand that is not a literal, an integer or a Status: its
// operator<< is code of ours.
BAD(const Printable &printable) {
  LOG(ERROR) << printable;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A chained member of the log message that is not what LOG(severity) << ...
// expands to: ToSinkAlso and ToSinkOnly run a LogSink of ours, WithPerror
// formats errno (library code, but not what the plain statement does).
BAD(absl::LogSink *sink) {
  LOG(ERROR).ToSinkAlso(sink) << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

BAD(absl::LogSink *sink, Tag<3>) {
  LOG(ERROR).ToSinkOnly(sink) << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

BAD(Tag<4>) {
  LOG(ERROR).WithPerror() << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A logged operand that is an enum or a class that converts to an integer:
// the stream operator<< picked is code of ours (or a conversion function).
BAD(Unscoped value) {
  LOG(ERROR) << value;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

BAD(Scoped value) {
  LOG(ERROR) << value;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

BAD(const Convertible &value) {
  LOG(ERROR) << value;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A severity that does not end by the exit status: LOG(FATAL) and LOG(DFATAL)
// abort, LOG(INFO) and LOG(WARNING) are not the one the real function uses.
BAD(Tag<16>) {
  LOG(FATAL) << "x";  // HIT
}

BAD(Tag<17>) {
  LOG(DFATAL) << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

BAD(Tag<18>) {
  LOG(WARNING) << "x";  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A floating-point operand is not an integer.
BAD(Tag<19>) {
  LOG(ERROR) << 1.5;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A construction (no destructor, so no temporary of its own).
BAD(Tag<5>) {
  (void)Built();  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A temporary with a destructor (an aggregate: no construction).
BAD(Tag<6>) {
  (void)Dtor{};  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A local variable, with nothing else in it.
BAD(Tag<7>) {
  [[maybe_unused]] int local = 0;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A lambda.
BAD(Tag<8>) {
  (void)[]{};  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// new.
BAD(Tag<9>) {
  (void)new int;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// delete.
BAD(int *pointer) {
  delete pointer;  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// An asm statement.
BAD(Tag<12>) {
  asm("");  // HIT
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// A default argument, in a call of an allowed function.
BAD(Tag<13>) {
  absl::FlushLogSinks(1);  // HIT
  syscalls::_Exit(kMountExitFailure);
}

// The one-statement ExitIfNotRestored the exit function is called from, and a
// plain overload of the exit function for the overloads below to call (in an
// unnamed namespace: the good fixture defines the same two, and the fixtures
// are linked together).
namespace {

[[noreturn, gnu::noinline]] void ExitAfterFailedCredentialRestore(
    const absl::Status &restored) {
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

void ExitIfNotRestored(const absl::Status &restored) {
  if (!restored.ok()) ExitAfterFailedCredentialRestore(restored);
}

}  // namespace

// ExitIfNotRestored runs between the failed restore and the exit, as the
// wrong user: its body is that one `if` and nothing else.
// An extra statement before the if.
template <int>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  (void)status.ok();
  if (!status.ok()) ExitAfterFailedCredentialRestore(status);
}

// An else.
template <char>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  if (!status.ok())
    ExitAfterFailedCredentialRestore(status);
  else {
  }
}

// A second statement in the if.
template <long>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  if (!status.ok()) {
    ExitAfterFailedCredentialRestore(status);
    ExitAfterFailedCredentialRestore(status);
  }
}

// Another condition.
template <short>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  if (status.ok()) ExitAfterFailedCredentialRestore(status);
}

// An init statement.
template <unsigned>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  if ((void)status.ok(); !status.ok()) ExitAfterFailedCredentialRestore(status);
}

// A call of the exit function with more arguments than the status.
template <bool>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  if (!status.ok()) ExitAfterFailedCredentialRestore(status, Tag<1>());
}

// A status that is not the parameter, in the condition or in the call.
template <signed char>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  if (!kOther.ok()) ExitAfterFailedCredentialRestore(status);
}

template <unsigned char>
void ExitIfNotRestored(const absl::Status &status) {  // HIT
  if (!status.ok()) ExitAfterFailedCredentialRestore(kOther);
}

// No parameter to test, a second parameter, a default argument.
void ExitIfNotRestored() {}  // HIT

void ExitIfNotRestored(const absl::Status &status, Tag<30>) {  // HIT
  if (!status.ok()) ExitAfterFailedCredentialRestore(status);
}

template <long long>
void ExitIfNotRestored(const absl::Status &status = Make()) {  // HIT
  if (!status.ok()) ExitAfterFailedCredentialRestore(status);
}

// The exit function called, or its address taken, from anywhere else.
void Elsewhere(const absl::Status &status) {
  ExitAfterFailedCredentialRestore(status);  // HIT
}

[[maybe_unused]] void (*const kExitFunction)(const absl::Status &) =
    &ExitAfterFailedCredentialRestore;  // HIT

// A call of ExitIfNotRestored whose argument is not directly a call of the
// restoring functions: something of ours may run between the failed restore
// and here.
void NotDirect(const absl::Status &status) {
  ExitIfNotRestored(status);  // HIT
}

void NotARestore() {
  ExitIfNotRestored(Make());  // HIT
}

// A function of ours that restores (it calls the wrapper and more), and one
// of a wrapper's name outside bedrock::syscalls.
absl::Status RaiseCapFsetid();
absl::Status capset(int sets);

void OursNotAWrapper() {
  ExitIfNotRestored(RaiseCapFsetid());  // HIT
}

void AWrappersNameElsewhere() {
  ExitIfNotRestored(capset(1));  // HIT
}

void Wrapped() {
  ExitIfNotRestored(Wrap(syscalls::setfsuid(0)));  // HIT
}

void CastToStatus() {
  ExitIfNotRestored(absl::Status(syscalls::setfsuid(0)));  // HIT
}

void CallInALambda() {
  ExitIfNotRestored([] {  // HIT
    Helper();
    return syscalls::setfsuid(0);
  }());
}

void MoreThanOneArgument() {
  ExitIfNotRestored(syscalls::setfsuid(0), Tag<30>());  // HIT
}

// ExitIfNotRestored reached through a pointer or a reference: its calls are
// not seen.
[[maybe_unused]] void (*const kPointer)(const absl::Status &) =
    &ExitIfNotRestored;  // HIT

[[maybe_unused]] void (&kReference)(const absl::Status &) =
    ExitIfNotRestored;  // HIT

// No noinline.
[[noreturn]] void ExitAfterFailedCredentialRestore(  // HIT
    const absl::Status &restored, Tag<14>) {
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

// No noreturn.
[[gnu::noinline]] void ExitAfterFailedCredentialRestore(  // HIT
    const absl::Status &restored, Tag<15>) {
  absl::FlushLogSinks();
  syscalls::_Exit(kMountExitFailure);
}

}  // namespace bedrock
